// VMware SVGA3D: shader IR as Direct3D 10 shader model 4 token streams (VGPU10)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"
#include "core/vec.h"

namespace fb::svga {

constexpr uint32_t kSm4Units = 16;    // SVGA3D_DX_MAX_SAMPLERS
constexpr uint32_t kSm4DriverCb = 15; // the driver's own constants, the last of SVGA3D_DX_MAX_CONSTBUFFERS
// Its vec4s. VS 0: y sign, z scale, z bias times w, vertex id bias (bits); 1, 2: clip distance enables (all bits or 0).
// FS 0: FragCoord.y = row * x + y (pipe::coord_rows)
constexpr uint32_t kSm4DriverVec4s = 3;

// A varying: VS output registers in order, by what the IR calls them
struct Sm4Var {
    gpu::shader::Sem sem;
    uint8_t index;
};

// What a variant of a shader depends on besides the IR
struct Sm4Key {
    gpu::Vec<Sm4Var> link; // FS: the outputs of the VS by register
    uint8_t swz[kSm4Units][4] = {};  // abi::kPipeSwz* of each unit's texture
    bool two_side = false, flat_color = false, sm41 = false;
    bool same(const Sm4Key& o) const;
    bool copy(const Sm4Key& o);
};

// Identity swizzles of every unit
void sm4_key_init(Sm4Key& k);
// Token stream of a vertex or fragment shader; nullptr or why SM4 cannot express it. VS: outputs gets the link.
const char* sm4_emit(const gpu::shader::Module& m, const Sm4Key& key, gpu::Vec<uint32_t>& out,
                     gpu::Vec<Sm4Var>* outputs = nullptr);

} // namespace fb::svga
