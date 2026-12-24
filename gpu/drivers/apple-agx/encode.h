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

struct Variant;
// gpu::pipe::Shader of the driver: variants compiled per key at draw time from State::vs_ir / fs_ir
struct Shader {
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;
    Variant* variants = nullptr;
};
Shader* shader_create(const gpu::shader::Module& m);
void shader_destroy(const Gpu& g, Shader* s);

// One render pass: its targets, the tile buffer and what the firmware render command points at
struct Pass {
    uint32_t width = 0, height = 0, samples = 1;
    uint32_t ncolor = 0;
    gpu::pipe::Surface color[kMaxRenderTargets];
    gpu::pipe::Surface zs;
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
};

// Uploaded words of a finished pass
struct PassWords {
    uint64_t vdm = 0;
    uint64_t scissors = 0, depth_bias = 0;
    uint64_t eot_usc = 0;      // USC words of the end-of-tile program, offset from usc_base
    uint32_t eot_counts = 0;   // its register counts (desc::counts_word)
    uint64_t bg_usc = 0;       // background program clearing the colour targets, 0: none (no colour clear)
    uint32_t bg_counts = 0;
};

// False with why set for targets the encoder cannot render to
bool pass_begin(const gpu::pipe::State& st, Pass& p, const char** why);
// The pass renders to the targets of st
bool pass_matches(const Pass& p, const gpu::pipe::State& st);
// Records a clear of the whole targets; false once the pass has draws or for a partial (scissored) clear
bool pass_clear(Pass& p, const gpu::pipe::State& st, const gpu::pipe::Clear& c);
// Vertex attribute formats the shaders fetch
bool vertex_format(abi::PipeFmt f);
// What draw() accepts: compiles the programs (cached), writes no pass memory
bool supported(const Gpu& g, const gpu::pipe::State& st, const gpu::pipe::Draw& d, const char** why);
bool draw(const Gpu& g, Pass& p, const gpu::pipe::State& st, const gpu::pipe::Draw& d, const char** why);
// Terminates and uploads the control stream, builds the end-of-tile program storing every target
bool pass_end(const Gpu& g, Pass& p, PassWords& w, const char** why);

} // namespace fb::apple_agx::enc
