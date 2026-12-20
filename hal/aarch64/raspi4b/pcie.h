// BCM2711 PCIe Root Complex (0xFD500000) for Raspberry Pi 4B VL805 USB 3.0 xHCI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "platform.h"

namespace raspi4b {

constexpr uint64_t kPciePhys = 0xFD500000ULL;
constexpr uint64_t kPcieCpuWindow = 0x600000000ULL; // 64 MiB outbound CPU MMIO window
constexpr uint32_t kPcieBusWindow = 0xF8000000u;    // Mapped to PCIe bus address 0xF8000000..0xFBFFFFFF

// BCM2711 PCIe Root Complex register offsets
constexpr uint32_t kPcieMiscCtrl       = 0x4008u;
constexpr uint32_t kPcieCpu2PcieLo0    = 0x400Cu;
constexpr uint32_t kPcieCpu2PcieHi0    = 0x4010u;
constexpr uint32_t kPcieRcBar2Lo       = 0x4034u;
constexpr uint32_t kPcieRcBar2Hi       = 0x4038u;
constexpr uint32_t kPcieHardDebug      = 0x4204u;
constexpr uint32_t kPcieStatus         = 0x4068u;
constexpr uint32_t kPcieWin0BaseLimit  = 0x4070u;
constexpr uint32_t kPcieWin0BaseHi     = 0x4080u;
constexpr uint32_t kPcieWin0LimitHi    = 0x4084u;
constexpr uint32_t kPcieExtCfgData     = 0x8000u;
constexpr uint32_t kPcieExtCfgIndex    = 0x9000u;
constexpr uint32_t kPcieRgr1SwInit1    = 0x9210u;
constexpr uint32_t kPcieIntr2CpuClr    = 0x4308u;
constexpr uint32_t kPcieIntr2CpuMaskSet = 0x4310u;

struct PcieRc {
    uintptr_t base = 0;
    bool link_up = false;

    uint32_t rd(uint32_t off) const { return r32(base + off); }
    void wr(uint32_t off, uint32_t v) const { w32(base + off, v); }

    bool link_active() const { return (rd(kPcieStatus) & 0x30u) == 0x30u; }

    bool init(uintptr_t direct_base, Mailbox& mbox, uint64_t (*now_ticks)(), uint64_t freq_hz) {
        base = direct_base + kPciePhys;
        // Probe RC vendor/device ID (Broadcom 0x14E4:0x2711). QEMU raspi4b reads 0 here.
        const uint32_t id = rd(0x00u);
        if ((id & 0xFFFFu) != 0x14E4u) {
            base = 0;
            return false;
        }

        auto delay_ms = [&](uint32_t ms) {
            const uint64_t end = now_ticks() + (freq_hz * ms) / 1000u;
            while (now_ticks() < end) asm volatile("yield");
        };

        // Assert bridge reset + PERST, then release bridge reset.
        wr(kPcieRgr1SwInit1, rd(kPcieRgr1SwInit1) | 0x3u);
        delay_ms(1u);
        wr(kPcieRgr1SwInit1, rd(kPcieRgr1SwInit1) & ~0x2u);
        delay_ms(1u);

        // Configure MISC_CTRL: SCB_ACCESS_EN | CFG_READ_UR_MODE | MAX_BURST=128B | SCB0_SIZE=4GiB (0x11 << 27)
        uint32_t misc = rd(kPcieMiscCtrl);
        misc |= (1u << 12) | (1u << 13); // SCB_ACCESS_EN | CFG_READ_UR_MODE
        misc = (misc & ~(3u << 20)) | (0u << 20); // 128B max burst
        misc = (misc & ~(0x1Fu << 27)) | (0x11u << 27); // 4 GiB inbound window
        wr(kPcieMiscCtrl, misc);

        // Inbound DMA BAR2: PCIe 0x00000000 -> CPU RAM 0x00000000 (size encoding 0x11 = 4 GiB).
        wr(kPcieRcBar2Lo, 0x11u);
        wr(kPcieRcBar2Hi, 0u);

        // Outbound CPU-to-PCIe window 0: CPU 0x600000000 -> PCIe 0xF8000000 (64 MiB).
        wr(kPcieCpu2PcieLo0, kPcieBusWindow);
        wr(kPcieCpu2PcieHi0, 0u);
        const uint32_t cpu_base_mb = static_cast<uint32_t>((kPcieCpuWindow >> 20) & 0xFFFu);
        const uint32_t cpu_lim_mb  = static_cast<uint32_t>(((kPcieCpuWindow + 0x03FFFFFFULL) >> 20) & 0xFFFu);
        wr(kPcieWin0BaseLimit, (cpu_lim_mb << 20) | (cpu_base_mb << 4));
        wr(kPcieWin0BaseHi, static_cast<uint32_t>(kPcieCpuWindow >> 32));
        wr(kPcieWin0LimitHi, static_cast<uint32_t>((kPcieCpuWindow + 0x03FFFFFFULL) >> 32));

        // Mask & clear legacy INTR2, enable SerDes clock, de-assert PERST#.
        wr(kPcieIntr2CpuMaskSet, 0xFFFFFFFFu);
        wr(kPcieIntr2CpuClr, 0xFFFFFFFFu);
        wr(kPcieHardDebug, rd(kPcieHardDebug) | (1u << 1)); // SERDES_IDDQ = 0 / CLKREQ_DEBUG
        wr(kPcieRgr1SwInit1, rd(kPcieRgr1SwInit1) & ~0x1u);

        for (uint32_t i = 0; i < 100u; ++i) {
            if (link_active()) {
                link_up = true;
                break;
            }
            delay_ms(1u);
        }
        if (!link_up) return false;

        // Program RC bus numbers (primary=0, secondary=1, subordinate=1), memory window, and Bus Master.
        wr(0x18u, (1u << 16) | (1u << 8) | 0u);
        wr(0x20u, (0xFBF0u << 16) | 0xF800u);
        wr(0x04u, (rd(0x04u) & ~0xFFFFu) | 0x0006u); // Memory Space | Bus Master

        // Notify VideoCore firmware to load VL805 xHCI firmware on bus 1, dev 0, fn 0 (0x00100000).
        mbox.buf[0] = 7u * 4u;
        mbox.buf[1] = 0u;
        mbox.buf[2] = 0x00030058u; // RPI_FIRMWARE_NOTIFY_XHCI_RESET
        mbox.buf[3] = 4u;
        mbox.buf[4] = 4u;
        mbox.buf[5] = 0x00100000u; // (bus=1 << 20) | (dev=0 << 15) | (fn=0 << 12)
        mbox.buf[6] = 0u;
        (void)mbox.call(direct_base, 8u);
        delay_ms(5u);

        // Assign BAR0 of VL805 xHCI (bus 1, slot 0, fn 0) into the outbound window if unassigned.
        const uint32_t dev_id = cfg_read32(1, 0, 0, 0x00u);
        if (dev_id != 0xFFFFFFFFu) {
            const uint32_t bar0 = cfg_read32(1, 0, 0, 0x10u);
            if ((bar0 & ~0xFu) == 0u) {
                cfg_write32(1, 0, 0, 0x10u, kPcieBusWindow);
                if ((bar0 & 0x6u) == 0x4u) cfg_write32(1, 0, 0, 0x14u, 0u); // 64-bit BAR high
            }
            cfg_write32(1, 0, 0, 0x04u, cfg_read32(1, 0, 0, 0x04u) | 0x0006u);
        }
        return true;
    }

    uint32_t cfg_read32(uint8_t bus, uint8_t slot, uint8_t func, uint16_t offset) const {
        if (!base || offset >= 0x1000u) return 0xFFFFFFFFu;
        if (bus == 0) {
            if (slot != 0 || func != 0) return 0xFFFFFFFFu;
            return rd(offset & 0xFFCu);
        }
        if (!link_up || bus > 1 || slot != 0) return 0xFFFFFFFFu;
        wr(kPcieExtCfgIndex, (static_cast<uint32_t>(bus) << 20) | (static_cast<uint32_t>(slot) << 15) |
                                 (static_cast<uint32_t>(func) << 12));
        return rd(kPcieExtCfgData + (offset & 0xFFCu));
    }

    void cfg_write32(uint8_t bus, uint8_t slot, uint8_t func, uint16_t offset, uint32_t val) const {
        if (!base || offset >= 0x1000u) return;
        if (bus == 0) {
            if (slot == 0 && func == 0) wr(offset & 0xFFCu, val);
            return;
        }
        if (!link_up || bus > 1 || slot != 0) return;
        wr(kPcieExtCfgIndex, (static_cast<uint32_t>(bus) << 20) | (static_cast<uint32_t>(slot) << 15) |
                                 (static_cast<uint32_t>(func) << 12));
        wr(kPcieExtCfgData + (offset & 0xFFCu), val);
    }
};

} // namespace raspi4b
