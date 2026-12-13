#!/usr/bin/env python3
"""Pack a fixed-base x86_64 PE image + Linux bzImage real-mode setup stub into krnl.bzImage."""
import struct
import sys


def main() -> None:
    if len(sys.argv) != 4:
        sys.exit(f"usage: {sys.argv[0]} <bzimage_setup.bin> <krnl_bz.pe> <out.bzImage>")
    setup_path, pe_path, out_path = sys.argv[1:4]

    setup = bytearray(open(setup_path, "rb").read())
    pe = open(pe_path, "rb").read()

    pe_off = struct.unpack_from("<I", pe, 0x3C)[0]
    if pe[pe_off : pe_off + 4] != b"PE\x00\x00":
        sys.exit("not a valid PE file")

    num_secs = struct.unpack_from("<H", pe, pe_off + 6)[0]
    opt_sz = struct.unpack_from("<H", pe, pe_off + 20)[0]
    opt_off = pe_off + 24
    entry_rva = struct.unpack_from("<I", pe, opt_off + 16)[0]
    image_base = struct.unpack_from("<Q", pe, opt_off + 24)[0]
    if image_base != 0x100000:
        sys.exit(f"expected ImageBase 0x100000, got {hex(image_base)}")

    sec_off = opt_off + opt_sz
    secs = []
    max_raw_end = 0
    max_virt_end = 0
    for i in range(num_secs):
        so = sec_off + i * 40
        vsize, vaddr, rsize, rptr = struct.unpack_from("<IIII", pe, so + 8)
        secs.append((vsize, vaddr, rsize, rptr))
        if rsize > 0:
            end = vaddr + min(rsize, vsize if vsize > 0 else rsize)
            if end > max_raw_end:
                max_raw_end = end
        vend = vaddr + max(vsize, rsize)
        if vend > max_virt_end:
            max_virt_end = vend

    flat = bytearray(max_raw_end)
    for vsize, vaddr, rsize, rptr in secs:
        if rsize > 0:
            n = min(rsize, vsize if vsize > 0 else rsize)
            flat[vaddr : vaddr + n] = pe[rptr : rptr + n]

    # Patch g_bz_meta: [0]=magic, [1]=bss_start, [2]=bss_end, [3]=image_end
    magic = struct.pack("<Q", 0x4B524E4C425A3634)
    idx = flat.find(magic)
    if idx < 0:
        sys.exit("g_bz_meta magic not found in PE image")
    bss_start = (image_base + max_raw_end + 3) & ~3
    image_end = (image_base + max_virt_end + 4095) & ~4095
    struct.pack_into("<QQQ", flat, idx + 8, bss_start, image_end, image_end)

    # Patch Linux bzImage setup header: syssize (0x1F4) and code32_start (0x214)
    struct.pack_into("<I", setup, 0x1F4, (len(flat) + 15) // 16)
    struct.pack_into("<I", setup, 0x214, image_base + entry_rva)

    with open(out_path, "wb") as f:
        f.write(setup)
        f.write(flat)


if __name__ == "__main__":
    main()
