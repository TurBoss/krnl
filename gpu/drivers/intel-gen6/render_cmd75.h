// Intel Haswell: commands and indirect state that draws and dispatches share
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/intel-common/render_state.h"
#include "gen75_genxml.h"

namespace fb::gen6 {

inline constexpr uint32_t kMocs = 1; // L3, the GTT entry decides about the last level cache

// render_state.cc. Addresses are relative to the batch when local.
void flush(Batch& b, gx75::PIPE_CONTROL pc, uint64_t addr = 0, bool local = false); // a post-sync operation writes to addr
void load_mem(Batch& b, uint32_t reg, uint64_t addr, bool local = false);
void store_reg(Batch& b, uint32_t reg, uint64_t addr, bool local = false);
void end_of_pipe(Batch& b); // the command streamer waits until everything before is in memory
void emit_base(Batch& b);   // flushes, points the state bases at the batch and invalidates the read caches
void copy_dword(Batch& b, uint32_t to, uint64_t from); // by the command streamer, to the state at offset to
void fill_surface(uint32_t* p, const HwSurf& h, bool rt);
void fill_raw(uint32_t* p, uint64_t addr, uint32_t bytes);
uint32_t border_color(Batch& b, const P::Sampler& s, const HwSurf& t);
void fill_sampler(uint32_t* p, const P::Sampler& s, const HwSurf& t, uint32_t border_off);

// Scratch memory is a surface in the binding table. Messages on the stateless one, index 255, now and then take the surface
// state of that entry: the table of a stage with scratch memory has all 256, null surfaces where nothing is used.
inline constexpr uint32_t kFullTable = 256;
inline uint32_t table_entries(const eu::Program& p, uint32_t used) { return p.scratch ? kFullTable : used ? used : 1; }
bool scratch_surface(const Render& r, Batch& b, const eu::Program& p, ScratchStage k, const StageState& st);

// For stage_surfaces()
struct Hw {
    static constexpr uint32_t kSurf = 32, kAddr = 4;
    static constexpr auto surf = fill_surface;
    static constexpr auto raw = fill_raw, storage = fill_raw;
    static constexpr auto sampler = fill_sampler;
    static constexpr auto border = border_color;
};

// Partitions of the L3 cache (intel_l3_config.c, crocus setup_l3_config): half is URB, the rest caches what shaders only read.
// Shared memory of workgroups (slm) takes half of the URB. They change while nothing runs and the caches are empty, for which
// dc() and invalidate() flush; load() writes a register.
template <class Flush, class Invalidate, class Load> void l3_partitions(bool slm, Flush&& dc, Invalidate&& invalidate, Load&& load) {
    constexpr uint32_t kUrbWays = 32, kReadWays = 32;
    dc(), invalidate(), dc();
    gx75::L3SQCREG1 q;
    q.ConvertDC_UC = true;
    q.L3SQGeneralPriorityCreditInitialization = gx75::L3SQCREG1::SQGPCI_DEFAULT;
    q.L3SQHighPriorityCreditInitialization = gx75::L3SQCREG1::SQHPCI_DEFAULT;
    gx75::L3CNTLREG2 c2;
    c2.SLMEnable = c2.URBLowBandwidth = slm; // shared memory lies in half of the banks, the URB in the same ways of the others
    c2.URBAllocation = slm ? kUrbWays / 2 : kUrbWays, c2.ROAllocation = kReadWays;
    uint32_t v;
    q.pack(&v), load(gx75::L3SQCREG1::kNum, v);
    c2.pack(&v), load(gx75::L3CNTLREG2::kNum, v);
    load(gx75::L3CNTLREG3::kNum, 0);
}

} // namespace fb::gen6
