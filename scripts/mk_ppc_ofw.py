#!/usr/bin/env python3
"""Convert a QEMU mac99 32-bit big-endian PPC krnl.elf into an Apple Open Firmware 3
netbootable ELF (p_paddr = p_vaddr = 0x01000000 + IEEE 1275 PowerPC PT_NOTE with
load-base = 0x02000000 so a >8 MiB TFTP image does not collide with 0x01000000)."""

import struct
import sys


def main():
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} <in.elf> <out.elf>")
    src_path, dst_path = sys.argv[1], sys.argv[2]
    data = open(src_path, "rb").read()

    # Parse ELF32 big-endian header
    if data[:6] != b"\x7fELF\x01\x02":
        raise SystemExit("not a 32-bit big-endian ELF")
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags,
     e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx) = struct.unpack_from(">HHIIIIIHHHHHH", data, 16)
    if e_machine != 20:  # EM_PPC
        raise SystemExit(f"unexpected e_machine={e_machine}")

    # Extract PT_LOAD segment(s)
    loads = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = struct.unpack_from(">IIIIIIII", data, off)
        if p_type == 1:  # PT_LOAD
            loads.append((p_offset, p_vaddr, p_filesz, p_memsz, p_flags, p_align))
    if len(loads) != 1:
        raise SystemExit(f"expected 1 PT_LOAD, found {len(loads)}")

    p_offset, p_vaddr, p_filesz, p_memsz, p_flags, p_align = loads[0]
    seg_data = data[p_offset:p_offset + p_filesz]

    # Build IEEE 1275 / CHRP PowerPC PT_NOTE (namesz=8 "PowerPC\0", descsz=24, type=0x1275)
    # Descriptor (6 big-endian u32s): real-mode, real-base, real-size, virt-base, virt-size, load-base
    note_name = b"PowerPC\x00"
    note_desc = struct.pack(">iiiiii",
                            0,           # real-mode = 0 (virtual mode, OF translates)
                            -1,          # real-base = default
                            -1,          # real-size = default
                            -1,          # virt-base = default
                            -1,          # virt-size = default
                            0x02000000)  # load-base = 32 MiB (above 0x01000000 + memsz)
    note_bytes = struct.pack(">III", len(note_name), len(note_desc), 0x1275) + note_name + note_desc

    # Layout:
    #   0x0000: ELF32 header (52 bytes)
    #   0x0034: 2 program headers (PT_LOAD + PT_NOTE, 64 bytes -> ends at 0x0074)
    #   0x0080: PT_NOTE payload (36 bytes)
    #   0x1000: PT_LOAD payload (4 KiB aligned)
    new_phoff = 52
    note_off = 0x80
    load_off = 0x1000

    ehdr = struct.pack(">16sHHIIIIIHHHHHH",
                       data[:16],
                       e_type, e_machine, e_version, e_entry,
                       new_phoff, 0, e_flags,
                       52, 32, 2, 0, 0, 0)
    ph_load = struct.pack(">IIIIIIII",
                          1, load_off, p_vaddr, p_vaddr, p_filesz, p_memsz, p_flags, 0x1000)
    ph_note = struct.pack(">IIIIIIII",
                          4, note_off, 0, 0, len(note_bytes), len(note_bytes), 0, 4)

    out = bytearray(load_off)
    out[0:52] = ehdr
    out[52:84] = ph_load
    out[84:116] = ph_note
    out[note_off:note_off + len(note_bytes)] = note_bytes
    out.extend(seg_data)

    with open(dst_path, "wb") as f:
        f.write(out)
    print(f"wrote {dst_path}: {len(out)} bytes (entry=0x{e_entry:x}, p_vaddr=p_paddr=0x{p_vaddr:x}, memsz=0x{p_memsz:x}, load-base=0x02000000)")


if __name__ == "__main__":
    main()
