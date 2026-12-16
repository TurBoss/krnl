// Intel Xe (DG1): commands and indirect state that draws and dispatches share
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "render.h"
#include "xe_genxml.h"

namespace fb::xe {

// MOCS index 5 (WB, L3) << 1: DG1 table (i915 intel_mocs.c dg1_mocs_table, Mesa isl_mocs)
inline constexpr uint32_t kMocs = 10;

template <class T> uint32_t* put_cmd(Batch& b, const T& s) {
    uint32_t* p = b.dw(T::kLength);
    if (p) s.pack(p);
    return p;
}

struct StageState {
    uint32_t bt = 0, nbt = 0;         // binding table offset and entries
    uint32_t samplers = 0, nsamp = 0; // SAMPLER_STATE table
    uint32_t push = 0;                // push constant buffer offset
};

// render_state.cc
void pipe_control(Batch& b, const gx::PIPE_CONTROL& pc, uint32_t scratch); // scratch: offset a post-sync operation writes to
void end_of_pipe(Batch& b, uint32_t scratch, bool depth);
void base_addresses(Batch& b, uint32_t scratch); // flushes, points the state bases at the batch and invalidates the read caches
void lri(Batch& b, uint32_t reg, uint32_t v);
void fill_rss(uint32_t* p, const HwSurf& h, bool rt);
void fill_raw(uint32_t* p, uint64_t addr, uint32_t bytes);
uint32_t scratch_code(uint32_t bytes);
uint32_t sampler_count(uint32_t n);
uint32_t bt_entries(const eu::Program& p, bool fs, uint32_t nrt);
// Writes Program::push to the state at offset out; copied: the command streamer fills in some of it
void push_constants(Batch& b, const eu::Program& p, const HwCbuf* cb, const HwCbuf& drv, uint32_t out, bool& copied);
// Textures, pulled constants and samplers; without other surfaces every entry of the table is the null surface
bool stage_surfaces(Batch& b, const StageBind& bind, const eu::Program& p, uint32_t null_ss, StageState& st);

} // namespace fb::xe
