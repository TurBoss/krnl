// Intel Sandy Bridge: commands and indirect state that draws and dispatches share
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/intel-common/render_state.h"
#include "gen60_genxml.h"

namespace fb::gen6::snb {

// render_state60.cc
void end_of_pipe(Batch& b); // the command streamer waits until everything before is in memory
void emit_base(Batch& b);   // flushes, points the state bases at the batch and invalidates the read caches
void fill_surface(uint32_t* p, const HwSurf& h, bool rt);
void fill_raw(uint32_t* p, uint64_t addr, uint32_t bytes);     // constants, for the sampler
void fill_storage(uint32_t* p, uint64_t addr, uint32_t bytes); // for the data port
// 16 bytes in place of storage buffers and images that are not bound: reads of null surfaces never return
bool unbound_surfaces(Batch& b, const StageBind& bind, const eu::Program& p, const StageState& st);
uint32_t border_color(Batch& b, const P::Sampler& s, const HwSurf& t);
void fill_sampler(uint32_t* p, const P::Sampler& s, const HwSurf& t, uint32_t border_off);

// For stage_surfaces()
struct Hw {
    static constexpr uint32_t kSurf = 32, kAddr = 4;
    static constexpr auto surf = fill_surface;
    static constexpr auto raw = fill_raw, storage = fill_storage;
    static constexpr auto sampler = fill_sampler;
    static constexpr auto border = border_color;
};

} // namespace fb::gen6::snb
