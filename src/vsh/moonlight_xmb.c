/*
 * VSH plugin loaded by hand from
 * /dev_hdd0/game/MNLTENH01/USRDIR/moonlight_xmb.sprx
 * (webMAN MOD). Nothing here registers the plugin or writes boot_plugins.txt.
 *
 * module_start only spawns the worker. The worker reads the on-disk catalog,
 * publishes a game entry for each app, and publishes the Games-column XML
 * once. Choosing an entry starts that entry's copy of the launch stub.
 * PNG entries keep a PIC1 still. Other entries have no still.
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
#define ML_CATEGORY_DST   "/dev_hdd0/game/MNLTENH01/USRDIR/xmb/category_game.moonlight.xml"
#define ML_XMB_ROOT       "/dev_hdd0/game/MNLTENH01/USRDIR/xmb"
#define ML_HOSTS_INI      ML_XMB_ROOT "/hosts.ini"
#define ML_MOONLIGHT_XML  "/dev_hdd0/xmlhost/game_plugin/moonlight.xml"
#define ML_LAUNCH_SELF    "/dev_hdd0/game/MNLTENH01/USRDIR/xmb_launch.self"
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
/* Cell FS: the path is not there. Any other stat result stays occupied. */
#define ML_FS_ENOENT ((s32)0x80010006)
#define ML_TITLE_TRIES 4096

SYS_MODULE_INFO(moonlight_xmb, 0, 1, 0);
SYS_MODULE_START(moonlight_xmb_start);
SYS_MODULE_STOP(moonlight_xmb_stop);

static sys_ppu_thread_t g_thread;
static int g_thread_started;
static char g_thread_name[] = "moonlight_xmb";

typedef struct {
    char id[ML_ID_LEN];
    char name[ML_NAME_LEN];
    char address[64];
} ml_host_t;

typedef struct {
    char name[ML_NAME_LEN];
    char asset[ML_ASSET_LEN];
    s32 id;
    u8 has_id;
    char title_id[10];
} ml_app_t;

typedef struct {
    s32 app_id;
    char title_id[10];
} ml_title_rec_t;

static ml_host_t g_hosts[ML_MAX_HOSTS];
static ml_app_t g_apps[ML_MAX_APPS];
static ml_title_rec_t g_prev_titles[ML_MAX_APPS];
static char g_ini[ML_INI_MAX];
static u8 g_category[ML_CATEGORY_MAX];
static u8 g_chunk[4096];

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

static int ml_append_i32(char *dst, u32 cap, u32 *used, s32 value)
{
    u32 mag;

    if (value < 0) {
        if (ml_append(dst, cap, used, "-") != 0) return -1;
        if (value == (s32)(-2147483647 - 1)) mag = 2147483648u;
        else mag = (u32)(-value);
    } else {
        mag = (u32)value;
    }
    return ml_append_u32(dst, cap, used, mag);
}

static int ml_parse_i32(const char *s, s32 *out)
{
    int neg = 0;
    u32 n = 0;

    if (!s || *s == '\0') return -1;
    if (*s == '-') {
        neg = 1;
        s++;
    }
    if (*s < '0' || *s > '9') return -1;
    for (; *s != '\0'; s++) {
        u32 d;

        if (*s < '0' || *s > '9') return -1;
        d = (u32)(*s - '0');
        if (n > 214748364u || (n == 214748364u && d > (neg ? 8u : 7u))) return -1;
        n = n * 10u + d;
    }
    if (neg) {
        if (n == 2147483648u) *out = (s32)(-2147483647 - 1);
        else *out = -(s32)n;
    } else {
        *out = (s32)n;
    }
    return 0;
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

/* Reject rather than truncate: the launch file keeps at most 63 address bytes. */
static int ml_take_address(char *dst, u32 cap, const char *src)
{
    u32 n = 0;

    if (!src || cap < 2) return -1;
    for (; src[n] != '\0'; n++) {
        if ((unsigned char)src[n] < 0x20) return -1;
        if (n + 1 >= cap) return -1;
    }
    if (n == 0) return -1;
    memcpy(dst, src, n + 1);
    return 0;
}

static void ml_load_host_name(ml_host_t *host)
{
    char path[192];
    const char *cursor;
    char line[512];

    host->name[0] = '\0';
    host->address[0] = '\0';
    if (ml_host_file(path, sizeof(path), host->id, "/host.ini") != 0) return;
    if (ml_read_text(path, g_ini, sizeof(g_ini)) != 0) return;
    cursor = g_ini;
    while (ml_next_line(&cursor, line, sizeof(line)) == 0) {
        char *key;
        char *value;

        ml_trim(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;
        if (ml_split(line, &key, &value) != 0) continue;
        if (ml_streq(key, "address")) {
            host->address[0] = '\0';
            if (ml_take_address(host->address, sizeof(host->address), value) != 0) {
                host->address[0] = '\0';
            }
            continue;
        }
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
        g_apps[i].id = 0;
        g_apps[i].has_id = 0;
        g_apps[i].title_id[0] = '\0';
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
        if (ml_parse_indexed(key, "app_", "_id", ML_MAX_APPS, &idx) == 0) {
            s32 id;

            if (idx >= cap) continue;
            if (ml_parse_i32(value, &id) != 0) {
                g_apps[idx].has_id = 0;
                continue;
            }
            g_apps[idx].id = id;
            g_apps[idx].has_id = 1;
            continue;
        }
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

static void ml_w16(u8 *p, u32 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

static void ml_w32(u8 *p, u32 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
    p[2] = (u8)(v >> 16);
    p[3] = (u8)(v >> 24);
}

static u16 ml_r16(const u8 *p)
{
    return (u16)((u32)p[0] | ((u32)p[1] << 8));
}

static u32 ml_r32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u32 ml_align4(u32 n)
{
    return (n + 3u) & ~3u;
}

static int ml_asset_is_png(const char *asset)
{
    u32 n;

    if (!asset) return 0;
    n = ml_strlen(asset);
    if (n < 4) return 0;
    return asset[n - 4] == '.' && asset[n - 3] == 'p' &&
           asset[n - 2] == 'n' && asset[n - 1] == 'g';
}

static int ml_title_id_ok(const char *id)
{
    int i;

    if (!id || ml_strlen(id) != 9) return 0;
    if (id[0] != 'M' || id[1] != 'L') return 0;
    for (i = 2; i < 9; i++) {
        char c = id[i];
        if ((c < '0' || c > '9') && (c < 'A' || c > 'F')) return 0;
    }
    return 1;
}

static u32 ml_fnv1a(const char *s)
{
    u32 h = 2166136261u;

    if (!s) return h;
    for (; *s != '\0'; s++) {
        h ^= (u32)(unsigned char)*s;
        h *= 16777619u;
    }
    return h;
}

static void ml_format_title(char *dst, u32 low28)
{
    static const char hex[] = "0123456789ABCDEF";
    int i;

    dst[0] = 'M';
    dst[1] = 'L';
    for (i = 0; i < 7; i++) dst[2 + i] = hex[(low28 >> ((6 - i) * 4)) & 0xF];
    dst[9] = '\0';
}

static int ml_title_dir(char *dst, u32 cap, const char *title_id)
{
    u32 used = 0;

    if (!ml_title_id_ok(title_id)) return -1;
    dst[0] = '\0';
    if (ml_append(dst, cap, &used, "/dev_hdd0/game/") != 0) return -1;
    if (ml_append(dst, cap, &used, title_id) != 0) return -1;
    return 0;
}

/* 1 when the path exists or the stat could not be trusted. */
static int ml_path_taken(const char *path)
{
    sysFSStat st;
    s32 res = sysLv2FsStat(path, &st);

    if (res == 0) return 1;
    if (res == ML_FS_ENOENT) return 0;
    return 1;
}

static int ml_title_assigned(int before, const char *title_id)
{
    int i;

    for (i = 0; i < before; i++) {
        if (g_apps[i].title_id[0] != '\0' && ml_streq(g_apps[i].title_id, title_id)) return 1;
    }
    return 0;
}

static int ml_prev_owns(int nprev, s32 app_id, const char *title_id)
{
    int i;

    for (i = 0; i < nprev; i++) {
        if (g_prev_titles[i].app_id == app_id &&
            ml_streq(g_prev_titles[i].title_id, title_id)) return 1;
    }
    return 0;
}

static int ml_hash_key(char *dst, u32 cap, const char *host_id, s32 app_id)
{
    u32 used = 0;

    dst[0] = '\0';
    if (ml_append(dst, cap, &used, host_id) != 0) return -1;
    if (ml_append(dst, cap, &used, "/") != 0) return -1;
    if (ml_append_i32(dst, cap, &used, app_id) != 0) return -1;
    return 0;
}

static int ml_pick_title(int slot, int nprev, const char *host_id, s32 app_id, char *out)
{
    char key[96];
    char dir[48];
    u32 h;
    u32 start;
    int n;

    if (ml_hash_key(key, sizeof(key), host_id, app_id) != 0) return -1;
    h = ml_fnv1a(key) & 0x0FFFFFFFu;
    start = h;
    for (n = 0; n < ML_TITLE_TRIES; n++) {
        ml_format_title(out, h);
        if (!ml_title_assigned(slot, out)) {
            if (ml_title_dir(dir, sizeof(dir), out) != 0) return -1;
            if (!ml_path_taken(dir) || ml_prev_owns(nprev, app_id, out)) return 0;
        }
        h = (h + 1u) & 0x0FFFFFFFu;
        if (h == start) break;
    }
    return -1;
}

static void ml_sfo_title(char *dst, const char *name)
{
    u32 n = 0;

    if (!name) name = "";
    for (; *name != '\0' && n < 126; name++) {
        if ((unsigned char)*name < 0x20) continue;
        dst[n++] = *name;
    }
    dst[n] = '\0';
}

static int ml_build_sfo(u8 *dst, u32 cap, u32 *out_len, const char *name, const char *title_id,
                        int bootable)
{
    static const char *keys[6] = {
        "ATTRIBUTE", "BOOTABLE", "CATEGORY", "PARENTAL_LEVEL", "TITLE", "TITLE_ID"
    };
    u16 koff[6];
    u32 data_len[6];
    u32 data_max[6];
    u32 data_at[6];
    u16 fmt[6];
    char title[128];
    u32 key_bytes = 0;
    u32 key_table;
    u32 data_table;
    u32 cursor = 0;
    u32 title_len;
    u32 i;

    if (!ml_title_id_ok(title_id)) return -1;
    ml_sfo_title(title, name);
    title_len = ml_strlen(title) + 1;
    if (title_len > 127) return -1;

    fmt[0] = fmt[1] = fmt[3] = 0x0404;
    fmt[2] = fmt[4] = fmt[5] = 0x0204;
    data_len[0] = data_len[1] = data_len[3] = 4;
    data_max[0] = data_max[1] = data_max[3] = 4;
    data_len[2] = 3;
    data_max[2] = 4;
    data_len[4] = title_len;
    data_max[4] = ml_align4(title_len);
    data_len[5] = 10;
    data_max[5] = 12;

    key_table = 20u + 6u * 16u;
    for (i = 0; i < 6; i++) {
        koff[i] = (u16)key_bytes;
        key_bytes += ml_strlen(keys[i]) + 1;
    }
    data_table = ml_align4(key_table + key_bytes);
    for (i = 0; i < 6; i++) {
        data_at[i] = cursor;
        cursor += data_max[i];
    }
    if (data_table + cursor > cap) return -1;
    memset(dst, 0, data_table + cursor);

    dst[0] = 0x00;
    dst[1] = 0x50;
    dst[2] = 0x53;
    dst[3] = 0x46;
    dst[4] = 0x01;
    dst[5] = 0x01;
    dst[6] = 0x00;
    dst[7] = 0x00;
    ml_w32(dst + 8, key_table);
    ml_w32(dst + 12, data_table);
    ml_w32(dst + 16, 6);
    for (i = 0; i < 6; i++) {
        u8 *e = dst + 20 + i * 16;
        ml_w16(e, koff[i]);
        ml_w16(e + 2, fmt[i]);
        ml_w32(e + 4, data_len[i]);
        ml_w32(e + 8, data_max[i]);
        ml_w32(e + 12, data_at[i]);
    }
    key_bytes = 0;
    for (i = 0; i < 6; i++) {
        u32 n = ml_strlen(keys[i]) + 1;
        memcpy(dst + key_table + key_bytes, keys[i], n);
        key_bytes += n;
    }
    /* ATTRIBUTE and PARENTAL_LEVEL stay zero. BOOTABLE becomes 1 only after the stub is installed. */
    if (bootable) ml_w32(dst + data_table + data_at[1], 1);
    memcpy(dst + data_table + data_at[2], "ML", 3);
    memcpy(dst + data_table + data_at[4], title, title_len);
    memcpy(dst + data_table + data_at[5], title_id, 9);
    dst[data_table + data_at[5] + 9] = 0;
    *out_len = data_table + cursor;
    return 0;
}

static int ml_open_temp(const char *dest, char *temp, u32 tcap, s32 *fd)
{
    if (ml_with_suffix(temp, tcap, dest, ".tmp") != 0) return -1;
    if (sysLv2FsOpen(temp, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, fd, 0666, NULL, 0) != 0) {
        return -1;
    }
    return 0;
}

static int ml_copy_published(const char *src, const char *dest)
{
    char temp[96];
    s32 in = -1;
    s32 out = -1;
    int ok = 1;

    if (sysLv2FsOpen(src, SYS_O_RDONLY, &in, 0, NULL, 0) != 0) return -1;
    if (ml_open_temp(dest, temp, sizeof(temp), &out) != 0) {
        sysLv2FsClose(in);
        return -1;
    }
    for (;;) {
        u64 got = 0;
        s32 res = sysLv2FsRead(in, g_chunk, sizeof(g_chunk), &got);

        if (res != 0 || got > sizeof(g_chunk)) {
            ok = 0;
            break;
        }
        if (got == 0) break;
        if (ml_write_all(out, g_chunk, (u32)got) != 0) {
            ok = 0;
            break;
        }
    }
    sysLv2FsClose(in);
    return ml_finish_publish(out, temp, dest, ok);
}

static int ml_write_published(const char *dest, const void *data, u32 len)
{
    char temp[96];
    s32 fd = -1;
    int ok = 1;

    if (ml_open_temp(dest, temp, sizeof(temp), &fd) != 0) return -1;
    if (ml_write_all(fd, data, len) != 0) ok = 0;
    return ml_finish_publish(fd, temp, dest, ok);
}

static int ml_join_dir(char *dst, u32 cap, const char *dir, const char *name)
{
    u32 used = 0;

    dst[0] = '\0';
    if (ml_append(dst, cap, &used, dir) != 0) return -1;
    if (ml_append(dst, cap, &used, "/") != 0) return -1;
    if (ml_append(dst, cap, &used, name) != 0) return -1;
    return 0;
}

static int ml_write_target_ini(const char *dir, const ml_host_t *host, const ml_app_t *app)
{
    char dest[96];
    char body[384];
    u32 used = 0;

    if (host->address[0] == '\0' || ml_strlen(host->address) > 63) return -1;
    body[0] = '\0';
    if (ml_append(body, sizeof(body), &used, "address=") != 0) return -1;
    if (ml_append(body, sizeof(body), &used, host->address) != 0) return -1;
    if (ml_append(body, sizeof(body), &used, "\napp_id=") != 0) return -1;
    if (ml_append_i32(body, sizeof(body), &used, app->id) != 0) return -1;
    if (ml_append(body, sizeof(body), &used, "\n") != 0) return -1;
    if (app->name[0] != '\0') {
        if (ml_append(body, sizeof(body), &used, "app_name=") != 0) return -1;
        if (ml_append(body, sizeof(body), &used, app->name) != 0) return -1;
        if (ml_append(body, sizeof(body), &used, "\n") != 0) return -1;
    }
    if (ml_join_dir(dest, sizeof(dest), dir, "USRDIR/target.ini") != 0) return -1;
    return ml_write_published(dest, body, used);
}

static int ml_install_launcher(const char *dir, const ml_host_t *host, const ml_app_t *app)
{
    char usr[64];
    char dest[96];
    sysFSStat st;

    if (host->address[0] == '\0' || ml_strlen(host->address) > 63) return -1;
    if (sysLv2FsStat(ML_LAUNCH_SELF, &st) != 0) return -1;
    if (ml_join_dir(usr, sizeof(usr), dir, "USRDIR") != 0) return -1;
    ml_mkdir(usr);
    if (ml_join_dir(dest, sizeof(dest), dir, "USRDIR/EBOOT.BIN") != 0) return -1;
    if (ml_copy_published(ML_LAUNCH_SELF, dest) != 0) return -1;
    if (ml_write_target_ini(dir, host, app) != 0) return -1;
    return 0;
}

static int ml_install_title(const ml_host_t *host, const ml_app_t *app, const char *title_id)
{
    char dir[48];
    char src[192];
    char dest[96];
    u8 sfo[512];
    u32 slen = 0;
    u32 used = 0;
    int bootable = 0;

    if (ml_title_dir(dir, sizeof(dir), title_id) != 0) return -1;
    ml_mkdir("/dev_hdd0/game");
    ml_mkdir(dir);
    if (ml_asset_is_png(app->asset)) {
        src[0] = '\0';
        if (ml_append(src, sizeof(src), &used, ML_XMB_ROOT "/") != 0) return -1;
        if (ml_append(src, sizeof(src), &used, host->id) != 0) return -1;
        if (ml_append(src, sizeof(src), &used, "/") != 0) return -1;
        if (ml_append(src, sizeof(src), &used, app->asset) != 0) return -1;
        if (ml_join_dir(dest, sizeof(dest), dir, "ICON0.PNG") != 0) return -1;
        if (ml_copy_published(src, dest) != 0) return -1;
        if (ml_join_dir(dest, sizeof(dest), dir, "PIC1.PNG") != 0) return -1;
        if (ml_copy_published(src, dest) != 0) return -1;
    }
    if (ml_install_launcher(dir, host, app) == 0) bootable = 1;
    if (ml_build_sfo(sfo, sizeof(sfo), &slen, app->name, title_id, bootable) != 0) return -1;
    if (ml_join_dir(dest, sizeof(dest), dir, "PARAM.SFO") != 0) return -1;
    if (ml_write_published(dest, sfo, slen) != 0) return -1;
    return 0;
}

static int ml_key_is(const u8 *buf, u32 len, u32 key_off, u32 koff, const char *lit)
{
    u32 n = ml_strlen(lit);
    u32 at;

    if (koff > len || key_off > len - koff) return 0;
    at = key_off + koff;
    if (n + 1 > len - at) return 0;
    if (memcmp(buf + at, lit, n) != 0) return 0;
    return buf[at + n] == 0;
}

static int ml_utf8_is(const u8 *buf, u32 len, u32 data_off, u32 doff, u32 dlen, const char *lit)
{
    u32 n = ml_strlen(lit);
    u32 at;

    if (doff > len || data_off > len - doff) return 0;
    at = data_off + doff;
    if (dlen < n + 1 || dlen > len - at) return 0;
    if (memcmp(buf + at, lit, n) != 0) return 0;
    return buf[at + n] == 0;
}

static int ml_sfo_is_ours(const u8 *buf, u32 len, const char *title_id)
{
    u32 key_off;
    u32 data_off;
    u32 count;
    u32 i;
    int saw_cat = 0;
    int saw_id = 0;

    if (len < 20 || !ml_title_id_ok(title_id)) return 0;
    if (buf[0] != 0x00 || buf[1] != 0x50 || buf[2] != 0x53 || buf[3] != 0x46) return 0;
    key_off = ml_r32(buf + 8);
    data_off = ml_r32(buf + 12);
    count = ml_r32(buf + 16);
    if (count == 0 || count > 32) return 0;
    if (20u + count * 16u > len) return 0;
    for (i = 0; i < count; i++) {
        const u8 *e = buf + 20 + i * 16;
        u32 koff = ml_r16(e);
        u32 fmt = ml_r16(e + 2);
        u32 dlen = ml_r32(e + 4);
        u32 doff = ml_r32(e + 12);

        if (ml_key_is(buf, len, key_off, koff, "CATEGORY")) {
            if (fmt != 0x0204 || !ml_utf8_is(buf, len, data_off, doff, dlen, "ML")) return 0;
            saw_cat = 1;
        } else if (ml_key_is(buf, len, key_off, koff, "TITLE_ID")) {
            if (fmt != 0x0204 || !ml_utf8_is(buf, len, data_off, doff, dlen, title_id)) return 0;
            saw_id = 1;
        }
    }
    return saw_cat && saw_id;
}

static void ml_remove_title_dir(const char *title_id)
{
    static const char *names[] = {
        "PARAM.SFO", "ICON0.PNG", "PIC1.PNG",
        "PARAM.SFO.tmp", "PARAM.SFO.aside",
        "ICON0.PNG.tmp", "ICON0.PNG.aside",
        "PIC1.PNG.tmp", "PIC1.PNG.aside",
        "USRDIR/EBOOT.BIN", "USRDIR/EBOOT.BIN.tmp", "USRDIR/EBOOT.BIN.aside",
        "USRDIR/target.ini", "USRDIR/target.ini.tmp", "USRDIR/target.ini.aside"
    };
    char dir[48];
    char path[96];
    u8 sfo[512];
    u32 n = 0;
    int i;

    if (ml_title_dir(dir, sizeof(dir), title_id) != 0) return;
    if (ml_join_dir(path, sizeof(path), dir, "PARAM.SFO") != 0) return;
    if (ml_read_bin(path, sfo, sizeof(sfo), &n) != 0) return;
    if (!ml_sfo_is_ours(sfo, n, title_id)) return;
    for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
        if (ml_join_dir(path, sizeof(path), dir, names[i]) != 0) continue;
        sysLv2FsUnlink(path);
    }
    if (ml_join_dir(path, sizeof(path), dir, "USRDIR") == 0) sysLv2FsRmdir(path);
    sysLv2FsRmdir(dir);
}

static int ml_load_prev_titles(const char *host_id)
{
    char path[192];
    const char *cursor;
    char line[512];
    u8 have_id[ML_MAX_APPS];
    u8 have_title[ML_MAX_APPS];
    s32 ids[ML_MAX_APPS];
    char titles[ML_MAX_APPS][10];
    int cap;
    int n = 0;
    int i;

    memset(g_prev_titles, 0, sizeof(g_prev_titles));
    if (ml_host_file(path, sizeof(path), host_id, "/titles.ini") != 0) return 0;
    if (ml_read_text(path, g_ini, sizeof(g_ini)) != 0) return 0;
    cap = ml_ini_count(g_ini, ML_MAX_APPS);
    memset(have_id, 0, sizeof(have_id));
    memset(have_title, 0, sizeof(have_title));
    memset(ids, 0, sizeof(ids));
    memset(titles, 0, sizeof(titles));
    cursor = g_ini;
    while (ml_next_line(&cursor, line, sizeof(line)) == 0) {
        char *key;
        char *value;
        int idx;

        ml_trim(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;
        if (ml_split(line, &key, &value) != 0) continue;
        if (ml_parse_indexed(key, "app_", "_id", ML_MAX_APPS, &idx) == 0) {
            s32 id;

            if (idx >= cap) continue;
            if (ml_parse_i32(value, &id) != 0) {
                have_id[idx] = 0;
                continue;
            }
            ids[idx] = id;
            have_id[idx] = 1;
            continue;
        }
        if (ml_parse_indexed(key, "app_", "_title", ML_MAX_APPS, &idx) == 0) {
            if (idx >= cap) continue;
            if (!ml_title_id_ok(value)) {
                have_title[idx] = 0;
                continue;
            }
            memcpy(titles[idx], value, 10);
            have_title[idx] = 1;
        }
    }
    for (i = 0; i < cap; i++) {
        if (!have_id[i] || !have_title[i]) continue;
        g_prev_titles[n].app_id = ids[i];
        memcpy(g_prev_titles[n].title_id, titles[i], 10);
        n++;
    }
    return n;
}

static int ml_find_prev_title(int nprev, s32 app_id, char *out)
{
    int i;

    for (i = 0; i < nprev; i++) {
        if (g_prev_titles[i].app_id != app_id) continue;
        if (!ml_title_id_ok(g_prev_titles[i].title_id)) continue;
        memcpy(out, g_prev_titles[i].title_id, 10);
        return 0;
    }
    return -1;
}

static int ml_write_titles_ini(const char *host_id)
{
    char path[192];
    char temp[208];
    char dir[160];
    s32 fd = -1;
    u32 used = 0;
    int ok = 1;
    int n = 0;
    int i;

    for (i = 0; i < ML_MAX_APPS; i++) {
        if (g_apps[i].title_id[0] == '\0') continue;
        if (!g_apps[i].has_id || !ml_title_id_ok(g_apps[i].title_id)) return -1;
        n++;
    }
    g_ini[0] = '\0';
    if (ml_append(g_ini, sizeof(g_ini), &used, "count=") != 0) return -1;
    if (ml_append_u32(g_ini, sizeof(g_ini), &used, (u32)n) != 0) return -1;
    if (ml_append(g_ini, sizeof(g_ini), &used, "\n") != 0) return -1;
    n = 0;
    for (i = 0; i < ML_MAX_APPS; i++) {
        if (g_apps[i].title_id[0] == '\0') continue;
        if (ml_append(g_ini, sizeof(g_ini), &used, "app_") != 0) return -1;
        if (ml_append_u32(g_ini, sizeof(g_ini), &used, (u32)n) != 0) return -1;
        if (ml_append(g_ini, sizeof(g_ini), &used, "_id=") != 0) return -1;
        if (ml_append_i32(g_ini, sizeof(g_ini), &used, g_apps[i].id) != 0) return -1;
        if (ml_append(g_ini, sizeof(g_ini), &used, "\napp_") != 0) return -1;
        if (ml_append_u32(g_ini, sizeof(g_ini), &used, (u32)n) != 0) return -1;
        if (ml_append(g_ini, sizeof(g_ini), &used, "_title=") != 0) return -1;
        if (ml_append(g_ini, sizeof(g_ini), &used, g_apps[i].title_id) != 0) return -1;
        if (ml_append(g_ini, sizeof(g_ini), &used, "\n") != 0) return -1;
        n++;
    }
    if (ml_host_file(dir, sizeof(dir), host_id, "") != 0) return -1;
    ml_mkdir(ML_XMB_ROOT);
    ml_mkdir(dir);
    if (ml_host_file(path, sizeof(path), host_id, "/titles.ini") != 0) return -1;
    if (ml_with_suffix(temp, sizeof(temp), path, ".tmp") != 0) return -1;
    if (sysLv2FsOpen(temp, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd, 0666, NULL, 0) != 0) {
        return -1;
    }
    if (ml_write_all(fd, g_ini, used) != 0) ok = 0;
    return ml_finish_publish(fd, temp, path, ok);
}

static int ml_title_kept(const char *title_id)
{
    int i;

    for (i = 0; i < ML_MAX_APPS; i++) {
        if (g_apps[i].title_id[0] != '\0' && ml_streq(g_apps[i].title_id, title_id)) return 1;
    }
    return 0;
}

static void ml_retire_titles(int nprev)
{
    int i;

    for (i = 0; i < nprev; i++) {
        if (ml_title_kept(g_prev_titles[i].title_id)) continue;
        ml_remove_title_dir(g_prev_titles[i].title_id);
    }
}

static void ml_keep_title(int slot, const char *title_id)
{
    memcpy(g_apps[slot].title_id, title_id, 10);
}

static void ml_publish_host_stills(const ml_host_t *host)
{
    int nprev;
    int i;

    nprev = ml_load_prev_titles(host->id);
    for (i = 0; i < ML_MAX_APPS; i++) {
        char picked[10];
        char kept[10];

        g_apps[i].title_id[0] = '\0';
        if (g_apps[i].name[0] == '\0' || !g_apps[i].has_id) continue;
        if (ml_pick_title(i, nprev, host->id, g_apps[i].id, picked) == 0 &&
            ml_install_title(host, &g_apps[i], picked) == 0) {
            ml_keep_title(i, picked);
            continue;
        }
        if (ml_find_prev_title(nprev, g_apps[i].id, kept) == 0 &&
            !ml_title_assigned(i, kept)) {
            ml_keep_title(i, kept);
        }
    }
    if (ml_write_titles_ini(host->id) == 0) ml_retire_titles(nprev);
}

static void ml_publish_loaded_hosts(int nhosts)
{
    int i;

    for (i = 0; i < nhosts; i++) {
        ml_load_apps(g_hosts[i].id);
        ml_publish_host_stills(&g_hosts[i]);
    }
}

static int ml_write_view(s32 fd, const ml_host_t *host)
{
    char escaped[1024];
    char path[256];
    int i;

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
        if (ml_title_id_ok(g_apps[i].title_id)) {
            /* The XMB runs this title's EBOOT when PARAM.SFO says it is bootable. */
            if (ml_write_str(fd, "<Query class=\"type:x-xmb/folder-pixmap\" key=\"") != 0) return -1;
            if (ml_write_str(fd, g_apps[i].title_id) != 0) return -1;
            if (ml_write_str(fd, "\" src=\"xcb://localhost/query?table=MMS_MEDIA_TYPE_HDD&amp;cond=Ae+Game:Game.titleId ") != 0) return -1;
            if (ml_write_str(fd, g_apps[i].title_id) != 0) return -1;
            if (ml_write_str(fd, "\"/>\n") != 0) return -1;
            continue;
        }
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
        ml_publish_loaded_hosts(nhosts);
        return -1;
    }
    if (ml_write_str(fd, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<XMBML version=\"1.0\">\n") != 0) {
        ok = 0;
    }
    for (i = 0; i < nhosts; i++) {
        ml_load_apps(g_hosts[i].id);
        ml_publish_host_stills(&g_hosts[i]);
        if (ok && ml_write_view(fd, &g_hosts[i]) != 0) ok = 0;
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

    ml_mkdir("/dev_hdd0/game/MNLTENH01");
    ml_mkdir("/dev_hdd0/game/MNLTENH01/USRDIR");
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
