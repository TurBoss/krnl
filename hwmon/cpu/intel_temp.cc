// intel-temp TjMax heuristics and target temperature (port of Linux drivers/hwmon/coretemp.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "cpu/intel_temp.h"
#include "cpu/intel_temp_tables.h"

namespace hwmon::intel_temp {

Tjmax adjust_tjmax(const cpu::CpuModel& m, const Access& a, uint32_t cpu) {
    Tjmax t;
    t.mc = 100000;
    int32_t tjmax_ee = 85000;
    bool usemsr_ee = true;
    uint64_t val = 0;

    // Explicit table entries override the heuristics: host bridge, model string, then model/stepping.
    if ((a.host_bridge_id & 0xFFFFu) == 0x8086u) {
        for (const TjmaxPci& p : kTjmaxPci) {
            if ((a.host_bridge_id >> 16) == p.device) return Tjmax{p.tjmax, false, false, false};
        }
    }
    for (const TjmaxId& p : kTjmaxId) {
        if (cpu::contains(m.brand, p.id)) return Tjmax{p.tjmax, false, false, false};
    }
    for (const TjmaxModel& p : kTjmaxModel) {
        if (m.vfm() == p.vfm && (p.stepping == kAnyStepping || p.stepping == m.stepping)) {
            return Tjmax{p.tjmax, false, false, false};
        }
    }

    // Early chips have no MSR for TjMax.
    if (m.vfm() == kVfmCore2Merom && m.stepping < 4) usemsr_ee = false;

    if (m.vfm() > kVfmCoreYonah && usemsr_ee) {
        // Mobile detection: MSR 0x17 bit 28 up to Penryn, platform id [52:50] on Penryn.
        if (!a.rdmsr || a.rdmsr(a.ctx, cpu, kMsrPlatformId, &val) != 0) {
            t.msr_warn = true;
            usemsr_ee = false;
        } else if (m.vfm() < kVfmCore2Penryn && (val & 0x10000000u) == 0) {
            usemsr_ee = false;
        } else {
            const uint32_t platform_id = static_cast<uint32_t>((val >> 50) & 0x7u);
            if (m.vfm() == kVfmCore2Penryn && (platform_id == 5 || platform_id == 7)) {
                tjmax_ee = 90000;
                t.mc = 105000;
            }
        }
    }

    if (usemsr_ee) {
        if (!a.rdmsr || a.rdmsr(a.ctx, cpu, kMsrExtConfig, &val) != 0) {
            t.msr_warn = true;
        } else if ((val & 0x40000000u) != 0) {
            t.mc = tjmax_ee;
        }
    } else if (t.mc == 100000) {
        t.relative = true;
    }
    return t;
}

Tjmax get_tjmax(const cpu::CpuModel& m, const Access& a, uint32_t cpu, int32_t force_c) {
    uint64_t v = 0;
    if (a.rdmsr && a.rdmsr(a.ctx, cpu, kMsrTempTarget, &v) == 0) {
        const uint32_t tj = static_cast<uint32_t>((v >> 16) & 0xFFu);
        if (tj != 0) return Tjmax{static_cast<int32_t>(tj) * 1000, true, false, false};
    }
    if (force_c != 0) return Tjmax{force_c * 1000, false, false, false};
    return adjust_tjmax(m, a, cpu);
}

bool ttarget_supported(const cpu::CpuModel& m) {
    return m.vfm() > kVfmCoreYonah && m.vfm() != kVfmAtomBonnell;
}

int32_t get_ttarget(const Access& a, uint32_t cpu, int32_t* out_mc) {
    uint64_t v = 0;
    if (!a.rdmsr) return -1;
    const int32_t rc = a.rdmsr(a.ctx, cpu, kMsrTempTarget, &v);
    if (rc != 0) return rc;
    const int32_t tjmax = static_cast<int32_t>((v >> 16) & 0xFFu);
    const int32_t offset = static_cast<int32_t>((v >> 8) & 0xFFu);
    *out_mc = (tjmax - offset) * 1000;
    return 0;
}

} // namespace hwmon::intel_temp
