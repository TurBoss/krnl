// Host tests of the V3D texture and sampler records, formats and texture copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/format.h"
#include "drivers/bcm-v3d/records.h"
#include "drivers/bcm-v3d/texture.h"
#include "core/util/sw_fmt.h"
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using namespace fb::v3d;
namespace P = gpu::pipe;

static int g_fail = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) ++g_fail, std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); \
    } while (0)

static void test_half() {
    CHECK(half(1.0f) == 0x3c00 && half(-2.0f) == 0xc000 && half(0.0f) == 0 && half(65504.0f) == 0x7bff);
    CHECK(half(1e6f) == 0x7c00 && half(5.9604645e-8f) == 1 && half(0.5f) == 0x3800);
}

static void test_clear_color() {
    const float c[4] = {1.0f, 0.5f, 0.0f, 0.25f};
    const uint32_t bits[4] = {};
    uint32_t out[4];
    clear_color(rt_format(abi::PipeFmt::kR8G8B8A8Unorm), c, bits, out);
    CHECK(out[0] == (0xffu | 0x80u << 8 | 0x00u << 16 | 0x40u << 24));
    clear_color(rt_format(abi::PipeFmt::kB8G8R8A8Unorm), c, bits, out); // the store swaps R and B, not the TLB
    CHECK(out[0] == (0xffu | 0x80u << 8 | 0x00u << 16 | 0x40u << 24) && rt_format(abi::PipeFmt::kB8G8R8A8Unorm).rb_swap);
    clear_color(rt_format(abi::PipeFmt::kR16G16B16A16Float), c, bits, out);
    CHECK(out[0] == (0x3c00u | 0x3800u << 16) && out[1] == (0u | 0x3400u << 16));
    const uint32_t ints[4] = {1, 2, 3, 0xffffffffu};
    clear_color(rt_format(abi::PipeFmt::kR32G32B32A32Uint), c, ints, out);
    CHECK(out[0] == 1 && out[3] == 0xffffffffu);
}

static void test_records() {
    for (uint32_t ver : {42u, 71u}) {
        rec::ShaderState s;
        s.fs.code = 0x123450, s.fs.uniforms = 0x200000, s.vs.code = 0x223458, s.cs.code = 0x323460, s.varyings = 5;
        s.fs.four_thread = true, s.cs.min_in = 3, s.vs.out_seg = 2;
        uint8_t b[64] = {};
        rec::shader_state(b, ver, s);
        const cl::Bits p{b};
        const uint32_t base = ver >= 71 ? 64 : 96;
        CHECK(p.get(24, 8) == 5 && p.get(44, 4) == 2 && p.get(48, 4) == 2);
        CHECK(p.get(base, 1) == 1 && (p.get(base, 32) & ~7u) == 0x123450 && p.get(base + 32, 32) == 0x200000);
        CHECK((p.get(base + 64, 32) & ~7u) == 0x223458 && (p.get(base + 128, 32) & ~7u) == 0x323460);
        CHECK(p.get(rec::shader_state_bytes(ver) * 8, 32) == 0);
    }
    // 7.1.10 layout: base vertex and draw index flags per stage, the rest moves up
    rec::ShaderState s;
    s.cs.draw_index = true, s.vs.vertex_id = true, s.fs_writes_z = true, s.never_defer_fep_z = true, s.varyings = 7;
    uint8_t d[64] = {};
    CHECK(rec::has_draw_index(71, 10) && !rec::has_draw_index(71, 6) && !rec::has_draw_index(42, 20));
    rec::shader_state(d, 71, s, true);
    const cl::Bits q{d};
    CHECK(q.get(6, 1) == 1 && q.get(7, 1) == 1 && q.get(12, 1) == 1 && q.get(23, 1) == 1 && q.get(24, 8) == 7);
    CHECK(q.get(2, 4) == 0 && q.get(8, 4) == 0 && q.get(1, 1) == 1);
    rec::Attr a;
    CHECK(rec::attr_format(abi::PipeFmt::kR8G8B8A8Unorm, a) && a.size == 4 && a.type == rec::kByte && a.normalized);
    a.addr = 0x1000, a.stride = 16, a.max_index = 99, a.vs_reads = 4, a.cs_reads = 1;
    uint8_t b[16] = {};
    rec::attr(b, a);
    const cl::Bits p{b};
    CHECK(p.get(0, 32) == 0x1000 && p.get(32, 2) == 0 && p.get(34, 3) == rec::kByte && p.get(38, 1) == 1);
    CHECK(p.get(40, 4) == 1 && p.get(44, 4) == 4 && p.get(64, 32) == 16 && p.get(96, 32) == 99);
}

// Formats of four bytes: the texture swizzle and the tile store reach the bytes the pipe format names
static void test_byte_order() {
    for (uint32_t i = 0; i < static_cast<uint32_t>(abi::PipeFmt::kCount); ++i) {
        const abi::PipeFmt f = static_cast<abi::PipeFmt>(i);
        gpu::sw::ChanLayout l;
        if (!gpu::sw::chan_layout(f, l) || l.bits[0] != 8 || l.bits[1] != 8 || l.bits[2] != 8 || P::fmt_info(f).bytes != 4) continue;
        const tex::Format t = tex::format(f);
        if (t.ok() && (t.type == 4 || t.type == 5 || t.type == 100 || t.type == 101))
            for (uint32_t c = 0; c < 4; ++c) {
                const uint8_t want = l.bits[c] ? static_cast<uint8_t>(tex::kR + l.off[c] / 8) : static_cast<uint8_t>(c == 3 ? tex::kOne : tex::kZero);
                if (t.swz[c] != want) ++g_fail, std::fprintf(stderr, "tex fmt %u channel %u: swizzle %u, want %u\n", i, c, t.swz[c], want);
            }
        const RtFormat r = rt_format(f);
        if (!r.ok()) continue;
        // The tile buffer holds R, G, B, A; stores swap R and B, then reverse the channels
        for (uint32_t c = 0; c < 4; ++c) {
            uint32_t byte = r.rb_swap && c != 1 && c != 3 ? 2 - c : c;
            if (r.reverse) byte = 3 - byte;
            const bool ok = l.bits[c] ? byte * 8 == l.off[c] : (r.keep >> c & 1) != 0;
            if (!ok) ++g_fail, std::fprintf(stderr, "rt fmt %u channel %u: byte %u\n", i, c, byte);
        }
    }
}

static void test_tex_state() {
    P::Texture t;
    t.fmt = abi::PipeFmt::kB8G8R8A8Unorm, t.width = 256, t.height = 128, t.levels = 9;
    t.swizzle[3] = abi::kPipeSwz1;
    for (uint32_t ver : {42u, 71u}) {
        Layout l;
        CHECK(tex_layout(ver, t, l));
        tex::State s;
        CHECK(tex_state(ver, t, l, 0x400000, s));
        uint8_t b[tex::kStateBytes] = {};
        tex::texture_state(b, ver, s);
        const cl::Bits p{b};
        CHECK(p.get(0, 32) == 0x400000 && p.get(58, 14) == 256 && p.get(72, 14) == 128 && p.get(100, 7) == 4);
        CHECK(p.get(108, 3) == tex::kB && p.get(111, 3) == tex::kG && p.get(114, 3) == tex::kR && p.get(117, 3) == tex::kOne);
        CHECK(p.get(120, 4) == 8 && p.get(124, 4) == 0);
        CHECK(p.get(134, 1) == s.level0_uif && p.get(107, 1) == s.level0_uif);
    }
    CHECK(!tex::format(abi::PipeFmt::kB5G5R5A1Unorm).ok());
    // The stencil view of D24S8: RGBA8UI with only its low byte in R
    P::Texture z;
    z.fmt = abi::PipeFmt::kZ24UnormS8Uint, z.width = z.height = 64, z.stencil = true;
    Layout l;
    tex::State s;
    CHECK(tex_layout(42, z, l) && tex_state(42, z, l, 0x400000, s));
    CHECK(s.type == 101 && s.swz[0] == tex::kR && s.swz[1] == tex::kZero && s.swz[2] == tex::kZero && s.swz[3] == tex::kOne);
    z.stencil = false;
    CHECK(tex_state(42, z, l, 0x400000, s) && s.type == 24);
    z.fmt = abi::PipeFmt::kZ32FloatS8X24Uint, z.stencil = true;
    CHECK(!tex::view_format(z.fmt, true).ok());
}

static void test_sampler() {
    P::Sampler in;
    in.border[0] = 1.0f, in.border[1] = 0.5f, in.border[2] = 0.25f, in.border[3] = 2.0f;
    in.wrap[0] = abi::PipeWrap::kClampToBorder, in.mip = abi::PipeMipFilter::kNone, in.max_aniso = 16;
    P::Texture t;
    t.fmt = abi::PipeFmt::kB8G8R8A8Unorm;
    tex::Sampler s;
    sampler(42, in, t, s);
    // BGRA in memory: the first channel of the TMU is blue; the shaders take 32-bit returns: floats, clamped to [0, 1]
    const auto f32 = [](float v) { return __builtin_bit_cast(uint32_t, v); };
    CHECK(s.border[0] == f32(0.25f) && s.border[1] == f32(0.5f) && s.border[2] == f32(1.0f) && s.border[3] == f32(1.0f));
    CHECK(s.max_lod <= 1.0f / 256.0f && s.aniso && s.max_aniso == 3 && s.wrap_s == tex::kBorder);
    sampler(71, in, t, s);
    CHECK(s.border[0] == __builtin_bit_cast(uint32_t, 0.25f));
    uint8_t b[tex::kSamplerBytes] = {};
    tex::sampler_state(b, s);
    const cl::Bits p{b};
    CHECK(p.get(48, 3) == tex::kBorder && p.get(58, 3) == 7 && p.get(61, 2) == 3 && p.get(64, 32) == s.border[0]);
}

static void test_copy() {
    std::mt19937 rng(7);
    P::Texture t;
    t.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t.width = 100, t.height = 70, t.levels = 3, t.depth = 2;
    t.target = abi::PipeTexTarget::k2DArray;
    Layout l;
    CHECK(tex_layout(42, t, l));
    std::vector<uint8_t> mem(l.alloc_size), in(100 * 70 * 4), out(in.size());
    for (auto& v : in) v = static_cast<uint8_t>(rng());
    CHECK(tex_copy(l, mem.data(), 1, 1, 3, 5, 40, 20, in.data(), true));
    CHECK(tex_copy(l, mem.data(), 1, 1, 3, 5, 40, 20, out.data(), false));
    CHECK(std::memcmp(in.data(), out.data(), 40 * 20 * 4) == 0);
    CHECK(!tex_copy(l, mem.data(), 1, 1, 30, 0, 40, 20, in.data(), true)); // level 1 is 50 wide
}

// pipe_fmt_caps: every capability backed by the driver's tables on 4.2 and 7.1, every working entry reported
static void test_fmt_caps() {
    using F = abi::PipeFmt;
    constexpr uint32_t kRender = abi::kFmtCapRender, kBlend = abi::kFmtCapBlend, kFilter = abi::kFmtCapFilter;
    constexpr uint32_t kVertex = abi::kFmtCapVertex, kTexture = abi::kFmtCapTexture;
    for (uint32_t i = 1; i < static_cast<uint32_t>(F::kCount); ++i) {
        const F f = static_cast<F>(i);
        const uint32_t c = fmt_caps(f);
        const tex::Format tf = tex::format(f);
        const RtFormat rt = rt_format(f);
        const uint32_t kind = P::fmt_info(f).kind;
        bool sampled = tf.ok(), color = rt.ok(), zs = zs_format(f).ok;
        for (uint32_t ver : {42u, 71u}) {
            P::Texture t;
            t.fmt = f, t.width = t.height = 64;
            Layout l;
            tex::State s;
            sampled = sampled && tex_layout(ver, t, l) && tex_state(ver, t, l, 0x400000, s) && s.type == tf.type;
            color = color && color_layout_of(ver, f, 64, 64, l);
            t.driver_zs = true;
            zs = zs && tex_layout(ver, t, l);
        }
        rec::Attr a;
        const bool vertex = rec::attr_format(f, a);
        const bool stencil = f == F::kS8Uint && tex::view_format(F::kZ24UnormS8Uint, true).ok();
        // Mesa v3dvx_formats.c:347 format_supports_blending: 8-bit unorm or 16-bit float tile buffers
        const bool blend = color && (rt.type == k8 || rt.type == k16F) && kind != P::kUint && kind != P::kSint;
        uint32_t want = (sampled && tf.filter ? kFilter : 0u) | ((sampled && color) || zs ? kRender : 0u);
        want |= (blend ? kBlend : 0u) | (vertex ? kVertex : 0u);
        want |= P::fmt_texture_by_caps(f) && (stencil || sampled) ? kTexture : 0u;
        CHECK(c == want);
        if (c != want) std::fprintf(stderr, "  format %u: caps 0x%x, tables 0x%x\n", i, c, want);
        CHECK(!(c & kFilter) || (kind != P::kUint && kind != P::kSint && !tf.depth));
        CHECK(!(c & kBlend) || (c & kRender));
    }
    // Spot checks against Mesa v3dvx_formats.c (rt, tex, return size, filtering)
    CHECK(fmt_caps(F::kR32G32B32A32Float) == (kRender | kVertex));                  // :81 RGBA32F, 32, false
    CHECK(fmt_caps(F::kR16G16B16A16Float) == (kRender | kBlend | kFilter | kVertex)); // :75 RGBA16F, 16, true
    CHECK(fmt_caps(F::kR16Unorm) == (kFilter | kVertex));                           // :112 NO, R16, 32, true
    CHECK(fmt_caps(F::kR8G8B8A8Uint) == (kRender | kVertex));                       // :73 RGBA8UI, 16, false
    CHECK(fmt_caps(F::kB8G8R8A8Unorm) == (kRender | kBlend | kFilter | kVertex));   // :67 RGBA8, ZYXW
    CHECK(fmt_caps(F::kBc1Unorm) == kFilter);                                       // :159 NO, BC1
    CHECK(fmt_caps(F::kZ24UnormS8Uint) == kRender);                                 // :144 D24S8, 32, false
    CHECK(fmt_caps(F::kS8Uint) == kTexture); // v3dx_format_table.c:151 S8X24_UINT as RGBA8UI
    CHECK(fmt_caps(F::kX8B8G8R8Unorm) == (kRender | kBlend | kFilter | kTexture));
    CHECK(fmt_caps(F::kB8G8R8Unorm) == 0 && fmt_caps(F::kB2G3R3Unorm) == 0 && fmt_caps(F::kB5G5R5A1Unorm) == 0);
    CHECK(fmt_caps(F::kR32G32B32Float) == kVertex && fmt_caps(F::kZ32FloatS8X24Uint) == 0);
}

int main() {
    test_half();
    test_clear_color();
    test_records();
    test_tex_state();
    test_sampler();
    test_copy();
    test_byte_order();
    test_fmt_caps();
    if (g_fail) return std::fprintf(stderr, "tex_test: %d failures\n", g_fail), 1;
    std::printf("tex_test: all passed\n");
    return 0;
}
