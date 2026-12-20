/*
 * Resident SPRX layout used when PSL1GHT has no lv2-prx.ld / prxgen.
 * Link with -Wl,-q. src/vsh/prx_image.py then fills the 0x700000A4 header
 * and PHDR[0].p_paddr. The loader accepts only PT_LOAD and that header.
 *
 * text  0x00400005  readable, executable, SPU-readable.
 * data  0x00600006  readable, writable, SPU-readable and SPU-writable.
 * .rodata, .got and .opd stay in the data segment so TOC-relative
 * addresses still reach them after the two segments load apart.
 */
OUTPUT_FORMAT("elf64-powerpc", "elf64-powerpc", "elf64-powerpc")
OUTPUT_ARCH(powerpc:common64)

PHDRS
{
  text PT_LOAD FILEHDR PHDRS FLAGS(0x00400005);
  data PT_LOAD FLAGS(0x00600006);
  rela 0x700000A4 FLAGS(0);
}

SECTIONS
{
  . = 0 + SIZEOF_HEADERS;

  .rodata.sceModuleInfo : { KEEP(*(.rodata.sceModuleInfo)) } :text

  .text : {
    *(.text .text.*)
    *(.sceStub.text .sceStub.text.*)
  } :text

  .rodata.sceResident : { KEEP(*(.rodata.sceResident .rodata.sceResident.*)) } :text
  .rodata.sceFNID : { KEEP(*(.rodata.sceFNID)) *(SORT(.rodata.sceFNID.*)) } :text
  .rodata.sceExportName : { KEEP(*(.rodata.sceExportName .rodata.sceExportName.*)) } :text
  .rodata.sceExportNID : { KEEP(*(.rodata.sceExportNID .rodata.sceExportNID.*)) } :text
  .rodata.sceExportAddr : { KEEP(*(.rodata.sceExportAddr .rodata.sceExportAddr.*)) } :text

  .lib.ent ALIGN(4) : { KEEP(*(.lib.ent)) } :text
  .lib.stub.top ALIGN(4) : { KEEP(*(.lib.stub.top)) } :text
  .lib.stub ALIGN(4) : { KEEP(*(.lib.stub)) *(.lib.stub.gc) } :text
  .lib.stub.btm ALIGN(4) : { KEEP(*(.lib.stub.btm)) } :text
  .sys_proc_prx_param ALIGN(4) : { KEEP(*(.sys_proc_prx_param)) } :text

  . = ALIGN(16);
  .rodata : { *(.rodata .rodata.* .gnu.linkonce.r.*) } :data
  .sdata2 : { *(.sdata2 .sdata2.*) } :data
  .data.rel.ro : { *(.data.rel.ro .data.rel.ro.*) } :data
  .data.sceFStub : { KEEP(*(.data.sceFStub)) *(SORT(.data.sceFStub.*)) } :data
  .opd ALIGN(8) : { KEEP(*(.opd)) } :data
  .branch_lt ALIGN(8) : { *(.branch_lt) } :data
  .got ALIGN(8) : { *(.got .toc) QUAD(0) } :data
  .data : { *(.data .data.*) *(.sdata .sdata.*) } :data
  .sbss : { *(.sbss .sbss.*) *(.scommon) } :data
  .bss : {
    *(.bss .bss.*)
    *(COMMON)
    . = ALIGN(16);
  } :data

  .prx_rela_anchor : { KEEP(*(.prx_rela_anchor)) } :rela

  _end = .;
  PROVIDE(end = .);

  __ml_ent_start = ADDR(.lib.ent) + 4;
  __ml_ent_end = __ml_ent_start + 28;
  __ml_stub_start = ADDR(.lib.stub.top) + SIZEOF(.lib.stub.top);
  __ml_stub_end = ADDR(.lib.stub.btm);

  ASSERT(SIZEOF(.rodata.sceModuleInfo) == 52, "sceModuleInfo must be 52 bytes")
  ASSERT(SIZEOF(.lib.ent) == 36, "management export must be a 4-byte prefix, one 28-byte record, and a terminator")
  ASSERT(__ml_ent_end == ADDR(.lib.ent) + 32, "export walk must cover exactly one record")
  ASSERT(SIZEOF(.lib.stub.top) == 4, "import prefix must be one word")
  ASSERT(SIZEOF(.lib.stub.btm) == 4, "import terminator must be one word")
  ASSERT(SIZEOF(.sys_proc_prx_param) == 40, "sys_proc_prx_param must be 0x28 bytes")

  /DISCARD/ : {
    *(.comment)
    *(.note.GNU-stack)
    *(.eh_frame)
    *(.eh_frame_hdr)
    *(.gnu.attributes)
  }
}
