// Intel Gen6 to Gen7.5 GT power and clocks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen6.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

constexpr uint32_t kAckUs = 50000;
constexpr uint32_t kStepMhz = 50;

template <class... T> void add(gpu::Vec<char>& out, const char* key, T... value) {
    char buf[48];
    size_t n = usr::append_str(buf, 0, key);
    ((n = usr::append_uint(buf, n, value)), ...);
    (void)out.append(buf, n);
}

void status_hook(FbDev* self, gpu::Vec<char>& out) {
    const Device& d = dev(self);
    const uint32_t stat = d.rd(reg::kRpStat);
    (void)out.append(" pipe=", 6);
    (void)out.push(static_cast<char>('A' + d.disp.pipe / reg::kPipeStride));
    add(out, " scanline=", d.rd(reg::kScanline + d.disp.pipe) & 0x1fff);
    const Engine* const engines[] = {d.rcs, d.bcs};
    for (const Engine* e : engines) {
        if (!e) continue;
        (void)out.push(' '), (void)out.append(e->name, 3);
        (void)out.append(e->ok ? "=up" : "=down", e->ok ? 3 : 5);
        (void)out.push(' '), (void)out.append(e->name, 3);
        add(out, "_seqno=", e->seqno);
    }
    add(out, " gt_mhz=", (stat >> (d.hsw() ? 7 : 8) & 0x7f) * kStepMhz);
    add(out, " gt_request_mhz=", d.power.clock * kStepMhz);
}

bool set_hook(FbDev* self, const char* key, size_t len, uint32_t value) {
    Device& d = dev(self);
    constexpr char kClock[] = "clock_saving";
    if (len != sizeof(kClock) - 1 || __builtin_memcmp(key, kClock, len) != 0) return false;
    d.power.clock_saving = value != 0;
    if (!value) clock_request(d, d.power.rp0);
    return true;
}

bool rest_hook(FbDev* self) {
    Device& d = dev(self);
    Engine* const engines[] = {d.rcs, d.bcs};
    for (Engine* e : engines)
        if (e && !engine_poll(*e, request_seqno(*e))) return false;
    if (d.power.clock_saving) clock_request(d, d.power.rpn);
    return true;
}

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

void clock_request(Device& d, uint32_t steps) {
    if (!steps || steps == d.power.clock) return;
    d.wr(reg::kRpnSwReq, d.hsw() ? steps << 24 : steps << 25);
    d.power.clock = steps;
}

// Without a request the GT stays at the slowest clock.
void clocks_init(Device& d) {
    const uint32_t cap = d.rd(reg::kRpStateCap);
    d.power.rp0 = cap & 0xff, d.power.rpn = cap >> 16 & 0xff;
    if (!d.power.rp0) return;
    d.wr(reg::kRpDownTimeout, 50000);
    d.wr(reg::kRpIdleHyst, 10);
    clock_request(d, d.power.rp0);
    d.log("gt: RP0 in 50 MHz steps ", d.power.rp0, " RPn ", d.power.rpn);
}

void power_hook(Device& d) {
    d.hw_status = status_hook;
    d.hw_set = set_hook;
    d.hw_rest = rest_hook;
}

} // namespace fb::gen6
