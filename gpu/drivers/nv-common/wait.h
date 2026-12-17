// NVIDIA GPU drivers: blocking waits that tell the kernel the server still works
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/nv_mmio.h"

namespace fb::nv {

// At least this often while a wait blocks; each wait keeps its own time limit
inline constexpr uint64_t kStillWorkingNs = 1000 * kMsec;

// For loops of their own: told is the PTIMER time of the last call (0 before the first look)
inline void still_working(const Sys& s, uint64_t now, uint64_t& told) {
    if (!told) told = now;
    else if (now - told >= kStillWorkingNs) s.still_working(), told = now;
}

// Mmio::wait that keeps the clients waiting meanwhile
template <class Cond> [[nodiscard]] bool wait_working(const Mmio& m, const Sys& s, uint64_t timeout_ns, Cond&& cond) {
    const uint64_t start = m.ns(), end = start + timeout_ns;
    uint64_t told = start;
    while (!cond()) {
        const uint64_t now = m.ns();
        if (now > end) return cond();
        still_working(s, now, told);
    }
    return true;
}

} // namespace fb::nv
