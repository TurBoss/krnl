// Driver/server ELF .krnl.modinfo metadata section macros and ELF32/ELF64 parser
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Format: NUL-terminated "key=value" ASCII strings stored in the non-allocated
// ELF section ".krnl.modinfo" (endian- and word-size-independent, inspectable
// via `readelf -p .krnl.modinfo`).
//
// Standard keys:
//   name=<module>          Canonical module / service name (e.g. "e1000-drv", "blk-srv")
//   role=<role>            Subsystem role (blk, net, gpu, hid, snd, usb, i2c, bt, hwmon, ...)
//   caps=<csv>             Comma-separated caps needed on spawn (server, hwmon, super)
//   auto=0|1               1 = bind/spawn automatically when a matching device is present
//   pci=VVVV:DDDD          PCI vendor:device hex match ("*" wildcard supported for device)
//   pci_class=CC:SS        PCI class:subclass hex match ("*" wildcard supported for subclass)
//   usb=VVVV:PPPP          USB vendor:product hex match
//   usb_class=CC:SS:PP     USB interface/device class:subclass:proto ("*" wildcard supported)
//   acpi=<HID>             ACPI _HID/_CID match ("*" = any ACPI system)
//   isa=<ID>               ISA / ISAPnP device ID match (e.g. "CTL0043", "PNP0303")
//   dt=<compat>            Device-Tree / platform compatible string (e.g. "virtio,mmio")
//   cpu=<vendor>           CPU vendor string (e.g. "GenuineIntel", "AuthenticAMD")

#pragma once

#include <stddef.h>
#include <stdint.h>

#define KRNL_MODINFO_CAT_(a, b) a##b
#define KRNL_MODINFO_CAT(a, b)  KRNL_MODINFO_CAT_(a, b)

#define KRNL_MODINFO_ENTRY(kv)                                                      \
    [[gnu::used, gnu::section(".krnl.modinfo"), gnu::aligned(1)]]                   \
    static const char KRNL_MODINFO_CAT(_krnl_modinfo_, __COUNTER__)[] = kv

#define KRNL_MOD_NAME(v)         KRNL_MODINFO_ENTRY("name=" v)
#define KRNL_MOD_ROLE(v)         KRNL_MODINFO_ENTRY("role=" v)
#define KRNL_MOD_CAPS(v)         KRNL_MODINFO_ENTRY("caps=" v)
#define KRNL_MOD_AUTO(v)         KRNL_MODINFO_ENTRY("auto=" #v)
#define KRNL_MATCH_PCI(v)        KRNL_MODINFO_ENTRY("pci=" v)
#define KRNL_MATCH_PCI_CLASS(v)  KRNL_MODINFO_ENTRY("pci_class=" v)
#define KRNL_MATCH_USB(v)        KRNL_MODINFO_ENTRY("usb=" v)
#define KRNL_MATCH_USB_CLASS(v)  KRNL_MODINFO_ENTRY("usb_class=" v)
#define KRNL_MATCH_ACPI(v)       KRNL_MODINFO_ENTRY("acpi=" v)
#define KRNL_MATCH_ISA(v)        KRNL_MODINFO_ENTRY("isa=" v)
#define KRNL_MATCH_DT(v)         KRNL_MODINFO_ENTRY("dt=" v)
#define KRNL_MATCH_CPU(v)        KRNL_MODINFO_ENTRY("cpu=" v)

namespace abi::modinfo {

// Endian-safe ELF32/ELF64 reader for the ".krnl.modinfo" section.
// Returns true and sets out_data/out_len to the raw section bytes inside `elf`.
inline bool extract(const uint8_t* elf, size_t elf_len, const char*& out_data, size_t& out_len) {
    out_data = nullptr;
    out_len = 0;
    if (!elf || elf_len < 64) return false;
    if (elf[0] != 0x7Fu || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F') return false;

    const uint8_t cls = elf[4]; // 1 = ELF32, 2 = ELF64
    const bool be = (elf[5] == 2); // 1 = LE, 2 = BE
    if ((cls != 1 && cls != 2) || (elf[5] != 1 && elf[5] != 2)) return false;

    auto rd16 = [&](size_t off) -> uint16_t {
        if (off + 2 > elf_len) return 0;
        return be ? static_cast<uint16_t>((uint16_t(elf[off]) << 8) | elf[off + 1])
                  : static_cast<uint16_t>(elf[off] | (uint16_t(elf[off + 1]) << 8));
    };
    auto rd32 = [&](size_t off) -> uint32_t {
        if (off + 4 > elf_len) return 0;
        return be ? ((uint32_t(elf[off]) << 24) | (uint32_t(elf[off + 1]) << 16) |
                     (uint32_t(elf[off + 2]) << 8) | uint32_t(elf[off + 3]))
                  : (uint32_t(elf[off]) | (uint32_t(elf[off + 1]) << 8) |
                     (uint32_t(elf[off + 2]) << 16) | (uint32_t(elf[off + 3]) << 24));
    };
    auto rd64 = [&](size_t off) -> uint64_t {
        if (off + 8 > elf_len) return 0;
        const uint64_t a = rd32(off);
        const uint64_t b = rd32(off + 4);
        return be ? ((a << 32) | b) : (a | (b << 32));
    };

    const uint64_t shoff     = (cls == 2) ? rd64(40) : rd32(32);
    const uint16_t shentsize = (cls == 2) ? rd16(58) : rd16(46);
    const uint16_t shnum     = (cls == 2) ? rd16(60) : rd16(48);
    const uint16_t shstrndx  = (cls == 2) ? rd16(62) : rd16(50);

    if (shoff == 0 || shnum == 0 || shstrndx >= shnum) return false;
    if (shentsize < (cls == 2 ? 64u : 40u)) return false;
    if (shoff > elf_len || uint64_t(shnum) * shentsize > elf_len - shoff) return false;

    const size_t str_sh = static_cast<size_t>(shoff + uint64_t(shstrndx) * shentsize);
    const uint64_t str_off = (cls == 2) ? rd64(str_sh + 24) : rd32(str_sh + 16);
    const uint64_t str_sz  = (cls == 2) ? rd64(str_sh + 32) : rd32(str_sh + 20);
    if (str_off > elf_len || str_sz > elf_len - str_off) return false;

    static constexpr char kSecName[] = ".krnl.modinfo";
    constexpr size_t kSecNameLen = sizeof(kSecName) - 1;

    for (uint16_t i = 0; i < shnum; ++i) {
        const size_t sh = static_cast<size_t>(shoff + uint64_t(i) * shentsize);
        const uint32_t name_off = rd32(sh);
        if (name_off + kSecNameLen + 1 > str_sz) continue;
        const char* name = reinterpret_cast<const char*>(elf + str_off + name_off);
        bool match = true;
        for (size_t k = 0; k <= kSecNameLen; ++k) {
            if (name[k] != kSecName[k]) { match = false; break; }
        }
        if (!match) continue;

        const uint64_t sec_off = (cls == 2) ? rd64(sh + 24) : rd32(sh + 16);
        const uint64_t sec_sz  = (cls == 2) ? rd64(sh + 32) : rd32(sh + 20);
        if (sec_off > elf_len || sec_sz > elf_len - sec_off || sec_sz == 0) return false;
        out_data = reinterpret_cast<const char*>(elf + sec_off);
        out_len = static_cast<size_t>(sec_sz);
        return true;
    }
    return false;
}

} // namespace abi::modinfo
