// vrtl: why a machine stopped
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace vrtl {

enum Stop : uint32_t { kNone, kPowerOff, kReset, kHalted, kQuit, kError };

inline const char* stop_name(Stop s) {
    switch (s) {
    case kPowerOff: return "powered off";
    case kReset: return "reset";
    case kHalted: return "halted";
    case kQuit: return "ended";
    default: return "failed";
    }
}

} // namespace vrtl
