// TGSI text backend for the shader IR (virgl / gallium consumers)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"

// Register mapping:
//   VS inputs: kGeneric n -> IN[n] (vertex element n), kVertexId / kInstanceId -> SV[k] VERTEXID / INSTANCEID.
//   FS inputs: IN[i] in module order: kGeneric GENERIC[n], kColor COLOR[n] (smooth: COLOR interpolation),
//     kTexCoord TEXCOORD[n], kFog FOG, kFragCoord POSITION, kPointCoord PCOORD, kFrontFace FACE (converted to
//     a boolean temp in the prologue).
//   Outputs: OUT[i] in module order: kPosition POSITION, kGeneric GENERIC[n], kColor COLOR[n], kBackColor
//     BCOLOR[n], kTexCoord TEXCOORD[n], kFog FOG, kPointSize PSIZE, kClipDist CLIPDIST[n], kDepth POSITION (.z).
//   Constant buffer binding b -> CONST[b][..], sampler unit u -> SAMP[u] + SVIEW[u], immediates IMM[i] as UINT32.
// Indirect temp / constant indices are clamped to the declared range (the IR reads 0 / drops the write).
namespace gpu::shader {

struct TgsiOptions {
    bool origin_upper_left = true;     // FS_COORD_ORIGIN (Vulkan: upper left)
    bool pixel_center_integer = false; // FS_COORD_PIXEL_CENTER
    uint32_t clip_distances = 0;       // NUM_CLIPDIST_ENABLED; 0 derives it from the kClipDist output masks
    bool indirect_temp_writes = true;  // false: relative temp writes become per-element selects (e.g. tgsi_exec)
};

// Translates a module (validated here) to NUL-terminated TGSI text; out.size() includes the NUL.
bool emit_tgsi(const Module& m, const TgsiOptions& o, Vec<char>& out, const char** err = nullptr);
inline bool emit_tgsi(const Module& m, Vec<char>& out, const char** err = nullptr) { return emit_tgsi(m, TgsiOptions{}, out, err); }

} // namespace gpu::shader
