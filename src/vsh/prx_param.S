/*
 * Management export and the parameter block for the fallback SPRX.
 * module_start is NID 0xBC9A0086. module_stop is NID 0xAB779874.
 * The address table points at descriptor+16, the 8-byte {code, toc} the
 * loader reads. prx_image.py fills that word from the 24-byte descriptor.
 * __ml_ent_start / __ml_stub_start come from prx.ld and are the same
 * pointers stored in sceModuleInfo.
 */
    .section ".rodata.sceExportNID","a",@progbits
    .align 2
.Lml_nids:
    .long 0xBC9A0086
    .long 0xAB779874

    .section ".rodata.sceExportAddr","a",@progbits
    .align 2
.Lml_addrs:
    .long module_start + 16
    .long module_stop + 16

    .section ".lib.ent","a",@progbits
    .align 2
    .long 0
    .byte 0x1c
    .byte 0x00
    .short 0x0000
    .short 0x8000
    .short 2
    .short 0
    .short 0
    .byte 0x00
    .byte 0x00
    .short 0x0000
    .long 0
    .long .Lml_nids
    .long .Lml_addrs
    .long 0

    .section ".lib.stub.top","a",@progbits
    .align 2
    .long 0

    .section ".lib.stub.btm","a",@progbits
    .align 2
    .long 0

    .section ".sys_proc_prx_param","a",@progbits
    .align 2
    .long 0x28
    .long 0x1b434cec
    .long 2
    .long 0
    .long __ml_ent_start
    .long __ml_ent_end
    .long __ml_stub_start
    .long __ml_stub_end
    .short 0x0101
    .short 0
    .long 0

    /* Keeps the 0x700000A4 program header in the link. prx_image.py
     * retargets that header at the relocation blob. */
    .section ".prx_rela_anchor","a",@progbits
    .align 4
    .zero 16
