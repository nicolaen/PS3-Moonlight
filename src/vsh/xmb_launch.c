/*
 * EBOOT for one catalog game. The XMB starts this fself from that title's
 * USRDIR. It writes Moonlight's launch.ini and replaces this process with
 * Moonlight. It does not link the game, the catalog, or the handshake.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <lv2/process.h>
#include <sys/process.h>

/* fself copies this section into the SELF header. Without it, that tool
 * treats a missing section as offset -1 and faults. */
__asm__(
    ".section .sceversion,\"a\"\n\t"
    ".asciz \"1.0.0\"\n\t"
    ".previous\n\t"
);

#define XL_TARGET_INI "/app_home/target.ini"
#define XL_LAUNCH_INI "/dev_hdd0/game/MNLTENH01/USRDIR/xmb/launch.ini"
#define XL_MOONLIGHT   "/dev_hdd0/game/MNLTENH01/USRDIR/EBOOT.BIN"
#define XL_XMB_DIR     "/dev_hdd0/game/MNLTENH01/USRDIR/xmb"

SYS_PROCESS_PARAM(1001, 0x100000);

static int xl_parse_i32(const char *text, int *out)
{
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

/* The consumer keeps an address only when it is non-empty and shorter than 64 bytes. */
static int xl_take_address(char *dst, const char *value)
{
    size_t n = 0;

    if (!value) return -1;
    for (; value[n] != '\0'; n++) {
        if (n >= 63 || (unsigned char)value[n] < 0x20) return -1;
    }
    if (n == 0) return -1;
    memcpy(dst, value, n + 1);
    return 0;
}

static void xl_take_name(char *dst, const char *value)
{
    size_t o = 0;

    dst[0] = '\0';
    if (!value) return;
    for (; *value != '\0' && o < 127; value++) {
        if ((unsigned char)*value < 0x20) continue;
        dst[o++] = *value;
    }
    dst[o] = '\0';
}

static int xl_split(char *line, char **key, char **value)
{
    char *eq = line;

    if (line[0] == '\0') return -1;
    while (*eq != '\0' && *eq != '=') eq++;
    if (*eq != '=' || eq == line) return -1;
    *eq = '\0';
    *key = line;
    *value = eq + 1;
    return 0;
}

static int xl_read_target(char *address, char *app_name, int *app_id)
{
    FILE *file;
    char line[512];
    int have_address = 0;
    int have_id = 0;

    address[0] = '\0';
    app_name[0] = '\0';
    file = fopen(XL_TARGET_INI, "r");
    if (!file) return -1;

    while (fgets(line, (int)sizeof(line), file)) {
        char *key;
        char *value;
        size_t n = strlen(line);
        int id;

        if (n == 0 || (n + 1 >= sizeof(line) && line[n - 1] != '\n')) {
            fclose(file);
            return -1;
        }
        if (n > 0 && line[n - 1] == '\n') line[--n] = '\0';
        if (n > 0 && line[n - 1] == '\r') line[--n] = '\0';
        if (line[0] == '\0') continue;
        if (xl_split(line, &key, &value) != 0) {
            fclose(file);
            return -1;
        }
        if (strcmp(key, "address") == 0) {
            have_address = (xl_take_address(address, value) == 0);
        } else if (strcmp(key, "app_id") == 0) {
            have_id = (xl_parse_i32(value, &id) == 0);
            if (have_id) *app_id = id;
        } else if (strcmp(key, "app_name") == 0) {
            xl_take_name(app_name, value);
        }
    }
    fclose(file);
    if (!have_address || !have_id) return -1;
    return 0;
}

/* CellOS rename fails with EEXIST. Leave both copies if the restore rename fails. */
static int xl_replace(const char *temp_path, const char *dest_path)
{
    char aside[320];
    struct stat st;
    int written;

    if (stat(dest_path, &st) != 0) {
        if (errno != ENOENT) {
            unlink(temp_path);
            return -1;
        }
        if (rename(temp_path, dest_path) == 0) return 0;
        unlink(temp_path);
        return -1;
    }

    written = snprintf(aside, sizeof(aside), "%s.aside", dest_path);
    if (written < 0 || (size_t)written >= sizeof(aside)) {
        unlink(temp_path);
        return -1;
    }
    if (stat(aside, &st) == 0 && stat(dest_path, &st) == 0) unlink(aside);
    if (rename(dest_path, aside) != 0) {
        unlink(temp_path);
        return -1;
    }
    if (rename(temp_path, dest_path) != 0) {
        if (rename(aside, dest_path) != 0) return -1;
        unlink(temp_path);
        return -1;
    }
    unlink(aside);
    return 0;
}

static int xl_write_launch(const char *address, int app_id, const char *app_name)
{
    char temp[320];
    FILE *file;
    int written;
    int ok = 1;
    int fd;

    mkdir(XL_XMB_DIR, 0777);
    written = snprintf(temp, sizeof(temp), "%s.tmp", XL_LAUNCH_INI);
    if (written < 0 || (size_t)written >= sizeof(temp)) return -1;
    file = fopen(temp, "w");
    if (!file) return -1;
    if (fprintf(file, "origin=xmb\naddress=%s\napp_id=%d\n", address, app_id) < 0) ok = 0;
    if (ok && app_name[0] != '\0' && fprintf(file, "app_name=%s\n", app_name) < 0) ok = 0;
    if (ok && fflush(file) != 0) ok = 0;
    fd = fileno(file);
    if (ok && (fd < 0 || fsync(fd) != 0)) ok = 0;
    if (fclose(file) != 0) ok = 0;
    if (!ok) {
        unlink(temp);
        return -1;
    }
    return xl_replace(temp, XL_LAUNCH_INI);
}

int main(void)
{
    char address[64];
    char app_name[128];
    struct stat st;
    int app_id = 0;

    if (xl_read_target(address, app_name, &app_id) != 0) return 0;
    if (stat(XL_MOONLIGHT, &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    if (xl_write_launch(address, app_id, app_name) != 0) return 0;
    sysProcessExitSpawn2(XL_MOONLIGHT, NULL, NULL, NULL, 0, 1001,
                         SYS_PROCESS_SPAWN_STACK_SIZE_1M);
    return 0;
}
