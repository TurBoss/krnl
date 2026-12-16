// Pipe sampler units onto the 16 TIC / TSC bindings per stage of G80 and GF100
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"
#include <stdint.h>

namespace fb::nv {

inline constexpr uint32_t kHwUnits = 16; // TEX_LIMITS 0x54: 16 samplers per stage

// Pipe sampler units go up to 31: units from 16 up take bindings the program leaves free (GL reports 16 units
// per stage, so they fit). map: IR unit -> binding, src[binding]: pipe unit; false if more than 16 are used.
inline bool map_units(const gpu::shader::Module& m, uint8_t (&map)[32], uint8_t (&src)[kHwUnits], bool& remap) {
    uint32_t used = 0;
    for (const gpu::shader::Sampler& sp : m.samplers) used |= sp.unit < 32 ? 1u << sp.unit : 0u;
    for (const gpu::shader::Inst& i : m.code)
        if (gpu::shader::op_info(i.op).cls == gpu::shader::OpClass::kTex && i.unit < 32) used |= 1u << i.unit;
    remap = (used >> kHwUnits) != 0;
    uint32_t taken = used & ((1u << kHwUnits) - 1);
    for (uint32_t u = 0; u < 32; ++u) map[u] = static_cast<uint8_t>(u < kHwUnits ? u : 0);
    for (uint32_t u = 0; u < kHwUnits; ++u) src[u] = static_cast<uint8_t>(u);
    for (uint32_t u = kHwUnits; u < 32; ++u) {
        if (!(used >> u & 1)) continue;
        uint32_t f = 0;
        while (f < kHwUnits && (taken >> f & 1)) ++f;
        if (f == kHwUnits) return false;
        taken |= 1u << f, map[u] = static_cast<uint8_t>(f), src[f] = static_cast<uint8_t>(u);
    }
    return true;
}

} // namespace fb::nv
