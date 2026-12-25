// SGX540 command memory of the driver against the words the user space driver's generators give for the same state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "scenes.h"

namespace rig {
namespace {

using namespace pvr::sgx;
#include "sgx540_words.inc"

constexpr uint32_t kDoutu = 0xffffff00u; // all but the USE base register and the page, which each driver assigns
constexpr uint32_t kSkip = 0;            // an address a relocation fills in there

struct Mask { uint32_t at, mask; };

template <size_t N, size_t M>
void compare(const char* what, const uint32_t (&want)[N], const uint32_t* got, const Mask (&masks)[M]) {
    for (uint32_t i = 0; i < N; ++i) {
        uint32_t m = ~0u;
        for (const Mask& k : masks) if (k.at == i) m = k.mask;
        check((want[i] & m) == (got[i] & m), "%s word %x: %08x, not %08x", what, i, got[i], want[i]);
    }
}

} // namespace

void words540() {
    const CoreDesc& c = kSgx540;
    std::vector<uint32_t> heap(kHeapBytes / 4), rast(kRastgeomBytes / 4), usse(kUsseBytes / 4), vtx(kVtxBytes / 4);
    frame_init_usse(c, usse.data(), 0);
    FrameConfig cfg;
    cfg.core = &c;
    cfg.width = 320, cfg.height = 240, cfg.stride_px = 320;
    cfg.target_va = c.layout->surface + 0x4ca000, cfg.depth_va = c.layout->surface + 0x4da000, cfg.dummy_tex_va = c.layout->tex;
    cfg.clear_color = 0xff000000u, cfg.store_depth = true;
    UseRegs use;
    FrameStreams s;
    check(frame_build(cfg, nullptr, 0, heap.data(), rast.data(), usse.data(), vtx.data(), use, s), "frame");
    compare("heap", kHeap, heap.data(), {{0x08, kDoutu}, {0x10, kDoutu}, {0x30, kDoutu}, {0x48, kDoutu}, {0x4c, ~0x07e00000u /* LOD bias, of one level */}, {0x64, kDoutu}, {0x90, kDoutu}, {0xa0, kDoutu}, {0xc4, kDoutu}});
    compare("setup record", kHeapSetup, heap.data() + 0x1120, {{0x8, kDoutu}, {0x1c, kDoutu}, {0x27, kSkip}});
    compare("secondary kick", kSecKick, heap.data() + kHeapSecKickOff / 4, {{0, kSkip}});
    // The background objects' secondary programs: relocated to the one that kicks
    compare("rastgeom", kRastgeom, rast.data(), {{0, kSkip}, {0x14, kSkip}});
    check(rast[0] == 0x04003000u && rast[0x14] == 0x04003000u, "background secondaries %08x %08x", rast[0], rast[0x14]);
    compare("TA stream", kTa, s.ta, {{13, kSkip}});
    compare("raster stream", kRaster, s.raster, {{35, kSkip}});
    compare("USSE", kUsse, usse.data(), {{0x70, ~0u}});
    compare("setup records", kRecords, vtx.data(), {{0, ~0u}});

    cfg.width = 160, cfg.height = 120, cfg.stride_px = 160, cfg.samples = 4;
    check(frame_build(cfg, nullptr, 0, heap.data(), rast.data(), usse.data(), vtx.data(), use, s), "4x MSAA frame");
    compare("4x MSAA raster stream", kRasterMsaa, s.raster, {{35, kSkip}});
    compare("4x MSAA emit", kUsseMsaa, usse.data(), {{0, ~0u}});

    for (const auto& d : kDms) {
        if (d[0] + d[1] > 127) continue;
        const uint32_t w = pds_dms_word(c, 0x30030002u, d[0], d[1], d[2]);
        const uint32_t want = d[3] | ((d[2] * 4 + 127) >> 7) << 18; // sgx_context.c adds the secondary size afterwards
        check(w == want, "DMS word of %u registers, %u temporaries, %u secondary: %08x, not %08x", d[0], d[1], d[2], w, want);
    }
    check(!pds_dms_word(c, 0x30030002u, 100, 40, 0), "more registers than the size field holds");

    auto primary = [&](uint32_t n, const uint32_t* want, uint32_t count) {
        PdsIssue is[4];
        const uint32_t u[3] = {0xa0a0a0a0u, 0xb1b1b1b1u, 0xc2c2c2c2u};
        for (uint32_t k = 0; k < n; ++k) {
            is[k].texissue = static_cast<uint8_t>(k), is[k].texdim = 2;
            is[k].useissue = static_cast<uint8_t>(k ? kDoutiNone : kDoutiColour0), is[k].usedim = k ? 1 : 4;
            is[k].ctl = 0x11110000u + k, is[k].fmt = 0x22220000u + k, is[k].addr = 0x33330000u + k;
        }
        uint32_t data[kPdsMaxData] = {}, code[kPdsMaxCode] = {}, nd = 0, nc = 0, off = 0;
        check(pds_gen_primary_issues(c, n, is, u, data, nd, code, nc, off, 32), "primary program of %u", n);
        check(nd + nc == count && off == nd * 4, "primary program of %u: %u + %u dwords, not %u", n, nd, nc, count);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t g = i < nd ? data[i] : code[i - nd];
            check(g == want[i], "primary program of %u word %x: %08x, not %08x", n, i, g, want[i]);
        }
    };
    primary(1, kPrimary1, std::size(kPrimary1));
    primary(2, kPrimary2, std::size(kPrimary2));
    primary(3, kPrimary3, std::size(kPrimary3));
    primary(4, kPrimary4, std::size(kPrimary4));

    for (const auto& t : kTex) {
        SurfaceDesc d;
        d.w = t[0], d.h = t[1], d.format = t[2], d.stride = linear_stride(c, t[2], t[0]);
        uint32_t w0 = 0, w1 = 0;
        check(d.stride == t[3] && tex_state_mode(c, w0, w1, d) && w0 == t[4] && w1 == t[5], "texture %ux%u: stride %u, %08x %08x", t[0], t[1], d.stride, w0, w1);
    }
}

} // namespace rig
