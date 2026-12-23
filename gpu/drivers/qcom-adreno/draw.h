// Adreno 7xx: one draw of gpu-srv in a direct render pass
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "core/pipe.h"
#include "drivers/qcom-adreno/chip.h"
#include "drivers/qcom-adreno/gfx.h"
#include "drivers/qcom-adreno/pm4.h"
#include "drivers/qcom-adreno/prim.h"
#include "drivers/qcom-adreno/prog.h"
#include "drivers/qcom-adreno/vfd.h"

namespace fb::adreno::draw {

// Constants loaded at c0 and the texture and sampler descriptor arrays of one stage
struct Stage {
    const uint32_t* consts = nullptr;
    uint32_t const_vec4 = 0;
    uint64_t textures = 0, samplers = 0;
    uint32_t ntex = 0, nsamp = 0;
};

struct Inputs {
    const prog::Vs* vs = nullptr;
    const prog::Fs* fs = nullptr;
    prog::Options opt;
    const vfd::Input* attribs = nullptr;
    uint32_t nattribs = 0;
    vfd::Memory mem;
    Stage vs_stage, fs_stage;
    uint64_t border = 0; // border colour table of both stages (border::kTableAlign), 0: none
    gfx::Targets targets;
    bool polygons = true;
    prim::Draw draw;
    uint32_t index_offset = 0, first_instance = 0; // first vertex or base vertex, first instance
    bool restart = false;
    uint32_t restart_index = 0xffffffffu;
};

// State, program, vertex fetch, constants, textures and the draw packet, inside a pass of rt::begin_sysmem;
// false for what the hardware cannot do, with nothing appended
bool emit(usr::Vec<uint32_t>& ib, const ChipInfo& chip, const gpu::pipe::State& st, const Inputs& in);

} // namespace fb::adreno::draw
