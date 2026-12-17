// Depth and stencil test of a fragment shader in the shader itself
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/drm.h"
#include "core/shader/ir.h"

namespace gpu::shader {

// For hardware that cannot run the tests where the API wants them beside a shader that stores or discards. The buffer is an
// image of kUint texels: depth in the low 16 or 24 bits with stencil in the upper 8, or 32 bit float depth with stencil in y.
struct FragmentTests {
    struct Face {
        abi::PipeCompare func = abi::PipeCompare::kAlways;
        abi::PipeStencilOp fail = abi::PipeStencilOp::kKeep, zfail = abi::PipeStencilOp::kKeep, zpass = abi::PipeStencilOp::kKeep;
        bool operator==(const Face&) const = default;
    };
    bool on = false, early = false;     // early: before the shader, else after it
    bool depth = false, depth_write = false, stencil = false;
    bool layered = false, coverage = false; // alpha to coverage, after the shader only
    bool count = false;                 // adds the samples that pass to dword 2 of storage buffer `unit`
    uint8_t depth_bits = 24, samples = 1; // with several the shader has to run for each
    uint8_t ranges = 0;                 // depth ranges to clamp to: 0 for [0, 1], else one for all viewports or one for each
    uint8_t unit = 0;                   // of the image and the storage buffer
    uint16_t state = 0, first = 0;      // constant buffer and its vec4 with the values below
    abi::PipeCompare func = abi::PipeCompare::kAlways;
    Face face[2];                       // front, back
    bool operator==(const FragmentTests&) const = default;
};
// Vec4 0: reference, mask << 8 and write mask << 16 of front and back, sample mask. Vec4 1: scale and offset of the rows of
// kFragCoord. Then two depth ranges each.
constexpr uint32_t test_state_vec4s(uint32_t ranges) { return 2 + (ranges + 1) / 2; }

bool test_fragments(const Module& in, const FragmentTests& t, Module& out);

} // namespace gpu::shader
