#ifndef ML_PRX_MODULE_H
#define ML_PRX_MODULE_H

/*
 * Resident-module macros for a PSL1GHT that has no sys/moduleexport.h.
 * The 52-byte sceModuleInfo is what sys_prx_start_module reads through
 * PHDR[0].p_paddr. Its ent/stub pointers are the prx.ld symbols also
 * stored in .sys_proc_prx_param. The caller supplies the trailing semicolon.
 */

#include <stddef.h>

#ifndef SYS_PRX_RESIDENT
#define SYS_PRX_RESIDENT 0
#endif

#ifndef SYS_PRX_STOP_OK
#define SYS_PRX_STOP_OK 0
#endif

#define ML_PRX_STR(x) #x
#define ML_PRX_XSTR(x) ML_PRX_STR(x)

#define SYS_MODULE_INFO(name, attribute, major, minor) \
    __asm__(".pushsection .rodata.sceModuleInfo,\"a\",@progbits\n\t" \
            ".align 2\n\t" \
            ".globl __sys_prx_module_info\n\t" \
            "__sys_prx_module_info:\n\t" \
            ".short " ML_PRX_XSTR(attribute) "\n\t" \
            ".byte " ML_PRX_XSTR(minor) "\n\t" \
            ".byte " ML_PRX_XSTR(major) "\n\t" \
            ".Lml_mod_name:\n\t" \
            ".asciz \"" #name "\"\n\t" \
            ".org .Lml_mod_name + 28\n\t" \
            ".long .TOC.\n\t" \
            ".long __ml_ent_start\n\t" \
            ".long __ml_ent_end\n\t" \
            ".long __ml_stub_start\n\t" \
            ".long __ml_stub_end\n\t" \
            ".popsection\n\t"); \
    extern int __sys_prx_module_info

#define SYS_MODULE_START(fn) \
    int module_start(size_t args, void *argp) __attribute__((alias(#fn)))

#define SYS_MODULE_STOP(fn) \
    int module_stop(size_t args, void *argp) __attribute__((alias(#fn)))

#endif
