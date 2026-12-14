// amd-temp model configuration and erratum 319 check (port of Linux drivers/hwmon/k10temp.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "cpu/amd_temp.h"
#include "cpu/amd_temp_tables.h"

namespace hwmon::amd_temp {

namespace {

void ccd(Config& c, uint32_t offset, uint32_t limit) {
    c.ccd_offset = offset;
    c.ccd_limit = limit;
}

bool in(uint32_t v, uint32_t lo, uint32_t hi) { return v >= lo && v <= hi; }

} // namespace

Config configure(const cpu::CpuModel& m) {
    Config c;
    c.disp_negative = m.family == 0x17 && cpu::contains(m.brand, "3255");
    c.is_zen = (m.vendor == cpu::Vendor::kAmd && m.family >= 0x17) ||
               (m.vendor == cpu::Vendor::kHygon && m.family == 0x18);
    if (c.is_zen) {
        c.path = Path::kSmn;
        c.temp_adjust_mask = kCurTempRangeSel;
    } else if (m.family == 0x15 && ((m.model & 0xF0u) == 0x60 || (m.model & 0xF0u) == 0x70)) {
        c.path = Path::kNbF0;
        c.has_htc = true;
    } else {
        c.path = Path::kPciF3;
        c.has_htc = true;
    }

    const uint32_t mo = m.model;
    if (m.family == 0x17 || m.family == 0x18) {
        if (mo == 0x01 || mo == 0x08 || mo == 0x11 || mo == 0x18) ccd(c, 0x154, 4);          // Zen, Zen+, APUs
        else if (mo == 0x31 || mo == 0x47 || mo == 0x60 || mo == 0x68 || mo == 0x71) ccd(c, 0x154, 8); // Zen2
        else if (in(mo, 0xA0, 0xAF)) ccd(c, 0x300, 8);
    } else if (m.family == 0x19) {
        if (in(mo, 0x00, 0x01) || mo == 0x08 || mo == 0x21 || in(mo, 0x50, 0x5F)) ccd(c, 0x154, 8); // Zen3
        else if (in(mo, 0x40, 0x4F)) ccd(c, 0x300, 8);                                          // Yellow Carp
        else if (in(mo, 0x60, 0x7F)) ccd(c, 0x308, 8);
        else if (in(mo, 0x10, 0x1F) || in(mo, 0xA0, 0xAF)) ccd(c, 0x300, 12);
    } else if (m.family == 0x1A) {
        if (in(mo, 0x40, 0x4F)) ccd(c, 0x308, 8);                                               // Zen5 desktop
    }

    for (const TctlOffset& e : kTctlOffsets) {
        if (m.family == e.family && cpu::contains(m.brand, e.id)) {
            c.show_tdie = true;
            c.temp_offset = e.offset;
            break;
        }
    }
    return c;
}

bool has_erratum_319(const cpu::CpuModel& m, uint32_t dram_cfg_high) {
    if (m.family != 0x10) return false;
    const uint32_t pkg_type = m.ext1_ebx & 0xF0000000u;
    if (pkg_type == 0x00000000u) return true;   // socket F
    if (pkg_type != 0x10000000u) return false;  // not AM2+/AM3
    if ((dram_cfg_high & (1u << 8)) != 0) return false; // DDR3 implies AM3
    return m.model < 4 || (m.model == 4 && m.stepping <= 2);
}

bool match_pci(uint16_t vendor, uint16_t device) {
    for (const PciId& p : kPciIds) {
        if (p.vendor == vendor && p.device == device) return true;
    }
    return false;
}

} // namespace hwmon::amd_temp
