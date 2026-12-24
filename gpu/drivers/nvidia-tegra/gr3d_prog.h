// NVIDIA Tegra20/30 GR3D program upload: vertex and fragment programs, their constants, the linker
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "drivers/nvidia-tegra/fp/fp.h"
#include "drivers/nvidia-tegra/gr3d_job.h"
#include "drivers/nvidia-tegra/gr3d_regs.h"
#include "drivers/nv-common/vp/vp.h"

namespace fb::tegra {
namespace vp = fb::nv::vp;
}

namespace fb::tegra::gr3d {

// ---- vertex programs ----
uint32_t vp_words(const vp::Program& p);
void emit_vp(Job& j, const vp::Program& p);
// The VP constant words of a draw: slots in order, uniforms from the vertex stage's constant buffers
bool vp_consts(const vp::Program& p, const gpu::pipe::CBuf* cb, const uint8_t* (*cpu)(const gpu::pipe::CBuf&, uint32_t&),
               uint32_t instance, gpu::Vec<uint32_t>& out);
// Uploads the range that differs from what the job holds (instance ids change per draw)
void emit_vp_consts(Job& j, const gpu::Vec<uint32_t>& w);

// ---- fragment programs ----
// Values the driver writes into constant registers (fp::ConstType)
struct FpConstCtx {
    const uint8_t* cb = nullptr; // fragment constant buffer 0
    uint32_t cb_bytes = 0;
    float blend[4] = {};
    float tex_size[fp::kNumSamplers][2] = {};      // base level of the view
    float tex_desc_size[fp::kNumSamplers][2] = {}; // level the descriptor starts at
    float frag_y[2] = {1.0f, 0.5f};                // kFragCoordYScale, kFragCoordYOffset
};
float fp_const_value(const fp::Const& c, const FpConstCtx& x);
// The 32 FP_CONST words of chunk c: fx10 pairs low | high << 10, else fp20
void fp_const_words(const fp::Program& p, uint32_t chunk, const FpConstCtx& x, uint32_t out[fp::kNumConsts]);

// Chunks the program sequencer fetches; start[chunks] = num_exec
uint32_t fp_chunks(const fp::Program& p, uint32_t start[fp::kMaxChunks + 1]);
// Words of the upload in the stream (PIO) or of one chunk's block (DMA)
uint32_t fp_pio_words(const fp::Program& p);
uint32_t fp_chunk_words(const fp::Program& p, uint32_t e0, uint32_t e1, bool consts);
// Block of host1x register writes the sequencer fetches for EXECs [e0, e1), instruction memories rebased
void fp_chunk_block(const fp::Program& p, uint32_t e0, uint32_t e1, const uint32_t* consts, uint32_t* out);

// What the fragment program upload needs besides the program
struct FpEmit {
    uint64_t id = 0;
    bool t30 = true;
    bool stencil = false;             // stencil test on (late test value)
    const FpConstCtx* consts = nullptr;
    uint32_t pixel_spill[2] = {};     // iova of the per unit buffers of split programs, 0 if absent
};
// Words of the whole fragment program setup in the stream, an upper bound
uint32_t fp_emit_words(const fp::Program& p);
// Parameters, constants and, if the job does not hold it, the program; false when the upload memory fails
bool emit_fp(Job& j, const fp::Program& p, const FpEmit& e);

// ---- linker ----
struct Link {
    uint32_t words[kMaxLinks * 2] = {};
    uint32_t n = 0;
    bool overflow = false;
};
// Export of the vertex program feeding each TRAM component; flat: colours take the provoking vertex
void link(const fp::Program& fs, const vp::Program& vs, bool flat_colors, Link& out);
// CULL_FACE_LINKER_SETUP with the cull bits, the linker program and TRAM_SETUP
void emit_linker(Job& j, const Link& l, uint32_t cull, uint32_t tram_rows);

} // namespace fb::tegra::gr3d
