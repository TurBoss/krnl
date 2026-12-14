// Intel coretemp decode logic: TjMax selection and digital thermal sensor readout (Linux coretemp.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "cpu/cpu_model.h"

namespace hwmon::coretemp {

inline constexpr uint32_t kMsrPlatformId     = 0x017;
inline constexpr uint32_t kMsrExtConfig      = 0x0EE;
inline constexpr uint32_t kMsrThermStatus    = 0x19C;
inline constexpr uint32_t kMsrTempTarget     = 0x1A2;
inline constexpr uint32_t kMsrPkgThermStatus = 0x1B1;

// MSR and PCI sources for the TjMax logic, kernel ops in the driver and recorded values in tests.
struct Access {
    void*    ctx = nullptr;
    int32_t  (*rdmsr)(void* ctx, uint32_t cpu, uint32_t msr, uint64_t* out) = nullptr; // 0 or error
    uint32_t host_bridge_id = ~0u; // 00:00.0 config dword 0: vendor | device << 16
};

struct Tjmax {
    int32_t mc = 0;          // millidegrees C
    bool    from_msr = false;// MSR_TEMPERATURE_TARGET provided it (re-read on every access, like Linux)
    bool    relative = false;// desktop heuristic fallback: values are relative to an assumed 100 C
    bool    msr_warn = false;// MSR 0x17 or 0xEE was unreadable
};

// CPUID.06H:EAX[0] DTS (X86_FEATURE_DTHERM) and [6] PTM (X86_FEATURE_PTS).
inline bool has_dts(const cpu::CpuModel& m) { return m.vendor == cpu::Vendor::kIntel && (m.leaf6_eax & 1u) != 0; }
inline bool has_pts(const cpu::CpuModel& m) { return (m.leaf6_eax & (1u << 6)) != 0; }

// Fallback for CPUs without a readable TjMax (adjust_tjmax()).
Tjmax adjust_tjmax(const cpu::CpuModel& m, const Access& a, uint32_t cpu);

// get_tjmax(): MSR_TEMPERATURE_TARGET[23:16], else force_c (if non-zero), else adjust_tjmax().
Tjmax get_tjmax(const cpu::CpuModel& m, const Access& a, uint32_t cpu, int32_t force_c = 0);

// get_ttarget(): TjMax - MSR_TEMPERATURE_TARGET[15:8]; only for a dynamic TjMax.
bool ttarget_supported(const cpu::CpuModel& m);
int32_t get_ttarget(const Access& a, uint32_t cpu, int32_t* out_mc);

// IA32_(PACKAGE_)THERM_STATUS fields.
struct Status {
    int32_t temp_mc;   // TjMax - digital readout [22:16] (Linux masks 8 bits)
    bool    valid;     // reading valid [31]
    bool    crit_alarm;// critical temperature status [5]
};

inline Status decode_status(int32_t tjmax_mc, uint64_t v) {
    const uint32_t lo = static_cast<uint32_t>(v);
    return Status{tjmax_mc - static_cast<int32_t>((lo >> 16) & 0xFFu) * 1000, (lo >> 31) != 0, ((lo >> 5) & 1u) != 0};
}

} // namespace hwmon::coretemp
