// Collaborative processor performance control through the registers that _CPC describes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "power/cpu/registers.h"

namespace power {

// The entries of _CPC after the count and the revision. Performance has no unit, only the order counts.
enum class CpcField : uint8_t {
    kHighest, kNominal, kLowestNonlinear, kLowest, kGuaranteed, kDesired, kMinimum, kMaximum, kReductionTolerance, kTimeWindow,
    kCounterWrap, kReferenceCounter, kDeliveredCounter, kLimited, kEnable, kAutonomous, kAutonomousWindow, kEnergyPreference,
    kReference, kLowestMhz, kNominalMhz, kCount
};

struct CpcValue {
    Register reg;       // or, when it is not present,
    uint64_t num = 0;   // a constant
    bool given = false;
};

struct Cpc {
    CpcValue v[static_cast<size_t>(CpcField::kCount)];
    uint32_t cpu = 0;
    bool running = false;
    uint32_t highest = 0, nominal = 0, efficient = 0, lowest = 0;
    bool autonomous = false; // the platform chooses the speed, else the OS does with kDesired

    const CpcValue& operator[](CpcField f) const { return v[static_cast<size_t>(f)]; }
    CpcValue& operator[](CpcField f) { return v[static_cast<size_t>(f)]; }

    bool parse(acpi::Reader r);
    bool read_range(Registers& regs);
    bool get(Registers& regs, CpcField f, uint32_t& out) const;
    bool put(Registers& regs, CpcField f, uint64_t x) const; // reaches the platform with Registers::commit()
};

// Turns the control on for all CPUs, with the full range; the preference counts for the autonomous selection. The
// steps are done for all CPUs together, as each command to a platform channel takes time. Returns how many run.
size_t start_cpc(Registers& regs, Cpc* cpus, size_t count, uint8_t preference);

} // namespace power
