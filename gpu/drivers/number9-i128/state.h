// Fixed-function state of the pipe commands as Revolution IV register values
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/number9-i128/i128_internal.h"

namespace fb::i128 {

// Levels of a texture: the engine derives the pitch of level n from level 0 in 16 byte units shifted right by n. Level 0
// is padded so that every level of more than one row keeps its rows apart; each level is 16 byte aligned and followed by
// the guard of the texture cache's line fetches.
struct Layout {
    uint32_t cpp = 0, pitch0 = 0, levels = 0;
    uint32_t off[kMaxLevels + 1] = {};
    uint32_t pitch(uint32_t l) const { return (pitch0 >> 4 >> l) << 4; }
    bool init(PipeFmt fmt, uint32_t w, uint32_t h, uint32_t levels);
};

uint32_t texel_format(PipeFmt fmt); // TEX_CNTRL FMT, 0: none
uint32_t pack_pixel(PipeFmt fmt, const float* rgba);
bool target_format(PipeFmt fmt, uint32_t& dsize, uint32_t& cpp);

// Register values of a draw
struct Ctx3d {
    uint32_t buf_ctrl = 0, dorg = 0, dptch = 0, zorg = 0, zptch = 0, clptl = 0, clpbr = 0;
    uint32_t ctrl = 0, acntrl = 0, alpha = 0, fog_col = 0, cmd = 0;
    uint32_t tex_cntrl = 0, tptch = 0, border = 0, lod[kMaxLevels] = {};
    uint32_t width = 0, height = 0, zbits = 0; // of the target; 0: no depth buffer
    bool tex = false, trilinear = false, repeat_u = false, repeat_v = false;
    uint32_t log2w = 0, log2h = 0, last_level = 0; // of the level the chain begins with
    bool spec = false;                            // vertices carry the specular colour and fog factor
    bool none = false;                            // nothing is drawn (empty scissor)
};

// The registers for st; modes the hardware does not have are reported to mode_missing and drawn with the closest one.
// False: the state cannot be drawn at all (pipe_reason set).
bool build_context(const FbDev* dev, const pipe::State& st, Ctx3d& c);
bool surface_at(const pipe::Surface& s, uint32_t& off, uint32_t& pitch);

} // namespace fb::i128
