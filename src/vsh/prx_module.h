#ifndef ML_PRX_MODULE_H
#define ML_PRX_MODULE_H

/*
 * Resident-module macros for a PSL1GHT that has no sys/moduleexport.h.
 * SYS_MODULE_START / SYS_MODULE_STOP alias the real functions to the names
 * the loader calls. The caller supplies the trailing semicolon.
 */

#include <stddef.h>

#ifndef SYS_PRX_RESIDENT
#define SYS_PRX_RESIDENT 0
#endif

#ifndef SYS_PRX_STOP_OK
#define SYS_PRX_STOP_OK 0
#endif

#define SYS_MODULE_INFO(name, attribute, major, minor) \
    __asm__(".section .rodata.sceModuleInfo,\"a\"\n\t" \
            ".asciz \"" #name "\"\n\t" \
            ".byte " #major "\n\t" \
            ".byte " #minor "\n\t" \
            ".short " #attribute "\n\t" \
            ".previous\n\t"); \
    extern int __moonlight_xmb_module_info

#define SYS_MODULE_START(fn) \
    int module_start(size_t args, void *argp) __attribute__((alias(#fn)))

#define SYS_MODULE_STOP(fn) \
    int module_stop(size_t args, void *argp) __attribute__((alias(#fn)))

#endif
