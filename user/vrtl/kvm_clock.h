// vrtl: the time for guests that know the clock of KVM
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "vm.h"

namespace vrtl {

// Nanoseconds since the start of the machine by the TSC, the same for all CPUs
class KvmClock {
public:
    void start(uint32_t tsc_khz);
    // Its MSRs; false for others
    bool msr(Vm& vm, uint32_t index, bool read, uint64_t& v) const;

private:
    uint64_t _tsc = 0, _realtime = 0; // at the start
    uint32_t _multiplier = 0;
    int8_t _shift = 0;
};

} // namespace vrtl
