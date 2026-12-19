/*
 * VSH plugin loaded by hand from
 * /dev_hdd0/game/MNLT00001/USRDIR/moonlight_xmb.sprx
 * (webMAN MOD). Nothing here registers the plugin, writes boot_plugins.txt,
 * writes launch.ini, or boots MNLT00001.
 *
 * module_start only spawns the worker. The worker reads the on-disk catalog,
 * publishes the Games-column XML once, and exits. A row click does nothing.
 * module_stop drops the flash redirect.
 */

#include <ppu-lv2.h>
#include <ppu-types.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/file.h>
#include <sys/thread.h>
#include <lv2/sysfs.h>
#include <lv2/thread.h>

#if defined(MOONLIGHT_VSH_SDK)
#include <sys/moduleexport.h>
#include <sys/prx.h>
#include <vsh/plugin.h>
#else
#include "prx_module.h"
#endif

#define ML_CATEGORY_FLASH "/dev_flash/vsh/resource/explore/xmb/category_game.xml"
#define ML_CATEGORY_DST   "/dev_hdd0/game/MNLT00001/USRDIR/xmb/category_game.moonlight.xml"
#define ML_XMB_ROOT       "/dev_hdd0/game/MNLT00001/USRDIR/xmb"
#define ML_HOSTS_INI      ML_XMB_ROOT "/hosts.ini"
#define ML_MOONLIGHT_XML  "/dev_hdd0/xmlhost/game_plugin/moonlight.xml"
#define ML_GAMEEXIT       "category_game.xml#seg_gameexit"
#define ML_SYSCALL8_MAP_PATH 0x7964ULL
/* Larger number is a lower LV2 priority. Stay under the XMB's own work. */
#define ML_THREAD_PRIO 2500
#define ML_THREAD_STACK 0x10000ULL

#define ML_MAX_HOSTS 64
#define ML_MAX_APPS 64
#define ML_ID_LEN 64
#define ML_NAME_LEN 128
#define ML_ASSET_LEN 64
#define ML_INI_MAX 20480
/* Stock category_game.xml is a few dozen KB. Larger files are left alone. */
#define ML_CATEGORY_MAX (192 * 1024)

SYS_MODULE_INFO(moonlight_xmb, 0, 1, 0);
SYS_MODULE_START(moonlight_xmb_start);
SYS_MODULE_STOP(moonlight_xmb_stop);

static sys_ppu_thread_t g_thread;
static int g_thread_started;
static char g_thread_name[] = "moonlight_xmb";

typedef struct {
    char id[ML_ID_LEN];
    char name[ML_NAME_LEN];
} ml_host_t;

typedef struct {
    char name[ML_NAME_LEN];
    char asset[ML_ASSET_LEN];
} ml_app_t;

static ml_host_t g_hosts[ML_MAX_HOSTS];
static ml_app_t g_apps[ML_MAX_APPS];
static char g_ini[ML_INI_MAX];
static u8 g_category[ML_CATEGORY_MAX];

/* Compiler may emit these. Weak so libvsh/newlib wins when it is linked. */
__attribute__((weak)) void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    size_t i;

    for (i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

__attribute__((weak)) void *memset(void *dst, int c, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    size_t i;

    for (i = 0; i < n; i++) d[i] = (unsigned char)c;
    return dst;
}

__attribute__((weak)) int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    size_t i;

    for (i = 0; i < n; i++) {
        if (x[i] != y[i]) return (int)x[i] - (int)y[i];
    }
    return 0;
}

__attribute__((weak)) void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    size_t i;

    if (d == s || n == 0) return dst;
    if (d < s) {
        for (i = 0; i < n; i++) d[i] = s[i];
    } else {
        for (i = n; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dst;
}

static u32 ml_strlen(const char *s)
{
    u32 n = 0;

    if (!s) return 0;
    while (s[n] != '\0') n++;
    return n;
}

static int ml_streq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int ml_append(char *dst, u32 cap, u32 *used, const char *src)
{
    u32 n = ml_strlen(src);

    if (*used + n >= cap) return -1;
    memcpy(dst + *used, src, n);
    *used += n;
    dst[*used] = '\0';
    return 0;
}

static int ml_append_u32(char *dst, u32 cap, u32 *used, u32 value)
{
    char rev[16];
    char tmp[16];
    u32 i = 0;
    u32 n = 0;

    if (value == 0) {
        rev[i++] = '0';
    } else {
        while (value > 0 && i < sizeof(rev)) {
            rev[i++] = (char)('0' + (value % 10));
            value /= 10;
        }
    }
    while (i > 0) tmp[n++] = rev[--i];
    tmp[n] = '\0';
    return ml_append(dst, cap, used, tmp);
}

static s32 ml_map_path(const char *old_path, const char *new_path)
{
    lv2syscall4(8,
                ML_SYSCALL8_MAP_PATH,
                (u64)(uintptr_t)old_path,
                (u64)(uintptr_t)new_path,
                0ULL);
    return_to_user_prog(s32);
}

static void ml_unmap_category(void)
{
    (void)ml_map_path(ML_CATEGORY_FLASH, NULL);
}

static int ml_read_bin(const char *path, u8 *buf, u32 cap, u32 *out_len)
{
    s32 fd;
    u32 filled = 0;

    if (sysLv2FsOpen(path, SYS_O_RDONLY, &fd, 0, NULL, 0) != 0) return -1;
    while (filled < cap) {
        u64 got = 0;
        s32 res = sysLv2FsRead(fd, buf + filled, (u64)(cap - filled), &got);

        if (res != 0) {
            sysLv2FsClose(fd);
            return -1;
        }
        if (got == 0) {
            sysLv2FsClose(fd);
            *out_len = filled;
            return 0;
        }
        filled += (u32)got;
    }

    {
        u8 extra;
        u64 got = 0;
        s32 res = sysLv2FsRead(fd, &extra, 1, &got);

        sysLv2FsClose(fd);
        if (res != 0 || got != 0) return -1;
    }
    *out_len = filled;
    return 0;
}

static int ml_read_text(const char *path, char *buf, u32 cap)
{
    u32 n = 0;

    if (cap < 2) return -1;
    if (ml_read_bin(path, (u8 *)buf, cap - 1, &n) != 0) return -1;
    buf[n] = '\0';
    return 0;
}

static int ml_write_all(s32 fd, const void *data, u32 len)
{
    const u8 *p = (const u8 *)data;

    while (len > 0) {
        u64 wrote = 0;
        s32 res = sysLv2FsWrite(fd, p, (u64)len, &wrote);

        if (res != 0 || wrote == 0) return -1;
        if (wrote > len) return -1;
        p += wrote;
        len -= (u32)wrote;
    }
    return 0;
}

static int ml_write_str(s32 fd, const char *text)
{
    return ml_write_all(fd, text, ml_strlen(text));
}

static void ml_mkdir(const char *path)
{
    (void)sysLv2FsMkdir(path, 0777);
}

static int ml_with_suffix(char *dst, u32 cap, const char *path, const char *suffix)
{
    u32 used = 0;

    dst[0] = '\0';
    if (ml_append(dst, cap, &used, path) != 0) return -1;
    if (ml_append(dst, cap, &used, suffix) != 0) return -1;
    return 0;
}

/* CellOS rename fails with EEXIST instead of replacing the destination. */
static int ml_publish(const char *temp, const char *dest)
{
    char aside[320];

    if (sysLv2FsRename(temp, dest) == 0) return 0;
    if (ml_with_suffix(aside, sizeof(aside), dest, ".aside") != 0) {
        sysLv2FsUnlink(temp);
        return -1;
    }
    sysLv2FsUnlink(aside);
    if (sysLv2FsRename(dest, aside) != 0) {
        sysLv2FsUnlink(temp);
        return -1;
    }
    if (sysLv2FsRename(temp, dest) != 0) {
        if (sysLv2FsRename(aside, dest) != 0) return -1;
        sysLv2FsUnlink(temp);
        return -1;
    }
    sysLv2FsUnlink(aside);
    return 0;
}

static int ml_finish_publish(s32 fd, const char *temp, const char *dest, int body_ok)
{
    int durable = 1;

    if (sysLv2FsFsync(fd) != 0) durable = 0;
    if (sysLv2FsClose(fd) != 0) durable = 0;
    if (!body_ok || !durable) {
        sysLv2FsUnlink(temp);
        return -1;
    }
    return ml_publish(temp, dest);
}

static int ml_next_line(const char **cursor, char *line, u32 cap)
{
    const char *s = *cursor;
    u32 i = 0;
    int too_long = 0;

    if (cap == 0 || *s == '\0') return -1;
    while (*s != '\0' && *s != '\n') {
        if (i + 1 < cap) line[i++] = *s;
        else too_long = 1;
        s++;
    }
    if (*s == '\n') s++;
    if (too_long) line[0] = '\0';
    else line[i] = '\0';
    *cursor = s;
    return 0;
}

static void ml_trim(char *line)
{
    char *start = line;
    u32 n;

    while (*start == ' ' || *start == '\t') start++;
    if (start != line) {
        char *dst = line;
        while (*start != '\0') *dst++ = *start++;
        *dst = '\0';
    }
    n = ml_strlen(line);
    while (n > 0 && (unsigned char)line[n - 1] < 0x20) line[--n] = '\0';
    while (n > 0 && (line[n - 1] == ' ' || line[n - 1] == '\t')) line[--n] = '\0';
}

static int ml_split(char *line, char **key, char **value)
{
    char *eq = line;
    char *end;

    if (line[0] == '\0') return -1;
    while (*eq != '\0' && *eq != '=') eq++;
    if (*eq != '=' || eq == line) return -1;
    *eq = '\0';
    end = eq;
    while (end > line && (end[-1] == ' ' || end[-1] == '\t')) end--;
    *end = '\0';
    if (line[0] == '\0') return -1;
    *key = line;
    *value = eq + 1;
    while (**value == ' ' || **value == '\t') (*value)++;
    return 0;
}

static void ml_copy_text(char *dst, u32 cap, const char *src)
{
    u32 o = 0;

    if (cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    for (; *src != '\0' && o + 1 < cap; src++) {
        unsigned char c = (unsigned char)*src;
        if (c < 0x20) continue;
        dst[o++] = (char)c;
    }
    dst[o] = '\0';
}

static int ml_parse_count(const char *value, int max)
{
    int n = 0;

    if (!value || *value < '0' || *value > '9') return -1;
    for (; *value != '\0'; value++) {
        if (*value < '0' || *value > '9') return -1;
        n = n * 10 + (*value - '0');
        if (n > max) return max;
    }
    return n;
}

static int ml_ini_count(const char *text, int max)
{
    const char *cursor = text;
    char line[512];
    int cap = max;

    while (ml_next_line(&cursor, line, sizeof(line)) == 0) {
        char *key;
        char *value;
        int n;

        ml_trim(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;
        if (ml_split(line, &key, &value) != 0) continue;
        if (!ml_streq(key, "count")) continue;
        n = ml_parse_count(value, max);
        if (n >= 0) cap = n;
    }
    return cap;
}

/* prefix + decimal + suffix, with no extra characters and no leading zeros. */
static int ml_parse_indexed(const char *key, const char *prefix, const char *suffix,
                            int max, int *idx)
{
    u32 plen = ml_strlen(prefix);
    u32 slen = ml_strlen(suffix);
    u32 klen = ml_strlen(key);
    const char *num;
    const char *end;
    int n = 0;

    if (klen < plen + slen + 1) return -1;
    if (memcmp(key, prefix, plen) != 0) return -1;
    if (slen != 0 && memcmp(key + (klen - slen), suffix, slen) != 0) return -1;
    num = key + plen;
    end = key + (klen - slen);
    if (num >= end || *num < '0' || *num > '9') return -1;
    if (*num == '0' && (u32)(end - num) > 1) return -1;
    for (; num < end; num++) {
        if (*num < '0' || *num > '9') return -1;
        n = n * 10 + (*num - '0');
        if (n >= max) return -1;
    }
    *idx = n;
    return 0;
}

static int ml_path_segment_ok(const char *name)
{
    const char *p;

    if (!name || name[0] == '\0') return 0;
    if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) return 0;
    for (p = name; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == '/' || c == '\\') return 0;
    }
    return 1;
}

/* View ids and attribute values are not escaped, so the host id stays in this set. */
static int ml_host_id_ok(const char *name)
{
    const char *p;

    if (!ml_path_segment_ok(name)) return 0;
    if (ml_strlen(name) >= ML_ID_LEN) return 0;
    for (p = name; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
        if (!ok) return 0;
    }
    return 1;
}

static int ml_xml_escape(char *dst, u32 cap, const char *src)
{
    u32 o = 0;

    if (!src) src = "";
    for (; *src != '\0'; src++) {
        const char *rep;
        u32 n;

        if (*src == '&') rep = "&amp;";
        else if (*src == '<') rep = "&lt;";
        else if (*src == '>') rep = "&gt;";
        else {
            if (o + 1 >= cap) return -1;
            dst[o++] = *src;
            continue;
        }
        n = ml_strlen(rep);
        if (o + n >= cap) return -1;
        memcpy(dst + o, rep, n);
        o += n;
    }
    if (o >= cap) return -1;
    dst[o] = '\0';
    return 0;
}

static int ml_host_file(char *dst, u32 cap, const char *host_id, const char *leaf)
{
    u32 used = 0;

    dst[0] = '\0';
    if (ml_append(dst, cap, &used, ML_XMB_ROOT "/") != 0) return -1;
    if (ml_append(dst, cap, &used, host_id) != 0) return -1;
    if (ml_append(dst, cap, &used, leaf) != 0) return -1;
    return 0;
}

static void ml_load_host_name(ml_host_t *host)
{
    char path[192];
    const char *cursor;
    char line[512];

    host->name[0] = '\0';
    if (ml_host_file(path, sizeof(path), host->id, "/host.ini") != 0) return;
    if (ml_read_text(path, g_ini, sizeof(g_ini)) != 0) return;
    cursor = g_ini;
    while (ml_next_line(&cursor, line, sizeof(line)) == 0) {
        char *key;
        char *value;

        ml_trim(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;
        if (ml_split(line, &key, &value) != 0) continue;
        if (!ml_streq(key, "name")) continue;
        ml_copy_text(host->name, sizeof(host->name), value);
    }
}

static int ml_load_hosts(void)
{
    char ids[ML_MAX_HOSTS][ML_ID_LEN];
    u8 used[ML_MAX_HOSTS];
    const char *cursor;
    char line[512];
    int cap;
    int n = 0;
    int i;

    memset(g_hosts, 0, sizeof(g_hosts));
    memset(ids, 0, sizeof(ids));
    memset(used, 0, sizeof(used));
    if (ml_read_text(ML_HOSTS_INI, g_ini, sizeof(g_ini)) != 0) return 0;
    cap = ml_ini_count(g_ini, ML_MAX_HOSTS);
    cursor = g_ini;
    while (ml_next_line(&cursor, line, sizeof(line)) == 0) {
        char *key;
        char *value;
        int idx;

        ml_trim(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;
        if (ml_split(line, &key, &value) != 0) continue;
        if (ml_parse_indexed(key, "host_", "", ML_MAX_HOSTS, &idx) != 0) continue;
        if (idx >= cap) continue;
        if (!ml_host_id_ok(value)) continue;
        memcpy(ids[idx], value, ml_strlen(value) + 1);
        used[idx] = 1;
    }

    for (i = 0; i < cap; i++) {
        int dup = 0;
        int j;

        if (!used[i]) continue;
        for (j = 0; j < n; j++) {
            if (ml_streq(g_hosts[j].id, ids[i])) {
                dup = 1;
                break;
            }
        }
        if (dup) continue;
        memcpy(g_hosts[n].id, ids[i], ml_strlen(ids[i]) + 1);
        n++;
    }
    for (i = 0; i < n; i++) ml_load_host_name(&g_hosts[i]);
    return n;
}

static void ml_load_apps(const char *host_id)
{
    char path[192];
    const char *cursor;
    char line[512];
    int cap;
    int i;

    for (i = 0; i < ML_MAX_APPS; i++) {
        g_apps[i].name[0] = '\0';
        g_apps[i].asset[0] = '\0';
    }
    if (ml_host_file(path, sizeof(path), host_id, "/apps.ini") != 0) return;
    if (ml_read_text(path, g_ini, sizeof(g_ini)) != 0) return;
    cap = ml_ini_count(g_ini, ML_MAX_APPS);
    cursor = g_ini;
    while (ml_next_line(&cursor, line, sizeof(line)) == 0) {
        char *key;
        char *value;
        int idx;

        ml_trim(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;
        if (ml_split(line, &key, &value) != 0) continue;
        if (ml_parse_indexed(key, "app_", "_name", ML_MAX_APPS, &idx) == 0) {
            if (idx < cap) ml_copy_text(g_apps[idx].name, sizeof(g_apps[idx].name), value);
            continue;
        }
        if (ml_parse_indexed(key, "app_", "_asset", ML_MAX_APPS, &idx) == 0) {
            if (idx >= cap) continue;
            if (ml_strlen(value) >= ML_ASSET_LEN || !ml_path_segment_ok(value)) {
                g_apps[idx].asset[0] = '\0';
                continue;
            }
            memcpy(g_apps[idx].asset, value, ml_strlen(value) + 1);
        }
    }
}

static int ml_write_view(s32 fd, const ml_host_t *host)
{
    char escaped[1024];
    char path[256];
    int i;

    ml_load_apps(host->id);
    if (ml_write_str(fd, "<View id=\"seg_") != 0) return -1;
    if (ml_write_str(fd, host->id) != 0) return -1;
    if (ml_write_str(fd, "\">\n<Attributes>\n") != 0) return -1;

    for (i = 0; i < ML_MAX_APPS; i++) {
        if (g_apps[i].name[0] == '\0') continue;
        if (ml_xml_escape(escaped, sizeof(escaped), g_apps[i].name) != 0) continue;
        if (ml_write_str(fd, "<Table key=\"app_") != 0) return -1;
        {
            char key[16];
            u32 used = 0;
            key[0] = '\0';
            if (ml_append_u32(key, sizeof(key), &used, (u32)i) != 0) return -1;
            if (ml_write_str(fd, key) != 0) return -1;
        }
        if (ml_write_str(fd, "\"><Pair key=\"title\"><String>") != 0) return -1;
        if (ml_write_str(fd, escaped) != 0) return -1;
        if (ml_write_str(fd, "</String></Pair>") != 0) return -1;
        if (g_apps[i].asset[0] != '\0') {
            u32 used = 0;
            path[0] = '\0';
            if (ml_append(path, sizeof(path), &used, ML_XMB_ROOT "/") != 0) return -1;
            if (ml_append(path, sizeof(path), &used, host->id) != 0) return -1;
            if (ml_append(path, sizeof(path), &used, "/") != 0) return -1;
            if (ml_append(path, sizeof(path), &used, g_apps[i].asset) != 0) return -1;
            if (ml_xml_escape(escaped, sizeof(escaped), path) == 0) {
                if (ml_write_str(fd, "<Pair key=\"icon\"><String>") != 0) return -1;
                if (ml_write_str(fd, escaped) != 0) return -1;
                if (ml_write_str(fd, "</String></Pair>") != 0) return -1;
            }
        }
        if (ml_write_str(fd, "</Table>\n") != 0) return -1;
    }
    if (ml_write_str(fd, "</Attributes>\n<Items>\n") != 0) return -1;

    for (i = 0; i < ML_MAX_APPS; i++) {
        char key[16];
        u32 used = 0;

        if (g_apps[i].name[0] == '\0') continue;
        key[0] = '\0';
        if (ml_append_u32(key, sizeof(key), &used, (u32)i) != 0) return -1;
        /* No module name and no module action: a click does nothing. */
        if (ml_write_str(fd, "<Item class=\"type:x-xmb/module-action\" key=\"app_") != 0) return -1;
        if (ml_write_str(fd, key) != 0) return -1;
        if (ml_write_str(fd, "\" attr=\"app_") != 0) return -1;
        if (ml_write_str(fd, key) != 0) return -1;
        if (ml_write_str(fd, "\"/>\n") != 0) return -1;
    }
    if (ml_write_str(fd, "</Items>\n</View>\n") != 0) return -1;
    return 0;
}

static int ml_write_moonlight(int nhosts)
{
    char temp[160];
    s32 fd = -1;
    int ok = 1;
    int i;

    ml_mkdir("/dev_hdd0/xmlhost");
    ml_mkdir("/dev_hdd0/xmlhost/game_plugin");
    if (ml_with_suffix(temp, sizeof(temp), ML_MOONLIGHT_XML, ".tmp") != 0) return -1;
    if (sysLv2FsOpen(temp, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd, 0666, NULL, 0) != 0) {
        return -1;
    }
    if (ml_write_str(fd, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<XMBML version=\"1.0\">\n") != 0) {
        ok = 0;
    }
    for (i = 0; ok && i < nhosts; i++) {
        if (ml_write_view(fd, &g_hosts[i]) != 0) ok = 0;
    }
    if (ok && ml_write_str(fd, "</XMBML>\n") != 0) ok = 0;
    return ml_finish_publish(fd, temp, ML_MOONLIGHT_XML, ok);
}

static int ml_find_forward(const u8 *buf, u32 end, u32 start, const char *needle, u32 *out)
{
    u32 n = ml_strlen(needle);
    u32 i;

    if (start > end || n > end - start) return -1;
    for (i = start; i + n <= end; i++) {
        if (memcmp(buf + i, needle, n) == 0) {
            *out = i;
            return 0;
        }
    }
    return -1;
}

static int ml_find_back(const u8 *buf, u32 from, const char *needle, u32 *out)
{
    u32 n = ml_strlen(needle);
    u32 i;

    if (n == 0 || from < n) return -1;
    i = from - n;
    for (;;) {
        if (memcmp(buf + i, needle, n) == 0) {
            *out = i;
            return 0;
        }
        if (i == 0) break;
        i--;
    }
    return -1;
}

static int ml_find_query(const u8 *buf, u32 game_at, u32 *query_at)
{
    u32 from = game_at;

    while (from > 0) {
        u32 q;
        u32 k;
        int clean = 1;

        if (ml_find_back(buf, from, "<Query", &q) != 0) return -1;
        for (k = q + 6; k < game_at; k++) {
            if (buf[k] == '<') {
                clean = 0;
                break;
            }
        }
        if (clean) {
            *query_at = q;
            return 0;
        }
        if (q == 0) return -1;
        from = q;
    }
    return -1;
}

static int ml_find_view(const u8 *buf, u32 from, u32 *view_at)
{
    u32 i;

    if (from == 0) return -1;
    i = from;
    while (i > 0) {
        i--;
        if (i + 6 <= from && memcmp(buf + i, "</View", 6) == 0) return -1;
        if (i + 5 <= from && memcmp(buf + i, "<View", 5) == 0) {
            *view_at = i;
            return 0;
        }
    }
    return -1;
}

static int ml_write_host_tables(s32 fd, int nhosts)
{
    char escaped[1024];
    int i;

    for (i = 0; i < nhosts; i++) {
        const char *title = g_hosts[i].name[0] != '\0' ? g_hosts[i].name : g_hosts[i].id;

        if (ml_xml_escape(escaped, sizeof(escaped), title) != 0) {
            if (ml_xml_escape(escaped, sizeof(escaped), g_hosts[i].id) != 0) return -1;
        }
        if (ml_write_str(fd, "\n<Table key=\"ml_") != 0) return -1;
        if (ml_write_str(fd, g_hosts[i].id) != 0) return -1;
        if (ml_write_str(fd, "\"><Pair key=\"title\"><String>") != 0) return -1;
        if (ml_write_str(fd, escaped) != 0) return -1;
        if (ml_write_str(fd, "</String></Pair></Table>") != 0) return -1;
    }
    return 0;
}

static int ml_write_host_queries(s32 fd, int nhosts)
{
    int i;

    for (i = 0; i < nhosts; i++) {
        if (ml_write_str(fd, "\n<Query class=\"type:x-xmb/folder-pixmap\" key=\"ml_") != 0) return -1;
        if (ml_write_str(fd, g_hosts[i].id) != 0) return -1;
        if (ml_write_str(fd, "\" attr=\"ml_") != 0) return -1;
        if (ml_write_str(fd, g_hosts[i].id) != 0) return -1;
        if (ml_write_str(fd, "\" src=\"xmb://localhost/dev_hdd0/xmlhost/game_plugin/moonlight.xml#seg_") != 0) {
            return -1;
        }
        if (ml_write_str(fd, g_hosts[i].id) != 0) return -1;
        if (ml_write_str(fd, "\"/>") != 0) return -1;
    }
    return 0;
}

static int ml_install_category(int nhosts)
{
    char temp[320];
    u32 len = 0;
    u32 game_at = 0;
    u32 query_at = 0;
    u32 view_at = 0;
    u32 attr_open = 0;
    u32 attr_close = 0;
    s32 fd = -1;
    int ok = 1;

    if (ml_read_bin(ML_CATEGORY_FLASH, g_category, ML_CATEGORY_MAX, &len) != 0) return -1;
    if (ml_find_forward(g_category, len, 0, ML_GAMEEXIT, &game_at) != 0) return -1;
    if (ml_find_query(g_category, game_at, &query_at) != 0) return -1;
    if (ml_find_view(g_category, query_at, &view_at) != 0) return -1;
    if (ml_find_forward(g_category, query_at, view_at, "<Attributes", &attr_open) != 0) return -1;
    if (ml_find_forward(g_category, query_at, attr_open, "</Attributes>", &attr_close) != 0) return -1;
    if (attr_close >= query_at) return -1;

    ml_mkdir("/dev_hdd0/game/MNLT00001");
    ml_mkdir("/dev_hdd0/game/MNLT00001/USRDIR");
    ml_mkdir(ML_XMB_ROOT);
    if (ml_with_suffix(temp, sizeof(temp), ML_CATEGORY_DST, ".tmp") != 0) return -1;
    if (sysLv2FsOpen(temp, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd, 0666, NULL, 0) != 0) {
        return -1;
    }
    if (ml_write_all(fd, g_category, attr_close) != 0) ok = 0;
    if (ok && ml_write_host_tables(fd, nhosts) != 0) ok = 0;
    if (ok && ml_write_all(fd, g_category + attr_close, query_at - attr_close) != 0) ok = 0;
    if (ok && ml_write_host_queries(fd, nhosts) != 0) ok = 0;
    if (ok && ml_write_all(fd, g_category + query_at, len - query_at) != 0) ok = 0;
    return ml_finish_publish(fd, temp, ML_CATEGORY_DST, ok);
}

static void moonlight_xmb_publish(void)
{
    int nhosts = ml_load_hosts();

    if (ml_write_moonlight(nhosts) != 0) return;
    if (nhosts == 0) return;
    if (ml_install_category(nhosts) != 0) return;
    (void)ml_map_path(ML_CATEGORY_FLASH, ML_CATEGORY_DST);
}

static void moonlight_xmb_worker(void *arg)
{
    (void)arg;
    moonlight_xmb_publish();
    sysThreadExit(0);
}

int moonlight_xmb_start(size_t args, void *argp)
{
    s32 res;

    (void)args;
    (void)argp;
    res = sysThreadCreate(&g_thread, moonlight_xmb_worker, NULL,
                          ML_THREAD_PRIO, ML_THREAD_STACK, THREAD_JOINABLE,
                          g_thread_name);
    g_thread_started = (res == 0);
    return SYS_PRX_RESIDENT;
}

int moonlight_xmb_stop(size_t args, void *argp)
{
    u64 retval = 0;

    (void)args;
    (void)argp;
    if (g_thread_started) {
        sysThreadJoin(g_thread, &retval);
        g_thread_started = 0;
    }
    ml_unmap_category();
    return SYS_PRX_STOP_OK;
}
