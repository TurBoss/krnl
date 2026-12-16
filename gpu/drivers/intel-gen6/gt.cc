// Intel Gen6 to Gen7.5 GT power and clocks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen6.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

constexpr uint32_t kAckUs = 50000;

bool wake(Device& d, uint32_t set, uint32_t ack, bool masked) {
    if (!d.wait(ack, 1, 0, kAckUs)) d.log("gt: forcewake still acknowledged from before"); // the firmware may hold it
    d.wr(set, masked ? intel::masked_en(1) : 1);
    return d.wait(ack, 1, 1, kAckUs);
}

} // namespace

void Device::fifo_wait() const {
    constexpr uint32_t kFree = 0x7f, kReserved = 20, kTimeoutUs = 10000;
    if (!fifo_free && !wait_for([&] {
            const uint32_t n = rd(reg::kGtFifoCtl) & kFree;
            return n > kReserved ? (fifo_free = n - kReserved) != 0 : false;
        }, kTimeoutUs)) {
        log("gt: register write queue full");
        return;
    }
    --fifo_free;
}

// Keeps the GT awake for as long as the driver runs: register writes to a sleeping GT are lost.
bool forcewake_get(Device& d) {
    bool ok;
    if (d.hsw()) {
        ok = wake(d, reg::kForcewakeMt, reg::kForcewakeAckHsw, true);
    } else {
        ok = d.gen7() && wake(d, reg::kForcewakeMt, reg::kForcewakeAckMt, true) && (d.rd(reg::kEcobus) & 1u << 5);
        if (!ok) ok = wake(d, reg::kForcewake, reg::kForcewakeAck, false);
    }
    // The threads need a moment longer than the acknowledge (WaRsForcewakeWaitTC0).
    if (!ok || !d.wait(reg::kGtThreadStatus, 7, 0, kAckUs)) return d.fail("gt: no forcewake acknowledge");
    return true;
}

// Without a request the GT stays at the slowest clock. An idle GT gates its clocks at any frequency.
void clocks_init(Device& d) {
    const uint32_t cap = d.rd(reg::kRpStateCap), rp0 = cap & 0xff;
    if (!rp0) return;
    d.wr(reg::kRpDownTimeout, 50000);
    d.wr(reg::kRpIdleHyst, 10);
    d.wr(reg::kRpnSwReq, d.hsw() ? rp0 << 24 : rp0 << 25);
    d.log("gt: RP0 in 50 MHz steps ", rp0, " RPn ", cap >> 16 & 0xff);
}

} // namespace fb::gen6
