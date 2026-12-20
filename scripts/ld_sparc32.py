#!/usr/bin/env python3
"""Minimal static ELF32 big-endian SPARC (EM_SPARC) linker for krnl."""
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

import struct
import sys

EM_SPARC = 2
ET_EXEC = 2
PT_LOAD = 1
SHT_PROGBITS = 1
SHT_SYMTAB = 2
SHT_RELA = 4
SHT_NOBITS = 8
SHF_WRITE = 1
SHF_ALLOC = 2
SHF_EXECINSTR = 4
SHF_TLS = 0x400
STB_LOCAL = 0
STB_GLOBAL = 1
STB_WEAK = 2
SHN_UNDEF = 0
SHN_ABS = 0xFFF1
SHN_COMMON = 0xFFF2

def align_up(v, a):
    if a <= 1:
        return v
    return (v + a - 1) & ~(a - 1)

def get_cstr(buf, off):
    end = buf.find(b"\x00", off)
    return buf[off:end].decode("latin1") if end != -1 else buf[off:].decode("latin1")

class Section:
    __slots__ = ("obj_id", "idx", "name", "sh_type", "flags", "align", "size", "data", "relas", "vaddr", "alive")
    def __init__(self, obj_id, idx, name, sh_type, flags, align, size, data):
        self.obj_id = obj_id
        self.idx = idx
        self.name = name
        self.sh_type = sh_type
        self.flags = flags
        self.align = max(align, 1)
        self.size = size
        self.data = bytearray(data) if sh_type != SHT_NOBITS else None
        self.relas = []
        self.vaddr = 0
        self.alive = False

class ObjFile:
    def __init__(self, obj_id, name, blob):
        self.obj_id = obj_id
        self.name = name
        if blob[:4] != b"\x7fELF" or blob[4] != 1 or blob[5] != 2:
            raise ValueError(f"{name}: not big-endian ELF32")
        e_machine, = struct.unpack_from(">H", blob, 18)
        if e_machine != EM_SPARC:
            raise ValueError(f"{name}: expected EM_SPARC (2), got {e_machine}")
        e_shoff, = struct.unpack_from(">I", blob, 32)
        e_shentsize, e_shnum, e_shstrndx = struct.unpack_from(">HHH", blob, 46)
        sh_hdrs = []
        for i in range(e_shnum):
            off = e_shoff + i * e_shentsize
            sh_hdrs.append(struct.unpack_from(">IIIIIIIIII", blob, off))
        shstr_off = sh_hdrs[e_shstrndx][4]
        shstr_sz = sh_hdrs[e_shstrndx][5]
        shstr = blob[shstr_off:shstr_off + shstr_sz]

        self.sections = []
        self.syms = []
        symtab_hdr = None
        for i, h in enumerate(sh_hdrs):
            sh_name, sh_type, sh_flags, sh_addr, sh_off, sh_size, sh_link, sh_info, sh_align, sh_entsz = h
            sname = get_cstr(shstr, sh_name)
            data = blob[sh_off:sh_off + sh_size] if sh_type != SHT_NOBITS else b""
            sec = Section(obj_id, i, sname, sh_type, sh_flags, sh_align, sh_size, data)
            self.sections.append(sec)
            if sh_type == SHT_SYMTAB:
                symtab_hdr = (sh_off, sh_size, sh_link)

        if symtab_hdr:
            s_off, s_sz, str_idx = symtab_hdr
            str_off, str_sz = sh_hdrs[str_idx][4], sh_hdrs[str_idx][5]
            strtab = blob[str_off:str_off + str_sz]
            for off in range(s_off, s_off + s_sz, 16):
                st_name, st_val, st_size, st_info, st_other, st_shndx = struct.unpack_from(">IIIBBH", blob, off)
                self.syms.append((get_cstr(strtab, st_name), st_val, st_size, st_info >> 4, st_info & 0xF, st_shndx))

        for i, h in enumerate(sh_hdrs):
            sh_name, sh_type, sh_flags, sh_addr, sh_off, sh_size, sh_link, sh_info, sh_align, sh_entsz = h
            if sh_type == SHT_RELA and sh_info < len(self.sections):
                target = self.sections[sh_info]
                for off in range(sh_off, sh_off + sh_size, 12):
                    r_off, r_info, r_addend = struct.unpack_from(">IIi", blob, off)
                    target.relas.append((r_off, r_info >> 8, r_info & 0xFF, r_addend))

def parse_archive(path):
    with open(path, "rb") as f:
        blob = f.read()
    if blob[:8] != b"!<arch>\n":
        raise ValueError(f"{path}: not an archive")
    pos = 8
    longnames = b""
    members = []
    while pos + 60 <= len(blob):
        hdr = blob[pos:pos + 60]
        pos += 60
        mname = hdr[:16].decode("latin1").strip()
        msize = int(hdr[48:58].decode("latin1").strip())
        mdata = blob[pos:pos + msize]
        pos += msize + (msize & 1)
        if mname in ("/", "/SYM64/"):
            continue
        if mname == "//":
            longnames = mdata
            continue
        if mname.startswith("/") and mname[1:].isdigit():
            off = int(mname[1:])
            end = longnames.find(b"/\n", off)
            if end == -1:
                end = longnames.find(b"\n", off)
            mname = longnames[off:end].decode("latin1")
        elif mname.endswith("/"):
            mname = mname[:-1]
        if mdata[:4] == b"\x7fELF":
            members.append((f"{path}({mname})", mdata))
    return members

def main():
    args = sys.argv[1:]
    script = ""
    out_path = ""
    inputs = []
    gc_sections = False
    i = 0
    while i < len(args):
        a = args[i]
        if a == "-T":
            script = args[i + 1]; i += 2
        elif a == "-o":
            out_path = args[i + 1]; i += 2
        elif a in ("-z", "-e", "-m"):
            i += 2
        elif a == "--gc-sections":
            gc_sections = True; i += 1
        elif a.startswith("-"):
            i += 1
        else:
            inputs.append(a); i += 1

    is_kernel = "sun4m" in script or "linker.ld" in script

    objs = []
    archives = []
    for p in inputs:
        if p.endswith(".a"):
            archives.append(parse_archive(p))
        else:
            with open(p, "rb") as f:
                objs.append(ObjFile(len(objs), p, f.read()))

    # Pull in archive members needed to satisfy undefined global symbols.
    defined = {}
    def register_obj(o):
        for sname, sval, ssz, bind, stype, shndx in o.syms:
            if bind in (STB_GLOBAL, STB_WEAK) and shndx != SHN_UNDEF and sname:
                if sname not in defined or bind == STB_GLOBAL:
                    defined[sname] = (o, sval, ssz, bind, shndx)

    for o in objs:
        register_obj(o)

    # Pre-index archive members by defined global/weak symbols.
    arch_used = [set() for _ in archives]
    arch_index = []
    for ai, members in enumerate(archives):
        idx_map = {}
        parsed = []
        for mi, (mname, mdata) in enumerate(members):
            mo = ObjFile(-1, mname, mdata)
            parsed.append(mo)
            for sname, sval, ssz, bind, stype, shndx in mo.syms:
                if bind in (STB_GLOBAL, STB_WEAK) and shndx != SHN_UNDEF and sname:
                    if sname not in idx_map:
                        idx_map[sname] = mi
        arch_index.append((parsed, idx_map))

    # Built-in linker symbols
    linker_syms = {
        "_kernel_start", "_bss_start", "_bss_end", "_stack_bottom", "_stack_top",
        "_trap_stack_bottom", "_trap_stack_top", "_kernel_end",
        "__init_array_start", "__init_array_end", "__fini_array_start", "__fini_array_end",
        "__tdata_start", "__tdata_end", "__tbss_end", "__user_image_end",
    }

    changed = True
    while changed:
        changed = False
        undefs = set()
        for o in objs:
            for sname, sval, ssz, bind, stype, shndx in o.syms:
                if shndx == SHN_UNDEF and bind != STB_LOCAL and sname and sname not in defined and sname not in linker_syms:
                    undefs.add(sname)
        for ai, (parsed, idx_map) in enumerate(arch_index):
            for u in list(undefs):
                if u in defined:
                    continue
                mi = idx_map.get(u)
                if mi is not None and mi not in arch_used[ai]:
                    arch_used[ai].add(mi)
                    mo = parsed[mi]
                    mo.obj_id = len(objs)
                    for s in mo.sections:
                        s.obj_id = mo.obj_id
                    objs.append(mo)
                    register_obj(mo)
                    changed = True

    # Handle SHN_COMMON symbols by creating synthetic BSS sections.
    for o in objs:
        for si, (sname, sval, ssz, bind, stype, shndx) in enumerate(o.syms):
            if shndx == SHN_COMMON and sname:
                if sname in defined and defined[sname][4] != SHN_COMMON:
                    continue
                sec = Section(o.obj_id, len(o.sections), f".bss.common.{sname}", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, max(sval, 4), ssz, b"")
                o.sections.append(sec)
                o.syms[si] = (sname, 0, ssz, bind, stype, sec.idx)
                defined[sname] = (o, 0, ssz, bind, sec.idx)

    # GC sections if requested.
    if gc_sections:
        roots = []
        for o in objs:
            for s in o.sections:
                if s.name in (".text.boot", ".text.traptable", ".text.user_entry") or \
                   s.name.startswith(".init_array") or s.name.startswith(".fini_array") or \
                   s.name.startswith(".ctors") or s.name.startswith(".dtors"):
                    roots.append(s)
        if "_start" in defined:
            o, _, _, _, shndx = defined["_start"]
            if shndx < len(o.sections):
                roots.append(o.sections[shndx])
        work = list(roots)
        for s in work:
            s.alive = True
        while work:
            cur = work.pop()
            co = objs[cur.obj_id]
            for _, sym_idx, _, _ in cur.relas:
                sname, sval, ssz, bind, stype, shndx = co.syms[sym_idx]
                if bind != STB_LOCAL and sname in defined:
                    to, _, _, _, tsh = defined[sname]
                    if tsh < len(to.sections) and not to.sections[tsh].alive:
                        to.sections[tsh].alive = True
                        work.append(to.sections[tsh])
                elif shndx != SHN_UNDEF and shndx < len(co.sections):
                    ts = co.sections[shndx]
                    if not ts.alive:
                        ts.alive = True
                        work.append(ts)
    else:
        for o in objs:
            for s in o.sections:
                if s.flags & SHF_ALLOC:
                    s.alive = True

    # Collect live ALLOC sections into output buckets.
    buckets = {
        "boot": [], "traptable": [], "text": [],
        "rodata": [], "init_array": [], "fini_array": [],
        "data": [], "tdata": [], "tbss": [], "bss": [],
    }
    for o in objs:
        for s in o.sections:
            if not s.alive or not (s.flags & SHF_ALLOC):
                continue
            n = s.name
            if n in (".text.boot", ".text.user_entry"):
                buckets["boot"].append(s)
            elif n == ".text.traptable":
                buckets["traptable"].append(s)
            elif n.startswith(".init_array") or n.startswith(".ctors"):
                buckets["init_array"].append(s)
            elif n.startswith(".fini_array") or n.startswith(".dtors"):
                buckets["fini_array"].append(s)
            elif (s.flags & SHF_TLS) and s.sh_type != SHT_NOBITS:
                buckets["tdata"].append(s)
            elif (s.flags & SHF_TLS) and s.sh_type == SHT_NOBITS:
                buckets["tbss"].append(s)
            elif s.sh_type == SHT_NOBITS:
                buckets["bss"].append(s)
            elif s.flags & SHF_EXECINSTR:
                buckets["text"].append(s)
            elif s.flags & SHF_WRITE:
                buckets["data"].append(s)
            else:
                buckets["rodata"].append(s)

    buckets["init_array"].sort(key=lambda s: s.name)
    buckets["fini_array"].sort(key=lambda s: s.name)

    sym_vals = {}
    base_va = 0x00004000 if is_kernel else 0x10000000
    cur = base_va
    if is_kernel:
        sym_vals["_kernel_start"] = cur

    def place(sec_list, min_align=1):
        nonlocal cur
        cur = align_up(cur, min_align)
        start = cur
        for s in sec_list:
            cur = align_up(cur, s.align)
            s.vaddr = cur
            cur += s.size
        return start, cur

    text_start = cur
    place(buckets["boot"], 4)
    if is_kernel and buckets["traptable"]:
        place(buckets["traptable"], 4096)
    place(buckets["text"], 4)
    text_end = cur

    cur = align_up(cur, 4096)
    ro_start = cur
    place(buckets["rodata"], 4)
    sym_vals["__init_array_start"], sym_vals["__init_array_end"] = place(buckets["init_array"], 4)
    sym_vals["__fini_array_start"], sym_vals["__fini_array_end"] = place(buckets["fini_array"], 4)
    ro_end = cur

    cur = align_up(cur, 4096)
    rw_start = cur
    place(buckets["data"], 4)
    sym_vals["__tdata_start"], sym_vals["__tdata_end"] = place(buckets["tdata"], 64)
    _, sym_vals["__tbss_end"] = place(buckets["tbss"], 1)
    rw_file_end = sym_vals["__tdata_end"]

    cur = align_up(cur, 4096)
    sym_vals["_bss_start"], sym_vals["_bss_end"] = place(buckets["bss"], 4)
    if is_kernel:
        cur = align_up(cur, 16)
        sym_vals["_bss_end"] = cur
        sym_vals["_stack_bottom"] = cur
        cur += 32768
        sym_vals["_stack_top"] = cur
        sym_vals["_trap_stack_bottom"] = cur
        cur += 32768
        sym_vals["_trap_stack_top"] = cur
        cur = align_up(cur, 4096)
        sym_vals["_kernel_end"] = cur
    else:
        sym_vals["__user_image_end"] = cur
    rw_mem_end = cur

    # Compute final symbol values.
    global_addr = dict(sym_vals)
    for sname, (o, sval, ssz, bind, shndx) in defined.items():
        if shndx == SHN_ABS:
            global_addr[sname] = sval
        elif shndx < len(o.sections):
            global_addr[sname] = o.sections[shndx].vaddr + sval

    tls_total = align_up(sym_vals["__tbss_end"] - sym_vals["__tdata_start"], 64)
    tdata_start = sym_vals["__tdata_start"]

    # Apply relocations.
    for o in objs:
        for s in o.sections:
            if not s.alive or s.data is None or not s.relas:
                continue
            for r_off, sym_idx, r_type, r_addend in s.relas:
                if r_type == 0:
                    continue
                sname, sval, ssz, bind, stype, shndx = o.syms[sym_idx]
                if bind != STB_LOCAL and sname in global_addr:
                    S = global_addr[sname]
                elif shndx == SHN_UNDEF:
                    if bind == STB_WEAK:
                        S = 0
                    else:
                        raise RuntimeError(f"undefined symbol '{sname}' referenced by {o.name}:{s.name}")
                elif shndx == SHN_ABS:
                    S = sval
                else:
                    S = o.sections[shndx].vaddr + sval
                P = s.vaddr + r_off
                A = r_addend

                if r_type in (3, 23):  # R_SPARC_32, R_SPARC_UA32
                    struct.pack_into(">I", s.data, r_off, (S + A) & 0xFFFFFFFF)
                elif r_type == 7:  # R_SPARC_WDISP30
                    w, = struct.unpack_from(">I", s.data, r_off)
                    disp = ((S + A - P) >> 2) & 0x3FFFFFFF
                    struct.pack_into(">I", s.data, r_off, (w & 0xC0000000) | disp)
                elif r_type == 8:  # R_SPARC_WDISP22
                    w, = struct.unpack_from(">I", s.data, r_off)
                    disp = ((S + A - P) >> 2) & 0x003FFFFF
                    struct.pack_into(">I", s.data, r_off, (w & 0xFFC00000) | disp)
                elif r_type == 9:  # R_SPARC_HI22
                    w, = struct.unpack_from(">I", s.data, r_off)
                    struct.pack_into(">I", s.data, r_off, (w & 0xFFC00000) | (((S + A) >> 10) & 0x003FFFFF))
                elif r_type == 10:  # R_SPARC_22
                    w, = struct.unpack_from(">I", s.data, r_off)
                    struct.pack_into(">I", s.data, r_off, (w & 0xFFC00000) | ((S + A) & 0x003FFFFF))
                elif r_type == 11:  # R_SPARC_13
                    w, = struct.unpack_from(">I", s.data, r_off)
                    struct.pack_into(">I", s.data, r_off, (w & 0xFFFFE000) | ((S + A) & 0x00001FFF))
                elif r_type == 12:  # R_SPARC_LO10
                    w, = struct.unpack_from(">I", s.data, r_off)
                    struct.pack_into(">I", s.data, r_off, (w & 0xFFFFFC00) | ((S + A) & 0x000003FF))
                elif r_type == 16:  # R_SPARC_PC10
                    w, = struct.unpack_from(">I", s.data, r_off)
                    struct.pack_into(">I", s.data, r_off, (w & 0xFFFFFC00) | ((S + A - P) & 0x000003FF))
                elif r_type == 17:  # R_SPARC_PC22
                    w, = struct.unpack_from(">I", s.data, r_off)
                    struct.pack_into(">I", s.data, r_off, (w & 0xFFC00000) | (((S + A - P) >> 10) & 0x003FFFFF))
                elif r_type == 72:  # R_SPARC_TLS_LE_HIX22
                    tpoff = (S + A - tdata_start) - tls_total
                    w, = struct.unpack_from(">I", s.data, r_off)
                    struct.pack_into(">I", s.data, r_off, (w & 0xFFC00000) | (((~tpoff) >> 10) & 0x003FFFFF))
                elif r_type == 73:  # R_SPARC_TLS_LE_LOX10
                    tpoff = (S + A - tdata_start) - tls_total
                    w, = struct.unpack_from(">I", s.data, r_off)
                    struct.pack_into(">I", s.data, r_off, (w & 0xFFFFE000) | ((tpoff & 0x3FF) | 0x1C00))
                else:
                    raise RuntimeError(f"unsupported SPARC32 reloc type {r_type} in {o.name}:{s.name}")

    entry = global_addr.get("_start", base_va)

    # Emit ELF32 big-endian executable.
    if is_kernel:
        # Single RWX PT_LOAD segment at 0x00004000 (p_paddr = 0xF0004000 for QEMU sun4m).
        hdr_size = 4096
        file_sz = rw_file_end - base_va
        mem_sz = rw_mem_end - base_va
        img = bytearray(hdr_size + file_sz)
        for bname in ("boot", "traptable", "text", "rodata", "init_array", "fini_array", "data", "tdata"):
            for s in buckets[bname]:
                if s.data:
                    foff = hdr_size + (s.vaddr - base_va)
                    img[foff:foff + len(s.data)] = s.data
        ehdr = struct.pack(">4sBBBBB7sHHIIIIIHHHHHH",
                           b"\x7fELF", 1, 2, 1, 0, 0, b"\x00" * 7,
                           ET_EXEC, EM_SPARC, 1, entry, 52, 0, 0, 52, 32, 1, 0, 0, 0)
        paddr = (base_va + 0xF0000000) & 0xFFFFFFFF
        phdr = struct.pack(">IIIIIIII", PT_LOAD, hdr_size, base_va, paddr, file_sz, mem_sz, 7, 4096)
        img[0:52] = ehdr
        img[52:84] = phdr
    else:
        # Three PT_LOAD segments: RX (.text), R (.rodata), RW (.data/.tdata/.tbss/.bss).
        segs = [
            (text_start, text_end - text_start, text_end - text_start, 5, ("boot", "text")),
            (ro_start, ro_end - ro_start, ro_end - ro_start, 4, ("rodata", "init_array", "fini_array")),
            (rw_start, rw_file_end - rw_start, rw_mem_end - rw_start, 6, ("data", "tdata")),
        ]
        segs = [sg for sg in segs if sg[2] > 0]
        ph_off = 52
        foff = 4096
        phdrs = bytearray()
        body = bytearray()
        for va, fsz, msz, fl, bnames in segs:
            seg_off = foff + (va & 0xFFF)
            if seg_off > foff:
                body.extend(b"\x00" * (seg_off - foff))
                foff = seg_off
            seg_data = bytearray(fsz)
            for bn in bnames:
                for s in buckets[bn]:
                    if s.data:
                        rel = s.vaddr - va
                        seg_data[rel:rel + len(s.data)] = s.data
            body.extend(seg_data)
            phdrs.extend(struct.pack(">IIIIIIII", PT_LOAD, foff, va, va, fsz, msz, fl, 4096))
            foff += fsz
            pad = align_up(foff, 4096) - foff
            if pad:
                body.extend(b"\x00" * pad)
                foff += pad
        img = bytearray(4096) + body
        ehdr = struct.pack(">4sBBBBB7sHHIIIIIHHHHHH",
                           b"\x7fELF", 1, 2, 1, 0, 0, b"\x00" * 7,
                           ET_EXEC, EM_SPARC, 1, entry, ph_off, 0, 0, 52, 32, len(segs), 0, 0, 0)
        img[0:52] = ehdr
        img[52:52 + len(phdrs)] = phdrs

    with open(out_path, "wb") as f:
        f.write(img)

if __name__ == "__main__":
    main()
