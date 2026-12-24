// Vivante GC pipe hooks: memory, fences, render target layouts and clears through the resolve engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "drivers/vivante-gc/batch.h"
#include "drivers/vivante-gc/mem.h"
#include "drivers/vivante-gc/rs.h"

namespace fb {
struct FbDev;
}

namespace fb::viv {

// hw_sys_take memory and the GPU work that uses it
struct SysBo {
    Bo bo;
    uint64_t seq = 0;      // last submit that uses it
    bool in_batch = false; // the open batch uses it
};

// Behind the tile status of a target, in its BO: whether tiles are in the cleared state and their value. A new BO
// reads as clean: the memory holds every pixel.
struct TsMeta {
    uint32_t dirty;
    uint32_t clear_lo, clear_hi, pad;
};

// A colour or depth BO in the driver's layout: pixels, the tile status where the core has fast clears, TsMeta
struct Target {
    Surf s;
    abi::PipeFmt fmt = abi::PipeFmt::kNone;
    uint64_t off = 0, bytes = 0;  // the BO, offsets like vram_off
    uint64_t ts_rel = 0, meta_rel = 0;
    uint32_t gpu = 0, gpu1 = 0;   // pixels of both pipe halves (gpu1 = gpu when not split)
    uint32_t ts = 0;              // tile status, 0: none
    uint32_t pe_fmt = 0;          // PE colour format
    bool swap_rb = false;         // R/B ordered colour: the shader swaps, the PE stores A8R8G8B8
    bool depth = false, d24 = false;
    bool meta = true;             // TsMeta behind the pixels: target BOs, not levels of textures
    uint32_t samples = 1;         // above 1: s holds the samples in blocks of ms_x x ms_y (tex.h)
};

struct Pipe {
    Device* dev = nullptr;
    FbDev* fb = nullptr;
    Batch batch;
    gpu::Vec<SysBo> sys;          // sorted by GPU address
    gpu::Vec<uint32_t> batch_bos; // GPU addresses of the BOs the open batch uses
    uint32_t va_base = 0;         // GPU address of offset 0: display memory, then the sys BOs
    uint64_t display_bytes = 0;   // VA kept for FbDev::vram_bytes
    uint64_t display_bus = 0;     // mapped there, 0: unmapped
    gpu::Vec<uint8_t> view;       // linear rows of a tiled BO for the CPU (color_cpu_begin)
    gpu::Vec<uint32_t> scratch;   // GPU addresses of the sys BOs that hold copies for single draws
    // Clears the RS cannot do (scissored, masked 16-bit, partial stencil masks) as a draw (draw.cc), nullptr: none
    bool (*clear_quad)(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Clear& c) = nullptr;
};
extern Pipe g_pipe;

constexpr uint32_t kTilingTag = 0x100; // ColorSurf::tiling: the tag plus the Tiling
constexpr uint32_t kRsWords = 96;      // a resolve and its flushes
inline uint32_t gpu_addr(uint64_t off) { return g_pipe.va_base + static_cast<uint32_t>(off); }

// Native layout of render targets: supertiled where the core has it, split between two pixel pipes
Tiling target_tiling(const Device& d);
// PE format, bytes and R/B order of a colour format the PE renders; false: none
bool color_format(abi::PipeFmt f, uint32_t& pe, uint32_t& cpp, bool& swap_rb);
bool target_layout(const Device& d, abi::PipeFmt fmt, Tiling tiling, uint32_t w, uint32_t h, bool depth, Target& t);
// Places t at off; false when the memory is too small or the GPU cannot reach it
bool target_place(Target& t, uint64_t off, uint64_t size);
// The target behind a surface of the pipe state; false for surfaces not in the driver's layout
// Target BOs, and images of levels of textures in the driver's layout where the PE writes that layout
bool target_of(const gpu::pipe::Surface& s, bool depth, Target& t);
TsMeta* ts_meta(const Target& t);
RsImage rs_image(const Target& t);
// The memory holds every pixel again: a resolve through the tile status in place, queued
bool ts_flush(const Target& t);
// Places t in a scratch BO that no queued work uses; the open batch uses it from then on
bool scratch_place(Target& t);
// RS copy of the w x h window from src to dst, src read through its tile status; queued
bool rs_copy(const Target& src, const Target& dst, uint32_t w, uint32_t h);

// The sys BO with [gpu, gpu + bytes), nullptr if none
SysBo* sys_find(uint32_t gpu, uint64_t bytes);
uint8_t* cpu_of(uint64_t off, uint64_t bytes);
// The GPU reaches [off, off + bytes): sys memory, or display memory while it is mapped
bool reachable(uint64_t off, uint64_t bytes);
// Commands of the open batch with room for words, after a flush if needed; nullptr without memory
Cmds* cmds(uint32_t words);
// The open batch reads or writes [off, off + bytes); after cmds()
void batch_uses(uint64_t off, uint64_t bytes);
bool flush(Device& d);
// CPU access to [off, off + bytes) after the queued GPU work on it
bool ready(uint64_t off, uint64_t bytes);
void wait_idle();
// Maps the display memory at FbDev::vram_bus when that changed, after all work on the old one
void display_sync(FbDev* self);
// The memory, fence, layout and clear hooks; drawing comes with draw.cc
bool attach_pipe(FbDev& fb, Device& d);

} // namespace fb::viv
