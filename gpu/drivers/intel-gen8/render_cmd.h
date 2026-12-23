// Intel Gen8 to Gen11 3D pipeline: commands and indirect state that draws, HiZ operations and dispatches share
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Templates on the generation G (80 BDW/CHV, 90 SKL/BXT/KBL/CFL/GLK, 110 ICL/EHL), instantiated for all three in the .cc
// that defines them. Batches run from PPGTT addresses without privileges (BDW vol 6 "User Mode Privileged Commands"), so
// every write of the command streamer goes to a PPGTT address, which mirrors the GGTT one.

#pragma once

#include "drivers/intel-common/render_state.h"
#include "gx_3d.h"
#include "gx_mi.h"
#include "gx_state.h"

namespace fb::gen8 {

// MEMORY_OBJECT_CONTROL_STATE. BDW vol 2d: LLC type from the PTE (6:5 = 0), L3 and LLC (4:3 = 3), age 0.
// SKL/ICL: bits 6:1 index GFX_MOCS_n / LNCFCMOCS, rcs.cc programs entry kMocsIndex as LLC from the PTE and L3 write-back.
inline constexpr uint32_t kMocsIndex = 1;
template <uint32_t G> inline constexpr uint32_t kMocs = G >= 90 ? kMocsIndex << 1 : 0x18u;

// L3CNTLREG (BDW/SKL vol 2c, ICL vol 2c): ways of All, URB (7:1) and SLM mode (0); ICL has no SLM mode
inline constexpr uint32_t kL3Cntl = 0x7034;
inline constexpr uint32_t kL3Default = 48u << 25 | 48u << 1;  // BDW/SKL vol 7 L3 configurations: URB 384 KB of 4 banks
inline constexpr uint32_t kL3Slm = 48u << 25 | 16u << 1 | 1u; // the SLM row: URB 128 KB, rest 384 KB of 4 banks
inline constexpr uint32_t kL3Icl = 80u << 25 | 1u << 10 | 16u << 1; // ICL vol 2c config 6: URB 64, rest 320 KB a bank, full ways

// Most threads of the stages, as their commands count them (vol 2a/2b Maximum Number of Threads)
template <uint32_t G> struct GenLimits;
template <> struct GenLimits<80> { // BDW vol 2b: VS [0,503], GS [3,251] for 8..504 threads, PS U8-2 less one (WaSubtract1FromMaxNoOfThreads)
    static constexpr uint32_t vs = 503, gs = 251, ps = 61, gs_threads = 2 * (gs + 1), vs_entries = 2560, gs_entries = 960;
};
template <> struct GenLimits<90> { // SKL vol 2a: VS [0,335], GS [7,335], PS U8-1 [1,63]
    static constexpr uint32_t vs = 335, gs = 335, ps = 63, gs_threads = gs + 1, vs_entries = 1856, gs_entries = 640;
};
template <> struct GenLimits<110> { // ICL vol 2a: VS [0,363], GS [0,223], PS 2 * (n + 1) threads a PSD
    static constexpr uint32_t vs = 363, gs = 223, ps = 63, gs_threads = gs + 1, vs_entries = 2384, gs_entries = 1032;
};

// rcs.cc: what differs between the parts of one generation
uint32_t slices(const Device& d);
uint32_t urb_kb(const Device& d); // of one slice, which 3DSTATE_URB_* describe
UrbLimits urb_limits(const Device& d);
uint32_t scratch_ids(const Device& d, ScratchStage k); // threads a scratch area has room for
uint32_t vfe_threads(const Device& d);                 // MEDIA_VFE_STATE Maximum Number of Threads, U16-1

// render_state.cc
template <uint32_t G> void pipe_control(Batch& b, gx::PIPE_CONTROL<G> pc, uint32_t scratch); // scratch: post-sync target
template <uint32_t G> void end_of_pipe(Batch& b, uint32_t scratch);
template <uint32_t G> void base_addresses(Batch& b, uint32_t scratch); // flushes, bases at the batch, invalidates
template <uint32_t G> void lri(Batch& b, uint32_t reg, uint32_t v);
template <uint32_t G> void store_counter(Batch& b, uint32_t kind, uint64_t addr); // kind: CountKind but not kCountSamples
template <uint32_t G> void copy_dword(Batch& b, uint32_t to, uint64_t from);    // to: state offset
template <uint32_t G> void fill_rss(uint32_t* p, const HwSurf& h, bool rt);
template <uint32_t G> void fill_raw(uint32_t* p, uint64_t addr, uint32_t bytes);
template <uint32_t G> void fill_sampler(uint32_t* p, const P::Sampler& s, const HwSurf& t, uint32_t border_off);
template <uint32_t G> uint32_t border_color(Batch& b, const P::Sampler& s, const HwSurf& t);
template <uint32_t G> void sample_pattern(Batch& b, uint32_t scratch);
template <uint32_t G> void l3_config(Batch& b, uint32_t value, uint32_t scratch); // BDW/SKL, from a batch

// render_depth.cc: buffers that the depth of the draws or a HiZ operation uses; false: not possible
template <uint32_t G> bool depth_buffers(Batch& b, const HwSurf* depth, const HwSurf* stencil);

// For stage_surfaces()
template <uint32_t G> struct Hw {
    static constexpr uint32_t kSurf = 64, kAddr = 32;
    static constexpr auto surf = fill_rss<G>;
    static constexpr auto raw = fill_raw<G>, storage = fill_raw<G>;
    static constexpr auto sampler = fill_sampler<G>;
    static constexpr auto border = border_color<G>;
};

// Calls f(GenTag<G>{}) for the generation of d
template <uint32_t G> struct GenTag {
    static constexpr uint32_t kG = G;
};
template <class F> decltype(auto) by_gen(const Device& d, F&& f) {
    switch (d.verx10()) {
    case 80: return f(GenTag<80>{});
    case 90: return f(GenTag<90>{});
    default: return f(GenTag<110>{});
    }
}

} // namespace fb::gen8
