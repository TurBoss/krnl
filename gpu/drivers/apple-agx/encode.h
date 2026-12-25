// Apple AGX draw encoder: pipe state to programs, descriptors, USC, PPP and VDM words in GPU memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "core/pipe.h"
#include "drivers/apple-agx/compiler.h"
#include "drivers/apple-agx/desc.h"
#include "drivers/apple-agx/layout.h"

namespace fb::apple_agx::enc {

// GPU memory of the encoder. The backend maps it and keeps pass memory until the GPU finished the pass.
struct Gpu {
    void* ctx = nullptr;
    // Zeroed memory of the current pass; usc: inside the 4 GiB window from usc_base that USC addresses reach
    bool (*alloc)(void* ctx, uint64_t bytes, uint32_t align, bool usc, uint64_t& va, uint8_t*& cpu) = nullptr;
    // Shader code until code_free, 128-byte aligned inside the USC window
    bool (*code_alloc)(void* ctx, uint64_t bytes, uint64_t& va, uint8_t*& cpu) = nullptr;
    void (*code_free)(void* ctx, uint64_t va) = nullptr;
    uint64_t (*va)(void* ctx, uint64_t vram) = nullptr;        // GPU address of gpu::pipe::Mem::vram
    const uint8_t* (*cpu)(void* ctx, uint64_t vram) = nullptr; // CPU view of it, for constant words of buffers
    uint64_t usc_base = 0; // agx_usc_addr: code, pipeline and CF binding addresses are 32-bit offsets from it
};

// Driver layout of textures and render targets (FbDev::pipe_tex_size): twiddled, all levels
bool tex_layout(abi::PipeFmt fmt, abi::PipeTexTarget target, uint32_t w, uint32_t h, uint32_t depth, uint32_t levels,
                uint32_t samples, layout::Layout& l);
bool tex_layout(const gpu::pipe::Texture& t, layout::Layout& l);

// Driver layout of depth/stencil BOs (FbDev::pipe_zs_size, multisampled ones pipe_tex_size): a GPU-tiled depth plane
// (Z16, or Z32F also for Z24), then a page-aligned S8 plane for formats with stencil
struct ZsLayout {
    bool depth = false, stencil = false;
    bool z16 = false;
    layout::Layout z, s;
    uint64_t s_offset = 0, size = 0;
};
bool zs_layout(abi::PipeFmt fmt, uint32_t width, uint32_t height, ZsLayout& l, uint32_t samples = 1, uint32_t layers = 1,
               uint32_t levels = 1);
// Depth/stencil textures of pipe_tex_size in that layout with every layer and level: mipmapped, array and cube 2D,
// single-level 2D multisample. Single-level single-sample 2D ones come from pipe_zs_size (zs_tex_size 0).
bool zs_tex_layout(const gpu::pipe::Texture& t, ZsLayout& l);
uint64_t zs_tex_size(const gpu::pipe::Texture& t);
// Byte offset of a layer and level of a plane (agx_pipe.c:1270-1281)
inline uint64_t zs_plane_offset(const layout::Layout& p, uint32_t layer, uint32_t level) {
    return uint64_t{layer} * p.layer_stride + p.level_offset[level < layout::kMaxLevels ? level : 0];
}
// CPU copy between packed rows of fmt (pipe_tex_write data) and the planes of image at a layer and level; src
// writes, else dst reads
bool zs_copy(const ZsLayout& l, abi::PipeFmt fmt, uint8_t* image, uint32_t layer, uint32_t level, uint32_t x, uint32_t y,
             uint32_t w, uint32_t h, const uint8_t* src, uint8_t* dst);

struct Variant;
// gpu::pipe::Shader of the driver: variants compiled per key at draw time from State::vs_ir / fs_ir
struct Shader {
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;
    uint32_t sampled = 0; // texture units of sampled lookups (not texel fetches or size queries)
    Variant* variants = nullptr;
    gpu::shader::Module* line_fs[3] = {}; // FS: line_fs() of the module by Key::line_fs - 1, for the link
};
Shader* shader_create(const gpu::shader::Module& m);
void shader_destroy(const Gpu& g, Shader* s);

// One render pass: its targets, the tile buffer and what the firmware render command points at
struct Pass {
    uint32_t width = 0, height = 0, samples = 1;
    uint32_t layers = 1; // layered targets (GL 3.2 4.4.7): the firmware renders each, tile programs get the layer
    uint32_t ncolor = 0;
    gpu::pipe::Surface color[kMaxRenderTargets];
    gpu::pipe::Surface zs;
    gpu::pipe::Surface stencil; // a stencil target of its own, else invalid (State::stencil)
    layout::Tib tib;
    // Clear at the start (pass_clear): colour targets through the background program, depth and stencil the
    // firmware's load/store configuration takes from here
    uint32_t clear = 0; // abi::kPipeClear*
    uint32_t clear_bits[4] = {}; // colour as raw words: floats, or the values of integer targets
    float clear_depth = 1.0f;
    uint8_t clear_stencil = 0;
    gpu::Vec<uint8_t> vdm;        // control stream, uploaded by pass_end
    gpu::Vec<uint8_t> scissors;   // desc::kScissorBytes each
    gpu::Vec<uint8_t> depth_bias; // desc::kDepthBiasBytes each
    uint32_t draws = 0;
    uint32_t scratch_vs = 0, scratch_fs = 0; // largest Program::scratch_dwords of the draws
    // Occlusion: draws with State::count_samples count into 64-bit slot oq_slots - 1 while oq_run holds
    uint32_t oq_slots = 0;
    bool oq_run = false;
    // pass_blit: no draws, the background program writes colour 0 from src at sx = ax + sx_sign * x (y alike)
    // inside [x0, x0 + w) x [y0, y0 + h), elsewhere it keeps the previous contents
    struct Blit {
        bool on = false;
        gpu::pipe::Surface src;
        int32_t ax = 0, ay = 0;
        bool mirror_x = false, mirror_y = false;
        uint32_t x0 = 0, y0 = 0, w = 0, h = 0;
    } blit;
};

// Depth/stencil load and store of a pass for the render command (agx_pipe.c:1244-1356)
struct Zls {
    uint64_t control = 0;              // desc::zls_control
    uint64_t z_base = 0, s_base = 0;   // 0: no such plane
    uint32_t z_stride = 0, s_stride = 0; // ((layer stride in pages - 1) << 14) | 1
    uint32_t pixels = 0;               // desc::zls_pixels, 0 without a depth/stencil target
    uint32_t bg_depth = 0;             // isp_bgobjdepth: clear depth as float bits, Z16 as a unorm value
    uint32_t bg_vals = 0;              // isp_bgobjvals: 0x300 | clear stencil
    bool depth_int = false;            // DRM_ASAHI_RENDER_DBIAS_IS_INT (Z16)
};

// Uploaded words of a finished pass
struct PassWords {
    uint64_t vdm = 0;
    uint64_t scissors = 0, depth_bias = 0;
    uint64_t eot_usc = 0;      // USC words of the end-of-tile program, offset from usc_base
    uint32_t eot_counts = 0;   // its register counts (desc::counts_word)
    // Background program: cleared colour targets get the clear value, the others their previous contents
    uint64_t bg_usc = 0;
    uint32_t bg_counts = 0;
    // Partial render (the firmware stores and reloads tiles mid-pass): every target loaded; end of tile as eot_usc
    uint64_t partial_bg_usc = 0;
    uint32_t partial_bg_counts = 0;
    Zls zls;
    bool process_empty_tiles = false; // a clear is stored: tiles without draws run the programs too
    // Stack of spilled registers per thread in dwords: the render command's vertex and fragment helper programs
    // and scratch buffers have to provide it (agx_scratch.c), 0 when no program spills
    uint32_t scratch_vs = 0, scratch_fs = 0;
    // Visibility counters: 8 bytes per slot at isp_oclqry_base (agx_pipe.c:1393), zeroed before the pass; a
    // query sums the slots pass_query_boundary() reported for it
    uint32_t oq_slots = 0;
    uint64_t oq_base = 0; // zeroed slots the caller keeps for reading back; 0: the backend allocates them per pass
    // Render command: samples per pixel, tile buffer bytes of a sample, PPP multisample control (agx_pipe.c:1381-1385)
    uint32_t samples = 1, sample_bytes = 0, sample_ctl = 0;
    // Stamps of the firmware in ns (four u64: vertex start, end, fragment start, end), 0: none (queue/render.rs:1025-1061)
    uint64_t ts_base = 0;
};

// False with why set for targets the encoder cannot render to
bool pass_begin(const gpu::pipe::State& st, Pass& p, const char** why);
// The pass renders to the targets of st
bool pass_matches(const Pass& p, const gpu::pipe::State& st);
// Unscaled colour blit, also resolving (the average of the samples, sample 0 of integers) and copying the samples of
// multisampled surfaces as sw_pipe_blit_region does; empty: nothing to do. False with why for what it cannot do.
bool pass_blit(const gpu::pipe::Surface& dst, const gpu::pipe::Surface& src, const gpu::pipe::Blit& b, Pass& p,
               bool& empty, const char** why);
// Blits other than pass_blit's (scaled colour, depth and stencil) as draws of internal programs, which progs caches
// (created at the first, freed by blit_progs_destroy); single-sampled, nearest or bilinear as sw_pipe_blit_region
struct BlitProgs;
bool blit_needs_draws(const gpu::pipe::Blit& b);
bool pass_blit_draws(const Gpu& g, BlitProgs*& progs, const gpu::pipe::Surface& dst, const gpu::pipe::Surface& src,
                     const gpu::pipe::Blit& b, Pass& p, bool& empty, const char** why);
void blit_progs_destroy(const Gpu& g, BlitProgs* b);
// Records a clear of the whole targets; false once the pass has draws or for a partial (scissored) clear
bool pass_clear(Pass& p, const gpu::pipe::State& st, const gpu::pipe::Clear& c);
// At query begin and end: later counting draws use a new slot, whose index is returned
uint32_t pass_query_boundary(Pass& p);
// Vertex attribute formats the shaders fetch
bool vertex_format(abi::PipeFmt f);

// Fragment shader key of colour target i at its tile buffer offset: format, blend state, logic op and mask
bool target_key(const gpu::pipe::State& st, uint32_t i, uint32_t offset, RenderTarget& rt);
// Uniform word of UniformKind::kBlendColor
uint32_t blend_color_word(const gpu::pipe::State& st, const Uniform& u);
// What draw() accepts: compiles the programs (cached), writes no pass memory
bool supported(const Gpu& g, const gpu::pipe::State& st, const gpu::pipe::Draw& d, const char** why);
bool draw(const Gpu& g, Pass& p, const gpu::pipe::State& st, const gpu::pipe::Draw& d, const char** why);
// Smooth or stippled lines drawn through core/util/line_vs: with restart they read the indices on the CPU
bool line_remap(const gpu::pipe::State& st, const gpu::pipe::Draw& d);
// Terminates and uploads the control stream, builds the end-of-tile program storing every target
bool pass_end(const Gpu& g, Pass& p, PassWords& w, const char** why);

// Compute (Mesa agx_pipe.c PIPE_COMPUTE_CAP limits): threads and shared bytes of a workgroup
constexpr uint32_t kMaxCsThreads = 1024, kMaxCsShared = 32768;
constexpr uint32_t kMaxLayers = 2048; // array layers and layered targets (agx_pipe.c:2098)
// Dispatches of one firmware compute command: a CDM stream of launches, each followed by a full barrier
struct ComputePass {
    uint64_t cdm = 0;        // GPU address of the stream, 0 before the first dispatch
    uint8_t* tail = nullptr; // terminate block of the last launch; the next dispatch links from there
    uint32_t dispatches = 0;
    uint32_t scratch = 0;    // largest Program::scratch_dwords: the command's helper program provides that stack
    uint64_t ts_base = 0;    // stamps of the firmware in ns (two u64: start, end), 0: none (queue/compute.rs:153-190)
};
bool dispatch_supported(const Gpu& g, const gpu::pipe::State& st, const gpu::pipe::Dispatch& d, const char** why);
// Appends a dispatch of State::cs; groups of 0 add nothing
bool dispatch(const Gpu& g, ComputePass& p, const gpu::pipe::State& st, const gpu::pipe::Dispatch& d, const char** why);
// Stream output (pipe::StreamOut, vertex stream 0): the vertex shader as a compute launch that captures the draw's
// primitives; queued in p ahead of the draw. generated and written count primitives, vertices advance the position
struct SoResult {
    uint64_t generated = 0, written = 0;
    uint32_t vertices = 0;
};
// Primitive restart: index positions between restart indices assemble on their own (sw_pipe_geom.cc restart()); a
// run holds those with primitives: its first primitive, first position after Draw::first and positions
struct SoRun {
    uint32_t base, start, count, pad;
};
// The runs of an indexed draw with restart from the index buffer as the CPU reads it in place (Gpu::cpu), which the
// caller makes sure the GPU no longer writes; prims: per instance
bool restart_runs(const Gpu& g, const gpu::pipe::State& st, const gpu::pipe::Draw& d, gpu::Vec<SoRun>& runs, uint32_t& prims);
// adj: every vertex of adjacency primitives, for a geometry shader (so_vpp)
bool stream_out_supported(const Gpu& g, const gpu::pipe::State& st, const gpu::pipe::Draw& d, const char** why, bool adj = false);
// With restart it reads the indices as restart_runs
bool stream_out(const Gpu& g, ComputePass& p, const gpu::pipe::State& st, const gpu::pipe::Draw& d, SoResult& r, const char** why,
                bool adj = false);
// Primitives a draw generates (GL_PRIMITIVES_GENERATED); with restart from the indices as restart_runs
bool draw_prims(const Gpu& g, const gpu::pipe::State& st, const gpu::pipe::Draw& d, uint64_t& prims);

} // namespace fb::apple_agx::enc
