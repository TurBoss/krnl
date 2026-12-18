// Userspace vDSO clock data layout and lock-free monotonic clock reader
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "syscall.h"

namespace abi {

constexpr uintptr_t kX86VdsoAddr        = 0xFF000000u;
constexpr uintptr_t kX86VdsoClockOffset = 0x40u;
constexpr uint32_t  kVdsoClockMagic     = 0x4B564453u; // "KVDS"

enum class VdsoTscMode : uint32_t {
    kNone        = 0,
    kRdtsc       = 1,
    kLfenceRdtsc = 2,
    kRdtscp      = 3,
};

struct alignas(64) VdsoClockData {
    uint32_t magic;       // kVdsoClockMagic when initialized by kernel
    uint32_t seq;         // seqlock: even = stable, odd = update in progress
    uint32_t tsc_mode;    // VdsoTscMode (0 = inactive -> fall back to /dev/time)
    uint32_t ns_mult;     // delta_ns = (delta_cycles * ns_mult) >> ns_shift
    uint32_t ns_shift;    // 0..63
    uint32_t base_nsec;   // nanoseconds [0..999999999] at calibration snapshot
    uint64_t base_cycles; // TSC at calibration snapshot
    uint64_t base_sec;    // whole seconds at calibration snapshot
};

#if defined(__i386__)
namespace vdso_detail {

inline uint64_t read_tsc(uint32_t mode) {
    uint32_t lo = 0, hi = 0;
    if (mode == static_cast<uint32_t>(VdsoTscMode::kRdtscp)) {
        asm volatile(".byte 0x0f, 0x01, 0xf9" : "=a"(lo), "=d"(hi) : : "ecx", "memory");
    } else if (mode == static_cast<uint32_t>(VdsoTscMode::kLfenceRdtsc)) {
        asm volatile(".byte 0x0f, 0xae, 0xe8\n\trdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    } else {
        asm volatile("rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    }
    return (static_cast<uint64_t>(hi) << 32) | lo;
}

inline uint64_t scale_cycles(uint64_t cycles, uint32_t mult, uint32_t shift) {
    const uint64_t lo = (cycles & 0xFFFFFFFFULL) * mult;
    const uint64_t hi = (cycles >> 32) * mult;
    if (shift >= 32u) {
        return (hi + (lo >> 32)) >> (shift - 32u);
    }
    return (hi << (32u - shift)) + (lo >> shift);
}

} // namespace vdso_detail

inline bool vdso_monotonic_timespec(uint64_t* out_sec, uint32_t* out_nsec) {
    const auto* v = reinterpret_cast<const VdsoClockData*>(kX86VdsoAddr + kX86VdsoClockOffset);
    if (__atomic_load_n(&v->magic, __ATOMIC_ACQUIRE) != kVdsoClockMagic) return false;
    for (;;) {
        const uint32_t s0 = __atomic_load_n(&v->seq, __ATOMIC_ACQUIRE);
        if (s0 & 1u) {
            asm volatile("pause" ::: "memory");
            continue;
        }
        const uint32_t mode = v->tsc_mode;
        const uint32_t ns_mult = v->ns_mult;
        const uint32_t ns_shift = v->ns_shift;
        const uint32_t base_nsec = v->base_nsec;
        const uint64_t base_cycles = v->base_cycles;
        const uint64_t base_sec = v->base_sec;
        if (mode == 0u || ns_mult == 0u || ns_shift > 63u) {
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&v->seq, __ATOMIC_RELAXED) == s0) return false;
            continue;
        }
        const uint64_t c = vdso_detail::read_tsc(mode);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&v->seq, __ATOMIC_RELAXED) != s0) continue;
        const uint64_t delta_c = static_cast<int64_t>(c - base_cycles) > 0 ? (c - base_cycles) : 0ULL;
        uint64_t nsec = static_cast<uint64_t>(base_nsec) + vdso_detail::scale_cycles(delta_c, ns_mult, ns_shift);
        uint64_t sec = base_sec;
        if (nsec >= 1000000000ULL) {
            if (nsec < 2000000000ULL) {
                ++sec;
                nsec -= 1000000000ULL;
            } else {
                uint32_t rem = 0;
                sec += divmod_u64_u32(nsec, 1000000000u, &rem);
                nsec = rem;
            }
        }
        *out_sec = sec;
        *out_nsec = static_cast<uint32_t>(nsec);
        return true;
    }
}

inline bool vdso_monotonic_us(uint64_t* out_us) {
    uint64_t sec = 0;
    uint32_t nsec = 0;
    if (!vdso_monotonic_timespec(&sec, &nsec)) return false;
    *out_us = sec * 1000000ULL + (nsec / 1000u);
    return true;
}
#else
inline bool vdso_monotonic_timespec(uint64_t*, uint32_t*) { return false; }
inline bool vdso_monotonic_us(uint64_t*) { return false; }
#endif

} // namespace abi
