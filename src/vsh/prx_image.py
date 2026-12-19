#!/usr/bin/env python3
"""Turn the -Wl,-q fallback ELF into a resident PRX image.

Fills PHDR[0].p_paddr with the sceModuleInfo file offset, packs .opd
descriptors down to the 8-byte {code, toc} the loader reads, and writes
the R_PPC64 relocations into the reserved 0x700000A4 program header.
The loader binds .lib.stub itself, so sprxlinker must not run on this file.
"""

import struct
import sys

ET_EXEC = 2
ET_SCE_PPURELEXEC = 0xFFA4
ELFOSABI_LV2 = 0x66
EM_PPC64 = 21
PT_LOAD = 1
PT_SCE_PPURELA = 0x700000A4
PF_X, PF_W, PF_R = 1, 2, 4
PF_SPU_W, PF_SPU_R = 0x00200000, 0x00400000
SHT_SYMTAB, SHT_STRTAB, SHT_RELA, SHT_NOBITS = 2, 3, 4, 8
SHF_ALLOC = 2
SHN_UNDEF, SHN_ABS, SHN_COMMON = 0, 0xFFF1, 0xFFF2
MODULE_INFO_SIZE = 52
PRX_RELOC_SIZE = 24
OPD_ENTRY_SIZE = 24
OPD_COMPACT_OFF = 16
INDEX_ABSOLUTE = 0xFF
IMPORT_RECORD_SIZE = 44

R_PPC64_NONE = 0
R_PPC64_ADDR32 = 1
R_PPC64_ADDR16_LO = 4
R_PPC64_ADDR16_HI = 5
R_PPC64_ADDR16_HA = 6
R_PPC64_REL24 = 10
R_PPC64_REL14 = 11
R_PPC64_REL14_BRTAKEN = 12
R_PPC64_REL14_BRNTAKEN = 13
R_PPC64_GOT16 = 14
R_PPC64_GOT16_LO = 15
R_PPC64_GOT16_HI = 16
R_PPC64_GOT16_HA = 17
R_PPC64_REL32 = 26
R_PPC64_SECTOFF = 33
R_PPC64_SECTOFF_LO = 34
R_PPC64_SECTOFF_HI = 35
R_PPC64_SECTOFF_HA = 36
R_PPC64_ADDR64 = 38
R_PPC64_UADDR64 = 43
R_PPC64_REL64 = 44
R_PPC64_TOC16 = 47
R_PPC64_TOC16_LO = 48
R_PPC64_TOC16_HI = 49
R_PPC64_TOC16_HA = 50
R_PPC64_TOC = 51
R_PPC64_ADDR16_LO_DS = 57
R_PPC64_TOC16_DS = 63
R_PPC64_TOC16_LO_DS = 64
R_PPC64_GOT16_DS = 91
R_PPC64_GOT16_LO_DS = 92
R_PPC64_REL16 = 249
R_PPC64_REL16_LO = 250
R_PPC64_REL16_HI = 251
R_PPC64_REL16_HA = 252

PRX_ADDR32 = 1
PRX_ADDR16_LO = 4
PRX_ADDR16_HI = 5
PRX_ADDR16_HA = 6
PRX_ADDR64 = 38
PRX_REL64 = 44
PRX_ADDR16_LO_DS = 57

CLASS_UNSUPPORTED, CLASS_IGNORE, CLASS_ABSOLUTE = 0, 1, 2
CLASS_TOC_BASE, CLASS_BRANCH24, CLASS_BRANCH14 = 3, 4, 5
CLASS_TOC_RELATIVE, CLASS_GOT_RELATIVE = 6, 7
CLASS_PC_RELATIVE, CLASS_PC_RELATIVE_REL64 = 8, 9


def die(msg):
    sys.stderr.write("prx_image: %s\n" % msg)
    sys.exit(1)


def u16(b, off):
    return struct.unpack_from(">H", b, off)[0]


def u32(b, off):
    return struct.unpack_from(">I", b, off)[0]


def u64(b, off):
    return struct.unpack_from(">Q", b, off)[0]


def s64(b, off):
    return struct.unpack_from(">q", b, off)[0]


def p16(b, off, v):
    struct.pack_into(">H", b, off, v & 0xFFFF)


def p32(b, off, v):
    struct.pack_into(">I", b, off, v & 0xFFFFFFFF)


def p64(b, off, v):
    struct.pack_into(">Q", b, off, v & 0xFFFFFFFFFFFFFFFF)


class Phdr(object):
    def __init__(self, data, off):
        self.off = off
        self.p_type = u32(data, off)
        self.p_flags = u32(data, off + 4)
        self.p_offset = u64(data, off + 8)
        self.p_vaddr = u64(data, off + 16)
        self.p_paddr = u64(data, off + 24)
        self.p_filesz = u64(data, off + 32)
        self.p_memsz = u64(data, off + 40)
        self.p_align = u64(data, off + 48)

    def write(self, data):
        p32(data, self.off, self.p_type)
        p32(data, self.off + 4, self.p_flags)
        p64(data, self.off + 8, self.p_offset)
        p64(data, self.off + 16, self.p_vaddr)
        p64(data, self.off + 24, self.p_paddr)
        p64(data, self.off + 32, self.p_filesz)
        p64(data, self.off + 40, self.p_memsz)
        p64(data, self.off + 48, self.p_align)


class Shdr(object):
    def __init__(self, data, off, name):
        self.name = name
        self.sh_type = u32(data, off + 4)
        self.sh_flags = u64(data, off + 8)
        self.sh_addr = u64(data, off + 16)
        self.sh_offset = u64(data, off + 24)
        self.sh_size = u64(data, off + 32)
        self.sh_link = u32(data, off + 40)
        self.sh_info = u32(data, off + 44)


class Sym(object):
    def __init__(self, name, shndx, value):
        self.name = name
        self.st_shndx = shndx
        self.st_value = value


class Rela(object):
    def __init__(self, target, r_offset, r_sym, r_type, r_addend):
        self.target = target
        self.r_offset = r_offset
        self.r_sym = r_sym
        self.r_type = r_type
        self.r_addend = r_addend


class Reloc(object):
    def __init__(self, offset, index_value, index_addr, typ, ptr):
        self.offset = offset
        self.index_value = index_value
        self.index_addr = index_addr
        self.type = typ
        self.ptr = ptr


def cstr(blob, off):
    end = blob.find(b"\x00", off)
    if end < 0:
        die("unterminated string table")
    return blob[off:end].decode("ascii", "replace")


def parse(data):
    if len(data) < 64 or data[:4] != b"\x7fELF":
        die("not an ELF")
    if data[4] != 2 or data[5] != 2:
        die("expected a big-endian ELF64")
    if u16(data, 18) != EM_PPC64:
        die("expected EM_PPC64")
    if u16(data, 16) != ET_EXEC:
        die("expected a linked executable (e_type 2)")
    phoff = u64(data, 32)
    shoff = u64(data, 40)
    phnum = u16(data, 56)
    shnum = u16(data, 60)
    shstrndx = u16(data, 62)
    if phnum == 0:
        die("no program headers")
    phdrs = [Phdr(data, phoff + i * 56) for i in range(phnum)]
    if shstrndx >= shnum:
        die("missing section name table")
    shdrs_raw = []
    names_off = shoff + shstrndx * 64
    name_off = u64(data, names_off + 24)
    name_size = u64(data, names_off + 32)
    name_blob = data[name_off:name_off + name_size]
    shdrs = []
    for i in range(shnum):
        off = shoff + i * 64
        shdrs_raw.append(off)
        shdrs.append(Shdr(data, off, cstr(name_blob, u32(data, off))))
    return phdrs, shdrs


def section(shdrs, name):
    found = [s for s in shdrs if s.name == name]
    if not found:
        return None
    return found[0]


def load_segments(phdrs):
    return [p for p in phdrs if p.p_type == PT_LOAD]


def contains(seg, addr):
    return seg.p_memsz > 0 and addr >= seg.p_vaddr and addr - seg.p_vaddr < seg.p_memsz


def load_index(loads, addr):
    for i, seg in enumerate(loads):
        if contains(seg, addr):
            return i
    return -1


def within_inclusive(seg, addr):
    return addr >= seg.p_vaddr and addr - seg.p_vaddr <= seg.p_memsz


def segment_of_addr(loads, addr):
    s = load_index(loads, addr)
    if s >= 0:
        return s
    for i, seg in enumerate(loads):
        if within_inclusive(seg, addr):
            return i
    return -1


def real_section(shndx):
    return shndx not in (SHN_ABS, SHN_UNDEF, SHN_COMMON) and shndx < 0xFF00


def symbols(data, shdrs):
    tabs = [s for s in shdrs if s.sh_type == SHT_SYMTAB]
    if not tabs:
        die("no symbol table; run this on the unstripped link output")
    tab = tabs[0]
    if tab.sh_link >= len(shdrs) or shdrs[tab.sh_link].sh_type != SHT_STRTAB:
        die("symbol table has no string table")
    strs = shdrs[tab.sh_link]
    blob = data[strs.sh_offset:strs.sh_offset + strs.sh_size]
    out = []
    if tab.sh_size % 24:
        die(".symtab size is not a multiple of 24")
    for i in range(tab.sh_size // 24):
        off = tab.sh_offset + i * 24
        out.append(Sym(cstr(blob, u32(data, off)), u16(data, off + 6), u64(data, off + 8)))
    return out


def symbol_named(syms, name):
    for sym in syms:
        if sym.name == name:
            return sym
    return None


def allocated_relas(data, shdrs):
    if any(s.sh_type == SHT_RELA and s.name in (".rela.dyn", ".rel.dyn") for s in shdrs):
        die("merged .rela.dyn is present; link with src/vsh/prx.ld so each relocation keeps its target section")
    out = []
    for sh in shdrs:
        if sh.sh_type != SHT_RELA:
            continue
        if sh.sh_info >= len(shdrs):
            continue
        if not (shdrs[sh.sh_info].sh_flags & SHF_ALLOC):
            continue
        if sh.sh_size % 24:
            die("%s size is not a multiple of 24" % sh.name)
        for j in range(sh.sh_size // 24):
            off = sh.sh_offset + j * 24
            info = u64(data, off + 8)
            out.append(Rela(sh.sh_info, u64(data, off), info >> 32, info & 0xFFFFFFFF, s64(data, off + 16)))
    return out


def classify(typ):
    table = {
        R_PPC64_NONE: (CLASS_IGNORE, 0),
        R_PPC64_ADDR32: (CLASS_ABSOLUTE, PRX_ADDR32),
        R_PPC64_ADDR16_LO: (CLASS_ABSOLUTE, PRX_ADDR16_LO),
        R_PPC64_ADDR16_HI: (CLASS_ABSOLUTE, PRX_ADDR16_HI),
        R_PPC64_ADDR16_HA: (CLASS_ABSOLUTE, PRX_ADDR16_HA),
        R_PPC64_ADDR64: (CLASS_ABSOLUTE, PRX_ADDR64),
        R_PPC64_UADDR64: (CLASS_ABSOLUTE, PRX_ADDR64),
        R_PPC64_ADDR16_LO_DS: (CLASS_ABSOLUTE, PRX_ADDR16_LO_DS),
        R_PPC64_TOC: (CLASS_TOC_BASE, PRX_ADDR64),
        R_PPC64_REL24: (CLASS_BRANCH24, 0),
        R_PPC64_REL14: (CLASS_BRANCH14, 0),
        R_PPC64_REL14_BRTAKEN: (CLASS_BRANCH14, 0),
        R_PPC64_REL14_BRNTAKEN: (CLASS_BRANCH14, 0),
        R_PPC64_TOC16: (CLASS_TOC_RELATIVE, 0),
        R_PPC64_TOC16_LO: (CLASS_TOC_RELATIVE, 0),
        R_PPC64_TOC16_HI: (CLASS_TOC_RELATIVE, 0),
        R_PPC64_TOC16_HA: (CLASS_TOC_RELATIVE, 0),
        R_PPC64_TOC16_DS: (CLASS_TOC_RELATIVE, 0),
        R_PPC64_TOC16_LO_DS: (CLASS_TOC_RELATIVE, 0),
        R_PPC64_GOT16: (CLASS_GOT_RELATIVE, 0),
        R_PPC64_GOT16_LO: (CLASS_GOT_RELATIVE, 0),
        R_PPC64_GOT16_HI: (CLASS_GOT_RELATIVE, 0),
        R_PPC64_GOT16_HA: (CLASS_GOT_RELATIVE, 0),
        R_PPC64_GOT16_DS: (CLASS_GOT_RELATIVE, 0),
        R_PPC64_GOT16_LO_DS: (CLASS_GOT_RELATIVE, 0),
        R_PPC64_REL64: (CLASS_PC_RELATIVE_REL64, 0),
        R_PPC64_REL32: (CLASS_PC_RELATIVE, 0),
        R_PPC64_REL16: (CLASS_PC_RELATIVE, 0),
        R_PPC64_REL16_LO: (CLASS_PC_RELATIVE, 0),
        R_PPC64_REL16_HI: (CLASS_PC_RELATIVE, 0),
        R_PPC64_REL16_HA: (CLASS_PC_RELATIVE, 0),
        R_PPC64_SECTOFF: (CLASS_IGNORE, 0),
        R_PPC64_SECTOFF_LO: (CLASS_IGNORE, 0),
        R_PPC64_SECTOFF_HI: (CLASS_IGNORE, 0),
        R_PPC64_SECTOFF_HA: (CLASS_IGNORE, 0),
    }
    return table.get(typ, (CLASS_UNSUPPORTED, 0))


def sign_extend(value, bits):
    value &= (1 << bits) - 1
    if value & (1 << (bits - 1)):
        value -= 1 << bits
    return value


def file_off_of(loads, addr):
    for seg in loads:
        if addr >= seg.p_vaddr and addr - seg.p_vaddr < seg.p_filesz:
            return seg.p_offset + (addr - seg.p_vaddr)
    return None


def branch_target(data, loads, site, is24):
    off = file_off_of(loads, site)
    if off is None or off + 4 > len(data):
        die("branch relocation at 0x%x is not in the file" % site)
    insn = u32(data, off)
    if insn & 2:
        die("absolute branch at 0x%x cannot be relocated" % site)
    disp = sign_extend(insn & 0x03FFFFFC, 26) if is24 else sign_extend(insn & 0xFFFC, 16)
    return site + disp


def symbol_segment(loads, shdrs, value, shndx):
    if real_section(shndx) and shndx < len(shdrs):
        sec = shdrs[shndx]
        if sec.sh_flags & SHF_ALLOC:
            s = segment_of_addr(loads, sec.sh_addr)
            if s >= 0:
                return s
    return segment_of_addr(loads, value)


def find_toc(syms, shdrs, loads):
    sym = symbol_named(syms, ".TOC.")
    if sym is None:
        die("module defines no .TOC. symbol")
    toc_addr = sym.st_value
    seg = -1
    if real_section(sym.st_shndx) and sym.st_shndx < len(shdrs):
        sec = shdrs[sym.st_shndx]
        if sec.sh_flags & SHF_ALLOC:
            seg = segment_of_addr(loads, sec.sh_addr)
    if seg < 0:
        got = section(shdrs, ".got")
        if got is not None:
            seg = segment_of_addr(loads, got.sh_addr)
    if seg < 0:
        seg = segment_of_addr(loads, toc_addr - 0x8000)
    if seg < 0 and len(loads) == 1:
        seg = 0
    if seg < 0:
        die("cannot tell which segment .TOC. belongs to")
    return toc_addr, seg


def convert(data, loads, shdrs, syms, relas, toc_addr, toc_seg):
    relocs = []
    unsupported = {}
    for ra in relas:
        kind, prx_type = classify(ra.r_type)
        if kind == CLASS_UNSUPPORTED:
            unsupported[ra.r_type] = unsupported.get(ra.r_type, 0) + 1
            continue
        index_addr = load_index(loads, ra.r_offset)
        if index_addr < 0:
            die("relocation at 0x%x is not in a PT_LOAD segment" % ra.r_offset)
        if ra.r_sym >= len(syms):
            die("relocation references a missing symbol")
        sym = syms[ra.r_sym]
        if sym.st_shndx == SHN_UNDEF and ra.r_sym != 0:
            die("unresolved symbol '%s'" % sym.name)
        if sym.st_shndx == SHN_COMMON:
            die("symbol '%s' is still COMMON" % sym.name)
        value = (sym.st_value + ra.r_addend) & 0xFFFFFFFFFFFFFFFF
        offset = ra.r_offset - loads[index_addr].p_vaddr
        if kind in (CLASS_IGNORE, CLASS_GOT_RELATIVE):
            continue
        if kind in (CLASS_BRANCH24, CLASS_BRANCH14):
            target = branch_target(data, loads, ra.r_offset, kind == CLASS_BRANCH24)
            s = load_index(loads, target)
            if s == index_addr:
                continue
            die("branch at 0x%x crosses segments" % ra.r_offset)
        if kind == CLASS_TOC_RELATIVE:
            s = symbol_segment(loads, shdrs, value, sym.st_shndx)
            if s == toc_seg:
                continue
            die("TOC-relative relocation at 0x%x targets another segment (%s). .rodata must sit with .got" % (ra.r_offset, sym.name))
        if kind in (CLASS_PC_RELATIVE, CLASS_PC_RELATIVE_REL64):
            s = symbol_segment(loads, shdrs, value, sym.st_shndx)
            if s == index_addr:
                continue
            if s < 0 or kind != CLASS_PC_RELATIVE_REL64:
                die("PC-relative relocation at 0x%x cannot cross segments" % ra.r_offset)
            relocs.append(Reloc(offset, s, index_addr, PRX_REL64, value - loads[s].p_vaddr))
            continue
        if kind == CLASS_TOC_BASE:
            value = (toc_addr + ra.r_addend) & 0xFFFFFFFFFFFFFFFF
            relocs.append(Reloc(offset, toc_seg, index_addr, prx_type, value - loads[toc_seg].p_vaddr))
            continue
        if kind == CLASS_ABSOLUTE:
            if sym.name == ".TOC.":
                s = toc_seg
            else:
                s = symbol_segment(loads, shdrs, value, sym.st_shndx)
            if s >= 0:
                relocs.append(Reloc(offset, s, index_addr, prx_type, value - loads[s].p_vaddr))
            else:
                relocs.append(Reloc(offset, INDEX_ABSOLUTE, index_addr, prx_type, value))
            limit = (loads[index_addr].p_memsz + 0xFF) & ~0xFF
            if offset >= limit:
                die("relocation offset 0x%x is outside segment %d" % (offset, index_addr))
    if unsupported:
        kinds = ", ".join("%d x%d" % (k, unsupported[k]) for k in sorted(unsupported))
        die("relocation types the loader does not accept: %s" % kinds)
    return relocs


def reloc_at(relocs, seg, offset, typ):
    hits = [r for r in relocs if r.index_addr == seg and r.offset == offset and r.type == typ]
    return hits


def process_opd(data, loads, shdrs, relocs, toc_addr, toc_seg):
    opd = section(shdrs, ".opd")
    if opd is None or opd.sh_size == 0:
        die("no .opd section")
    if opd.sh_size % OPD_ENTRY_SIZE:
        die(".opd is not a multiple of 24-byte descriptors")
    added = []
    count = 0
    for i in range(0, opd.sh_size, OPD_ENTRY_SIZE):
        va = opd.sh_addr + i
        seg = load_index(loads, va)
        if seg < 0:
            die(".opd entry is outside every PT_LOAD")
        off = va - loads[seg].p_vaddr
        rc = reloc_at(relocs, seg, off, PRX_ADDR64)
        rt = reloc_at(relocs, seg, off + 8, PRX_ADDR64)
        if len(rc) != 1 or len(rt) != 1:
            die("function descriptor at 0x%x has no relocated code and TOC" % va)
        if rt[0].index_value != toc_seg or rt[0].ptr != (toc_addr - loads[toc_seg].p_vaddr) & 0xFFFFFFFFFFFFFFFF:
            die("function descriptor at 0x%x does not use the module TOC" % va)
        file_off = opd.sh_offset + i
        if u64(data, file_off + OPD_COMPACT_OFF) != 0:
            die("descriptor at 0x%x already has a packed third word; do not run sprxlinker first" % va)
        code = u64(data, file_off)
        if code > 0xFFFFFFFF or toc_addr > 0xFFFFFFFF:
            die("descriptor at 0x%x does not fit in 32 bits" % va)
        p32(data, file_off + OPD_COMPACT_OFF, code)
        p32(data, file_off + OPD_COMPACT_OFF + 4, toc_addr)
        added.append(Reloc(off + OPD_COMPACT_OFF, rc[0].index_value, seg, PRX_ADDR32, rc[0].ptr))
        added.append(Reloc(off + OPD_COMPACT_OFF + 4, rt[0].index_value, seg, PRX_ADDR32, rt[0].ptr))
        count += 1
    relocs.extend(added)
    return count


def fixup_imports(data, shdrs):
    stub = section(shdrs, ".lib.stub")
    if stub is None or stub.sh_size == 0:
        return 0
    fnid = section(shdrs, ".rodata.sceFNID")
    if fnid is None:
        die(".lib.stub is present but .rodata.sceFNID is missing")
    fnid_end = fnid.sh_addr + fnid.sh_size
    off = stub.sh_offset
    limit = stub.sh_offset + stub.sh_size
    recs = []
    while off + 28 <= limit:
        size = data[off]
        step = size if size else IMPORT_RECORD_SIZE
        if off + step > limit:
            die(".lib.stub record runs past the section")
        recs.append(off)
        off += step
    if off != limit:
        die(".lib.stub size is not a whole number of import records")
    patched = 0
    for i, rec in enumerate(recs):
        nids = u32(data, rec + 0x14)
        end = fnid_end
        for j, other in enumerate(recs):
            if i == j:
                continue
            other_nids = u32(data, other + 0x14)
            if nids <= other_nids < end:
                end = other_nids
        if end < nids or (end - nids) % 4:
            die("import record points outside .rodata.sceFNID")
        count = (end - nids) // 4
        if u16(data, rec + 6) != count:
            p16(data, rec + 6, count)
            patched += 1
    return patched


def resolved(reloc, loads):
    if reloc.index_value == INDEX_ABSOLUTE:
        return reloc.ptr
    return loads[reloc.index_value].p_vaddr + reloc.ptr


def reloc_value(relocs, loads, va):
    seg = load_index(loads, va)
    if seg < 0:
        die("address 0x%x is outside every PT_LOAD" % va)
    hits = reloc_at(relocs, seg, va - loads[seg].p_vaddr, PRX_ADDR32)
    if len(hits) != 1:
        die("address 0x%x needs one ADDR32 relocation, found %d" % (va, len(hits)))
    return resolved(hits[0], loads)


def require_in(shdrs, loads, name, index, what):
    sh = section(shdrs, name)
    if sh is None or sh.sh_size == 0:
        die("missing %s" % name)
    if load_index(loads, sh.sh_addr) != index:
        die("%s is not in the %s segment" % (name, what))
    return sh


def check_image(data, loads, shdrs, syms, relocs, info):
    if len(loads) != 2:
        die("expected two PT_LOAD segments, found %d" % len(loads))
    text, data_seg = loads
    if text.p_flags & PF_W or not (text.p_flags & PF_X and text.p_flags & PF_R and text.p_flags & PF_SPU_R):
        die("text segment flags are 0x%x, want 0x00400005 without write" % text.p_flags)
    if data_seg.p_flags & PF_X or not (data_seg.p_flags & PF_W and data_seg.p_flags & PF_R and data_seg.p_flags & PF_SPU_R and data_seg.p_flags & PF_SPU_W):
        die("data segment flags are 0x%x, want 0x00600006 without execute" % data_seg.p_flags)
    require_in(shdrs, loads, ".text", 0, "text")
    require_in(shdrs, loads, ".rodata.sceModuleInfo", 0, "text")
    require_in(shdrs, loads, ".lib.ent", 0, "text")
    require_in(shdrs, loads, ".rodata.sceExportNID", 0, "text")
    require_in(shdrs, loads, ".rodata.sceExportAddr", 0, "text")
    require_in(shdrs, loads, ".opd", 1, "data")
    require_in(shdrs, loads, ".got", 1, "data")
    ro = section(shdrs, ".rodata")
    if ro is not None and ro.sh_size and load_index(loads, ro.sh_addr) != 1:
        die(".rodata is not in the data segment")
    slots = section(shdrs, ".data.sceFStub")
    if slots is not None and slots.sh_size and load_index(loads, slots.sh_addr) != 1:
        die(".data.sceFStub is not in the data segment")
    toc = symbol_named(syms, ".TOC.")
    if toc is None or reloc_value(relocs, loads, info.sh_addr + 0x20) != toc.st_value:
        die("sceModuleInfo TOC is not relocated to .TOC.")
    param = require_in(shdrs, loads, ".sys_proc_prx_param", 0, "text")
    if data[param.sh_offset:param.sh_offset + 8] != b"\x00\x00\x00\x28\x1b\x43\x4c\xec":
        die(".sys_proc_prx_param magic is wrong")
    names = ("__ml_ent_start", "__ml_ent_end", "__ml_stub_start", "__ml_stub_end")
    for i, name in enumerate(names):
        sym = symbol_named(syms, name)
        if sym is None:
            die("missing symbol %s" % name)
        info_word = u32(data, info.sh_offset + 0x24 + i * 4)
        param_word = u32(data, param.sh_offset + 0x10 + i * 4)
        info_rel = reloc_value(relocs, loads, info.sh_addr + 0x24 + i * 4)
        param_rel = reloc_value(relocs, loads, param.sh_addr + 0x10 + i * 4)
        if info_word != param_word or info_rel != sym.st_value or param_rel != sym.st_value:
            die("%s does not match in sceModuleInfo and .sys_proc_prx_param" % name)
    ent = section(shdrs, ".lib.ent")
    rec = data[ent.sh_offset + 4:ent.sh_offset + 32]
    if rec[0] != 0x1C or u16(rec, 4) != 0x8000 or u16(rec, 6) != 2 or u16(rec, 8) != 0:
        die(".lib.ent is not one management record (attribute 0x8000, two functions)")
    nids = section(shdrs, ".rodata.sceExportNID")
    if nids.sh_size != 8 or data[nids.sh_offset:nids.sh_offset + 8] != b"\xbc\x9a\x00\x86\xab\x77\x98\x74":
        die("export NIDs are not module_start and module_stop")
    addrs = section(shdrs, ".rodata.sceExportAddr")
    if addrs.sh_size != 8:
        die("export address table must hold module_start and module_stop")
    for i, name in enumerate(("module_start", "module_stop")):
        sym = symbol_named(syms, name)
        if sym is None:
            die("missing %s" % name)
        if reloc_value(relocs, loads, addrs.sh_addr + i * 4) != sym.st_value + 16:
            die("%s export does not point at its function descriptor" % name)
    ent_addr = ent.sh_addr + 4
    if reloc_value(relocs, loads, ent_addr + 0x14) != nids.sh_addr:
        die("export record does not point at the NID table")
    if reloc_value(relocs, loads, ent_addr + 0x18) != addrs.sh_addr:
        die("export record does not point at the address table")
    top = section(shdrs, ".lib.stub.top")
    btm = section(shdrs, ".lib.stub.btm")
    stub = section(shdrs, ".lib.stub")
    start = symbol_named(syms, "__ml_stub_start").st_value
    end = symbol_named(syms, "__ml_stub_end").st_value
    if top is None or btm is None or start != top.sh_addr + top.sh_size or end != btm.sh_addr:
        die("import range markers do not match .lib.stub.top/.lib.stub.btm")
    if stub is not None and stub.sh_size:
        if start != stub.sh_addr or end != stub.sh_addr + stub.sh_size:
            die("import records are not contiguous with the stub range")
    elif start != end:
        die("empty import range has a gap, so the loader would walk padding")


def reloc_bytes(relocs):
    relocs.sort(key=lambda r: (r.index_addr, r.offset, r.type, r.ptr))
    out = bytearray(len(relocs) * PRX_RELOC_SIZE)
    for i, r in enumerate(relocs):
        off = i * PRX_RELOC_SIZE
        p64(out, off, r.offset)
        p16(out, off + 8, 0)
        out[off + 10] = r.index_value & 0xFF
        out[off + 11] = r.index_addr & 0xFF
        p32(out, off + 12, r.type)
        p64(out, off + 16, r.ptr)
    return out


def build(path, dest):
    data = bytearray(open(path, "rb").read())
    phdrs, shdrs = parse(data)
    loads = load_segments(phdrs)
    if phdrs[0].p_type != PT_LOAD:
        die("the first program header is not PT_LOAD")
    syms = symbols(data, shdrs)
    relas = allocated_relas(data, shdrs)
    toc_addr, toc_seg = find_toc(syms, shdrs, loads)
    relocs = convert(data, loads, shdrs, syms, relas, toc_addr, toc_seg)
    opds = process_opd(data, loads, shdrs, relocs, toc_addr, toc_seg)
    imports = fixup_imports(data, shdrs)
    info = section(shdrs, ".rodata.sceModuleInfo")
    if len(loads) != 2:
        die("expected two PT_LOAD segments, found %d" % len(loads))
    if info is None or info.sh_size != MODULE_INFO_SIZE:
        die("sceModuleInfo must be the 52-byte .rodata.sceModuleInfo section")
    if not contains(loads[0], info.sh_addr):
        die("sceModuleInfo is not inside the first PT_LOAD")
    p_paddr = loads[0].p_offset + (info.sh_addr - loads[0].p_vaddr)
    if p_paddr != info.sh_offset or p_paddr == 0:
        die("sceModuleInfo file offset cannot be stored in PHDR[0].p_paddr")
    # Set the flags the loader checks. ld's FLAGS() can pick up a writable
    # import record and mark the text segment writable; the records are only read.
    loads[0].p_flags = PF_SPU_R | PF_R | PF_X
    loads[1].p_flags = PF_SPU_R | PF_SPU_W | PF_R | PF_W
    for i, seg in enumerate(loads):
        seg.p_paddr = p_paddr if i == 0 else 0
        seg.write(data)
    check_image(data, loads, shdrs, syms, relocs, info)
    blob = reloc_bytes(relocs)
    rela = [p for p in phdrs if p.p_type == PT_SCE_PPURELA]
    if len(rela) != 1:
        die("link with src/vsh/prx.ld so the 0x700000A4 header already exists")
    reloc_off = (len(data) + 15) & ~15
    rela[0].p_offset = reloc_off
    rela[0].p_vaddr = 0
    rela[0].p_paddr = 0
    rela[0].p_filesz = len(blob)
    rela[0].p_memsz = len(blob)
    rela[0].p_flags = 0
    rela[0].p_align = 4
    rela[0].write(data)
    data[7] = ELFOSABI_LV2
    p16(data, 16, ET_SCE_PPURELEXEC)
    p64(data, 24, 0)
    out = data + bytearray(reloc_off - len(data)) + blob
    open(dest, "wb").write(out)
    sys.stderr.write("prx_image: %d relocations, %d descriptors, %d import counts, module info at 0x%x\n" % (
        len(relocs), opds, imports, p_paddr))


def main(argv):
    if len(argv) != 3:
        die("usage: prx_image.py <input.elf> <output.elf>")
    if argv[1] == argv[2]:
        die("input and output must be different files")
    build(argv[1], argv[2])


if __name__ == "__main__":
    main(sys.argv)
