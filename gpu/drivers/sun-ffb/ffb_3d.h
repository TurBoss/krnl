// Sun FFB/AFB fixed-function 3D: register state of a draw
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/fixed.h"
#include "core/pipe.h"
#include "drivers/sun-ffb/ffb_internal.h"

namespace fb::ffb {

// Depth cue registers of the Elite3D fog
struct Fog {
    uint32_t dcz[5], dcs[5], dcss[4], c1, c2;
};
bool fog_regs(const gpu::pipe::State& st, Fog& out);

struct Draw {
    Spot at;                // the colour target in plane A or B; Z and stencil at the same place in plane C
    uint32_t ppc = 0, fbc = 0, cmp = 0, rop = 0, pmask = 0, xclip = 0, blendc = 0, fg_alpha = 0;
    uint32_t stencil = kStencilDefault, stencilctl = kStencilCtlOff, consty = 0, ypmask = 0xf, magnc = 0;
    uint32_t vclip_min = 0, vclip_max = 0;
    bool flat = false, alpha = false, fog = false, stipple = false, blend_const = false;
    Fog dc{};
    uint32_t pattern[32]{};
};

} // namespace fb::ffb
