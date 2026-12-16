// Pipe sampler units onto the TIC / TSC bindings per stage of G80 and GF100
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"
#include <stdint.h>

namespace fb::nv {

inline constexpr uint32_t kHwUnits = 16; // TEX_LIMITS: 16 samplers per stage

// Pipe sampler units go up to 31: units from 16 up take bindings the program leaves free. With N > kHwUnits,
// bindings kHwUnits..N-1 have a TIC but no TSC: units only fetched or size-queried go there first, and low
// fetch-only units move there when a sampling unit needs their binding. map: IR unit -> binding,
// src[binding]: pipe unit; false if the units do not fit.
template <uint32_t N>
inline bool map_units(const gpu::shader::Module& m, uint8_t (&map)[32], uint8_t (&src)[N], bool& remap) {
    static_assert(N >= kHwUnits && N <= 32);
    using gpu::shader::Op;
    uint32_t used = 0, sampled = 0;
    for (const gpu::shader::Sampler& sp : m.samplers) used |= sp.unit < 32 ? 1u << sp.unit : 0u;
    for (const gpu::shader::Inst& i : m.code)
        if (gpu::shader::op_info(i.op).cls == gpu::shader::OpClass::kTex && i.unit < 32)
            used |= 1u << i.unit, sampled |= i.op != Op::kTxf && i.op != Op::kTxs ? 1u << i.unit : 0u;
    sampled |= N == kHwUnits ? used : 0u; // without fetch bindings every unit is a sampler binding
    uint32_t taken = used & ((1u << kHwUnits) - 1), low_fetch = taken & ~sampled;
    for (uint32_t u = 0; u < 32; ++u) map[u] = static_cast<uint8_t>(u < kHwUnits ? u : 0);
    for (uint32_t u = 0; u < N; ++u) src[u] = static_cast<uint8_t>(u < kHwUnits ? u : 0);
    auto free_bind = [&](uint32_t lo, uint32_t hi) {
        uint32_t f = lo;
        while (f < hi && (taken >> f & 1)) ++f;
        return f;
    };
    auto bind = [&](uint32_t u, uint32_t f) { taken |= 1u << f, map[u] = static_cast<uint8_t>(f), src[f] = static_cast<uint8_t>(u); };
    for (uint32_t u = kHwUnits; u < 32; ++u) {
        if (!(sampled >> u & 1)) continue;
        uint32_t f = free_bind(0, kHwUnits);
        if (f == kHwUnits) { // evict a low fetch-only unit to a fetch binding
            const uint32_t v = __builtin_ctz(low_fetch | 1u << kHwUnits);
            const uint32_t g = free_bind(kHwUnits, N);
            if (v == kHwUnits || g == N) return false;
            low_fetch &= ~(1u << v);
            bind(v, g);
            f = v;
        }
        bind(u, f);
    }
    for (uint32_t u = kHwUnits; u < 32; ++u) {
        if (!(used >> u & 1) || (sampled >> u & 1)) continue;
        uint32_t f = free_bind(kHwUnits, N);
        if (f == N && (f = free_bind(0, kHwUnits)) == kHwUnits) return false;
        bind(u, f);
    }
    remap = false;
    for (uint32_t u = 0; u < 32; ++u) remap |= (used >> u & 1) && map[u] != u;
    return true;
}

} // namespace fb::nv
