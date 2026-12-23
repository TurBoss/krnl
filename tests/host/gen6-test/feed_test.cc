// Haswell draws that sample their own targets, alone: for trees without tessellation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#define main snb_main
#include "test.cc"
#undef main

extern "C" unsigned dec_pci;

int main(int argc, char** argv) {
    g_out = std::fopen(argc > 1 ? argv[1] : "/dev/null", "w");
    dec_pci = 0x0a26;
    static const Chip chip{0x0a26, 75, 2, "hsw"};
    static Device d;
    d.chip = &chip, d.pool = kPoolAt, d.vram_bytes = kPool, d.fb_bytes = 1u << 20;
    auto* mem = static_cast<uint8_t*>(std::calloc(1, kPool));
    d.aperture = mem, d.shown = 0;
    g_mem.push_back({kPoolAt, kPool, mem});
    d.vram_take = [](fb::FbDev*, uint64_t bytes, uint64_t, uint64_t& off) { off = g_take, g_take += bytes; return g_take <= kPool; };
    d.vram_give = [](fb::FbDev*, uint64_t, uint64_t) {};
    static Engine rcs, bcs;
    rcs.d = bcs.d = &d, rcs.ok = true, rcs.render = true;
    d.rcs = &rcs, d.bcs = &bcs;
    CHECK(render_init(d) && rect_init(d));
    render_hook(d);
    Feedback(d).all(true);
    std::fclose(g_out);
    std::printf("%u batches, %u failures\n", g_batches, g_fail);
    return g_fail != 0;
}
