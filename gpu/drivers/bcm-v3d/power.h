// Broadcom V3D power domain and reset sequences
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/bcm-v3d/regs.h"
#include "drivers/bcm-v3d/soc.h"

namespace fb::v3d {

// Io provides pm_rd/pm_wr (power manager), asb_rd/asb_wr (AXI bridge), sms_rd/sms_wr, clock(on) through the
// firmware, delay_us and now_us. The order follows the BCM2711 power domain driver of Linux (bcm2835-power.c).
template <class Io> bool wait_us(Io& io, uint32_t us, auto done) {
    const uint64_t end = io.now_us() + us;
    for (;;) {
        if (done()) return true;
        if (io.now_us() > end) return done();
    }
}

template <class Io> void pm_update(Io& io, uint32_t reg, uint32_t set, uint32_t clear) {
    io.pm_wr(reg, pm::kPassword | ((io.pm_rd(reg) & 0x00ffffffu & ~clear) | set));
}

// Request (stop) or release the bridge and wait for its acknowledge to follow
template <class Io> bool asb_stop(Io& io, uint32_t reg, bool stop) {
    const uint32_t v = io.asb_rd(reg) & 0x00ffffffu;
    io.asb_wr(reg, pm::kPassword | (stop ? v | pm::kAsbReqStop : v & ~pm::kAsbReqStop));
    return wait_us(io, 100, [&] { return ((io.asb_rd(reg) & pm::kAsbAck) != 0) == stop; });
}

template <class Io> bool power_on(Io& io, const Soc& soc) {
    if (!io.clock(true)) return false;
    io.delay_us(1); // 32 clocks for the reset to reach every block
    io.clock(false);
    pm_update(io, soc.pm_grafx, pm::kV3dResetN, 0);
    if (!io.clock(true)) return pm_update(io, soc.pm_grafx, 0, pm::kV3dResetN), false;
    auto undo = [&] { return io.clock(false), pm_update(io, soc.pm_grafx, 0, pm::kV3dResetN), false; };
    if (soc.asb) {
        if (!asb_stop(io, pm::kAsbV3dMaster, false)) return undo();
        if (!asb_stop(io, pm::kAsbV3dSlave, false)) return asb_stop(io, pm::kAsbV3dMaster, true), undo();
    }
    if (soc.sms) {
        io.sms_wr(sms::kTeeCs, sms::kClearPowerOff);
        if (!wait_us(io, 100000, [&] { return sms::state(io.sms_rd(sms::kTeeCs)) == sms::kIdle; })) return undo();
    }
    return true;
}

template <class Io> bool power_off(Io& io, const Soc& soc) {
    if (soc.sms) {
        io.sms_wr(sms::kTeeCs, sms::kPowerOff);
        (void)wait_us(io, 100000, [&] { return sms::state(io.sms_rd(sms::kTeeCs)) == sms::kPowerOffState; });
    }
    if (soc.asb) {
        if (!asb_stop(io, pm::kAsbV3dSlave, true)) return false;
        if (!asb_stop(io, pm::kAsbV3dMaster, true)) return asb_stop(io, pm::kAsbV3dSlave, false), false;
    }
    io.clock(false);
    pm_update(io, soc.pm_grafx, 0, pm::kV3dResetN);
    return true;
}

// 7.1 resets the core through the sequencer, without the power domain (Linux v3d_reset_sms)
template <class Io> bool sms_reset(Io& io) {
    io.sms_wr(sms::kReeCs, sms::kStartReset);
    return wait_us(io, 100000, [&] {
        const uint32_t s = sms::state(io.sms_rd(sms::kReeCs));
        return s != sms::kIsolatingForReset && s != sms::kResetting;
    });
}

} // namespace fb::v3d
