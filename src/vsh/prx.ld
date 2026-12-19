/*
 * Resident SPRX layout for a PSL1GHT that has no lv2-prx.ld / prxgen.
 * sprxlinker looks up .sys_proc_prx_param, .lib.stub, .rodata.sceFNID, and
 * .opd by section name, so those input sections stay their own output sections.
 */
OUTPUT_FORMAT("elf64-powerpc", "elf64-powerpc", "elf64-powerpc")
OUTPUT_ARCH(powerpc:common64)
ENTRY(module_start)

PHDRS
{
  text PT_LOAD FILEHDR PHDRS FLAGS(0x5);
  data PT_LOAD FLAGS(0x6);
  prx  0x60000002 FLAGS(0);
}

SECTIONS
{
  . = 0x10000 + SIZEOF_HEADERS;

  .text : {
    *(.text .text.*)
    *(.sceStub.text .sceStub.text.*)
  } :text

  .rodata.sceModuleInfo : { KEEP(*(.rodata.sceModuleInfo)) } :text
  .rodata.sceFNID : { KEEP(*(.rodata.sceFNID .rodata.sceFNID.*)) } :text
  .rodata.sceResident : { KEEP(*(.rodata.sceResident .rodata.sceResident.*)) } :text
  .rodata : { *(.rodata .rodata.*) } :text
  .sdata2 : { *(.sdata2 .sdata2.*) } :text

  . = ALIGN(4);
  PROVIDE(__libentstart = .);
  .lib.ent : { KEEP(*(.lib.ent .lib.ent.*)) } :text
  PROVIDE(__libentend = .);

  . = ALIGN(4);
  PROVIDE(__libstubstart = .);
  .lib.stub : { KEEP(*(.lib.stub .lib.stub.*)) } :text
  PROVIDE(__libstubend = .);

  .sys_proc_prx_param : { KEEP(*(.sys_proc_prx_param)) } :text :prx

  . = ALIGN(16);
  .data : {
    *(.data .data.*)
    *(.data.rel.ro .data.rel.ro.*)
    *(.sdata .sdata.*)
  } :data
  .data.sceFStub : { KEEP(*(.data.sceFStub .data.sceFStub.*)) } :data
  .opd : ALIGN(8) { KEEP(*(.opd)) } :data
  .branch_lt : ALIGN(8) { *(.branch_lt) } :data
  .got : ALIGN(8) { *(.got) *(.toc) } :data

  .sbss : {
    *(.sbss .sbss.*)
    *(.scommon)
  } :data
  .bss : {
    *(.bss .bss.*)
    *(COMMON)
    . = ALIGN(16);
  } :data

  _end = .;
  PROVIDE(end = .);

  /DISCARD/ : {
    *(.comment)
    *(.note.GNU-stack)
    *(.eh_frame)
    *(.eh_frame_hdr)
    *(.gnu.attributes)
  }
}
