// ISA-agnostic native JIT compiler for 3D software ROP (depth, blend, varying interp, 2D tex)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/util/sw_pipe_priv.h"

namespace gpu::sw::detail::jit_rop {

// Specialized native RtFn for 8-bit 32bpp unorm, RGB565, and RGBA32F render targets.
RtFn lookup_rt(PipeFmt fmt, const pipe::Blend& b, bool full);

// Batched native RtGroupFn for 1..4 quads of a Frags group (hoists blend/SIMD constants once).
RtGroupFn lookup_rt_group(PipeFmt fmt, const pipe::Blend& b, bool full);

// Specialized native DsFn for Z32Float / Z24UnormS8Uint / Z16Unorm depth-only targets.
DsFn lookup_ds(PipeFmt fmt, PipeCompare zfunc, bool write);

// Native JIT 4-lane perspective varying interpolation across n quad groups (1..4).
struct InterpArgs {
    const float* b1;       // [n][4]
    const float* b2;       // [n][4]
    float* wi;             // [n][4] output 1/w
    const float* planes;   // [n_varyings * 4 * 3]
    ip::Reg** dst_regs;    // [n_varyings] pointers to fsm.in(reg)
    float q0, q1, q2;
    uint32_t n;
};
using InterpFn = void (*)(const InterpArgs* args);
InterpFn lookup_interp(uint32_t n_varyings, uint32_t np_mask);

// Native JIT 4-lane 2D RGBA8/BGRA8 nearest/bilinear texture sampler.
struct Tex2dArgs {
    const uint8_t* base;
    uint32_t w, h, pitch;
    const float* u4;
    const float* v4;
    float* out4; // 4 components x 4 lanes (16 floats, Reg layout)
};
using Tex2dFn = void (*)(const Tex2dArgs* args);
Tex2dFn lookup_tex2d(PipeFmt fmt, bool linear, abi::PipeWrap ws, abi::PipeWrap wt, bool rect);

// Native JIT AoS->SoA vertex attribute fetcher (up to 16 vertices per batch).
struct VFetchArgs {
    const uint8_t* base;
    uint64_t size;
    const uint32_t* vids;
    uint32_t offset;
    uint32_t stride;
    uint32_t n;
    ip::Reg* dst;
};
using VFetchFn = void (*)(const VFetchArgs* args);
VFetchFn lookup_vfetch(PipeFmt fmt);

} // namespace gpu::sw::detail::jit_rop
