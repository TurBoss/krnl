// Arm Mali power domains and GPU interrupt waits shared by Bifrost and Valhall
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/mali-common/regs.h"

namespace fb::mali_common {

// Polls GPU_IRQ_RAWSTAT for bit and clears it; yield runs every 256 polls.
template <class Yield> bool wait_gpu_irq(const Mmio& m, uint32_t bit, uint32_t spins, Yield&& yield) {
    for (uint32_t i = 0; i < spins; ++i) {
        if ((m.rd(kGpuIrqRawstat) & bit) != 0) {
            m.wr(kGpuIrqClear, bit);
            return true;
        }
        if ((i & 255u) == 255u) yield();
    }
    return false;
}

// Present, PWRON and READY register of a core type: shader, tiler or L2
struct Domain {
    uint32_t present, pwron, ready;
};
constexpr Domain kL2Domain{kL2PresentLo, kL2PwronLo, kL2ReadyLo};
constexpr Domain kTilerDomain{kTilerPresentLo, kTilerPwronLo, kTilerReadyLo};
constexpr Domain kShaderDomain{kShaderPresentLo, kShaderPwronLo, kShaderReadyLo};

// Powers all present cores of the domain (low word); true also when none is present.
template <class Yield> bool power_on(const Mmio& m, const Domain& d, uint32_t spins, Yield&& yield) {
    const uint32_t mask = m.rd(d.present);
    if (!mask) return true;
    m.wr(d.pwron, mask);
    for (uint32_t i = 0; i < spins; ++i) {
        if ((m.rd(d.ready) & mask) == mask) return true;
        if ((i & 255u) == 255u) yield();
    }
    return false;
}

} // namespace fb::mali_common
