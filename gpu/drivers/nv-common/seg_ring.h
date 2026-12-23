// NVIDIA streaming ring of fence-tracked segments in driver VRAM, shared by nv-fermi and nv-kepler
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/gpu.h"
#include "usr/usr.h"

namespace fb::nv {

// A segment is reused once the fence after its last user has passed. Ctx is the channel its users run on:
// wait_seq(ctx, seq) and next_seq(ctx) are found by ADL. alloc() may wait on fences, so call it before opening a Pb.
template <class Ctx> struct SegRing {
    Mem mem;
    uint64_t put = 0;
    uint32_t seg_shift = 0, nseg = 0, cur = ~0u;
    uint32_t* seq = nullptr;

    bool init(Gpu& d, VramHeap& heap, uint32_t shift, uint32_t segs) {
        seg_shift = shift;
        nseg = segs < 2 ? 2 : segs;
        mem = d.alloc(heap, uint64_t{nseg} << seg_shift, 0x1000);
        seq = static_cast<uint32_t*>(usr::malloc(nseg * sizeof(uint32_t)));
        if (!mem || !seq) return false;
        for (uint32_t i = 0; i < nseg; ++i) seq[i] = 0;
        return true;
    }
    bool alloc(Ctx& c, uint64_t bytes, uint64_t align, uint64_t& vram) {
        if (!bytes || bytes > seg_bytes() || !align || (align & (align - 1))) return false;
        uint64_t at = (put + align - 1) & ~(align - 1);
        if (at + bytes > mem.size) at = 0;
        const uint32_t s0 = static_cast<uint32_t>(at >> seg_shift), s1 = static_cast<uint32_t>((at + bytes - 1) >> seg_shift);
        for (uint32_t s = s0; s <= s1; ++s) {
            if (s != cur) wait_seq(c, seq[s]);
            seq[s] = next_seq(c);
        }
        cur = s1;
        vram = mem.vram + at;
        put = at + bytes;
        return true;
    }
    [[nodiscard]] uint64_t seg_bytes() const { return uint64_t{1} << seg_shift; }
};

} // namespace fb::nv
