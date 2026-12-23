// vrtl: the host's time
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "clock.h"

#include "libc/time.h"

namespace vrtl {

uint64_t now_ns() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1'000'000'000u + static_cast<uint64_t>(t.tv_nsec);
}

uint64_t rdtsc() {
    uint32_t lo, hi;
    asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return static_cast<uint64_t>(hi) << 32 | lo;
}

uint32_t measure_tsc_khz() {
    const uint64_t t0 = now_ns(), c0 = rdtsc();
    uint64_t t1 = t0;
    while (t1 - t0 < 20'000'000) t1 = now_ns();
    return static_cast<uint32_t>((rdtsc() - c0) * 1'000'000u / (t1 - t0));
}

} // namespace vrtl
