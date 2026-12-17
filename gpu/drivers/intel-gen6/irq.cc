// Intel Gen6 to Gen7.5 interrupts: the CPU sleeps while it waits for a fence or a flip
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen6.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

constexpr uint32_t kSleepMs = 20, kMissed = 4;
constexpr uint32_t kNearUs = 1000, kSettleUs = 20; // polls for the end of the last requests, and of a flip after its interrupt

uint32_t flip_bit(const Device& d) { return 1u << (3 + 5 * (d.disp.pipe / reg::kPipeStride)); }

// The message goes out again only for interrupts that arrive with the switch on.
void acknowledge(Device& d) {
    d.wr(reg::kDeIer, 0);
    d.wr(reg::kDeIir, flip_bit(d));
    d.wr(reg::kGtIir, reg::kIrqRcs | reg::kIrqBcs);
    (void)d.rd(reg::kGtIir);
    d.wr(reg::kDeIer, reg::kIrqMaster | flip_bit(d));
}

// Until cond(), which the interrupt that the caller has unmasked announces; false: not within the time.
template <class Cond> bool sleep_until(Device& d, Cond&& cond, uint32_t timeout_us) {
    for (uint32_t ms = 0; ms < timeout_us / 1000;) {
        if (cond() || d.sys.stopping()) return true;
        const int32_t r = d.sys.irq_wait(d.irq.line, kSleepMs);
        acknowledge(d);
        ++d.irq.sleeps;
        if (r > 0) {
            d.irq.missed = 0;
            continue;
        }
        ms += kSleepMs;
        if (cond() && ++d.irq.missed >= kMissed) {
            d.log("irq: no interrupts arrive, waits poll, line ", d.irq.line);
            irq_stop(d);
            return true;
        }
    }
    return cond();
}

} // namespace

// Every fence ends with an interrupt, which each engine masks unless somebody waits for it.
void irq_start(Device& d, uint32_t line) {
    irq_stop(d);
    d.irq.line = line;
    if (!d.hsw() || !d.sys.irq_claim(line)) return d.log("irq: waits poll, line ", line);
    d.wr(reg::kDeImr, ~0u);
    d.wr(reg::kPmIer, 0);
    d.wr(reg::kSdeIer, 0);
    d.wr(reg::kGtImr, ~(reg::kIrqRcs | reg::kIrqBcs));
    d.wr(reg::kGtIer, reg::kIrqRcs | reg::kIrqBcs);
    acknowledge(d);
    d.irq.on = true, d.irq.missed = 0;
}

void irq_stop(Device& d) {
    if (!d.irq.on) return;
    d.wr(reg::kDeIer, 0);
    d.wr(reg::kDeImr, ~0u);
    d.wr(reg::kGtIer, 0);
    (void)d.rd(reg::kDeIer);
    d.irq.on = false;
}

bool irq_sleep(Engine& e, uint32_t seqno, uint32_t timeout_us) {
    Device& d = *e.d;
    const auto passed = [&] { return seqno_passed(e, seqno); };
    // A CPU takes long to wake, so it is awake before the last requests end.
    const auto near = [&] { return static_cast<int32_t>(seqno - seqno_done(e)) <= static_cast<int32_t>(d.irq.near); };
    if (near() && d.wait_for(passed, kNearUs)) return true;
    d.wr(e.base + reg::kImr, ~(e.render ? reg::kIrqRcs : reg::kIrqBcs));
    (void)d.rd(e.base + reg::kImr);
    (void)sleep_until(d, near, timeout_us);
    if (!d.wait_for(passed, kNearUs)) (void)sleep_until(d, passed, timeout_us);
    d.wr(e.base + reg::kImr, ~0u);
    return passed() || d.sys.stopping();
}

bool irq_flip(Device& d, uint32_t at, uint32_t timeout_us) {
    d.wr(reg::kDeImr, ~flip_bit(d));
    d.wr(d.disp.pipe + reg::kDspSurf, at);
    const auto live = [&] { return d.wait_for([&] { return d.rd(d.disp.pipe + reg::kDspSurfLive) == at; }, kSettleUs); };
    const bool done = sleep_until(d, live, timeout_us);
    d.wr(reg::kDeImr, ~0u);
    return done;
}

} // namespace fb::gen6
