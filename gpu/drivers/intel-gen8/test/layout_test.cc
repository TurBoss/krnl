// Host test of the Gen8 to Gen11 surface layouts against layouts computed by hand from the PRM rules
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-common/render.h"

#include <stdio.h>
#include <stdlib.h>

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
}

namespace fb::gen8 {
const HwCaps& hw_caps(const Device&) { // the defaults of render.h
    static constexpr HwCaps kCaps;
    return kCaps;
}
}

namespace {

using namespace fb::gen8;
namespace P = gpu::pipe;
using Target = abi::PipeTexTarget;

int checks, failures;

void check_eq(unsigned long long a, unsigned long long b, const char* what, int line) {
    ++checks;
    if (a != b) ++failures, printf("layout_test.cc:%d: %s = %llu, expected %llu\n", line, what, a, b);
}
#define CHECK_EQ(a, b) check_eq((a), (b), #a, __LINE__)

struct Gpu {
    Device d;
    explicit Gpu(Platform p) { d.info_hw = &platform_info(p); }
};

P::Texture tex(P::PipeFmt f, Target target, uint32_t w, uint32_t h, uint32_t depth, uint32_t levels, uint32_t samples = 1) {
    P::Texture t;
    t.fmt = f, t.target = target, t.width = w, t.height = h, t.depth = depth, t.levels = levels, t.samples = samples;
    return t;
}

TexPos pos(const Device& d, const P::Texture& t, const TexLayout& y, uint32_t level, uint32_t slice) {
    return native_pos(d, t, y, level, slice);
}

// Levels below and right of level 0, aligned to 4 x 4: the same on all generations
void test_mip_chain(const Device& d) {
    const P::Texture t = tex(P::PipeFmt::kR8G8B8A8Unorm, Target::k2D, 64, 32, 1, 7);
    const TexLayout y = tex_layout(d, t);
    CHECK_EQ(y.pitch, 256), CHECK_EQ(y.qpitch, 56), CHECK_EQ(y.bytes, 256 * 56 + 64), CHECK_EQ(y.tiled, false);
    const uint32_t px[7][2] = {{0, 0}, {0, 32}, {32, 32}, {32, 40}, {32, 44}, {32, 48}, {32, 52}};
    for (uint32_t l = 0; l < 7; ++l) CHECK_EQ(pos(d, t, y, l, 0).x, px[l][0]), CHECK_EQ(pos(d, t, y, l, 0).y, px[l][1]);
    CHECK_EQ(tex_image(d, t, y, 3, 0).offset, 40 * 256 + 32 * 4);
}

void test_array(const Device& d) {
    const P::Texture t = tex(P::PipeFmt::kR8G8B8A8Unorm, Target::k2DArray, 20, 10, 3, 2);
    const TexLayout y = native_layout(d, t, ShadowKind::kColor, 4);
    CHECK_EQ(y.tiled, true), CHECK_EQ(y.w_tiled, false), CHECK_EQ(y.halign, 4), CHECK_EQ(y.valign, 4);
    CHECK_EQ(y.qpitch, 20), CHECK_EQ(y.pitch, 128), CHECK_EQ(y.bytes, 64 * 128);
    CHECK_EQ(pos(d, t, y, 1, 2).x, 0), CHECK_EQ(pos(d, t, y, 1, 2).y, 12 + 2 * 20);
}

// BDW aligns blocks to one block, SKL and later to 4 blocks
void test_compressed(const Device& d) {
    const P::Texture t = tex(P::PipeFmt::kBc1Unorm, Target::k2D, 20, 20, 1, 3);
    const TexLayout y = tex_layout(d, t);
    if (!d.gen9()) {
        CHECK_EQ(y.qpitch, 8), CHECK_EQ(y.pitch, 64), CHECK_EQ(y.bytes, 8 * 64 + 64);
        CHECK_EQ(pos(d, t, y, 2, 0).x, 3), CHECK_EQ(pos(d, t, y, 2, 0).y, 5);
    } else {
        CHECK_EQ(y.qpitch, 12), CHECK_EQ(y.pitch, 64), CHECK_EQ(y.bytes, 12 * 64 + 64);
        CHECK_EQ(pos(d, t, y, 2, 0).x, 4), CHECK_EQ(pos(d, t, y, 2, 0).y, 8);
    }
}

// BDW: 2D with a height of 1; SKL and later: levels side by side, aligned to 64, QPitch in elements
void test_1d(const Device& d) {
    const P::Texture t = tex(P::PipeFmt::kR8G8B8A8Unorm, Target::k1DArray, 100, 1, 2, 3);
    const TexLayout y = tex_layout(d, t), n = native_layout(d, t, ShadowKind::kColor, 4);
    CHECK_EQ(n.pitch, y.pitch), CHECK_EQ(n.bytes, y.bytes), CHECK_EQ(n.tiled, false);
    if (!d.gen9()) {
        CHECK_EQ(y.qpitch, 8), CHECK_EQ(y.pitch, 448), CHECK_EQ(y.bytes, 16 * 448 + 64);
        CHECK_EQ(pos(d, t, y, 2, 1).x, 52), CHECK_EQ(pos(d, t, y, 2, 1).y, 12);
        CHECK_EQ(tex_image(d, t, y, 2, 1).offset, 12 * 448 + 52 * 4);
    } else {
        CHECK_EQ(y.qpitch, 256), CHECK_EQ(y.pitch, 1024), CHECK_EQ(y.bytes, 2 * 1024 + 64);
        CHECK_EQ(pos(d, t, y, 2, 1).x, 192), CHECK_EQ(pos(d, t, y, 2, 1).y, 1);
        CHECK_EQ(tex_image(d, t, y, 2, 1).offset, 1024 + 192 * 4);
    }
    // depth is tiled and laid out as 2D everywhere
    const P::Texture z = tex(P::PipeFmt::kZ32Float, Target::k1D, 100, 1, 1, 2);
    const TexLayout zy = native_layout(d, z, ShadowKind::kDepth, 4);
    CHECK_EQ(zy.tiled, true), CHECK_EQ(zy.qpitch, 8), CHECK_EQ(zy.pitch, 512), CHECK_EQ(pos(d, z, zy, 1, 0).y, 4);
}

// BDW: 2^L planes of level L in a row; SKL and later: QPitch apart like array slices, whole tiles when tiled
void test_3d(const Device& d) {
    const P::Texture t = tex(P::PipeFmt::kR8G8B8A8Unorm, Target::k3D, 16, 8, 4, 3);
    const TexLayout y = native_layout(d, t, ShadowKind::kColor, 4), l = tex_layout(d, t);
    if (!d.gen9()) {
        CHECK_EQ(y.volume, true), CHECK_EQ(y.qpitch, 8), CHECK_EQ(y.pitch, 128), CHECK_EQ(y.bytes, 64 * 128);
        CHECK_EQ(pos(d, t, y, 0, 3).x, 0), CHECK_EQ(pos(d, t, y, 0, 3).y, 24);
        CHECK_EQ(pos(d, t, y, 1, 1).x, 8), CHECK_EQ(pos(d, t, y, 1, 1).y, 32);
        CHECK_EQ(pos(d, t, y, 2, 0).x, 0), CHECK_EQ(pos(d, t, y, 2, 0).y, 36);
        CHECK_EQ(l.volume, true), CHECK_EQ(l.pitch, 64), CHECK_EQ(l.bytes, 40 * 64 + 64);
    } else {
        CHECK_EQ(y.volume, false), CHECK_EQ(y.qpitch, 32), CHECK_EQ(y.pitch, 128), CHECK_EQ(y.bytes, 128 * 128);
        CHECK_EQ(pos(d, t, y, 1, 1).x, 0), CHECK_EQ(pos(d, t, y, 1, 1).y, 8 + 32);
        CHECK_EQ(pos(d, t, y, 2, 0).x, 8), CHECK_EQ(pos(d, t, y, 2, 0).y, 8);
        CHECK_EQ(l.volume, false), CHECK_EQ(l.qpitch, 12), CHECK_EQ(l.pitch, 64), CHECK_EQ(l.bytes, 12 * 4 * 64 + 64);
    }
}

// Faces are array slices with two rows of padding below the last
void test_cube(const Device& d) {
    const P::Texture t = tex(P::PipeFmt::kR8G8B8A8Unorm, Target::kCube, 16, 16, 6, 1);
    const TexLayout y = native_layout(d, t, ShadowKind::kColor, 4), l = tex_layout(d, t);
    CHECK_EQ(y.qpitch, 16), CHECK_EQ(y.pitch, 128), CHECK_EQ(y.bytes, 128 * 128);
    CHECK_EQ(pos(d, t, y, 0, 5).y, 80);
    CHECK_EQ(l.pitch, 64), CHECK_EQ(l.bytes, 98 * 64 + 64);
}

void test_tiled(const Device& d) {
    const P::Texture t = tex(P::PipeFmt::kR16G16B16A16Float, Target::k2D, 100, 50, 1, 1);
    const TexLayout y = native_layout(d, t, ShadowKind::kColor, 8);
    CHECK_EQ(y.pitch, 896), CHECK_EQ(y.qpitch, 52), CHECK_EQ(y.bytes, 896 * 64);
    const P::Texture wide = tex(P::PipeFmt::kR32G32B32A32Float, Target::k2D, 20000, 4, 1, 1);
    CHECK_EQ(native_layout(d, wide, ShadowKind::kColor, 16).bytes, 0); // above max_pitch
}

// Separate stencil 8 x 8 in W tiles, D16 8 x 4, other depth 4 x 4
void test_depth_stencil(const Device& d) {
    const P::Texture t = tex(P::PipeFmt::kZ24UnormS8Uint, Target::k2DArray, 100, 50, 2, 2);
    const TexLayout s = native_layout(d, t, ShadowKind::kStencil, 1);
    CHECK_EQ(s.w_tiled, true), CHECK_EQ(s.halign, 8), CHECK_EQ(s.valign, 8);
    CHECK_EQ(s.qpitch, 88), CHECK_EQ(s.pitch, 256), CHECK_EQ(s.bytes, 96 * 256);
    CHECK_EQ(pos(d, t, s, 1, 1).x, 0), CHECK_EQ(pos(d, t, s, 1, 1).y, 56 + 88);
    const P::Texture z16 = tex(P::PipeFmt::kZ16Unorm, Target::k2D, 100, 50, 1, 2);
    const TexLayout a = native_layout(d, z16, ShadowKind::kDepth, 2);
    CHECK_EQ(a.halign, 8), CHECK_EQ(a.valign, 4), CHECK_EQ(a.qpitch, 80), CHECK_EQ(a.pitch, 256), CHECK_EQ(a.bytes, 96 * 256);
    const P::Texture z32 = tex(P::PipeFmt::kZ32Float, Target::k2D, 100, 50, 1, 2);
    const TexLayout b = native_layout(d, z32, ShadowKind::kDepth, 4);
    CHECK_EQ(b.halign, 4), CHECK_EQ(b.qpitch, 80), CHECK_EQ(b.pitch, 512), CHECK_EQ(b.bytes, 96 * 512);
    CHECK_EQ(pos(d, z32, b, 1, 0).y, 52);
}

void test_hiz(const Device& d) {
    const P::Texture t = tex(P::PipeFmt::kZ32Float, Target::k2DArray, 100, 50, 2, 3);
    HizSurf h;
    CHECK_EQ(hiz_size(d, t), 96 * 128);
    CHECK_EQ(hiz_place(d, t, 0, h), true), CHECK_EQ(h.pitch, 128), CHECK_EQ(h.qpitch, 88), CHECK_EQ(h.addr, 0);
    CHECK_EQ(hiz_place(d, t, 1, h), false); // 50 x 25
    const P::Texture e = tex(P::PipeFmt::kZ32Float, Target::k2D, 64, 32, 1, 3);
    CHECK_EQ(hiz_place(d, e, 2, h), true), CHECK_EQ(h.qpitch, 32 + 16), CHECK_EQ(hiz_size(d, e), 32 * 128);
    const P::Texture ms = tex(P::PipeFmt::kZ32Float, Target::k2D, 100, 50, 1, 1, 4);
    CHECK_EQ(hiz_size(d, ms), 64 * 256);
    CHECK_EQ(hiz_place(d, ms, 0, h), true), CHECK_EQ(h.pitch, 256), CHECK_EQ(h.qpitch, 104);
    CHECK_EQ(hiz_size(d, tex(P::PipeFmt::kZ32Float, Target::k3D, 16, 16, 4, 1)), 0);
}

void test_targets(const Device& d) {
    CHECK_EQ(target_rows(d, ShadowKind::kColor, 50), 64), CHECK_EQ(target_rows(d, ShadowKind::kDepth, 70), 96);
    CHECK_EQ(target_rows(d, ShadowKind::kStencil, 50), 64), CHECK_EQ(target_rows(d, ShadowKind::kStencil, 70), 128);
    HwSurf s;
    s.addr = 0x10000, s.pitch = 256, s.qpitch = 64, s.depth = 4, s.bytes = 4 * 64 * 256, s.tiled_y = true;
    HwSurf l = layer_of(s, 2);
    CHECK_EQ(l.addr, 0x10000 + 2 * 64 * 256), CHECK_EQ(l.depth, 1), CHECK_EQ(l.bytes, 64 * 256), CHECK_EQ(l.layer, 0);
    s.w_tiled = true, s.tiled_y = false;
    CHECK_EQ(layer_of(s, 2).addr, 0x10000 + 2 * 64 * 128);
    s.w_tiled = false, s.samples = 4;
    CHECK_EQ(layer_of(s, 1).addr, 0x10000 + 4 * 64 * 256);
    s.native = true;
    l = layer_of(s, 3);
    CHECK_EQ(l.addr, 0x10000), CHECK_EQ(l.layer, 3), CHECK_EQ(l.depth, 1);
    s.native = false, s.interleaved = true;
    CHECK_EQ(layer_of(s, 2).addr, 0x10000), CHECK_EQ(layer_of(s, 2).layer, 2);
}

} // namespace

int main() {
    const Platform gens[] = {Platform::kBdw, Platform::kSkl, Platform::kKbl, Platform::kIcl};
    for (Platform p : gens) {
        Gpu g(p);
        const Device& d = g.d;
        test_mip_chain(d), test_array(d), test_compressed(d), test_1d(d), test_3d(d), test_cube(d), test_tiled(d);
        test_depth_stencil(d), test_hiz(d), test_targets(d);
    }
    printf("layout_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
