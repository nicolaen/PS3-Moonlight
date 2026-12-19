#include "xmb_catalog.h"

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "net_logger.h"
#include "random.h"
#include "ui.h"
#include "uuid.h"

#define XMB_USRDIR       "/dev_hdd0/game/MNLTENH01/USRDIR"
#define XMB_ROOT         "/dev_hdd0/game/MNLTENH01/USRDIR/xmb"
#define XMB_HOSTS_INI    XMB_ROOT "/hosts.ini"
#define XMB_LAUNCH_INI   XMB_ROOT "/launch.ini"

#define XMB_MAX_HOSTS    64
#define XMB_HOST_ID_LEN  64
#define XMB_MAX_APPS     64
#define XMB_APP_NAME_LEN 128
#define XMB_ASSET_LEN    32

typedef struct {
    int id;
    char name[XMB_APP_NAME_LEN];
    char asset[XMB_ASSET_LEN];
} xmb_app_t;

static int xmb_mkdir(const char *path) {
    if (mkdir(path, 0700) == 0 || errno == EEXIST) return 0;
    return -1;
}

static int xmb_finish_file(FILE *file) {
    int ok = 1;
    if (fflush(file) != 0) ok = 0;
    if (fsync(fileno(file)) != 0) ok = 0;
    if (fclose(file) != 0) ok = 0;
    return ok ? 0 : -1;
}

/** Open dest_path + ".tmp" in the same directory. The destination is not touched. */
static int xmb_begin_publish(const char *dest_path, char *temp_path, size_t temp_size, FILE **file) {
    int written;

    if (!dest_path || !temp_path || !file || temp_size == 0) return -1;
    *file = NULL;
    written = snprintf(temp_path, temp_size, "%s.tmp", dest_path);
    if (written < 0 || (size_t)written >= temp_size) return -1;

    *file = fopen(temp_path, "w");
    if (!*file) {
        NLOG("XMB: failed to open %s", temp_path);
        return -1;
    }
    return 0;
}

/** CellOS rename fails with EEXIST instead of replacing dest_path.
 *  Move a live file to a same-directory aside name, then move temp onto dest.
 *  The aside suffix is not a catalog asset name. If installing temp fails,
 *  restore the previous file and unlink temp. If that restore fails, leave
 *  both temp and the aside file in place. */
static int xmb_replace_file(const char *temp_path, const char *dest_path) {
    char aside_path[300];
    struct stat st;
    int written;

    if (!temp_path || !dest_path) return -1;

    if (stat(dest_path, &st) != 0) {
        if (errno != ENOENT) {
            unlink(temp_path);
            return -1;
        }
        if (rename(temp_path, dest_path) == 0) return 0;
        unlink(temp_path);
        return -1;
    }

    written = snprintf(aside_path, sizeof(aside_path), "%s.aside", dest_path);
    if (written < 0 || (size_t)written >= sizeof(aside_path)) {
        unlink(temp_path);
        return -1;
    }

    /* A leftover aside can itself cause EEXIST. Remove it only while dest is still here. */
    if (stat(aside_path, &st) == 0 && stat(dest_path, &st) == 0) {
        unlink(aside_path);
    }

    if (rename(dest_path, aside_path) != 0) {
        NLOG("XMB: failed to move %s aside", dest_path);
        unlink(temp_path);
        return -1;
    }
    if (rename(temp_path, dest_path) != 0) {
        if (rename(aside_path, dest_path) != 0) {
            NLOG("XMB: failed to restore %s", dest_path);
            return -1;
        }
        unlink(temp_path);
        return -1;
    }

    unlink(aside_path);
    return 0;
}

/** fflush/fsync/fclose the temp file, then publish it over dest_path.
 *  Any failure unlinks the temp file and leaves dest_path unchanged. */
static int xmb_commit_publish(const char *dest_path, const char *temp_path, FILE *file, int body_ok) {
    int durable = (xmb_finish_file(file) == 0);

    if (!body_ok || !durable) {
        unlink(temp_path);
        return -1;
    }
    if (xmb_replace_file(temp_path, dest_path) != 0) {
        NLOG("XMB: failed to replace %s", dest_path);
        return -1;
    }
    return 0;
}

/** Copy src into dst, dropping bytes below 0x20 and keeping at most dst_size-1 visible chars. */
static void xmb_copy_visible(char *dst, size_t dst_size, const char *src) {
    size_t out = 0;

    if (dst_size == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }

    for (size_t i = 0; src[i] != '\0' && out + 1 < dst_size; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x20) continue;
        dst[out++] = (char)c;
    }
    dst[out] = '\0';
}

static void xmb_trim_line(char *line) {
    char *start = line;
    size_t len;

    while (*start == ' ' || *start == '\t') start++;
    if (start != line) memmove(line, start, strlen(start) + 1);

    len = strlen(line);
    while (len > 0 && (unsigned char)line[len - 1] < 0x20) {
        line[--len] = '\0';
    }
    while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';
    }
}

/** Split on the first '=' so values may themselves contain '='. */
static int xmb_split_ini(char *line, char **key, char **value) {
    char *eq;
    char *end;

    if (!line || line[0] == '\0') return -1;
    eq = strchr(line, '=');
    if (!eq || eq == line) return -1;

    *eq = '\0';
    end = eq;
    while (end > line && (end[-1] == ' ' || end[-1] == '\t')) {
        end--;
    }
    *end = '\0';
    if (line[0] == '\0') return -1;

    *key = line;
    *value = eq + 1;
    return 0;
}

static int xmb_read_line(FILE *file, char *buf, size_t buf_size) {
    size_t len;

    if (!fgets(buf, (int)buf_size, file)) return -1;
    len = strlen(buf);
    if (len > 0 && buf[len - 1] == '\n') return 0;
    if (len + 1 >= buf_size) {
        int c;
        do {
            c = fgetc(file);
        } while (c != '\n' && c != EOF);
        buf[0] = '\0';
    }
    return 0;
}

static int xmb_host_id_ok(const char *host_id) {
    size_t len;

    if (!host_id || host_id[0] == '\0') return 0;
    len = strlen(host_id);
    if (len >= XMB_HOST_ID_LEN) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)host_id[i];
        if (!isalnum(c) && c != '_') return 0;
    }
    return 1;
}

static int xmb_find_host(char ids[][XMB_HOST_ID_LEN], int count, const char *host_id) {
    for (int i = 0; i < count; i++) {
        if (strcmp(ids[i], host_id) == 0) return i;
    }
    return -1;
}

static int xmb_make_uuid(char output[37]) {
    uuid_t uuid;

    if (ps3_random_bytes(uuid, sizeof(uuid)) != 0) return -1;
    uuid[6] = (uuid[6] & 0x0F) | 0x40;
    uuid[8] = (uuid[8] & 0x3F) | 0x80;
    uuid_unparse(uuid, output);
    return 0;
}

static char *xmb_extract_xml(const char *xml, const char *tag) {
    char start_tag[64];
    char end_tag[64];
    const char *start;
    const char *end;
    size_t len;
    char *result;
    int written;

    if (!xml || !tag) return NULL;
    written = snprintf(start_tag, sizeof(start_tag), "<%s>", tag);
    if (written < 0 || (size_t)written >= sizeof(start_tag)) return NULL;
    written = snprintf(end_tag, sizeof(end_tag), "</%s>", tag);
    if (written < 0 || (size_t)written >= sizeof(end_tag)) return NULL;

    start = strstr(xml, start_tag);
    if (!start) return NULL;
    start += strlen(start_tag);
    end = strstr(start, end_tag);
    if (!end) return NULL;

    len = (size_t)(end - start);
    result = malloc(len + 1);
    if (!result) return NULL;
    memcpy(result, start, len);
    result[len] = '\0';
    return result;
}

static int xmb_parse_applist(const char *xml, xmb_app_t *apps, int *count) {
    const char *curr = xml;

    *count = 0;
    if (!xml) return -1;

    while (curr && *count < XMB_MAX_APPS) {
        const char *app_start = strstr(curr, "<App>");
        const char *app_end;
        size_t block_len;
        char *block;
        char *title;
        char *id_str;

        if (!app_start) app_start = strstr(curr, "<app>");
        if (!app_start) break;

        app_end = strstr(app_start, "</App>");
        if (!app_end) app_end = strstr(app_start, "</app>");
        if (!app_end) break;

        block_len = (size_t)(app_end - app_start);
        block = malloc(block_len + 1);
        if (!block) return -1;
        memcpy(block, app_start, block_len);
        block[block_len] = '\0';

        title = xmb_extract_xml(block, "AppTitle");
        if (!title) title = xmb_extract_xml(block, "apptitle");
        id_str = xmb_extract_xml(block, "ID");
        if (!id_str) id_str = xmb_extract_xml(block, "id");

        if (title && id_str) {
            xmb_app_t *app = &apps[*count];
            app->id = atoi(id_str);
            xmb_copy_visible(app->name, sizeof(app->name), title);
            app->asset[0] = '\0';
            (*count)++;
        }

        free(title);
        free(id_str);
        free(block);
        curr = app_end + 6;
    }

    if (*count == 0) {
        char *id_str = xmb_extract_xml(xml, "ID");
        if (id_str) {
            char *title = xmb_extract_xml(xml, "AppTitle");
            apps[0].id = atoi(id_str);
            if (title) {
                xmb_copy_visible(apps[0].name, sizeof(apps[0].name), title);
            } else {
                xmb_copy_visible(apps[0].name, sizeof(apps[0].name), "Default Host Game");
            }
            apps[0].asset[0] = '\0';
            *count = 1;
            free(title);
            free(id_str);
        }
    }

    return (*count > 0) ? 0 : -1;
}

static int xmb_fetch_apps(handshake_info_t *info, xmb_app_t *apps, int *count) {
    char path[512];
    char uuid_str[40];
    unsigned char *response = NULL;
    size_t response_len = 0;
    int written;
    int parsed;

    *count = 0;
    if (info->unique_id[0] == '\0') return -1;
    if (xmb_make_uuid(uuid_str) != 0) return -1;

    written = snprintf(path, sizeof(path), "/applist?uniqueid=%s&uuid=%s",
                       info->unique_id, uuid_str);
    if (written < 0 || (size_t)written >= sizeof(path)) return -1;
    if (hv_https_get(info, path, &response, &response_len) != 0 || !response) {
        free(response);
        return -1;
    }

    (void)response_len;
    parsed = xmb_parse_applist((const char *)response, apps, count);
    free(response);
    return parsed;
}

static int xmb_prepare_dirs(const char *host_id, char *host_dir, size_t host_dir_size) {
    int written;

    if (xmb_mkdir(XMB_USRDIR) != 0) return -1;
    if (xmb_mkdir(XMB_ROOT) != 0) return -1;

    written = snprintf(host_dir, host_dir_size, "%s/%s", XMB_ROOT, host_id);
    if (written < 0 || (size_t)written >= host_dir_size) return -1;
    if (xmb_mkdir(host_dir) != 0) return -1;
    return 0;
}

static int xmb_write_host_ini(const char *host_dir, const handshake_info_t *info) {
    char path[256];
    char temp_path[260];
    char address[64];
    char name[XMB_APP_NAME_LEN];
    FILE *file;
    int written;
    int ok = 1;

    written = snprintf(path, sizeof(path), "%s/host.ini", host_dir);
    if (written < 0 || (size_t)written >= sizeof(path)) return -1;

    xmb_copy_visible(address, sizeof(address), info->address);
    if (address[0] == '\0') return -1;
    xmb_copy_visible(name, sizeof(name), info->server_hostname);
    if (name[0] == '\0') {
        memcpy(name, address, sizeof(address));
    }

    if (xmb_begin_publish(path, temp_path, sizeof(temp_path), &file) != 0) return -1;
    if (fprintf(file, "address=%s\n", address) < 0) ok = 0;
    if (ok && fprintf(file, "name=%s\n", name) < 0) ok = 0;
    return xmb_commit_publish(path, temp_path, file, ok);
}

static int xmb_write_apps_ini(const char *host_dir, const xmb_app_t *apps, int count) {
    char path[256];
    char temp_path[260];
    FILE *file;
    int written;
    int ok = 1;

    written = snprintf(path, sizeof(path), "%s/apps.ini", host_dir);
    if (written < 0 || (size_t)written >= sizeof(path)) return -1;

    if (xmb_begin_publish(path, temp_path, sizeof(temp_path), &file) != 0) return -1;
    if (fprintf(file, "count=%d\n", count) < 0) ok = 0;
    for (int i = 0; ok && i < count; i++) {
        if (fprintf(file, "app_%d_id=%d\n", i, apps[i].id) < 0) ok = 0;
        if (ok && fprintf(file, "app_%d_name=%s\n", i, apps[i].name) < 0) ok = 0;
        if (ok && fprintf(file, "app_%d_asset=%s\n", i, apps[i].asset) < 0) ok = 0;
    }
    return xmb_commit_publish(path, temp_path, file, ok);
}

static int xmb_load_hosts(char ids[][XMB_HOST_ID_LEN], int cap, int *count) {
    uint8_t used[XMB_MAX_HOSTS];
    FILE *file;
    char line[256];

    if (cap > XMB_MAX_HOSTS) cap = XMB_MAX_HOSTS;
    memset(ids, 0, (size_t)cap * XMB_HOST_ID_LEN);
    memset(used, 0, sizeof(used));
    *count = 0;

    file = fopen(XMB_HOSTS_INI, "r");
    if (!file) {
        return (errno == ENOENT) ? 0 : -1;
    }

    while (xmb_read_line(file, line, sizeof(line)) == 0) {
        char *key;
        char *value;
        char expect[32];
        int idx;
        int written;

        xmb_trim_line(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;
        if (xmb_split_ini(line, &key, &value) != 0) continue;
        if (sscanf(key, "host_%d", &idx) != 1) continue;
        written = snprintf(expect, sizeof(expect), "host_%d", idx);
        if (written < 0 || (size_t)written >= sizeof(expect)) continue;
        if (strcmp(key, expect) != 0) continue;
        if (idx < 0 || idx >= cap) continue;
        if (!xmb_host_id_ok(value)) continue;

        memcpy(ids[idx], value, strlen(value) + 1);
        used[idx] = 1;
    }

    if (ferror(file)) {
        fclose(file);
        return -1;
    }
    fclose(file);

    for (int i = 0; i < cap; i++) {
        int duplicate = 0;
        if (!used[i]) continue;
        for (int j = 0; j < *count; j++) {
            if (strcmp(ids[j], ids[i]) == 0) {
                duplicate = 1;
                break;
            }
        }
        if (duplicate) continue;
        if (*count != i) memcpy(ids[*count], ids[i], XMB_HOST_ID_LEN);
        (*count)++;
    }
    return 0;
}

static int xmb_write_hosts(char ids[][XMB_HOST_ID_LEN], int count) {
    char temp_path[260];
    FILE *file;
    int ok = 1;

    if (xmb_mkdir(XMB_USRDIR) != 0 || xmb_mkdir(XMB_ROOT) != 0) return -1;

    if (xmb_begin_publish(XMB_HOSTS_INI, temp_path, sizeof(temp_path), &file) != 0) return -1;
    if (fprintf(file, "count=%d\n", count) < 0) ok = 0;
    for (int i = 0; ok && i < count; i++) {
        if (fprintf(file, "host_%d=%s\n", i, ids[i]) < 0) ok = 0;
    }
    return xmb_commit_publish(XMB_HOSTS_INI, temp_path, file, ok);
}

static int xmb_upsert_host(const char *host_id) {
    char ids[XMB_MAX_HOSTS][XMB_HOST_ID_LEN];
    int count = 0;

    if (xmb_load_hosts(ids, XMB_MAX_HOSTS, &count) != 0) {
        NLOG("XMB: could not read hosts.ini; leaving it unchanged");
        return -1;
    }
    if (xmb_find_host(ids, count, host_id) < 0) {
        if (count >= XMB_MAX_HOSTS) {
            NLOG("XMB: hosts.ini is full; not adding '%s'", host_id);
            return -1;
        }
        memcpy(ids[count], host_id, strlen(host_id) + 1);
        count++;
    }
    return xmb_write_hosts(ids, count);
}

static void xmb_unlink_ini(const char *host_dir, const char *name) {
    char path[256];
    int written = snprintf(path, sizeof(path), "%s/%s", host_dir, name);
    if (written < 0 || (size_t)written >= sizeof(path)) return;
    unlink(path);
}

static int xmb_asset_name_ok(const char *name) {
    size_t i = 0;

    if (!name || name[0] == '\0') return 0;
    if (name[0] == '-') {
        if (!isdigit((unsigned char)name[1])) return 0;
        i = 1;
    }
    if (!isdigit((unsigned char)name[i])) return 0;
    while (isdigit((unsigned char)name[i])) i++;
    if (i == 0 || i > 11) return 0;
    return strcmp(name + i, ".png") == 0 || strcmp(name + i, ".jpg") == 0;
}

static const unsigned char *xmb_http_body(const unsigned char *data, size_t len,
                                          size_t *body_len) {
    if (!data || !body_len || len < 4) return NULL;

    for (size_t i = 0; i + 4 <= len; i++) {
        if (data[i] == '\r' && data[i + 1] == '\n' &&
            data[i + 2] == '\r' && data[i + 3] == '\n') {
            *body_len = len - (i + 4);
            return data + (i + 4);
        }
    }
    return NULL;
}

static const char *xmb_image_ext(const unsigned char *body, size_t len) {
    if (len >= 4 &&
        body[0] == 0x89 && body[1] == 0x50 &&
        body[2] == 0x4E && body[3] == 0x47) {
        return "png";
    }
    if (len >= 3 && body[0] == 0xFF && body[1] == 0xD8 && body[2] == 0xFF) {
        return "jpg";
    }
    return NULL;
}

/** Write a temporary image. A short write unlinks only path, never the published asset. */
static int xmb_write_binary(const char *path, const void *data, size_t len) {
    FILE *file = fopen(path, "wb");
    int ok = 1;

    if (!file) return -1;
    if (len > 0 && fwrite(data, 1, len, file) != len) ok = 0;
    if (xmb_finish_file(file) != 0) ok = 0;
    if (!ok) unlink(path);
    return ok ? 0 : -1;
}

static void xmb_unlink_asset_file(const char *host_dir, const char *name, void *ctx) {
    char asset_path[256];
    int written;

    (void)ctx;
    written = snprintf(asset_path, sizeof(asset_path), "%s/%s", host_dir, name);
    if (written < 0 || (size_t)written >= sizeof(asset_path)) return;
    unlink(asset_path);
}

/** Visit asset basenames named by the current apps.ini. Names that are not
 *  "<id>.png" or "<id>.jpg" are ignored so a bad value cannot escape host_dir. */
static void xmb_each_saved_asset(const char *host_dir,
                                 void (*visit)(const char *host_dir, const char *name, void *ctx),
                                 void *ctx) {
    char ini_path[256];
    char line[256];
    FILE *file;
    int written;

    written = snprintf(ini_path, sizeof(ini_path), "%s/apps.ini", host_dir);
    if (written < 0 || (size_t)written >= sizeof(ini_path)) return;

    file = fopen(ini_path, "r");
    if (!file) return;

    while (xmb_read_line(file, line, sizeof(line)) == 0) {
        char *key;
        char *value;
        char expect[32];
        int idx;

        xmb_trim_line(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;
        if (xmb_split_ini(line, &key, &value) != 0) continue;
        if (sscanf(key, "app_%d_asset", &idx) != 1 || idx < 0) continue;
        written = snprintf(expect, sizeof(expect), "app_%d_asset", idx);
        if (written < 0 || (size_t)written >= sizeof(expect)) continue;
        if (strcmp(key, expect) != 0) continue;
        if (!xmb_asset_name_ok(value)) continue;
        visit(host_dir, value, ctx);
    }
    fclose(file);
}

static void xmb_unlink_saved_assets(const char *host_dir) {
    xmb_each_saved_asset(host_dir, xmb_unlink_asset_file, NULL);
}

typedef struct {
    char (*names)[XMB_ASSET_LEN];
    int cap;
    int count;
} xmb_asset_mem_t;

static void xmb_remember_one(const char *host_dir, const char *name, void *ctx) {
    xmb_asset_mem_t *mem = ctx;
    size_t len;

    (void)host_dir;
    if (!mem || mem->count >= mem->cap) return;
    len = strlen(name);
    if (len == 0 || len >= XMB_ASSET_LEN) return;
    memcpy(mem->names[mem->count], name, len + 1);
    mem->count++;
}

static int xmb_remember_assets(const char *host_dir, char names[][XMB_ASSET_LEN], int cap) {
    xmb_asset_mem_t mem;

    mem.names = names;
    mem.cap = cap;
    mem.count = 0;
    xmb_each_saved_asset(host_dir, xmb_remember_one, &mem);
    return mem.count;
}

static int xmb_asset_still_named(const xmb_app_t *apps, int count, const char *name) {
    for (int i = 0; i < count; i++) {
        if (strcmp(apps[i].asset, name) == 0) return 1;
    }
    return 0;
}

static void xmb_drop_retired_assets(const char *host_dir,
                                    char names[][XMB_ASSET_LEN], int old_count,
                                    const xmb_app_t *apps, int app_count) {
    for (int i = 0; i < old_count; i++) {
        if (!xmb_asset_name_ok(names[i])) continue;
        if (xmb_asset_still_named(apps, app_count, names[i])) continue;
        xmb_unlink_asset_file(host_dir, names[i], NULL);
    }
}

static int xmb_download_asset(handshake_info_t *info, const char *host_dir,
                              int app_id, char *asset, size_t asset_size) {
    char uuid_str[40];
    char url[512];
    char filename[XMB_ASSET_LEN];
    char temp_name[XMB_ASSET_LEN];
    char path[256];
    char temp_path[256];
    unsigned char *response = NULL;
    size_t response_len = 0;
    const unsigned char *body;
    size_t body_len = 0;
    const char *ext;
    int written;

    if (!asset || asset_size == 0) return -1;
    asset[0] = '\0';
    if (info->unique_id[0] == '\0') return -1;
    if (xmb_make_uuid(uuid_str) != 0) return -1;

    written = snprintf(url, sizeof(url),
                       "/appasset?uniqueid=%s&uuid=%s&appid=%d&AssetType=2&AssetIdx=0",
                       info->unique_id, uuid_str, app_id);
    if (written < 0 || (size_t)written >= sizeof(url)) return -1;

    if (hv_https_get(info, url, &response, &response_len) != 0 || !response) {
        free(response);
        return -1;
    }

    body = xmb_http_body(response, response_len, &body_len);
    ext = body ? xmb_image_ext(body, body_len) : NULL;
    if (!ext) {
        free(response);
        return -1;
    }

    written = snprintf(filename, sizeof(filename), "%d.%s", app_id, ext);
    if (written < 0 || (size_t)written >= sizeof(filename) ||
        (size_t)written >= asset_size || !xmb_asset_name_ok(filename)) {
        free(response);
        return -1;
    }

    written = snprintf(temp_name, sizeof(temp_name), ".xmb_%d.part", app_id);
    if (written < 0 || (size_t)written >= sizeof(temp_name) || xmb_asset_name_ok(temp_name)) {
        free(response);
        return -1;
    }
    written = snprintf(temp_path, sizeof(temp_path), "%s/%s", host_dir, temp_name);
    if (written < 0 || (size_t)written >= sizeof(temp_path)) {
        free(response);
        return -1;
    }
    written = snprintf(path, sizeof(path), "%s/%s", host_dir, filename);
    if (written < 0 || (size_t)written >= sizeof(path)) {
        free(response);
        return -1;
    }

    if (xmb_write_binary(temp_path, body, body_len) != 0) {
        free(response);
        return -1;
    }
    if (xmb_replace_file(temp_path, path) != 0) {
        free(response);
        return -1;
    }
    free(response);
    memcpy(asset, filename, strlen(filename) + 1);
    return 0;
}

static int xmb_pairing_cancelled(void) {
    return !ui_is_running() || ui_get_state() == UI_STATE_IP_ENTRY;
}

/** A missing or unrecognized image leaves that app's asset empty.
 *  A Circle cancel stops further downloads and leaves the rest empty. */
static void xmb_fill_assets(handshake_info_t *info, const char *host_dir,
                            xmb_app_t *apps, int count) {
    for (int i = 0; i < count; i++) {
        if (xmb_pairing_cancelled()) {
            for (int j = i; j < count; j++) apps[j].asset[0] = '\0';
            return;
        }
        if (xmb_download_asset(info, host_dir, apps[i].id,
                               apps[i].asset, sizeof(apps[i].asset)) != 0) {
            apps[i].asset[0] = '\0';
            NLOG("XMB: box art unavailable for app %d", apps[i].id);
        }
    }
}

/** 0 when host_id is absent from a successfully published hosts.ini. */
static int xmb_remove_host_id(const char *host_id) {
    char ids[XMB_MAX_HOSTS][XMB_HOST_ID_LEN];
    int count = 0;
    int idx;

    if (xmb_load_hosts(ids, XMB_MAX_HOSTS, &count) != 0) {
        NLOG("XMB: could not read hosts.ini while removing '%s'", host_id);
        return -1;
    }

    idx = xmb_find_host(ids, count, host_id);
    if (idx < 0) return 0;

    for (int i = idx; i < count - 1; i++) {
        memcpy(ids[i], ids[i + 1], XMB_HOST_ID_LEN);
    }
    count--;
    if (xmb_write_hosts(ids, count) != 0) {
        NLOG("XMB: failed to update hosts.ini while removing '%s'", host_id);
        return -1;
    }
    return 0;
}

int hv_sync_xmb_catalog(handshake_info_t *info) {
    xmb_app_t *apps = NULL;
    char old_assets[XMB_MAX_APPS][XMB_ASSET_LEN];
    char host_id[XMB_HOST_ID_LEN];
    char host_dir[256];
    int old_asset_count = 0;
    int count = 0;
    int result = -1;

    if (!info || info->address[0] == '\0') return -1;
    if (hv_build_host_id(info->address, host_id, sizeof(host_id)) != 0) return -1;

    apps = calloc((size_t)XMB_MAX_APPS, sizeof(*apps));
    if (!apps) return -1;

    if (xmb_fetch_apps(info, apps, &count) != 0) {
        NLOG("XMB: app list fetch failed for %s", info->address);
        goto cleanup;
    }
    if (xmb_prepare_dirs(host_id, host_dir, sizeof(host_dir)) != 0) goto cleanup;
    old_asset_count = xmb_remember_assets(host_dir, old_assets, XMB_MAX_APPS);
    if (xmb_write_host_ini(host_dir, info) != 0) goto cleanup;
    xmb_fill_assets(info, host_dir, apps, count);
    if (xmb_write_apps_ini(host_dir, apps, count) != 0) goto cleanup;
    xmb_drop_retired_assets(host_dir, old_assets, old_asset_count, apps, count);
    if (xmb_upsert_host(host_id) != 0) goto cleanup;

    NLOG("XMB catalog written for %s (%d apps)", info->address, count);
    result = 0;

cleanup:
    free(apps);
    return result;
}

void xmb_catalog_remove_host(const char *address) {
    char host_id[XMB_HOST_ID_LEN];
    char host_dir[256];
    int written;

    if (!address || address[0] == '\0') return;
    if (hv_build_host_id(address, host_id, sizeof(host_id)) != 0) return;

    written = snprintf(host_dir, sizeof(host_dir), "%s/%s", XMB_ROOT, host_id);
    if (written < 0 || (size_t)written >= sizeof(host_dir)) return;
    if (xmb_remove_host_id(host_id) != 0) return;

    xmb_unlink_saved_assets(host_dir);
    xmb_unlink_ini(host_dir, "host.ini");
    xmb_unlink_ini(host_dir, "apps.ini");
    rmdir(host_dir);
}

/** The whole value must be one integer. Leading spaces are not part of the token. */
static int xmb_parse_app_id(const char *text, int *out) {
    char *end = NULL;
    long value;

    if (!text || text[0] == '\0' || text[0] == ' ' || text[0] == '\t') return -1;
    errno = 0;
    value = strtol(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE) return -1;
    if (value > 2147483647L || value < (-2147483647L - 1)) return -1;
    *out = (int)value;
    return 0;
}

int xmb_take_direct_launch(xmb_direct_launch_t *out) {
    FILE *file;
    char line[512];
    int origin_ok = 0;
    int address_ok = 0;
    int app_id_ok = 0;

    if (!out) return 0;
    memset(out, 0, sizeof(*out));

    file = fopen(XMB_LAUNCH_INI, "r");
    if (!file) {
        if (errno != ENOENT) {
            NLOG("XMB: cannot read launch.ini");
            unlink(XMB_LAUNCH_INI);
        }
        return 0;
    }

    while (xmb_read_line(file, line, sizeof(line)) == 0) {
        char visible[512];
        char *key;
        char *value;

        xmb_copy_visible(visible, sizeof(visible), line);
        if (visible[0] == '\0') continue;
        if (xmb_split_ini(visible, &key, &value) != 0) continue;

        if (strcmp(key, "origin") == 0) {
            origin_ok = (strcmp(value, "xmb") == 0);
        } else if (strcmp(key, "address") == 0) {
            address_ok = 0;
            out->address[0] = '\0';
            if (value[0] != '\0' && strlen(value) < sizeof(out->address)) {
                memcpy(out->address, value, strlen(value) + 1);
                address_ok = 1;
            }
        } else if (strcmp(key, "app_id") == 0) {
            app_id_ok = (xmb_parse_app_id(value, &out->app_id) == 0);
        } else if (strcmp(key, "app_name") == 0) {
            xmb_copy_visible(out->app_name, sizeof(out->app_name), value);
        }
    }
    fclose(file);

    /* Delete before connect so a crash cannot launch this game again. */
    if (unlink(XMB_LAUNCH_INI) != 0) {
        NLOG("XMB: failed to delete launch.ini");
        memset(out, 0, sizeof(*out));
        return 0;
    }

    if (!origin_ok || !address_ok || !app_id_ok) {
        NLOG("XMB: launch.ini is not a direct launch");
        memset(out, 0, sizeof(*out));
        return 0;
    }

    if (out->app_name[0] != '\0') {
        NLOG("XMB: direct launch %s app %d (%s)", out->address, out->app_id, out->app_name);
    } else {
        NLOG("XMB: direct launch %s app %d", out->address, out->app_id);
    }
    return 1;
}
