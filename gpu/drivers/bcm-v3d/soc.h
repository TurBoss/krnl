// Broadcom V3D placement per SoC
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::v3d {

// One MMIO window from the hub on; offsets of the other blocks in it, 0 where the SoC lacks one.
// From the Linux device trees bcm2711.dtsi (gpu@7ec00000, pm) and bcm2712.dtsi (gpu@1002000000).
struct Soc {
    const char* compat;
    uint32_t ver;        // the version the device tree promises, IDENT must agree
    uint32_t core0;      // core 0 registers
    uint32_t asb;        // AXI bridge control of the V3D power domain
    uint32_t sms;        // 7.1 power sequencer
    uint32_t window;     // bytes the platform device has to cover
    uint32_t pm_grafx;   // power manager register with the V3D reset
    uint32_t fw_clock;   // firmware mailbox clock id (clk-raspberrypi V3D), 0: none
    uint32_t irq_lines;  // 1: hub and core share one line
};

inline constexpr Soc kSocs[] = {
    {"brcm,2711-v3d", 42, 0x4000, 0x11000, 0, 0x11024, 0x10c, 5, 1},
    {"brcm,2712-v3d", 71, 0x8000, 0, 0x30800, 0x30f00, 0x304, 5, 2},
};

inline bool str_same(const char* a, const char* b) {
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

inline const Soc* soc_of(const char* compat) {
    for (const Soc& s : kSocs)
        if (str_same(s.compat, compat)) return &s;
    return nullptr;
}

} // namespace fb::v3d
