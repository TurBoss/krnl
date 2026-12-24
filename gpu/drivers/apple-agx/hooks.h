// Apple AGX pipe hooks: gpu-srv's programmable pipeline on the draw encoder
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/apple-agx/encode.h"
#include "drivers/fb_drv.h"

namespace fb::apple_agx {

// Render submission of the platform layer: one firmware render command (TA and 3D work) per pass
struct Backend {
    enc::Gpu gpu;
    // Queues a finished pass with the pass memory allocated since the previous submit; seq: its fence value
    bool (*submit)(void* ctx, const enc::Pass& p, const enc::PassWords& w, uint64_t& seq) = nullptr;
    // Optional, compute: queues a firmware compute command for the CDM stream at p.cdm with the pass memory allocated
    // since the previous submit (agx_pipe.c:1517-1537). Commands of both kinds have to run in submit order.
    bool (*submit_compute)(void* ctx, const enc::ComputePass& p, uint64_t& seq) = nullptr;
    bool (*passed)(void* ctx, uint64_t seq) = nullptr;
    void (*wait)(void* ctx, uint64_t seq) = nullptr;
    uint8_t* (*cpu)(void* ctx, uint64_t vram) = nullptr; // writable CPU view of gpu-srv memory
    uint32_t sample_counts = 1; // render target sample counts of the GPU as bits (PipeCaps::sample_counts)
    // Optional, occlusion queries: zeroed gpu-srv memory at offset off (Gpu::va gives its GPU address) until
    // mem_give, and a count of commands the GPU lost since boot
    bool (*mem_take)(void* ctx, uint64_t bytes, uint64_t& off, uint8_t*& cpu) = nullptr;
    void (*mem_give)(void* ctx, uint64_t off) = nullptr;
    uint64_t (*losses)(void* ctx) = nullptr;
    // Optional, timer queries with the query memory above: firmware memory (va in the firmware's VM) for the stamps
    // the firmware writes (PassWords::ts_base, ComputePass::ts_base), and their clock in ns
    bool (*stamp_take)(void* ctx, uint64_t bytes, uint64_t& va, uint8_t*& cpu) = nullptr;
    void (*stamp_give)(void* ctx, uint64_t va, uint64_t bytes) = nullptr;
    uint64_t (*now)(void* ctx) = nullptr;
};

// Installs the pipe hooks; the platform layer calls it once render submission works
bool attach_pipe(FbDev& dev, const Backend& b);

} // namespace fb::apple_agx
