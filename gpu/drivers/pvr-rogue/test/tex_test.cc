// Host check of the Rogue texture state: screen format X8B8G8R8, array layers and views
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/pvr-rogue/pipe.cc"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace usr {
void free(void* p) { std::free(p); } // caches of pipe.cc
} // namespace usr

namespace pvr::rogue::rt {
bool host_to_gpu(uintptr_t host, uint64_t, uint64_t& gpu) { return gpu = host & 0xffffffffffu, true; } // 40 bit GPU VA
bool flush_gpu_range(uint64_t, uint64_t) { return true; }
void wait_idle() {}
} // namespace pvr::rogue::rt

namespace pvr::rogue {
const RogueDevice* rogue_device() { return nullptr; }
} // namespace pvr::rogue

static int g_checks = 0, g_fail = 0;
#define CHECK(c)                                                                                                   \
    do {                                                                                                           \
        ++g_checks;                                                                                                \
        if (!(c)) ++g_fail, std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                              \
    } while (0)
#define CHECK_EQ(a, b)                                                                                             \
    do {                                                                                                           \
        ++g_checks;                                                                                                \
        const uint64_t va_ = (a);                                                                                    \
        const uint64_t vb_ = (b);                                                                                 \
        if (va_ != vb_)                                                                                            \
            ++g_fail, std::printf("FAIL %s:%d: %s = 0x%llx, expected 0x%llx\n", __FILE__, __LINE__, #a,             \
                                  (unsigned long long)va_, (unsigned long long)vb_);                                \
    } while (0)

namespace {

namespace R = pvr::rogue;

uint64_t texaddr(uint64_t word1) { return (word1 >> 16 & ((uint64_t{1} << 38) - 1u)) << 2; }

// Layers sampled, rendered and copied: views of a layer, cube views of an array, the twiddled layer stride of the TPU
void test_layers() {
    std::vector<uint8_t> mem(1u << 20);
    const uintptr_t base = (reinterpret_cast<uintptr_t>(mem.data()) + 4095u) & ~uintptr_t{4095u};
    const uint64_t gbase = base & 0xffffffffffu; // its GPU address
    R::raster::TextureState ts;
    const char* why = nullptr;

    // Twiddled 2D array, 16x16 RGBA8, 4 layers, 3 levels: each layer a full chain to 1x1 (1364 bytes), 4K apart
    P::Texture t;
    t.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t.target = abi::PipeTexTarget::k2DArray;
    t.width = t.height = 16, t.depth = 4, t.levels = 3;
    CHECK_EQ(hook_tex_size(nullptr, t), 4u * 4096u);
    t.mem = {base, 4u * 4096u}, t.driver_layout = true;
    const uint32_t texel = 0x11223344u;
    CHECK(hook_tex_write(nullptr, t, 1, 3, 1, 0, 1, 1, &texel));
    // Level 1 of layer 3 at 3 * 4096 + 1024; (1, 0) is twiddle index 2 in its 8x8 square
    uint32_t got = 0;
    std::memcpy(&got, reinterpret_cast<const uint8_t*>(base) + 3 * 4096 + 1024 + 2 * 4, 4);
    CHECK_EQ(got, texel);
    uint32_t back = 0;
    CHECK(hook_tex_read(nullptr, t, 1, 3, 1, 0, 1, 1, &back));
    CHECK_EQ(back, texel);

    // 2D view of layer 3: level 0 of that layer, BASELEVEL picks the level
    P::TexBinding tb;
    tb.tex = t;
    tb.tex.target = abi::PipeTexTarget::k2D, tb.tex.first_layer = 3, tb.tex.layers = 1;
    tb.tex.base_level = 1, tb.tex.max_level = 2;
    CHECK(make_texture_state(tb, ts, why));
    CHECK_EQ(texaddr(ts.image_word1), gbase + 3 * 4096);
    CHECK_EQ(ts.image_word1, R::tex_image_word1_layered(gbase + 3 * 4096, 1, 2, 1, true, true));
    CHECK_EQ(ts.image_word0 & 7u, R::kTexType2D);
    CHECK_EQ(ts.image_word0 >> 34 & 0x3fffu, 15u); // level 0 width
    // The array itself: typed 2D state of the first layer, the shader adds the layer offset from the meta words
    tb.tex = t;
    tb.tex.first_layer = 1, tb.tex.layers = 3;
    CHECK(make_texture_state(tb, ts, why));
    CHECK_EQ(ts.image_word0 & 7u, R::kTexType2D);
    CHECK_EQ(ts.image_word1, R::tex_image_word1_layered(gbase + 4096, 3, 3, 0, true, true));
    CHECK_EQ(ts.meta[R::usc::kMetaLayerMax], 0x40000000u); // 2.0f
    CHECK_EQ(ts.meta[R::usc::kMetaLayerStride], 4096u);
    CHECK_EQ(ts.meta[R::usc::kMetaBaseLo], static_cast<uint32_t>(gbase + 4096));
    CHECK_EQ(ts.meta[R::usc::kMetaBaseHi], static_cast<uint32_t>((gbase + 4096) >> 32));
    CHECK_EQ(ts.meta[R::usc::kMetaLayers], 0x40400000u); // 3.0f
    tb.tex.layers = 4; // past the storage
    CHECK(!make_texture_state(tb, ts, why));
    tb.tex.target = abi::PipeTexTarget::k2D, tb.tex.layers = 2; // a 2D view has one layer
    CHECK(!make_texture_state(tb, ts, why));

    // Cube views of a 12 layer array, 20x12: power of two levels 32x16 and 16x8, the chain to 1x1 (2732 bytes)
    t.width = 20, t.height = 12, t.depth = 12, t.levels = 2;
    CHECK_EQ(hook_tex_size(nullptr, t), 12u * 4096u);
    t.mem.size = 12u * 4096u;
    tb.tex = t;
    tb.tex.target = abi::PipeTexTarget::kCube, tb.tex.first_layer = 6, tb.tex.layers = 6;
    CHECK(make_texture_state(tb, ts, why));
    CHECK_EQ(ts.image_word0 & 7u, R::kTexTypeCube);
    CHECK_EQ(ts.image_word1, R::tex_image_word1_layered(gbase + 6 * 4096, 6, 2, 0, true, true));
    CHECK(hook_tex_write(nullptr, t, 1, 7, 0, 0, 1, 1, &texel));
    std::memcpy(&got, reinterpret_cast<const uint8_t*>(base) + 7 * 4096 + 2048, 4);
    CHECK_EQ(got, texel);
    // A cube's own faces: 4K apart like any layers
    t.target = abi::PipeTexTarget::kCube, t.depth = 6, t.levels = 1;
    CHECK_EQ(hook_tex_size(nullptr, t), 6u * 4096u);

    // Linear 1D array, 32 texels, 4 layers, 2 levels: a 1D view of one level of layer 2
    P::Texture l;
    l.fmt = abi::PipeFmt::kR8G8B8A8Unorm, l.target = abi::PipeTexTarget::k1D, l.width = 32, l.height = 1;
    l.depth = 4, l.levels = 2, l.mem = {base, 4 * 128 + 4 * 64};
    tb.tex = l;
    tb.tex.first_layer = 2, tb.tex.layers = 1, tb.tex.base_level = tb.tex.max_level = 1;
    CHECK(make_texture_state(tb, ts, why));
    CHECK_EQ(ts.image_word1, R::tex_image_word1_layered(gbase + 4 * 128 + 2 * 64, 1, 1, 0, true, true));
    CHECK_EQ(ts.image_word0 >> 34 & 0x3fffu, 15u); // the level's width
    tb.tex.base_level = 0, tb.tex.max_level = 1000; // a layer of the linear layout has no chain of levels
    CHECK(!make_texture_state(tb, ts, why));
    // Mipmapped 1D textures and their arrays are twiddled, levels a power of two, the chain held down to 1
    l.target = abi::PipeTexTarget::k1D, l.width = 20, l.depth = 1, l.levels = 3;
    CHECK_EQ(hook_tex_size(nullptr, l), (32u + 16u + 8u + 4u + 2u + 1u) * 4u);
    l.target = abi::PipeTexTarget::k1DArray, l.depth = 2, l.levels = 1;
    CHECK_EQ(hook_tex_size(nullptr, l), 0u); // a single level is the same linear and twiddled
    l.width = 32, l.depth = 4, l.levels = 2, l.target = abi::PipeTexTarget::k1D;
    // Typed cube state reads twiddled texels
    tb.tex = l;
    tb.tex.target = abi::PipeTexTarget::kCube, tb.tex.width = tb.tex.height = 8, tb.tex.depth = 6, tb.tex.levels = 1;
    tb.tex.layers = 6;
    CHECK(!make_texture_state(tb, ts, why));

    // 3D: 4x4x4 cubes in Morton order, slices of 4x4 twiddled squares in them (Mesa pco/usclib/tex.cl:153-212)
    P::Texture v;
    v.fmt = abi::PipeFmt::kR8G8B8A8Unorm, v.target = abi::PipeTexTarget::k3D;
    v.width = v.height = v.depth = 8, v.levels = 2;
    CHECK_EQ(hook_tex_size(nullptr, v), (512u + 3u * 64u) * 4u); // levels 4, 2 and 1 take a 4x4x4 cube each
    v.mem = {base, (512u + 3u * 64u) * 4u}, v.driver_layout = true;
    std::memset(mem.data(), 0, mem.size() - (base - reinterpret_cast<uintptr_t>(mem.data())));
    CHECK(hook_tex_write(nullptr, v, 0, 1, 1, 0, 1, 1, &texel)); // (1, 0, 1): slice 1, square index 2
    std::memcpy(&got, reinterpret_cast<const uint8_t*>(base) + (16 + 2) * 4, 4);
    CHECK_EQ(got, texel);
    CHECK(hook_tex_write(nullptr, v, 0, 0, 4, 0, 1, 1, &texel)); // (4, 0, 0): cube 2, after y bit 0
    std::memcpy(&got, reinterpret_cast<const uint8_t*>(base) + 128 * 4, 4);
    CHECK_EQ(got, texel);
    CHECK(hook_tex_write(nullptr, v, 0, 4, 0, 0, 1, 1, &texel)); // (0, 0, 4): cube 4
    std::memcpy(&got, reinterpret_cast<const uint8_t*>(base) + 256 * 4, 4);
    CHECK_EQ(got, texel);
    CHECK(hook_tex_write(nullptr, v, 1, 3, 1, 2, 1, 1, &texel)); // level 1 (1, 2, 3)
    std::memcpy(&got, reinterpret_cast<const uint8_t*>(base) + (512 + 48 + 6) * 4, 4);
    CHECK_EQ(got, texel);
    // 16x16x16: cube (1, 2, 3) has the bits y0 x0 z0 y1 x1 z1 = 0, 1, 1, 1, 0, 1 = 46; slice 1, square index 3
    v.width = v.height = v.depth = 16, v.levels = 1, v.mem.size = 16u * 16u * 16u * 4u;
    CHECK(hook_tex_write(nullptr, v, 0, 13, 5, 9, 1, 1, &texel));
    std::memcpy(&got, reinterpret_cast<const uint8_t*>(base) + (46 * 64 + 16 + 3) * 4, 4);
    CHECK_EQ(got, texel);
    // Non power of two 3D levels align each axis to 4: 5x3x2 is stored as 8x4x4
    v.width = 5, v.height = 3, v.depth = 2, v.levels = 1;
    CHECK_EQ(hook_tex_size(nullptr, v), 8u * 4u * 4u * 4u);

    // Compressed arrays twiddle 4x4 blocks: BC1 16x16, one layer of 16 blocks, layers 4K apart
    P::Texture c;
    c.fmt = abi::PipeFmt::kBc1Unorm, c.target = abi::PipeTexTarget::k2DArray;
    c.width = c.height = 16, c.depth = 2, c.levels = 1;
    CHECK_EQ(hook_tex_size(nullptr, c), 2u * 4096u);

    // A single level sampler keeps the clamped LOD positive for the minification filter, at the base level
    tb = P::TexBinding{};
    tb.tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm, tb.tex.width = tb.tex.height = 16, tb.tex.levels = 1;
    tb.tex.mem = {base, 16 * 16 * 4};
    tb.samp.min = abi::PipeFilter::kLinear;
    CHECK(make_texture_state(tb, ts, why));
    CHECK_EQ(ts.sampler_word0 >> 23 & 0x3ffu, 16u); // 0.25 in 4.6
    tb.samp.max_lod = 0.0f;
    CHECK(make_texture_state(tb, ts, why));
    CHECK_EQ(ts.sampler_word0 >> 23 & 0x3ffu, 0u);

    // Rendered at a level or layer of a linear texture, whose surface starts there; twiddled layers are no targets
    P::Surface s;
    s.fmt = abi::PipeFmt::kR8G8B8A8Unorm, s.width = s.height = 32, s.pitch = 128, s.level = 1;
    s.mem = {base + 0x4000, 128 * 32};
    uint64_t gva = 0;
    pvr::rogue::RtFmt rf{};
    CHECK(draw_target_va(s, gva, rf) && gva == gbase + 0x4000 && rf == pvr::rogue::RtFmt::kRgba8);
    s.level = 0, s.layer = 2, s.target = abi::PipeTexTarget::k1DArray, s.height = 1, s.mem.size = 128;
    CHECK(draw_target_va(s, gva, rf) && gva == gbase + 0x4000);
    s.pitch = 0, s.target = abi::PipeTexTarget::k2DArray, s.height = 32;
    CHECK(!draw_target_va(s, gva, rf));

    // Copied from level 1 of layer 3 of the twiddled 16x16 array
    t.target = abi::PipeTexTarget::k2DArray, t.width = t.height = 16, t.depth = 4, t.levels = 3;
    t.mem.size = 4u * 4096u;
    P::Surface src;
    src.fmt = t.fmt, src.mem = t.mem, src.target = t.target, src.level = 1, src.layer = 3, src.width = src.height = 8;
    src.tex_width = src.tex_height = 16, src.depth = 4, src.levels = 3;
    CHECK(blit_source(src, abi::PipeFilter::kNearest, tb));
    CHECK(make_texture_state(tb, ts, why));
    CHECK_EQ(ts.image_word1, R::tex_image_word1_layered(gbase + 3 * 4096, 1, 1, 1, true, true));
    // and from a linear level, which starts at mem
    src = P::Surface{};
    src.fmt = t.fmt, src.width = src.height = 32, src.pitch = 128, src.level = 1, src.mem = {base + 0x4000, 128 * 32};
    CHECK(blit_source(src, abi::PipeFilter::kNearest, tb));
    CHECK(make_texture_state(tb, ts, why));
    CHECK_EQ(texaddr(ts.image_word1), gbase + 0x4000);
}

} // namespace

int main() {
    P::TexBinding tb;
    tb.tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm, tb.tex.width = tb.tex.height = 16, tb.tex.levels = 1;
    tb.tex.mem = {0x100000, 16 * 16 * 4};
    R::raster::TextureState rgba, xbgr;
    const char* why = nullptr;
    assert(make_texture_state(tb, rgba, why));
    tb.tex.fmt = abi::PipeFmt::kX8B8G8R8Unorm;
    assert(make_texture_state(tb, xbgr, why));
    // bytes X, B, G, R of U8U8U8U8: red from source 3, green 2, blue 1, alpha one
    assert(xbgr.image_word0 == R::tex_image_word0(16, 16, R::kTexFmtU8U8U8U8, R::kTexSwizSrc3, R::kTexSwizSrc2, R::kTexSwizSrc1, R::kTexSwizOne));
    assert(xbgr.image_word1 == rgba.image_word1);
    assert(hook_fmt_caps(nullptr, abi::PipeFmt::kX8B8G8R8Unorm) == (abi::kFmtCapFilter | abi::kFmtCapTexture));
    assert(!hook_fmt_caps(nullptr, abi::PipeFmt::kB8G8R8Unorm) && !hook_fmt_caps(nullptr, abi::PipeFmt::kB2G3R3Unorm));
    tb.tex.fmt = abi::PipeFmt::kB8G8R8Unorm;
    assert(!make_texture_state(tb, xbgr, why));
    // no border colour table: clamp to border and GL_CLAMP with linear filtering declined, GL_CLAMP with nearest
    // filtering is clamp to edge; wrap modes the target does not use are not checked
    {
        P::TexBinding bt = tb;
        bt.tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm, bt.samp.mag = bt.samp.min = abi::PipeFilter::kNearest;
        R::raster::TextureState a, e;
        bt.samp.wrap[0] = bt.samp.wrap[1] = bt.samp.wrap[2] = abi::PipeWrap::kClampToEdge;
        CHECK(make_texture_state(bt, e, why));
        bt.samp.wrap[1] = abi::PipeWrap::kClampToBorder;
        CHECK(!make_texture_state(bt, a, why) && why && !std::strcmp(why, "border colour"));
        bt.samp.wrap[1] = abi::PipeWrap::kClamp;
        CHECK(make_texture_state(bt, a, why) && a.sampler_word0 == e.sampler_word0);
        bt.samp.min = abi::PipeFilter::kLinear;
        CHECK(!make_texture_state(bt, a, why));
        bt.samp.min = abi::PipeFilter::kNearest, bt.samp.mag = abi::PipeFilter::kLinear;
        CHECK(!make_texture_state(bt, a, why));
        bt.samp.wrap[1] = abi::PipeWrap::kClampToEdge, bt.samp.wrap[2] = abi::PipeWrap::kClampToBorder;
        CHECK(make_texture_state(bt, a, why));
        bt.samp.wrap[0] = abi::PipeWrap::kClampToBorder;
        CHECK(!make_texture_state(bt, a, why));
        bt.samp.wrap[0] = abi::PipeWrap::kRepeat, bt.samp.wrap[1] = abi::PipeWrap::kClampToBorder;
        bt.tex.target = abi::PipeTexTarget::k1D, bt.tex.height = 1;
        CHECK(make_texture_state(bt, a, why));
        bt.tex.target = abi::PipeTexTarget::kCube, bt.tex.height = 16, bt.tex.depth = 6, bt.tex.mem.size = 1u << 20;
        bt.tex.driver_layout = true;
        bt.samp.wrap[0] = bt.samp.wrap[1] = bt.samp.wrap[2] = abi::PipeWrap::kClampToBorder;
        CHECK(make_texture_state(bt, a, why));
    }
    // maximum anisotropy rounded down to 2, 4, 8 or 16 (sampler word bits 33..35); integer textures none
    {
        P::TexBinding bt = tb;
        bt.tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm;
        static constexpr uint32_t kAniso[][2] = {{0, 0}, {1, 0}, {2, 1}, {3, 1}, {4, 2}, {7, 2}, {8, 3}, {15, 3}, {16, 4}, {64, 4}};
        R::raster::TextureState a;
        for (const auto& e : kAniso) {
            bt.samp.max_aniso = e[0];
            CHECK(make_texture_state(bt, a, why) && (a.sampler_word0 >> 33 & 7u) == e[1]);
        }
        bt.tex.fmt = abi::PipeFmt::kR8G8B8A8Uint;
        CHECK(make_texture_state(bt, a, why) && (a.sampler_word0 >> 33 & 7u) == 0u);
    }
    // sRGB rendering only with an sRGB format that renders
    abi::PipeCaps caps{};
    hook_caps(nullptr, caps);
    const bool srgb_rt = (hook_fmt_caps(nullptr, abi::PipeFmt::kR8G8B8A8Srgb) & abi::kFmtCapRender) ||
                         (hook_fmt_caps(nullptr, abi::PipeFmt::kB8G8R8A8Srgb) & abi::kFmtCapRender);
    CHECK(!(caps.features2 & abi::kPipeFeat2SrgbRender) || srgb_rt);
    test_layers();
    std::printf("rogue tex test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
