// Intel Gen6 to Gen7.5: limits of the generations, choice of the 3D pipeline state and scratch memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "render_gen.h"

namespace fb::gen6 {

namespace {

const StateGen& gen(const Device& d) { return d.snb() ? kState60 : kState75; }

} // namespace

const HwCaps& hw_caps(const Device& d) {
    static constexpr HwCaps kGen75 = {.samples = 1 | 4 | 8, .system_copies = true};
    // crocus_screen.c, genxml field widths; a vertex URB entry has at most 5 x 128 bytes
    static constexpr HwCaps kGen60 = {
        .max_dim = 8192, .max_layers = 512, .max_pitch = 1u << 17, .max_vs_rows = 10, .max_gather_comps = 1,
        .max_units = 16, .max_tiled_bytes = 8, .samples = 1 | 4,
        .cube_arrays = false, .surface_swizzle = false, .copy_consts = false, .system_copies = true,
        .any_restart = false, .zs_combined = true, .logic_int = false, .ms_blocks = true, .gs_streams = true,
    };
    return d.snb() ? kGen60 : kGen75;
}

bool emit_draw(Device& d, Batch& b, const DrawSetup& s, bool next, const UrbRows& rows) { return gen(d).draw(d, b, s, next, rows); }

void emit_finish(Batch&) {} // the fence behind every batch flushes

void timestamp(Device& d, Batch& b, uint64_t addr) { gen(d).timestamp(b, addr); }

bool emit_store(Device& d, Batch& b, uint64_t va, uint64_t pitch, const void* data, uint32_t row, uint32_t rows, bool first) {
    constexpr uint32_t kStore = 0x20u << 23 | 1u << 22; // MI_STORE_DATA_IMM to the global GTT
    if (first) gen(d).end_of_pipe(b);
    const auto* s = static_cast<const uint8_t*>(data);
    for (uint32_t r = 0; r < rows; ++r, va += pitch) {
        uint64_t at = va;
        for (uint32_t bytes = row, n; bytes; at += n * 4, bytes -= n * 4) {
            n = !(at & 7) && bytes >= 8 ? 2 : 1;
            uint32_t* p = b.dw(3 + n);
            if (!p) return false;
            p[0] = kStore | (1 + n), p[2] = static_cast<uint32_t>(at);
            for (uint32_t i = 0; i < n; ++i, s += 4) p[3 + i] = abi::rd_le32(s);
        }
    }
    return !b.oom;
}

// Grows the stages' scratch memory to what the bound programs need, before the batch is built
bool scratch_ready(Device& d, const DrawSetup& s) {
    Render& r = *d.r3d;
    uint32_t threads[3];
    gen(d).threads(d, threads);
    const uint32_t need[3] = {s.vs->prog.scratch, s.fs->prog.scratch, s.gs ? s.gs->prog.scratch : 0};
    for (uint32_t k = 0; k < 3; ++k) {
        if (need[k] <= r.scratch_thread[k]) continue;
        uint32_t bytes = 1024;
        while (bytes < need[k]) bytes *= 2;
        if (r.scratch[k]) {
            if (!gpu_idle(d)) return false;
            mem_free(d, r.scratch[k]);
            r.scratch_thread[k] = 0;
        }
        r.scratch[k] = driver_alloc(d, uint64_t{bytes} * threads[k]);
        if (!r.scratch[k]) return false;
        r.scratch_thread[k] = bytes;
    }
    return true;
}

} // namespace fb::gen6
