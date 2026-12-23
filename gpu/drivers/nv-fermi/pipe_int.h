// NVIDIA GF100 programmable pipeline: state shared by the draw path (pipe.cc) and compute (compute.cc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "layout.h"
#include "prog.h"

#include "core/pipe.h"
#include "core/vec.h"
#include "drivers/nv-common/pipe_query.h"

namespace fb::nvf {

namespace P = gpu::pipe;
using nv::HwQuery;
using nv::QSlot;
using nv::gf100::kCounters;
using nv::gf100::kCounterType;

inline constexpr uint32_t kStageCs = 2, kCbStages = P::kGfxStages + 1; // gpu::pipe stage of compute
// c[0] of every stage: driver words, storage buffer table and image info (Sm20 contract)
inline constexpr uint32_t kAuxBytes = 1024, kCbMax = 65536, kCbUser = 15;
inline constexpr uint32_t kCpAuxBytes = kAuxBytes;
inline constexpr uint32_t kSeamCbBytes = 32 * gpu::shader::kLodqVec4sPerUnit * 16; // pipe::lodq_params of 32 units
// IMAGE(i) at 0x20 i on 3D and COMPUTE (aliased): address high / low, width, height, format, tile mode
inline constexpr uint32_t kImageSlots = 0x2700;
inline constexpr uint32_t kHwUnits = 16;     // TEX_LIMITS 0x54: 16 samplers, 32 textures per stage

struct PipeCtx {
    struct Slot { // per stage constant buffer slot c[n] as last bound
        uint64_t va = 0;
        uint32_t size = 0;
    };
    using TexCache = nv::TexCache;
    Mem aux, ucb, cp_aux, seam_cb; // seam_cb: kSeamCbBytes per stage, compute last
    Ring staging;
    uint32_t aux_shadow[P::kGfxStages][kAuxBytes / 4]{};
    uint32_t aux_shadow_n[P::kGfxStages]{}; // words of aux_shadow uploaded
    uint32_t img3d[kSm20MaxImages][6]{};    // 3D IMAGE slots as emitted (valid with `valid`)
    bool img3d_set = false;                 // a draw wrote the 3D IMAGE slots
    const Program* last_prog[P::kGfxStages]{}; // programs (variants) as bound
    gpu::Vec<uint32_t> cb_shadow[kCbStages][P::kMaxCbufs];
    Slot slot[P::kGfxStages][16];
    TexCache tex[kCbStages][P::kMaxUnits];
    uint32_t tex_seq[kTexEntries - kTexAccel]{};
    uint16_t tex_owner[kTexEntries - kTexAccel]{};
    uint32_t tex_next = 0;
    gpu::Vec<P::Mem> rt_written; // render target ranges written since the last texture-cache barrier
    P::State last;               // state as emitted, compared section by section
    bool valid = false;          // `last` and the slot/aux shadows match the hardware
    bool mem_dirty = true;       // buffer contents changed since the last draw
    bool tex_dirty = true;       // texture contents changed since the last draw
    bool gr_busy = false;        // 3D work since the last SERIALIZE
    bool cp_tex_dirty = true;    // texture contents changed since the last dispatch
    uint32_t index_bias = 0, restart = ~0u, restart_index = 0;
    Program* null_fs = nullptr; // bound when the state has no fragment shader (depth-only passes)
    Program *blit_vs = nullptr, *resolve_fs[3] = {}; // multisampled colour resolves of 2, 4 and 8 samples
    // Query reports: 16-byte slots in CPU-visible VRAM pages
    gpu::Vec<Mem> qpages;
    gpu::Vec<uint64_t> qfree;
    gpu::Vec<QSlot> qorphans; // slots of destroyed queries the GPU may still write
    uint32_t qseq = 0;
    HwQuery* prims[kCounters]{}; // open counter intervals, counted per draw
    HwQuery* cs_inv = nullptr;   // open compute invocation interval, counted by the CPU (as Mesa nvc0)
    bool samplecnt = false;      // SAMPLECNT_ENABLE as last emitted
    int8_t tex_misc = -1, cp_tex_misc = -1; // seamless cube filtering as last emitted on 3D (with `valid`) and compute
    // Stream output: the report of the write position after the last draw into each buffer range, for draws that append
    struct SoPos {
        uint64_t va = 0, size = 0;
        QSlot q{};
    };
    gpu::Vec<SoPos> so_pos;
};

inline PipeCtx& ctx(Device& d) { return *d.accel->pipe; }
using nv::gf100::gpu_va;
using nv::gf100::in_fb;
using nv::gf100::kTexelBufferMax;
using nv::gf100::overlaps;

// pipe.cc
// Pipe-owned TIC/TSC pair for (stage, unit); rewritten only when its contents change. May wait.
bool tex_entry(Device& d, uint32_t stage, uint32_t unit, const P::TexBinding& tb, uint32_t& idx, bool& written);
// TEX_MISC SEAMLESS_CUBE_MAP is one switch for all units: the filtered cube samplings agree on it (seamless 1, faces
// apart 0, -1 none yet); false on a conflict
bool cube_vote(const P::TexBinding& tb, int& seamless);
// TEX_MISC of a draw (n stages) or dispatch, -1 when no cube map is filtered. When the samplers disagree it keeps
// the faces apart and the stages with seamless ones switch to Program::seam_variant. May fail.
bool seam_plan(Device& d, const P::TexBinding* const* tex, const Program** progs, const gpu::shader::Module* const* irs,
               uint32_t n, int& misc);
// Binding hardware unit u of p reads: the 2D array of the faces for a seam unit
const P::TexBinding& unit_binding(const P::TexBinding* tex, const Program& p, uint32_t u, P::TexBinding& tmp);
// Uploads the seam parameters of p (if any) for stage s into its buffer: va and size to bind at slot p.lodq_cb
void seam_params(Device& d, uint32_t s, const Program& p, const P::TexBinding* tex, uint64_t& va, uint32_t& size);
using nv::gf100::cb_data; // CB_POS/CB_DATA upload on subchannel subc into the buffer at va
// Address and bound size of IR constant buffer b of stage s; user constants are uploaded first. May fail.
bool cb_source(Device& d, uint32_t s, uint32_t b, const P::CBuf& cb, uint64_t& va, uint32_t& size);
void serialize_if_busy(Device& d);
void pipe_cs_invocations(Device& d, uint64_t n);

uint32_t pipe_fmt_caps(FbDev*, abi::PipeFmt f);

// compute.cc
bool pipe_dispatch(FbDev* self, P::State& st, const P::Dispatch& dp);
using nv::gf100::img_va; // VM address of a storage image's memory for img_slot: textures block-linear, buffers linear
// c[0] words a program with nimg images reads
uint32_t storage_aux_words(uint32_t nimg);
// c[0] storage buffer table of p from nsbuf bindings and the image info; false: refused
bool storage_aux(Device& d, const Program& p, const P::Mem* sbuf, uint32_t nsbuf, const ImgSlot* img, uint32_t nimg, uint32_t* aux);
// The program (variant of an image shell) for the bound images with their slots in img_units order; nullptr: refused
const Program* image_program(Device& d, const Program* p, const gpu::shader::Module& ir, const P::Image* bound, uint32_t units,
                             ImgSlot* img, uint32_t& nimg);

} // namespace fb::nvf
