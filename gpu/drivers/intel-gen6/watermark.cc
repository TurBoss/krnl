// Intel Gen6 watermarks for memory self refresh
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen6.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

constexpr uint32_t kCpp = 4, kLevels = 2; // i915 leaves LP3 off, it can lose interrupts

struct Timing {
    uint32_t khz, htotal, width;
};

uint32_t div_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

// FIFO entries of 64 bytes that last for a latency in 0.1 us: ilk_compute_pri_wm() of i915
uint32_t plane_entries(const Timing& t, uint32_t latency) {
    const uint32_t lines = latency * t.khz / (t.htotal * 10000) + 1;
    const uint32_t by_rate = div_up(div_up(t.khz * kCpp * latency, 10000), 64) + 2;
    const uint32_t by_line = div_up(lines * t.width * kCpp, 64) + 2;
    return by_rate < by_line ? by_rate : by_line;
}

uint32_t underrun_bit(const Device& d) { return 1u << 8 * (d.disp.pipe / reg::kPipeStride); }

// The identity register latches underruns once they are unmasked, also without an interrupt.
void underruns_watch(Device& d) {
    const uint32_t bit = underrun_bit(d);
    d.rmw(reg::kDeIer, bit, 0);
    d.wr(reg::kDeIir, bit);
    d.rmw(reg::kDeImr, bit, 0);
    d.disp.underrun = false;
}

bool one_plain_pipe(const Device& d) {
    uint32_t pipes = 0;
    for (uint32_t i = 0; i < 2; ++i) pipes += d.rd(i * reg::kPipeStride + reg::kPipeConf) >> 31;
    const uint32_t fitter = reg::kPfCtl + d.disp.pipe / reg::kPipeStride * reg::kPfStride;
    return pipes == 1 && !(d.rd(fitter) >> 31) && !(d.rd(d.disp.pipe + reg::kDvsCntr) >> 31);
}

} // namespace

bool underrun_seen(Device& d) {
    const uint32_t bit = underrun_bit(d);
    if (d.rd(reg::kDeIir) & bit) d.disp.underrun = true, d.wr(reg::kDeIir, bit);
    return d.disp.underrun;
}

void watermarks(Device& d, bool on) {
    constexpr uint32_t kMaxEntries = 511, kMaxFbc = 15, kLeastWm0 = 12, kLeastLp = 3;
    if (!d.snb()) return d.log("display: self refresh is for Sandy Bridge only");
    for (uint32_t i = 3; i--;) d.rmw(reg::kWmLp1 + 4 * i, reg::kWmLpEnable, 0);
    d.disp.self_refresh = false;
    if (!on) return;
    const Display& s = d.disp;
    if (!s.refresh || !one_plain_pipe(d)) return d.log("display: no self refresh in this configuration");
    const uint32_t htotal = (d.rd(s.trans + reg::kHtotal) >> 16) + 1, vtotal = (d.rd(s.trans + reg::kVtotal) >> 16) + 1;
    const Timing t{div_up((s.refresh + 1) * htotal * vtotal, 1000), htotal, s.width};
    const uint32_t memory = d.rd(reg::kMemLatency);
    uint32_t level[kLevels];
    for (uint32_t i = 0; i < kLevels; ++i) {
        uint32_t latency = memory >> 8 * (i + 1) & 0x3f; // in steps of 0.5 us
        if (!latency) return d.log("display: no memory latency from the firmware");
        if ((memory & 0x3f) < kLeastWm0 && latency < kLeastLp) latency = kLeastLp; // snb_wm_latency_quirk()
        const uint32_t entries = plane_entries(t, latency * 5), fbc = div_up(entries * 64, t.width * kCpp) + 2;
        if (entries > kMaxEntries) return d.log("display: FIFO too small for self refresh ", entries);
        level[i] = reg::kWmLpEnable | latency << 24 | (fbc > kMaxFbc ? 0 : fbc) << 20 | entries << 8;
    }
    underruns_watch(d);
    d.rmw(reg::kDispChicken1, 0, 3u << 21);
    d.rmw(reg::kDispChicken2, 0, 3u << 21);
    d.rmw(reg::kDispClockGate, 0, 1u << 5 | 1u << 7);
    for (uint32_t i = 0; i < kLevels; ++i) d.wr(reg::kWmLp1 + 4 * i, level[i]);
    d.disp.self_refresh = true;
    d.log("display: self refresh levels ", level[0], " ", level[1]);
}

} // namespace fb::gen6
