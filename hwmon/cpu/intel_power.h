// Energy and idle state counters of Intel CPUs: which ones a model has and how they are read
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/hwmon.h"
#include "cpu/cpu_model.h"

namespace hwmon::intel_power {

inline constexpr uint32_t kMsrTsc          = 0x010;
inline constexpr uint32_t kMsrPkgCstConfig = 0x0E2;
inline constexpr uint32_t kMsrPkgThermStatus = 0x1B1;
inline constexpr uint32_t kMsrPowerUnit    = 0x606;
inline constexpr uint32_t kMsrPkgPowerLimit = 0x610;
inline constexpr uint32_t kMsrPkgPowerInfo = 0x614;

struct Counter {
    const char* name;
    uint32_t msr;
};

// Counters that end with an entry without a name.
struct PowerModel {
    uint32_t vfm;
    const Counter* states;        // of the package, in cycles of the TSC
    const Counter* core_states;
    const Counter* energy;        // 32 bits, in units of kMsrPowerUnit
    const char* const* limits;    // by kMsrPkgCstConfig[3:0], 16 entries, nullptr = reserved
    const Counter* reasons;       // registers that tell why a clock is below the requested one
};

const PowerModel* find_model(const cpu::CpuModel& m);

using ReadMsr = int32_t (*)(void* ctx, uint32_t cpu, uint32_t msr, uint64_t* out); // 0 or an error

// One line "key=value ..." without the line end; counters that cannot be read are left out:
//   package=0 cpu=0 tsc=N [limit=c7 locked=1 demote=c1,c3 undemote=c1] [tdp_mw=N] [shift=16 e_package=N ...] [c2=N ...]
//       [pl1_mw=N pl1_us=N pl2_mw=N pl2_us=N pl_locked=0] [by_package=power by_cores=pl1,current ... log_package=...]
//   core=0 cpu=0 tsc=N [c3=N ...]
// pl1 and pl2 are the limits of the package for the average power over that time, left out when off. by_ is what holds the
// clock back now, log_ what did since the firmware or an operating system cleared the bits; "none" if nothing.
// An energy counter has 32 bits and units of 2^-shift J. State counters have 64 bits and count like the TSC.
void format_package(const PowerModel& m, ReadMsr read, void* ctx, uint32_t package, uint32_t cpu, Sink sink, void* out);
void format_core(const PowerModel& m, ReadMsr read, void* ctx, uint32_t core, uint32_t cpu, Sink sink, void* out);

} // namespace hwmon::intel_power
