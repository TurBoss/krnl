// Fixed hardware described by the FADT
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "acpi/core/fadt.h"

namespace acpi {

bool parse_fadt(const uint8_t* t, size_t len, Fadt& out) {
    const auto get = [&](size_t at, uint32_t bytes) {
        uint64_t v = 0;
        if (at + bytes <= len) for (uint32_t i = 0; i < bytes; ++i) v |= static_cast<uint64_t>(t[at + i]) << (8 * i);
        return v;
    };
    // The extended address counts when it is set, else the 32-bit port number.
    const auto block = [&](size_t port, size_t extended, uint32_t bytes) {
        Block b{kSystemIo, get(port, 4), bytes};
        if (const uint64_t a = get(extended + 4, 8)) b.space = static_cast<uint8_t>(get(extended, 1)), b.addr = a;
        if (!b.addr) b.len = 0;
        return b;
    };
    if (len < 116) return false;
    out = Fadt{};
    out.facs = get(132, 8) ? get(132, 8) : get(36, 4);
    out.dsdt = get(140, 8) ? get(140, 8) : get(40, 4);
    out.sci = static_cast<uint16_t>(get(46, 2));
    out.smi_command = static_cast<uint32_t>(get(48, 4));
    out.enable = t[52], out.pstates = t[55];
    out.flags = static_cast<uint32_t>(get(112, 4));
    if (out.hw_reduced()) return true;
    out.pm1_event[0] = block(56, 148, t[88]), out.pm1_event[1] = block(60, 160, t[88]);
    out.pm1_control[0] = block(64, 172, t[89]), out.pm1_control[1] = block(68, 184, t[89]);
    out.pm_timer = block(76, 208, t[91]);
    out.gpe[0] = block(80, 220, t[92]), out.gpe[1] = block(84, 232, t[93]);
    out.gpe1_base = t[94];
    return true;
}

} // namespace acpi
