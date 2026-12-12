// Shared Open Firmware (IEEE 1275) client interface helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

// Shared IEEE 1275 Open Firmware / PowerMac mac99 (KeyLargo + UniNorth + CUDA) HAL glue
// shared by both 32-bit PowerPC (`hal/ppc/mac99/`) and 64-bit PowerPC 970 (`hal/ppc64/mac99/`).

#include "abi/endian.h"
#include "hal/hal.h"

namespace hal::ieee1275 {

// PowerMac mac99 KeyLargo ESCC Z8530 serial (Channel A) & CUDA VIA1 bases.
inline constexpr uintptr_t kEsccPage = 0x80013000u;
inline constexpr uintptr_t kEsccCtrl = kEsccPage + 0x20u;
inline constexpr uintptr_t kEsccData = kEsccPage + 0x30u;
inline constexpr uintptr_t kCudaBase = 0x80016000u;

// PowerMac mac99 UniNorth PCI host bridge config & I/O windows.
inline constexpr uintptr_t kUniNorthPciIo   = 0xF2000000u;
inline constexpr uintptr_t kUniNorthCfgAddr = 0xF2800000u;
inline constexpr uintptr_t kUniNorthCfgData = 0xF2C00000u;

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
    while ((mmio_r8(kEsccCtrl) & 0x04u) == 0u) {}
    mmio_w8(kEsccData, static_cast<uint8_t>(c));
}

inline void console_putc(char c) {
    if (c == '\n') escc_putc_raw('\r');
    escc_putc_raw(c);
}

inline void console_write(const char* str, size_t len) {
    for (size_t i = 0; i < len; ++i) console_putc(str[i]);
}

inline uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    if (bus != 0 || slot >= 32 || func >= 8) return 0xFFFFFFFFu;
    const uint32_t cfg = (slot < 11)
        ? ((1u << 31) | (static_cast<uint32_t>(slot) << 11) | (static_cast<uint32_t>(func) << 8) | (offset & 0xFCu))
        : ((1u << slot) | (static_cast<uint32_t>(func) << 8) | (offset & 0xFCu));
    *reinterpret_cast<volatile uint32_t*>(kUniNorthCfgAddr) = abi::cpu_to_le32(cfg);
    asm volatile("eieio; sync" ::: "memory");
    const uint32_t raw = *reinterpret_cast<const volatile uint32_t*>(kUniNorthCfgData);
    asm volatile("eieio" ::: "memory");
    return abi::le32_to_cpu(raw);
}

inline void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val) {
    if (bus != 0 || slot >= 32 || func >= 8) return;
    const uint32_t cfg = (slot < 11)
        ? ((1u << 31) | (static_cast<uint32_t>(slot) << 11) | (static_cast<uint32_t>(func) << 8) | (offset & 0xFCu))
        : ((1u << slot) | (static_cast<uint32_t>(func) << 8) | (offset & 0xFCu));
    *reinterpret_cast<volatile uint32_t*>(kUniNorthCfgAddr) = abi::cpu_to_le32(cfg);
    asm volatile("eieio; sync" ::: "memory");
    *reinterpret_cast<volatile uint32_t*>(kUniNorthCfgData) = abi::cpu_to_le32(val);
    asm volatile("eieio; sync" ::: "memory");
}

inline void probe_uninorth_virtio(hal::PhysAddr* blk_mmio_phys, hal::PhysAddr* net_mmio_phys) {
    *blk_mmio_phys = 0;
    *net_mmio_phys = 0;
    for (uint8_t slot = 1; slot < 32; ++slot) {
        const uint32_t id = pci_read32(0, slot, 0, 0x00);
        if ((id & 0xFFFFu) != 0x1AF4u) continue;
        const uint16_t dev = static_cast<uint16_t>((id >> 16) & 0xFFFFu);
        if (dev == 0x1001u && *blk_mmio_phys == 0) {
            uint32_t bar0 = pci_read32(0, slot, 0, 0x10);
            if ((bar0 & ~0x3u) == 0u) {
                pci_write32(0, slot, 0, 0x10, 0x00001001u);
                bar0 = pci_read32(0, slot, 0, 0x10);
            }
            const uint32_t cmd = pci_read32(0, slot, 0, 0x04) & 0xFFFFu;
            pci_write32(0, slot, 0, 0x04, cmd | 0x05u);
            if ((bar0 & 1u) != 0u && (bar0 & ~0x3u) != 0u) {
                *blk_mmio_phys = static_cast<hal::PhysAddr>(kUniNorthPciIo + (bar0 & ~0x3u));
            }
        } else if (dev == 0x1000u && *net_mmio_phys == 0) {
            uint32_t bar0 = pci_read32(0, slot, 0, 0x10);
            if ((bar0 & ~0x3u) == 0u) {
                pci_write32(0, slot, 0, 0x10, 0x00001081u);
                bar0 = pci_read32(0, slot, 0, 0x10);
            }
            const uint32_t cmd = pci_read32(0, slot, 0, 0x04) & 0xFFFFu;
            pci_write32(0, slot, 0, 0x04, cmd | 0x05u);
            if ((bar0 & 1u) != 0u && (bar0 & ~0x3u) != 0u) {
                *net_mmio_phys = static_cast<hal::PhysAddr>(kUniNorthPciIo + (bar0 & ~0x3u));
            }
        }
    }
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

[[noreturn]] inline void shutdown() { cuda_command(0x0Au); }
[[noreturn]] inline void reboot()   { cuda_command(0x11u); }

} // namespace hal::ieee1275
