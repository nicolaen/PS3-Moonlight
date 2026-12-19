/*
 * VSH plugin loaded by hand from
 * /dev_hdd0/game/MNLT00001/USRDIR/moonlight_xmb.sprx
 * (webMAN MOD). Nothing here registers the plugin or writes boot_plugins.txt.
 *
 * module_start only spawns the worker. The worker returns immediately in this
 * slice. module_stop drops the Games-column redirect.
 */

#include <ppu-lv2.h>
#include <ppu-types.h>
#include <stdint.h>
#include <sys/thread.h>
#include <lv2/thread.h>

#if defined(MOONLIGHT_VSH_SDK)
#include <sys/moduleexport.h>
#include <sys/prx.h>
#include <vsh/plugin.h>
#else
#include "prx_module.h"
#endif

#define ML_CATEGORY_FLASH "/dev_flash/vsh/resource/explore/xmb/category_game.xml"
#define ML_SYSCALL8_MAP_PATH 0x7964ULL
/* Larger number is a lower LV2 priority. Stay under the XMB's own work. */
#define ML_THREAD_PRIO 2500
#define ML_THREAD_STACK 0x10000ULL

SYS_MODULE_INFO(moonlight_xmb, 0, 1, 0);
SYS_MODULE_START(moonlight_xmb_start);
SYS_MODULE_STOP(moonlight_xmb_stop);

static sys_ppu_thread_t g_thread;
static int g_thread_started;
static char g_thread_name[] = "moonlight_xmb";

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

static void moonlight_xmb_worker(void *arg)
{
    (void)arg;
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
