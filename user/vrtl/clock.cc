// vrtl: the host's time
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "clock.h"

#include "libc/poll.h"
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
#if defined(__x86_64__) || defined(__i386__)
    auto cpuid = [](uint32_t leaf, uint32_t& a, uint32_t& b, uint32_t& c, uint32_t& d) {
        a = leaf, c = 0;
        asm volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    };
    uint32_t a = 0, b = 0, c = 0, d = 0;
    cpuid(0, a, b, c, d);
    const uint32_t max_leaf = a;
    if (max_leaf >= 0x15) {
        cpuid(0x15, a, b, c, d);
        if (a && b && c) {
            const uint64_t khz = uint64_t{c} * b / a / 1000u;
            if (khz > 0 && khz <= 0xFFFFFFFFu) return static_cast<uint32_t>(khz);
        }
    }
    if (max_leaf >= 0x16) {
        cpuid(0x16, a, b, c, d);
        const uint32_t mhz = a & 0xFFFFu;
        if (mhz) return mhz * 1000u;
    }
#endif
    const uint64_t t0 = now_ns(), c0 = rdtsc();
    poll(nullptr, 0, 5);
    const uint64_t t1 = now_ns(), c1 = rdtsc();
    if (t1 <= t0 || c1 <= c0) return 1u;
    const uint64_t dt = t1 - t0, dc = c1 - c0;
    const uint64_t khz = dc / dt * 1'000'000u + dc % dt * 1'000'000u / dt;
    return khz == 0 ? 1u : khz > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(khz);
}

} // namespace vrtl
