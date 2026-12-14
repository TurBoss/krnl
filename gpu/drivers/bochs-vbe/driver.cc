// Bochs/QEMU VBE linear framebuffer driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/fb_drv.h"

namespace fb {
namespace {

// Bochs VBE Dispi register indices
constexpr uint16_t kVbeIdxId          = 0;
constexpr uint16_t kVbeIdxXres        = 1;
constexpr uint16_t kVbeIdxYres        = 2;
constexpr uint16_t kVbeIdxBpp         = 3;
constexpr uint16_t kVbeIdxEnable      = 4;
constexpr uint16_t kVbeIdxVirtWidth   = 6;
constexpr uint16_t kVbeIdxVirtHeight  = 7;
constexpr uint16_t kVbeIdxXOffset     = 8;
constexpr uint16_t kVbeIdxYOffset     = 9;

constexpr uint16_t kVbeDisabled       = 0x00u;
constexpr uint16_t kVbeEnabled        = 0x01u;
constexpr uint16_t kVbeLfbEnabled     = 0x40u;

#if defined(__i386__) || defined(__x86_64__)
inline void outw(uint16_t port, uint16_t val) { asm volatile("outw %0, %1" : : "a"(val), "Nd"(port)); }
inline uint16_t inw(uint16_t port) { uint16_t v = 0; asm volatile("inw %1, %0" : "=a"(v) : "Nd"(port)); return v; }
#endif

struct BochsVbeDev {
    FbDev base;
    uintptr_t mmio_regs = 0; // BAR2 + 0x500

    void vbe_write(uint16_t idx, uint16_t val) {
        if (mmio_regs != 0) {
            *reinterpret_cast<volatile uint16_t*>(mmio_regs + 0x500u + static_cast<uintptr_t>(idx) * 2u) =
                abi::cpu_to_le16(val);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            return;
        }
#if defined(__i386__) || defined(__x86_64__)
        outw(0x01CEu, idx);
        outw(0x01CFu, val);
#else
        (void)idx; (void)val;
#endif
    }

    uint16_t vbe_read(uint16_t idx) {
        if (mmio_regs != 0) {
            return abi::le16_to_cpu(
                *reinterpret_cast<const volatile uint16_t*>(mmio_regs + 0x500u + static_cast<uintptr_t>(idx) * 2u));
        }
#if defined(__i386__) || defined(__x86_64__)
        outw(0x01CEu, idx);
        return inw(0x01CFu);
#else
        (void)idx;
        return 0;
#endif
    }
};

BochsVbeDev g_bochs{};

} // namespace

FbDev* probe_bochs_vbe_pci(abi::IoRing& /*ring*/, const abi::PciDevInfo& pinfo) {
    // BAR0 = framebuffer, BAR2 = MMIO (VBE DISPI at +0x500), absent on the ISA-style std VGA.
    if (abi::pci_bar_va(pinfo, 0) == 0) return nullptr;
    g_bochs = BochsVbeDev{};
    g_bochs.mmio_regs = abi::pci_bar_va(pinfo, 2);

    const uint16_t id = g_bochs.vbe_read(kVbeIdxId);
    if ((id & 0xFFF0u) != 0xB0C0u) return nullptr;

    constexpr uint32_t kW = 320;
    constexpr uint32_t kH = 200;
    g_bochs.vbe_write(kVbeIdxEnable, kVbeDisabled);
    g_bochs.vbe_write(kVbeIdxXres, static_cast<uint16_t>(kW));
    g_bochs.vbe_write(kVbeIdxYres, static_cast<uint16_t>(kH));
    g_bochs.vbe_write(kVbeIdxBpp, 32);
    g_bochs.vbe_write(kVbeIdxVirtWidth, static_cast<uint16_t>(kW));
    g_bochs.vbe_write(kVbeIdxVirtHeight, static_cast<uint16_t>(kH));
    g_bochs.vbe_write(kVbeIdxXOffset, 0);
    g_bochs.vbe_write(kVbeIdxYOffset, 0);
    g_bochs.vbe_write(kVbeIdxEnable, kVbeEnabled | kVbeLfbEnabled);

    g_bochs.base.name = "bochs-vbe";
    g_bochs.base.hw_present = true;
    g_bochs.base.width = kW;
    g_bochs.base.height = kH;
    g_bochs.base.bpp = 32;
    g_bochs.base.pitch = kW * 4u;
    g_bochs.base.pixels = reinterpret_cast<volatile uint32_t*>(abi::pci_bar_va(pinfo, 0));
    g_bochs.base.fb_bytes = static_cast<size_t>(kW) * kH * 4u;
    return &g_bochs.base;
}

} // namespace fb
