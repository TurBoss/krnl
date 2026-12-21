#!/usr/bin/env python3
"""Wrap an IA-64 kernel binary (linked at 0x00101000) in a UEFI IA-64 PE32+ image
loaded at ImageBase=0x00100000, compatible with both UEFI IA-64 firmware and
QEMU ia64-vpc -bios krnl.efi."""

import struct
import sys

IMAGE_BASE = 0x00100000
HEADER_SIZE = 0x1000
PE_OFF = 0x80
PLABEL_RVA = 0x200
PAL_PROC_OFF = 0x60


def read_elf_symbols(elf_path):
    with open(elf_path, "rb") as f:
        data = f.read()
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_shentsize, e_shnum = struct.unpack_from("<HH", data, 58)
    syms = {}
    for i in range(e_shnum):
        sh = e_shoff + i * e_shentsize
        sh_type = struct.unpack_from("<I", data, sh + 4)[0]
        if sh_type != 2:  # SHT_SYMTAB
            continue
        sh_off, sh_size, sh_link = struct.unpack_from("<QQI", data, sh + 24)
        sh_entsize = struct.unpack_from("<Q", data, sh + 56)[0]
        str_sh = e_shoff + sh_link * e_shentsize
        str_off = struct.unpack_from("<Q", data, str_sh + 24)[0]
        for off in range(sh_off, sh_off + sh_size, sh_entsize):
            st_name, _info, _other, _shndx, st_value = struct.unpack_from("<IBBHQ", data, off)
            end = data.index(b"\0", str_off + st_name)
            name = data[str_off + st_name : end].decode("ascii", errors="ignore")
            if name in ("_efi_entry", "__gp", "_bss_end", "_kernel_end"):
                syms[name] = st_value
    return syms


def align_up(v, a):
    return (v + a - 1) & ~(a - 1)


def main():
    if len(sys.argv) != 4:
        sys.exit(f"Usage: {sys.argv[0]} <krnl_efi.elf> <krnl_efi.bin> <krnl.efi>")
    elf_path, bin_path, out_path = sys.argv[1:4]

    syms = read_elf_symbols(elf_path)
    for k in ("_efi_entry", "__gp", "_kernel_end"):
        if k not in syms:
            sys.exit(f"mk_efi_ia64: missing symbol {k} in {elf_path}")

    with open(bin_path, "rb") as f:
        payload = f.read()

    raw_size = align_up(len(payload), HEADER_SIZE)
    payload_padded = payload + b"\0" * (raw_size - len(payload))
    virt_size = align_up(max(len(payload), syms["_kernel_end"] - (IMAGE_BASE + HEADER_SIZE)), HEADER_SIZE)
    size_of_image = HEADER_SIZE + virt_size

    hdr = bytearray(HEADER_SIZE)

    # 1. DOS MZ header (0x00..0x3F)
    hdr[0:2] = b"MZ"
    struct.pack_into("<I", hdr, 0x3C, PE_OFF)

    # 2. Copy architected PAL_PROC stub (break.m 0x100000 ;; br.many b0 ;;) at 0x60..0x7F
    hdr[PAL_PROC_OFF : PAL_PROC_OFF + 32] = payload[PAL_PROC_OFF : PAL_PROC_OFF + 32]

    # 3. PE32+ signature + COFF File Header (0x80..0x97)
    hdr[PE_OFF : PE_OFF + 4] = b"PE\0\0"
    coff = struct.pack(
        "<HHIIIHH",
        0x0200,  # Machine = IMAGE_FILE_MACHINE_IA64
        1,       # NumberOfSections
        0,       # TimeDateStamp
        0,       # PointerToSymbolTable
        0,       # NumberOfSymbols
        240,     # SizeOfOptionalHeader (PE32+)
        0x022E,  # Characteristics: EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE | DEBUG_STRIPPED | LINE_NUMS_STRIPPED | LOCAL_SYMS_STRIPPED
    )
    hdr[PE_OFF + 4 : PE_OFF + 24] = coff

    # 4. PE32+ Optional Header (240 bytes: 0x98..0x187)
    opt_off = PE_OFF + 24
    opt = struct.pack(
        "<HBBIIIIIQIIHHHHHHIIIIHHQQQQII",
        0x020B,          # Magic = PE32+
        0, 1,            # Major/MinorLinkerVersion
        raw_size,        # SizeOfCode
        0,               # SizeOfInitializedData
        virt_size - raw_size,  # SizeOfUninitializedData
        PLABEL_RVA,      # AddressOfEntryPoint -> 16-byte IA-64 plabel
        HEADER_SIZE,     # BaseOfCode
        IMAGE_BASE,      # ImageBase
        HEADER_SIZE,     # SectionAlignment (4 KiB)
        HEADER_SIZE,     # FileAlignment (4 KiB)
        0, 0,            # Major/MinorOperatingSystemVersion
        0, 0,            # Major/MinorImageVersion
        0, 0,            # Major/MinorSubsystemVersion
        0,               # Win32VersionValue
        size_of_image,   # SizeOfImage
        HEADER_SIZE,     # SizeOfHeaders
        0,               # CheckSum
        10,              # Subsystem = EFI_IMAGE_SUBSYSTEM_EFI_APPLICATION
        0,               # DllCharacteristics
        0, 0, 0, 0,      # Stack/Heap Reserve/Commit
        0,               # LoaderFlags
        16,              # NumberOfRvaAndSizes
    )
    hdr[opt_off : opt_off + len(opt)] = opt

    # 5. Single RWX section ".krnl" covering payload + .bss (40 bytes at 0x188..0x1AF)
    sec_off = opt_off + 240
    sec = struct.pack(
        "<8sIIIIIIHHI",
        b".krnl\0\0\0",
        virt_size,       # VirtualSize
        HEADER_SIZE,     # VirtualAddress (RVA 0x1000 -> 0x00101000)
        raw_size,        # SizeOfRawData
        HEADER_SIZE,     # PointerToRawData
        0, 0, 0, 0,
        0xE0000060,      # CODE | INITIALIZED_DATA | MEM_EXECUTE | MEM_READ | MEM_WRITE
    )
    hdr[sec_off : sec_off + 40] = sec

    # 6. IA-64 entry plabel { entry_ip, gp } at RVA 0x200
    struct.pack_into("<QQ", hdr, PLABEL_RVA, syms["_efi_entry"], syms["__gp"])

    with open(out_path, "wb") as f:
        f.write(hdr)
        f.write(payload_padded)


if __name__ == "__main__":
    main()
