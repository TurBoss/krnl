// Idle states that drivers add by writing to /proc/cpuidle, requires kCapSuper
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

// An idle state described by the firmware.
struct IdleStateSpec {
    enum Method : uint8_t { kMwait, kIoPort };
    char name[8];
    uint32_t latency_us;
    uint32_t residency_us;
    uint32_t arg;  // MWAIT hint or I/O port
    uint8_t method;
    bool deep;     // beyond clock gating: timers may stop
};

} // namespace abi
