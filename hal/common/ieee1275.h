// Shared Open Firmware (IEEE 1275) client interface helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

// Shared IEEE 1275 Open Firmware / PowerMac mac99 (KeyLargo + UniNorth + CUDA) HAL glue
// shared by both 32-bit PowerPC (`hal/ppc/mac99/`) and 64-bit PowerPC 970 (`hal/ppc64/mac99/`).

#include "abi/endian.h"
#include "hal/hal.h"

namespace hal::ieee1275 {

// ---------------------------------------------------------------------------
// IEEE 1275 Open Firmware Client Interface (ppc, ppc64, sparc64)
// ---------------------------------------------------------------------------
#if defined(__sparc__) && defined(__arch64__)
using OfCell = uint64_t;
#else
using OfCell = uint32_t;
#endif

using OfPhandle = int32_t;
using OfEntry   = int (*)(void*);

inline constexpr OfPhandle kOfInvalidPhandle = -1;

namespace detail {

template <size_t N>
struct OfCallArgs {
    OfCell service;
    OfCell nargs;
    OfCell nret;
    OfCell args[N];
};

inline OfCell ptr_to_cell(const void* p) {
    return static_cast<OfCell>(reinterpret_cast<uintptr_t>(p));
}

} // namespace detail

inline OfPhandle of_finddevice(OfEntry entry, const char* path) {
    if (!entry || !path) return kOfInvalidPhandle;
    detail::OfCallArgs<2> a{};
    a.service = detail::ptr_to_cell("finddevice");
    a.nargs   = 1;
    a.nret    = 1;
    a.args[0] = detail::ptr_to_cell(path);
    a.args[1] = static_cast<OfCell>(kOfInvalidPhandle);
    if (entry(&a) != 0) return kOfInvalidPhandle;
    return static_cast<OfPhandle>(a.args[1]);
}

inline OfPhandle of_peer(OfEntry entry, OfPhandle node) {
    if (!entry) return kOfInvalidPhandle;
    detail::OfCallArgs<2> a{};
    a.service = detail::ptr_to_cell("peer");
    a.nargs   = 1;
    a.nret    = 1;
    a.args[0] = static_cast<OfCell>(node);
    a.args[1] = 0;
    if (entry(&a) != 0) return kOfInvalidPhandle;
    return static_cast<OfPhandle>(a.args[1]);
}

inline OfPhandle of_child(OfEntry entry, OfPhandle node) {
    if (!entry) return kOfInvalidPhandle;
    detail::OfCallArgs<2> a{};
    a.service = detail::ptr_to_cell("child");
    a.nargs   = 1;
    a.nret    = 1;
    a.args[0] = static_cast<OfCell>(node);
    a.args[1] = 0;
    if (entry(&a) != 0) return kOfInvalidPhandle;
    return static_cast<OfPhandle>(a.args[1]);
}

inline OfPhandle of_parent(OfEntry entry, OfPhandle node) {
    if (!entry) return kOfInvalidPhandle;
    detail::OfCallArgs<2> a{};
    a.service = detail::ptr_to_cell("parent");
    a.nargs   = 1;
    a.nret    = 1;
    a.args[0] = static_cast<OfCell>(node);
    a.args[1] = 0;
    if (entry(&a) != 0) return kOfInvalidPhandle;
    return static_cast<OfPhandle>(a.args[1]);
}

inline int32_t of_getproplen(OfEntry entry, OfPhandle node, const char* prop) {
    if (!entry || !prop) return -1;
    detail::OfCallArgs<3> a{};
    a.service = detail::ptr_to_cell("getproplen");
    a.nargs   = 2;
    a.nret    = 1;
    a.args[0] = static_cast<OfCell>(node);
    a.args[1] = detail::ptr_to_cell(prop);
    a.args[2] = static_cast<OfCell>(-1);
    if (entry(&a) != 0) return -1;
    return static_cast<int32_t>(a.args[2]);
}

inline int32_t of_getprop(OfEntry entry, OfPhandle node, const char* prop,
                          void* buf, uint32_t buflen) {
    if (!entry || !prop || (!buf && buflen != 0)) return -1;
    detail::OfCallArgs<5> a{};
    a.service = detail::ptr_to_cell("getprop");
    a.nargs   = 4;
    a.nret    = 1;
    a.args[0] = static_cast<OfCell>(node);
    a.args[1] = detail::ptr_to_cell(prop);
    a.args[2] = detail::ptr_to_cell(buf);
    a.args[3] = static_cast<OfCell>(buflen);
    a.args[4] = static_cast<OfCell>(-1);
    if (entry(&a) != 0) return -1;
    return static_cast<int32_t>(a.args[4]);
}

inline int32_t of_package_to_path(OfEntry entry, OfPhandle node,
                                  char* buf, uint32_t buflen) {
    if (!entry || !buf || buflen == 0) return -1;
    detail::OfCallArgs<4> a{};
    a.service = detail::ptr_to_cell("package-to-path");
    a.nargs   = 3;
    a.nret    = 1;
    a.args[0] = static_cast<OfCell>(node);
    a.args[1] = detail::ptr_to_cell(buf);
    a.args[2] = static_cast<OfCell>(buflen);
    a.args[3] = static_cast<OfCell>(-1);
    if (entry(&a) != 0) return -1;
    return static_cast<int32_t>(a.args[3]);
}

using PciRead32  = uint32_t (*)(uint8_t bus, uint8_t slot, uint8_t func, uint16_t offset);
using PciWrite32 = void (*)(uint8_t bus, uint8_t slot, uint8_t func, uint16_t offset, uint32_t val);

// Finds the first virtio disk and network card with a legacy I/O BAR on a bus; io_base is the window onto PCI I/O space.
inline void probe_legacy_virtio(PciRead32 rd, PciWrite32 wr, uint8_t bus, hal::PhysAddr io_base,
                                hal::PhysAddr* blk_phys, hal::PhysAddr* net_phys) {
    constexpr uint32_t kNet = 0x10001AF4u, kBlk = 0x10011AF4u;
    for (uint8_t slot = 0; slot < 32; ++slot) {
        const uint32_t id = rd(bus, slot, 0, 0x00);
        hal::PhysAddr* const out = id == kBlk ? blk_phys : id == kNet ? net_phys : nullptr;
        if (!out || *out != 0) continue;
        uint32_t bar0 = rd(bus, slot, 0, 0x10);
        if ((bar0 & ~0x3u) == 0u) {
            wr(bus, slot, 0, 0x10, id == kBlk ? 0x1001u : 0x1081u);
            bar0 = rd(bus, slot, 0, 0x10);
        }
        wr(bus, slot, 0, 0x04, (rd(bus, slot, 0, 0x04) & 0xFFFFu) | 0x05u); // I/O space, bus master
        if ((bar0 & 1u) != 0u && (bar0 & ~0x3u) != 0u) *out = io_base + (bar0 & ~0x3u);
    }
}

#if defined(__powerpc__) || defined(__powerpc64__)
// PowerMac mac99 KeyLargo ESCC Z8530 serial (Channel A) & CUDA VIA1 bases.
inline constexpr uintptr_t kEsccPage = 0x80013000u;
inline constexpr uintptr_t kEsccCtrl = kEsccPage + 0x20u;
inline constexpr uintptr_t kEsccData = kEsccPage + 0x30u;
inline constexpr uintptr_t kCudaBase = 0x80016000u;

// PCI host bridge config & I/O windows: UniNorth of the G4, the AGP bridge of the U3 of the G5.
inline constexpr uintptr_t kUniNorthPciIo   = 0xF2000000u;
#if defined(__powerpc64__)
inline constexpr uintptr_t kUniNorthCfgAddr = 0xF0800000u;
inline constexpr uintptr_t kUniNorthCfgData = 0xF0C00000u;
#else
inline constexpr uintptr_t kUniNorthCfgAddr = 0xF2800000u;
inline constexpr uintptr_t kUniNorthCfgData = 0xF2C00000u;
#endif

inline uint8_t mmio_r8(uintptr_t addr) {
    uint8_t v = *reinterpret_cast<volatile uint8_t*>(addr);
    asm volatile("eieio" ::: "memory");
    return v;
}

inline void mmio_w8(uintptr_t addr, uint8_t val) {
    *reinterpret_cast<volatile uint8_t*>(addr) = val;
    asm volatile("eieio" ::: "memory");
}

inline void escc_putc_raw(char c) {
    for (uint32_t i = 0; i < 4096u; ++i) {
        if ((mmio_r8(kEsccCtrl) & 0x04u) != 0u) break;
    }
    mmio_w8(kEsccData, static_cast<uint8_t>(c));
}

inline void console_putc(char c) {
    if (c == '\n') escc_putc_raw('\r');
    escc_putc_raw(c);
}

inline void console_write(const char* str, size_t len) {
    for (size_t i = 0; i < len; ++i) console_putc(str[i]);
}

// Selects a config register and returns its data port: UniNorth takes bit 2 of the offset from there.
// On 32-bit Apple UniNorth (PowerBook/PowerMac G4):
//   bus 0 -> 0xF2800000 (Main PCI: KeyLargo, USB, CardBus, AirPort; also QEMU mac99)
//   bus 1 -> 0xF0800000 (AGP: ATI Radeon / GeForce)
//   bus 2 -> 0xF4800000 (UniNorth GMAC/FireWire: SunGEM Ethernet, OHCI FireWire)
inline volatile uint32_t* uninorth_cfg(uint8_t bus, uint8_t slot, uint8_t func, uint16_t offset) {
    if (slot >= 32 || func >= 8 || offset >= 0x100u) return nullptr;
    uintptr_t cfg_addr = kUniNorthCfgAddr;
    uintptr_t cfg_data = kUniNorthCfgData;
#if !defined(__powerpc64__)
    if (bus == 1) {
        cfg_addr = 0xF0800000u;
        cfg_data = 0xF0C00000u;
    } else if (bus == 2) {
        cfg_addr = 0xF4800000u;
        cfg_data = 0xF4C00000u;
    } else if (bus != 0) {
        return nullptr;
    }
#else
    if (bus != 0) return nullptr;
#endif
    const uint32_t cfg = abi::cpu_to_le32((slot < 11 ? 1u << 31 | static_cast<uint32_t>(slot) << 11 : 1u << slot) |
                                          static_cast<uint32_t>(func) << 8 | (offset & 0xFCu));
    auto* const addr = reinterpret_cast<volatile uint32_t*>(cfg_addr);
    *addr = cfg;
    asm volatile("eieio; sync" ::: "memory");
    (void)*addr; // the bridge needs it read back
    asm volatile("eieio; sync" ::: "memory");
    return reinterpret_cast<volatile uint32_t*>(cfg_data + (offset & 4u));
}

inline uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint16_t offset) {
    const volatile uint32_t* const data = uninorth_cfg(bus, slot, func, offset);
    if (!data) return 0xFFFFFFFFu;
    const uint32_t raw = *data;
    asm volatile("eieio" ::: "memory");
    return abi::le32_to_cpu(raw);
}

inline void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint16_t offset, uint32_t val) {
    volatile uint32_t* const data = uninorth_cfg(bus, slot, func, offset);
    if (!data) return;
    *data = abi::cpu_to_le32(val);
    asm volatile("eieio; sync" ::: "memory");
}

inline void probe_uninorth_virtio(hal::PhysAddr* blk_mmio_phys, hal::PhysAddr* net_mmio_phys) {
    probe_legacy_virtio(pci_read32, pci_write32, 0, kUniNorthPciIo, blk_mmio_phys, net_mmio_phys);
}

// Send a 2-byte CUDA VIA1 command packet (0x0A = CUDA_POWERDOWN, 0x11 = CUDA_RESET_SYSTEM).
[[noreturn]] inline void cuda_command(uint8_t cmd_byte) {
    constexpr uintptr_t kB   = kCudaBase + 0x0000u;
    constexpr uintptr_t kSr  = kCudaBase + 0x1400u;
    constexpr uintptr_t kAcr = kCudaBase + 0x1600u;
    constexpr uintptr_t kIfr = kCudaBase + 0x1A00u;
    constexpr uint8_t kTip   = 0x20u;
    constexpr uint8_t kTack  = 0x10u;
    constexpr uint8_t kSrOut = 0x10u;

    mmio_w8(kAcr, static_cast<uint8_t>(mmio_r8(kAcr) | kSrOut));
    mmio_w8(kSr, 0x01u); // CUDA_PACKET
    mmio_w8(kB, static_cast<uint8_t>(mmio_r8(kB) & ~kTip));
    while ((mmio_r8(kIfr) & 0x04u) == 0u) {}
    mmio_w8(kSr, cmd_byte);
    mmio_w8(kB, static_cast<uint8_t>(mmio_r8(kB) ^ kTack));
    while ((mmio_r8(kIfr) & 0x04u) == 0u) {}
    mmio_w8(kB, static_cast<uint8_t>(mmio_r8(kB) | kTip | kTack));
    for (;;) {}
}

// CUDA GET_TIME (0x03): seconds since 1904-01-01 in a 7-byte reply; 0 if CUDA does not answer.
inline uint64_t cuda_get_time() {
    constexpr uintptr_t kB   = kCudaBase + 0x0000u;
    constexpr uintptr_t kSr  = kCudaBase + 0x1400u;
    constexpr uintptr_t kAcr = kCudaBase + 0x1600u;
    constexpr uintptr_t kIfr = kCudaBase + 0x1A00u;
    constexpr uint8_t kTreq  = 0x08u;
    constexpr uint8_t kTip   = 0x20u;
    constexpr uint8_t kTack  = 0x10u;
    constexpr uint8_t kSrOut = 0x10u;
    auto wait_sr = [] {
        for (uint32_t i = 0; i < 2000000u; ++i) {
            if (mmio_r8(kIfr) & 0x04u) return true;
        }
        return false;
    };
    for (int attempt = 0; attempt < 3; ++attempt) {
        (void)mmio_r8(kSr);
        mmio_w8(kAcr, static_cast<uint8_t>(mmio_r8(kAcr) | kSrOut));
        mmio_w8(kSr, 0x01u); // CUDA_PACKET
        mmio_w8(kB, static_cast<uint8_t>(mmio_r8(kB) & ~kTip));
        bool ok = wait_sr();
        if (ok) {
            mmio_w8(kSr, 0x03u);
            mmio_w8(kB, static_cast<uint8_t>(mmio_r8(kB) ^ kTack));
            ok = wait_sr();
        }
        mmio_w8(kAcr, static_cast<uint8_t>(mmio_r8(kAcr) & ~kSrOut));
        (void)mmio_r8(kSr);
        mmio_w8(kB, static_cast<uint8_t>(mmio_r8(kB) | kTip | kTack));
        if (!ok || !wait_sr()) return 0;

        // The end-of-send interrupt carries no data; asserting TIP clocks in the reply.
        (void)mmio_r8(kSr);
        mmio_w8(kB, static_cast<uint8_t>(mmio_r8(kB) & ~kTip));
        uint8_t r[8]{};
        uint32_t n = 0;
        while (wait_sr()) {
            const uint8_t v = mmio_r8(kSr);
            if (n < sizeof(r)) r[n++] = v;
            if (mmio_r8(kB) & kTreq) break; // TREQ negated: last byte
            mmio_w8(kB, static_cast<uint8_t>(mmio_r8(kB) ^ kTack));
        }
        mmio_w8(kB, static_cast<uint8_t>(mmio_r8(kB) | kTip | kTack));
        if (n >= 7 && r[0] == 0x01u && r[2] == 0x03u) {
            const uint32_t t = (static_cast<uint32_t>(r[3]) << 24) | (static_cast<uint32_t>(r[4]) << 16) |
                               (static_cast<uint32_t>(r[5]) << 8) | r[6];
            return t > 2082844800u ? t - 2082844800u : 0;
        }
    }
    return 0;
}

[[noreturn]] inline void shutdown() { cuda_command(0x0Au); }
[[noreturn]] inline void reboot()   { cuda_command(0x11u); }
#endif // defined(__powerpc__) || defined(__powerpc64__)

} // namespace hal::ieee1275
