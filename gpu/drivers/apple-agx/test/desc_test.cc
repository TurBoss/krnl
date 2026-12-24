// Host test of the AGX descriptor, command word, format and layout encoders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "drivers/apple-agx/desc.h"
#include "drivers/apple-agx/format.h"
#include "drivers/apple-agx/layout.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::apple_agx;
using abi::PipeFmt;

namespace {

int g_fail = 0, g_pass = 0;

void check(const std::string& name, bool ok) {
    if (ok) ++g_pass;
    else ++g_fail, std::printf("FAIL %s\n", name.c_str());
}

void check_eq(const std::string& name, uint64_t got, uint64_t want) {
    if (got == want) { ++g_pass; return; }
    ++g_fail;
    std::printf("FAIL %s: got 0x%llx want 0x%llx\n", name.c_str(), (unsigned long long)got, (unsigned long long)want);
}

void check_bytes(const std::string& name, const uint8_t* got, size_t n, const std::vector<uint8_t>& want) {
    bool ok = n == want.size();
    for (size_t i = 0; ok && i < n; ++i) ok = got[i] == want[i];
    if (ok) { ++g_pass; return; }
    ++g_fail;
    std::printf("FAIL %s: got", name.c_str());
    for (size_t i = 0; i < n; ++i) std::printf(" %02x", got[i]);
    std::printf(", want");
    for (uint8_t b : want) std::printf(" %02x", b);
    std::printf("\n");
}

// Field reader of the test, positions typed from cmdbuf.xml separately from desc.cc
uint64_t get(const uint8_t* p, uint32_t start, uint32_t size) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; ++i) v |= static_cast<uint64_t>(p[(start + i) / 8] >> ((start + i) % 8) & 1) << i;
    return v;
}

struct Field {
    const char* name;
    uint32_t start, size;
    uint64_t want;
};

void check_fields(const std::string& what, const uint8_t* p, size_t bytes, const std::vector<Field>& fs) {
    std::vector<bool> covered(bytes * 8);
    for (const Field& f : fs) {
        check_eq(what + "." + f.name, get(p, f.start, f.size), f.want);
        for (uint32_t i = 0; i < f.size; ++i) covered[f.start + i] = true;
    }
    for (size_t i = 0; i < bytes * 8; ++i)
        if (!covered[i] && get(p, static_cast<uint32_t>(i), 1)) {
            ++g_fail;
            std::printf("FAIL %s: bit %zu set outside the checked fields\n", what.c_str(), i);
            return;
        }
    ++g_pass;
}

void t_texture() {
    desc::Texture t;
    t.dim = desc::TexDim::k2DArray;
    t.layout = desc::Layout::kGpu;
    t.channels = desc::channels::kR16G16B16A16;
    t.type = desc::TexType::kFloat;
    t.swz[0] = desc::Channel::kB, t.swz[1] = desc::Channel::kG, t.swz[2] = desc::Channel::kR, t.swz[3] = desc::Channel::k1;
    t.width = 1000, t.height = 77, t.depth = 6;
    t.first_level = 2, t.last_level = 9;
    t.samples = 1;
    t.address = 0x23456789a0ull;
    t.mipmapped = true, t.srgb = true, t.page_aligned_layers = true;
    uint8_t o[desc::kTextureBytes];
    check("texture packs", desc::pack_texture(t, o));
    check_fields("texture", o, sizeof(o), {
        {"dim", 0, 4, 3}, {"layout", 4, 2, 2}, {"channels", 6, 7, 0x32}, {"type", 13, 3, 4},
        {"swz_r", 16, 3, 2}, {"swz_g", 19, 3, 1}, {"swz_b", 22, 3, 0}, {"swz_a", 25, 3, 4},
        {"width", 28, 14, 999}, {"height", 42, 14, 76}, {"first", 56, 4, 2}, {"last", 60, 4, 9},
        {"samples", 64, 1, 0}, {"address", 66, 36, 0x23456789a}, {"mipmapped", 102, 1, 1},
        {"srgb", 108, 1, 1}, {"depth", 110, 14, 5}, {"page_aligned", 126, 1, 1}, {"extended", 127, 1, 0},
    });
    // Linear with stride, compressed with metadata
    desc::Texture l;
    l.layout = desc::Layout::kLinear, l.width = 640, l.height = 480, l.address = 0x1000, l.linear_stride = 2560;
    check("texture linear packs", desc::pack_texture(l, o));
    check_fields("texture linear", o, sizeof(o), {
        {"dim", 0, 4, 2}, {"layout", 4, 2, 0}, {"channels", 6, 7, 0x28}, {"swz_g", 19, 3, 1}, {"swz_b", 22, 3, 2},
        {"swz_a", 25, 3, 3}, {"width", 28, 14, 639}, {"height", 42, 14, 479}, {"address", 66, 36, 0x100},
        {"stride", 110, 18, (2560 - 16) >> 4},
    });
    desc::Texture c;
    c.width = 256, c.height = 256, c.address = 0x40000, c.accel_buffer = 0x80000;
    c.samples = 4, c.dim = desc::TexDim::k2DMs;
    check("texture compressed packs", desc::pack_texture(c, o));
    check_fields("texture compressed", o, sizeof(o), {
        {"dim", 0, 4, 4}, {"layout", 4, 2, 2}, {"channels", 6, 7, 0x28}, {"swz_g", 19, 3, 1}, {"swz_b", 22, 3, 2},
        {"swz_a", 25, 3, 3}, {"width", 28, 14, 255}, {"height", 42, 14, 255}, {"samples", 64, 1, 1},
        {"address", 66, 36, 0x4000}, {"compressed", 103, 1, 1}, {"extended", 127, 1, 1}, {"accel", 128, 64, 0x8000},
    });
    desc::Texture a;
    a.layout = desc::Layout::kLinear, a.dim = desc::TexDim::k2DArray, a.width = 64, a.height = 64;
    a.linear_stride = 256, a.linear_layers = 3, a.linear_layer_stride = 16384;
    check("texture linear array packs", desc::pack_texture(a, o));
    check_eq("texture linear array layers", get(o, 128, 11), 2);
    check_eq("texture linear array stride", get(o, 139, 27), (16384 - 128) >> 7);
    check_eq("texture linear array extended", get(o, 127, 1), 1);
    // Invalid values
    desc::Texture bad;
    bad.width = 0;
    check("texture width 0 refused", !desc::pack_texture(bad, o));
    bad = desc::Texture{};
    bad.address = 0x1008;
    check("texture unaligned address refused", !desc::pack_texture(bad, o));
    bad = desc::Texture{};
    bad.width = 16385;
    check("texture width over 16384 refused", !desc::pack_texture(bad, o));
    bad = desc::Texture{};
    bad.samples = 8;
    check("texture 8 samples refused", !desc::pack_texture(bad, o));
}

void t_pbe() {
    desc::Pbe p;
    p.dim = desc::TexDim::k2D;
    p.channels = desc::channels::kR8G8B8A8;
    p.swz[0] = desc::Channel::kB, p.swz[2] = desc::Channel::kR;
    p.width = 1920, p.height = 1080, p.samples = 2, p.mipmapped = true, p.srgb = true;
    p.buffer = 0x2000000, p.level = 3, p.levels = 11, p.layers = 1, p.page_aligned_layers = true;
    uint8_t o[desc::kPbeBytes];
    check("pbe packs", desc::pack_pbe(p, o));
    check_fields("pbe", o, sizeof(o), {
        {"dim", 0, 4, 2}, {"layout", 4, 2, 2}, {"channels", 6, 7, 0x28}, {"type", 13, 3, 0}, {"swz_r", 16, 2, 2},
        {"swz_g", 18, 2, 1}, {"swz_b", 20, 2, 0}, {"swz_a", 22, 2, 3}, {"width", 24, 14, 1919},
        {"height", 38, 14, 1079}, {"samples", 56, 1, 0}, {"mipmapped", 58, 1, 1}, {"buffer", 64, 36, 0x200000},
        {"level", 100, 4, 3}, {"levels", 104, 4, 10}, {"layers", 108, 14, 0}, {"page_aligned", 124, 1, 1},
        {"srgb", 125, 1, 1},
    });
    desc::Pbe l;
    l.layout = desc::Layout::kLinear, l.width = 800, l.height = 600, l.buffer = 0x10000, l.linear_stride = 3200;
    check("pbe linear packs", desc::pack_pbe(l, o));
    check_fields("pbe linear", o, sizeof(o), {
        {"dim", 0, 4, 2}, {"layout", 4, 2, 0}, {"channels", 6, 7, 0x28}, {"swz_g", 18, 2, 1}, {"swz_b", 20, 2, 2},
        {"swz_a", 22, 2, 3}, {"width", 24, 14, 799}, {"height", 38, 14, 599}, {"buffer", 64, 36, 0x1000},
        {"stride", 104, 21, 3196},
    });
    desc::Pbe bad;
    bad.swz[1] = desc::Channel::k1;
    check("pbe constant swizzle refused", !desc::pack_pbe(bad, o));
    bad = desc::Pbe{};
    bad.layout = desc::Layout::kLinear, bad.linear_stride = 256, bad.levels = 2;
    check("pbe mipmapped linear refused", !desc::pack_pbe(bad, o));
}

void t_sampler() {
    desc::Sampler s;
    s.min_lod = 0.0f, s.max_lod = 14.0f;
    s.mag = desc::Filter::kLinear, s.min = desc::Filter::kLinear, s.mip = desc::MipFilter::kLinear;
    for (auto& w : s.wrap) w = desc::Wrap::kClampToEdge;
    s.compare_func = desc::CompareFunc::kAlways;
    s.border = desc::BorderColour::kOpaqueWhite;
    uint8_t o[desc::kSamplerBytes];
    check("sampler packs", desc::pack_sampler(s, o));
    // max lod 0x380 << 10, mag 1 << 23, min 1 << 25, mip 2 << 27; compare 6 << 39, border 2 << 55
    check_bytes("sampler bytes", o, sizeof(o), {0x00, 0x00, 0x8e, 0x12, 0x00, 0x03, 0x00, 0x01});
    desc::Sampler t;
    t.min_lod = 1.5f, t.max_lod = 100.0f, t.max_aniso = 16, t.wrap[0] = desc::Wrap::kMirroredRepeat;
    t.wrap[1] = desc::Wrap::kClampToBorder, t.wrap[2] = desc::Wrap::kMirroredClampToEdge;
    t.pixel_coords = true, t.compare = true, t.compare_func = desc::CompareFunc::kGreater, t.seamful_cube = true;
    t.border = desc::BorderColour::kCustom;
    check("sampler 2 packs", desc::pack_sampler(t, o));
    check_fields("sampler", o, sizeof(o), {
        {"min_lod", 0, 10, 96}, {"max_lod", 10, 10, 0x380}, {"aniso", 20, 3, 4}, {"wrap_s", 29, 3, 2},
        {"wrap_t", 32, 3, 3}, {"wrap_r", 35, 3, 5}, {"pixel", 38, 1, 1}, {"cmp_func", 39, 3, 3},
        {"cmp", 42, 1, 1}, {"border", 55, 2, 3}, {"seamful", 57, 1, 1},
    });
    t.max_aniso = 3;
    check("sampler aniso 3 refused", !desc::pack_sampler(t, o));
    t.max_aniso = 1, t.min_lod = -4.0f;
    check("sampler negative lod clamps", desc::pack_sampler(t, o) && get(o, 0, 10) == 0);
    const uint32_t rgba[4] = {0x3f800000, 1, 0x80000000, 0xdeadbeef};
    uint8_t b[desc::kBorderBytes];
    desc::pack_border(rgba, b);
    check_bytes("border", b, sizeof(b), {0, 0, 0x80, 0x3f, 1, 0, 0, 0, 0, 0, 0, 0x80, 0xef, 0xbe, 0xad, 0xde});
}

void t_misc_arrays() {
    desc::Scissor s;
    s.min_x = 1, s.max_x = 0x500, s.min_y = 2, s.max_y = 0x2d0, s.min_z = 0.0f, s.max_z = 1.0f;
    uint8_t o[desc::kScissorBytes];
    check("scissor packs", desc::pack_scissor(s, o));
    check_bytes("scissor", o, sizeof(o), {0x00, 0x05, 0x01, 0x00, 0xd0, 0x02, 0x02, 0x00, 0, 0, 0, 0, 0, 0, 0x80, 0x3f});
    s.max_x = 70000;
    check("scissor out of range refused", !desc::pack_scissor(s, o));
    uint8_t d[desc::kDepthBiasBytes];
    desc::pack_depth_bias(1.0f, -2.0f, 0.0f, d);
    check_bytes("depth bias", d, sizeof(d), {0, 0, 0x80, 0x3f, 0, 0, 0, 0xc0, 0, 0, 0, 0});

    gpu::Vec<desc::CfBinding> b;
    desc::CfBinding w;
    w.comps = 1, w.shade = desc::ShadeModel::kLinear, w.source = desc::CfSource::kVarying, w.base_slot = 3;
    w.base_cf = 0;
    (void)b.push(w);
    desc::CfBinding z;
    z.comps = 1, z.shade = desc::ShadeModel::kLinear, z.source = desc::CfSource::kFragCoordZ, z.base_cf = 1;
    (void)b.push(z);
    desc::CfBinding v;
    v.comps = 4, v.shade = desc::ShadeModel::kFlat2, v.base_slot = 4, v.base_cf = 2;
    (void)b.push(v);
    gpu::Vec<uint8_t> out;
    check("cf bindings pack", desc::pack_cf_bindings(8, 6, b, out));
    // header slots 8, cf 6; comps-1 at 0, shade at 2, source at 5, slot at 8, cf at 16
    check_bytes("cf bindings", out.data(), out.size(),
                {0x08, 0x06, 0, 0, 0x0c, 0x03, 0x00, 0, 0x2c, 0x00, 0x01, 0, 0x0b, 0x04, 0x02, 0});

    desc::Counts c;
    c.uniforms = 130, c.textures = 3, c.samplers = desc::SamplerStates::k8Extended, c.preshader = 256, c.cf_bindings = 9;
    // uniforms ceil(130/64)=3 at 1, textures 1 at 4, samplers 6 at 9, preshader 16 groups = 0 at 12, cf 9 at 16
    check_eq("counts word", desc::counts_word(c, nullptr), (3u << 1) | (1u << 4) | (6u << 9) | (9u << 16));
    desc::Counts all;
    all.uniforms = 512, all.textures = 256;
    check_eq("counts all", desc::counts_word(all, nullptr), 1u << 12); // preshader 0 encodes 1 group
    desc::Counts bg;
    bg.background = true;
    check_eq("background counts: unknown 16-31 set", desc::counts_word(bg, nullptr), 1u << 1 | 1u << 4 | 1u << 12 | 0xffffu << 16);
    desc::Pack err{nullptr, 0};
    bg.cf_bindings = 1;
    desc::counts_word(bg, &err);
    check("background with CF bindings refused", !err.ok);

    // ZLS control (cmdbuf.xml:1110-1127)
    desc::ZlsControl zc;
    zc.z_load = zc.s_store = zc.z_compress = true, zc.s_tiling = desc::ZlsTiling::kTwiddled, zc.z_format = desc::ZlsFormat::k16;
    // Z load compress 2, S load tiling 3, Z store compress 6, S store tiling 7, Z load 15, S store 18, format 2 at 25
    check_eq("zls control", desc::zls_control(zc), 1u << 2 | 1u << 3 | 1u << 6 | 1u << 7 | 1u << 15 | 1u << 18 | 2u << 25);
    desc::Pack pe{nullptr, 0};
    check_eq("zls pixels", desc::zls_pixels(1920, 1080, &pe), 1919u | 1079u << 15);
    desc::zls_pixels(32769, 1, &pe);
    check("zls pixels past 15 bits refused", !pe.ok);
}

// Walks a PPP update with the block sizes of cmdbuf.xml / agx_ppp.h and returns the offsets of the blocks
std::map<std::string, size_t> walk_ppp(const uint8_t* p, size_t n, bool& ok) {
    std::map<std::string, size_t> at;
    const uint32_t h = static_cast<uint32_t>(get(p, 0, 32));
    const uint32_t nvp = (h >> 12 & 15) + 1;
    size_t o = 4;
    struct B {
        uint32_t bit;
        const char* name;
        size_t size;
    };
    const B blocks[] = {
        {0, "fragment_control", 4}, {1, "fragment_control2", 4}, {2, "front_face", 4}, {3, "front_face2", 4},
        {4, "front_stencil", 4}, {5, "back_face", 4}, {6, "back_face2", 4}, {7, "back_stencil", 4},
        {8, "depth_bias_scissor", 4}, {10, "region_clip", 8 * nvp}, {11, "viewport", 4 + 24 * nvp},
        {16, "w_clamp", 4}, {17, "output_select", 4}, {18, "varying32", 4}, {19, "varying16", 4}, {21, "cull", 4},
        {22, "cull2", 4}, {23, "fragment_shader", 16}, {24, "occlusion", 4}, {25, "occlusion2", 4},
        {26, "output_unknown", 4}, {27, "output_size", 4}, {28, "varying_word2", 8},
    };
    for (const B& b : blocks)
        if (h >> b.bit & 1) at[b.name] = o, o += b.size;
    ok = o == n;
    return at;
}

void t_ppp() {
    desc::Ppp s;
    s.has_fragment_control = s.has_front_face = s.has_front_face2 = s.has_front_stencil = true;
    s.has_back_face = s.has_back_face2 = s.has_back_stencil = s.has_depth_bias_scissor = true;
    s.has_region_clip = s.has_viewport = s.has_w_clamp = s.has_output_select = true;
    s.has_varying_counts32 = s.has_varying_counts16 = s.has_cull = s.has_cull2 = true;
    s.has_fragment_shader = s.has_occlusion_query = s.has_output_size = true;
    s.fragment_control.visibility = desc::VisibilityMode::kCounting;
    s.fragment_control.stencil = true, s.fragment_control.pass = desc::PassType::kPunchThrough;
    s.front_face.stencil_ref = 0x5a, s.front_face.depth_func = desc::ZsFunc::kLequal;
    s.front_face2.object = desc::ObjectType::kLine, s.front_face2.depth_func = desc::ZsFunc::kGreater;
    s.front_stencil.compare = desc::ZsFunc::kEqual, s.front_stencil.pass = desc::StencilOp::kIncrWrap;
    s.back_face.polygon = desc::PolygonMode::kLine, s.back_face.disable_depth_write = true;
    s.back_face2.conservative = desc::ConservativeDepth::kLess;
    s.back_stencil.read_mask = 0x0f, s.back_stencil.fail = desc::StencilOp::kInvert;
    s.scissor_index = 7, s.depth_bias_index = 3;
    desc::RegionClip rc;
    rc.enable = true, rc.min_x = 1, rc.max_x = 60, rc.min_y = 2, rc.max_y = 34;
    (void)s.region_clips.push(rc), (void)s.region_clips.push(rc);
    desc::Viewport vp;
    vp.tx = 960.0f, vp.sx = 960.0f, vp.ty = 540.0f, vp.sy = -540.0f;
    (void)s.viewports.push(vp), (void)s.viewports.push(vp);
    s.w_clamp = 1e-10f;
    s.output_select.point_size = true, s.output_select.clip_planes = 0x3;
    s.vary32[0] = 12, s.vary32[1] = 4, s.vary16[2] = 2;
    s.cull.back = true, s.cull.ccw = true, s.cull.flat_vertex = 2;
    s.cull2.needs_prim_id = true;
    s.fs.counts.uniforms = 64, s.fs.counts.cf_bindings = 3, s.fs.pipeline = 0x12340, s.fs.cf_bindings = 0x5678;
    s.occlusion_index = 9, s.output_size = 44;
    gpu::Vec<uint8_t> out;
    check("ppp packs", desc::pack_ppp(s, out));
    bool ok = false;
    auto at = walk_ppp(out.data(), out.size(), ok);
    check("ppp block sizes add up", ok);
    const uint8_t* p = out.data();
    check_eq("ppp viewport count", get(p, 12, 4), 1);
    check_eq("ppp fc unk1 exact", get(p + at["fragment_control"], 9, 1), 1);
    check_eq("ppp fc visibility", get(p + at["fragment_control"], 14, 2), 2);
    check_eq("ppp fc stencil", get(p + at["fragment_control"], 18, 1), 1);
    check_eq("ppp fc pass", get(p + at["fragment_control"], 29, 3), 2);
    check_eq("ppp front ref", get(p + at["front_face"], 0, 8), 0x5a);
    check_eq("ppp front line width", get(p + at["front_face"], 8, 8), 0x0f);
    check_eq("ppp front depth func", get(p + at["front_face"], 24, 3), 3);
    check_eq("ppp front2 object", get(p + at["front_face2"], 28, 4), 1);
    check_eq("ppp front2 depth func", get(p + at["front_face2"], 24, 3), 4);
    check_eq("ppp front stencil compare", get(p + at["front_stencil"], 25, 3), 2);
    check_eq("ppp front stencil pass", get(p + at["front_stencil"], 16, 3), 6);
    check_eq("ppp front stencil masks", get(p + at["front_stencil"], 0, 16), 0xffff);
    check_eq("ppp back polygon", get(p + at["back_face"], 18, 2), 1);
    check_eq("ppp back no depth write", get(p + at["back_face"], 21, 1), 1);
    check_eq("ppp back2 conservative", get(p + at["back_face2"], 22, 2), 2);
    check_eq("ppp back stencil read", get(p + at["back_stencil"], 8, 8), 0x0f);
    check_eq("ppp back stencil fail", get(p + at["back_stencil"], 22, 3), 5);
    check_eq("ppp scissor index", get(p + at["depth_bias_scissor"], 0, 16), 7);
    check_eq("ppp bias index", get(p + at["depth_bias_scissor"], 16, 16), 3);
    for (int i = 0; i < 2; ++i) {
        const uint8_t* r = p + at["region_clip"] + 8 * i;
        check_eq("ppp region max x", get(r, 0, 9), 59);
        check_eq("ppp region min x", get(r, 16, 9), 1);
        check_eq("ppp region enable", get(r, 31, 1), 1);
        check_eq("ppp region max y", get(r, 32, 9), 33);
        check_eq("ppp region min y", get(r, 48, 9), 2);
    }
    check_eq("ppp viewport control", get(p + at["viewport"], 0, 32), 0);
    check_eq("ppp viewport 1 scale y", get(p + at["viewport"] + 4 + 24, 96, 32), 0xc4070000); // -540.0f
    check_eq("ppp w clamp", get(p + at["w_clamp"], 0, 32), 0x2edbe6ff); // 1e-10f
    check_eq("ppp output select", get(p + at["output_select"], 0, 32), 0x3 | 1u << 16 | 1u << 18);
    check_eq("ppp varying32", get(p + at["varying32"], 0, 32), 12 | 4 << 8);
    check_eq("ppp varying16", get(p + at["varying16"], 0, 32), 2 << 16);
    check_eq("ppp cull", get(p + at["cull"], 0, 32), 1u << 1 | 3u << 7 | 1u << 10 | 1u << 16);
    check_eq("ppp cull2", get(p + at["cull2"], 0, 32), 1u << 12);
    check_eq("ppp fs word0", get(p + at["fragment_shader"], 0, 32), 1u << 1 | 1u << 4 | 1u << 12 | 3u << 16);
    check_eq("ppp fs pipeline", get(p + at["fragment_shader"], 38, 26), 0x12340 >> 6);
    check_eq("ppp fs word1 low", get(p + at["fragment_shader"], 32, 6), 0);
    check_eq("ppp fs cf", get(p + at["fragment_shader"], 66, 30), 0x5678 >> 2);
    check_eq("ppp occlusion", get(p + at["occlusion"], 17, 15), 9);
    check_eq("ppp output size", get(p + at["output_size"], 0, 32), 44);

    desc::Ppp m;
    m.has_viewport = true;
    gpu::Vec<uint8_t> o2;
    check("ppp without viewports refused", !desc::pack_ppp(m, o2));
    desc::Ppp u;
    u.has_fragment_shader = true, u.fs.pipeline = 0x12345;
    check("ppp unaligned pipeline refused", !desc::pack_ppp(u, o2));
}

void t_vdm() {
    gpu::Vec<uint8_t> o;
    check("vdm ppp", desc::vdm_ppp_update(0x1234567890ull, 64, o));
    check_bytes("vdm ppp bytes", o.data(), o.size(), {0x12, 0x10, 0x00, 0x00, 0x90, 0x78, 0x56, 0x34});
    o.clear();
    check("vdm ppp 41-bit address refused", !desc::vdm_ppp_update(1ull << 40, 64, o));

    o.clear();
    desc::Draw d;
    d.count = 3;
    check("vdm draw", desc::vdm_draw(d, o));
    check_bytes("vdm draw bytes", o.data(), o.size(), {0x00, 0x06, 0xc0, 0x61, 3, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0});

    o.clear();
    desc::Draw x;
    x.prim = desc::Primitive::kTriangleStrip, x.indexed = true, x.restart = true, x.index_size = desc::IndexSize::kU32;
    x.index_buffer = 0xab12345678ull, x.index_buffer_bytes = 4002, x.count = 1000, x.instances = 4, x.start = 7;
    check("vdm indexed draw", desc::vdm_draw(x, o));
    // header: buffer hi ab, prim 9, restart, size 2 at 17, bits 20..24, type 3
    check_bytes("vdm indexed draw bytes", o.data(), o.size(),
                {0xab, 0x09, 0xf5, 0x61, 0x78, 0x56, 0x34, 0x12, 0xe8, 0x03, 0, 0, 4, 0, 0, 0, 7, 0, 0, 0,
                 0xe9, 0x03, 0, 0});

    o.clear();
    desc::Draw ind;
    ind.indirect = 0x0300001000ull;
    check("vdm indirect draw", desc::vdm_draw(ind, o));
    check_bytes("vdm indirect draw bytes", o.data(), o.size(), {0x00, 0x06, 0x00, 0x64, 0x03, 0, 0, 0, 0x00, 0x10, 0, 0});

    o.clear();
    desc::Draw zero;
    zero.instances = 0;
    check("vdm zero instances refused", !desc::vdm_draw(zero, o));

    o.clear();
    desc::VdmState s;
    s.has_vs = s.has_outputs = s.has_vertex_unknown = true;
    s.vs_counts.uniforms = 100, s.vs_counts.textures = 9, s.vs_pipeline = 0x40c0;
    s.outputs1 = 8, s.outputs2 = 8, s.flat_vertex = 2;
    check("vdm state", desc::vdm_state(s, o));
    // header bits 1, 2, 3, 5 and type 2; word0 uniforms 2 groups, textures 2 groups; word1 pipeline >> 6 at 6
    check_bytes("vdm state bytes", o.data(), o.size(),
                {0x2e, 0, 0, 0x40, 0x24, 0x10, 0, 0, 0xc0, 0x40, 0, 0, 8, 8, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0});
    o.clear();
    desc::VdmState r;
    r.has_restart = true, r.restart_index = 0xffff;
    check("vdm restart", desc::vdm_state(r, o));
    check_bytes("vdm restart bytes", o.data(), o.size(), {0x01, 0, 0, 0x40, 0xff, 0xff, 0, 0});

    o.clear();
    check("vdm barrier", desc::vdm_barrier(true, o));
    check_bytes("vdm barrier bytes", o.data(), o.size(), {0x08, 0, 0, 0x20});
    o.clear();
    check("vdm link", desc::vdm_stream_link(0x0587654320ull, true, o));
    check_bytes("vdm link bytes", o.data(), o.size(), {0x05, 0, 0, 0x90, 0x20, 0x43, 0x65, 0x87});
    o.clear();
    check("vdm terminate", desc::vdm_terminate(o));
    std::vector<uint8_t> term(32, 0);
    term[3] = 0xc0;
    check_bytes("vdm terminate bytes", o.data(), o.size(), term);
}

void t_usc() {
    gpu::Vec<uint8_t> o;
    desc::Usc u(o);
    u.uniform(0, 64, 0x1000);
    u.uniform(264, 4, 0x10);
    u.texture(0, 3, 0x4000);
    u.sampler(1, 2, 0x88);
    desc::Shared sh;
    sh.used = true, sh.layout = desc::SharedLayout::k32x32, sh.samples = 1, sh.sample_stride8 = 1, sh.bytes_per_group = 8192;
    u.shared(sh);
    u.shader(0x123456, true, desc::UscStage::kFragment);
    u.registers(256, true);
    u.no_preshader();
    desc::FragmentProps fp;
    fp.early_z = true;
    u.fragment_props(fp);
    check("usc ok", u.ok());
    check_bytes("usc bytes", o.data(), o.size(), {
        0x1d, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, // uniform 0..63 at 0x1000: size 64 is 0
        0x3d, 0x08, 0x40, 0x10, 0x00, 0x00, 0x00, 0x00, // uniform high 256+8, 4 halves at 0x10
        0xdd, 0x00, 0x30, 0x00, 0x40, 0x00, 0x00, 0x00, // texture 3 at 0x4000: 0x800 << 27
        0x9d, 0x01, 0x20, 0x88, 0x00, 0x00, 0x00, 0x00, // sampler 2 at 0x88: 0x11 << 27
        0x4d, 0xbd, 0x10, 0x20,                         // shared: used, layout 0x2f, stride 1, 32 groups
        0x0d, 0x09, 0x56, 0x34, 0x12, 0x00,             // shader loads varyings, unk 2 = 2 (fragment)
        0x8d, 0x20, 0x00, 0x01,                         // 256 halves: 32 groups is 0, unk 1, unk 4 = 1
        0x88, 0x00,                                     // no preshader
        0x58, 0xf3, 0x02, 0x00,                         // early z, unk 2 = 1, unk 3 = 0xf, unk 4 = 2
    });
    // spill size bucket at 18: 1 + log2 of 8-dword units (agx_scratch.c:57-70)
    for (const auto& [dw, bucket] : {std::pair<uint32_t, uint32_t>{0, 0}, {8, 1}, {9, 2}, {20, 3}, {32, 3}, {36, 4}, {1u << 20, 15}}) {
        gpu::Vec<uint8_t> r;
        desc::Usc ur(r);
        ur.registers(16, false, true, dw);
        check_eq("usc spill size", (r[2] >> 2 | r[3] << 6) & 0xf, bucket);
    }
    gpu::Vec<uint8_t> o2;
    desc::Usc bad(o2);
    bad.uniform(500, 64, 0x1000);
    check("usc uniform past 512 refused", !bad.ok());
    gpu::Vec<uint8_t> o3;
    desc::Usc bad2(o3);
    bad2.texture(0, 1, 0x1004);
    check("usc unaligned texture table refused", !bad2.ok());
}

void t_formats() {
    fmt::Info i;
    check("bgra8", fmt::info(PipeFmt::kB8G8R8A8Unorm, i));
    check_eq("bgra8 channels", i.channels, 0x28);
    check_eq("bgra8 swz", uint32_t(i.swz[0]) | uint32_t(i.swz[1]) << 4 | uint32_t(i.swz[2]) << 8 | uint32_t(i.swz[3]) << 12, 0x3012);
    check_eq("bgra8 pbe", uint32_t(i.pbe_swz[0]) | uint32_t(i.pbe_swz[1]) << 4 | uint32_t(i.pbe_swz[2]) << 8 | uint32_t(i.pbe_swz[3]) << 12, 0x3012);
    check("bgra8 tib", i.renderable && i.tib == isa::MemFmt::kU8Norm && i.tib_bytes == 4 && i.tib_align == 1);
    check("565", fmt::info(PipeFmt::kB5G6R5Unorm, i));
    check("565 hw", i.channels == 0x0b && i.swz[0] == desc::Channel::kB && i.swz[3] == desc::Channel::k1);
    check("565 pbe", i.pbe_swz[0] == desc::Channel::kB && i.pbe_swz[2] == desc::Channel::kR);
    check("565 tib", i.tib == isa::MemFmt::kF16 && i.tib_bytes == 6 && i.tib_align == 2);
    check("xbgr", fmt::info(PipeFmt::kX8B8G8R8Unorm, i));
    check("xbgr swz", i.swz[0] == desc::Channel::kA && i.swz[1] == desc::Channel::kB && i.swz[2] == desc::Channel::kG &&
                          i.swz[3] == desc::Channel::k1);
    check("xbgr pbe", i.pbe_swz[3] == desc::Channel::kR && i.pbe_swz[2] == desc::Channel::kG && i.pbe_swz[1] == desc::Channel::kB);
    check("rgba32f", fmt::info(PipeFmt::kR32G32B32A32Float, i) && i.tib == isa::MemFmt::kI32 && i.tib_bytes == 16 && i.bytes == 16);
    check("rgb10a2", fmt::info(PipeFmt::kR10G10B10A2Unorm, i) && i.tib == isa::MemFmt::kRgb10a2 && i.tib_bytes == 4 && i.tib_align == 4);
    check("srgb", fmt::info(PipeFmt::kB8G8R8A8Srgb, i) && i.srgb && i.tib == isa::MemFmt::kSrgba8);
    check("bc1", fmt::info(PipeFmt::kBc1Unorm, i) && i.channels == 0x74 && i.bytes == 8 && i.block_w == 4 && !i.renderable);
    check("etc2 rgba", fmt::info(PipeFmt::kEtc2Rgba8Srgb, i) && i.channels == 0x59 && i.bytes == 16 && i.srgb);
    check("z24s8 as z32f", fmt::info(PipeFmt::kZ24UnormS8Uint, i) && i.depth && i.stencil && i.z_as_z32f && i.channels == 0x21);
    check("r8 swz", fmt::info(PipeFmt::kR8Unorm, i) && i.swz[1] == desc::Channel::k0 && i.swz[3] == desc::Channel::k1);
    check("rgb32 not sampled", !fmt::info(PipeFmt::kR32G32B32Float, i));
    check("bgr8 not sampled", !fmt::info(PipeFmt::kB8G8R8Unorm, i));
    check("uscaled not sampled", !fmt::info(PipeFmt::kR8G8B8A8Uscaled, i));
    fmt::Info bgra;
    fmt::info(PipeFmt::kB8G8R8A8Unorm, bgra);
    const uint8_t view[4] = {abi::kPipeSwzA, abi::kPipeSwzR, abi::kPipeSwz0, abi::kPipeSwz1};
    desc::Channel c[4];
    fmt::compose(bgra, view, c);
    check("compose", c[0] == desc::Channel::kA && c[1] == desc::Channel::kB && c[2] == desc::Channel::k0 && c[3] == desc::Channel::k1);
}

// Cases of Mesa 26.2.7 src/asahi/lib/tests/test-tilebuffer.cpp:23-154
// CDM blocks (cmdbuf.xml:999-1098): words as libagx_dgc.h and agx_state.c write them
void t_cdm() {
    auto w = [](const uint8_t* p, uint32_t i) { return uint32_t(p[4 * i]) | uint32_t(p[4 * i + 1]) << 8 | uint32_t(p[4 * i + 2]) << 16 | uint32_t(p[4 * i + 3]) << 24; };
    desc::CdmLaunch l;
    l.counts.uniforms = 70, l.counts.textures = 3, l.counts.cf_bindings = 5;
    l.pipeline = 0x12340;
    l.global[0] = 32, l.global[1] = 12, l.global[2] = 1;
    l.local[0] = 16, l.local[1] = 4, l.local[2] = 1;
    uint8_t b[desc::kCdmLaunchBytes];
    check_eq("direct launch bytes", desc::pack_cdm_launch(l, b), 32);
    check_eq("launch word 0: counts without CF bindings, mode 0", w(b, 0), 2u << 1 | 1u << 4 | 1u << 12);
    check_eq("launch word 1: pipeline", w(b, 1), 0x12340);
    check_eq("global x", w(b, 2), 32), check_eq("global y", w(b, 3), 12), check_eq("global z", w(b, 4), 1);
    check_eq("local x", w(b, 5), 16), check_eq("local y", w(b, 6), 4), check_eq("local z", w(b, 7), 1);
    l.indirect = 0x4000070004ull;
    check_eq("indirect launch bytes", desc::pack_cdm_launch(l, b), 28);
    check_eq("indirect mode 1", w(b, 0) >> 27 & 3, 1);
    check_eq("indirect address 39:32", w(b, 2), 0x40);
    check_eq("indirect address 31:2", w(b, 3), 0x70004);
    check_eq("indirect local x", w(b, 4), 16);
    l.indirect = 0x4000070002ull;
    check_eq("unaligned indirect refused", desc::pack_cdm_launch(l, b), 0);
    l.indirect = 0, l.pipeline = 0x12348;
    check_eq("unaligned pipeline refused", desc::pack_cdm_launch(l, b), 0);
    uint8_t e[8];
    desc::pack_cdm_barrier(desc::kCdmBarrierAll, e);
    check_eq("barrier after launches", w(e, 0), 0x600fffff);
    desc::pack_cdm_barrier(desc::kCdmBarrierStart, e);
    check_eq("barrier at the stream start", w(e, 0), 0x60000168);
    desc::pack_cdm_terminate(e);
    check_eq("terminate", w(e, 0) | uint64_t(w(e, 1)) << 32, 0x40000000);
    check("link", desc::pack_cdm_link(0x4012345678ull, e));
    check_eq("link word 0", w(e, 0), 0x20000040);
    check_eq("link word 1", w(e, 1), 0x12345678);
    check("link past 40 bits refused", !desc::pack_cdm_link(1ull << 40, e));
}

void t_tilebuffer() {
    struct Case {
        const char* name;
        uint32_t samples;
        std::vector<PipeFmt> f;
        std::vector<uint8_t> off;
        std::vector<bool> spilled;
        uint32_t sample_bytes, tile_px, total;
    };
    using P = PipeFmt;
    const std::vector<Case> cases = {
        {"simple", 1, {P::kR8G8B8A8Unorm}, {0}, {}, 8, 1024, 8192},
        {"msaa 2", 2, {P::kR8G8B8A8Unorm}, {0}, {}, 8, 1024, 16384},
        {"msaa 4", 4, {P::kR8G8B8A8Unorm}, {0}, {}, 8, 512, 16384},
        {"mrt", 1, {P::kR16Sint, P::kR32G32Float, P::kR8Sint, P::kR32G32Sint}, {16, 0, 18, 8}, {}, 24, 1024, 24576},
        {"mrt msaa 2", 2, {P::kR16Sint, P::kR32G32Float, P::kR8Sint, P::kR32G32Sint}, {16, 0, 18, 8}, {}, 24, 512, 24576},
        {"mrt msaa 4", 4, {P::kR16Sint, P::kR32G32Float, P::kR8Sint, P::kR32G32Sint}, {16, 0, 18, 8}, {}, 24, 256, 24576},
        {"align 2", 1, {P::kR8Unorm, P::kR16G16Snorm}, {4, 0}, {}, 8, 1024, 8192},
        {"align 4", 1, {P::kR8Unorm, P::kR10G10B10A2Unorm}, {4, 0}, {}, 8, 1024, 8192},
        {"spill", 4, std::vector<PipeFmt>(8, P::kR32Float), {0, 4, 8, 12, 16, 20, 0, 0},
         {false, false, false, false, false, false, true, true}, 24, 256, 24576},
    };
    for (const Case& c : cases) {
        layout::Tib t;
        check(std::string("tib ") + c.name, layout::tilebuffer(c.f.data(), static_cast<uint32_t>(c.f.size()), c.samples, t));
        check_eq(std::string("tib sample bytes ") + c.name, t.sample_bytes, c.sample_bytes);
        check_eq(std::string("tib tile ") + c.name, t.tile_px, c.tile_px);
        check_eq(std::string("tib total ") + c.name, t.total(), c.total);
        for (size_t i = 0; i < c.off.size(); ++i) {
            const bool sp = i < c.spilled.size() && c.spilled[i];
            check_eq(std::string("tib spilled ") + c.name, t.spilled[i], sp);
            if (!sp) check_eq(std::string("tib offset ") + c.name + " " + std::to_string(i), t.offset[i], c.off[i]);
        }
    }
}

struct MesaFmt {
    uint32_t bytes, block;
    bool zs;
};

bool mesa_fmt(const std::string& n, MesaFmt& f) {
    static const std::map<std::string, MesaFmt> m = {
        {"PIPE_FORMAT_R8_UNORM", {1, 1, false}},          {"PIPE_FORMAT_R8G8_UNORM", {2, 1, false}},
        {"PIPE_FORMAT_R8G8B8A8_UNORM", {4, 1, false}},    {"PIPE_FORMAT_R16G16B16A16_UNORM", {8, 1, false}},
        {"PIPE_FORMAT_R32G32B32A32_FLOAT", {16, 1, false}}, {"PIPE_FORMAT_S8_UINT", {1, 1, true}},
        {"PIPE_FORMAT_Z32_FLOAT", {4, 1, true}},          {"PIPE_FORMAT_ETC2_RGB8", {8, 4, false}},
    };
    auto it = m.find(n);
    if (it == m.end()) return false;
    f = it->second;
    return true;
}

// Parses "{ FORMAT, n, n, ... }" rows of the Mesa tables; nested braces flatten
std::vector<std::vector<std::string>> rows(const std::string& path, size_t fields) {
    std::vector<std::vector<std::string>> out;
    FILE* fp = std::fopen(path.c_str(), "r");
    if (!fp) return out;
    std::string all;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), fp)) > 0) all.append(buf, n);
    std::fclose(fp);
    std::vector<std::string> cur;
    std::string tok;
    int depth = 0;
    for (char ch : all) {
        if (ch == '{') { ++depth; continue; }
        if (ch == '}' || ch == ',') {
            if (!tok.empty()) cur.push_back(tok), tok.clear();
            if (ch == '}' && --depth == 0) {
                if (cur.size() >= fields) out.push_back(cur);
                cur.clear();
            }
            continue;
        }
        if (ch != ' ' && ch != '\n' && ch != '\t' && depth > 0) tok += ch;
    }
    return out;
}

uint64_t num(const std::string& s) { return std::strtoull(s.c_str(), nullptr, 0); }

layout::Desc desc_of(const MesaFmt& f, uint32_t w, uint32_t h, uint32_t d, uint32_t levels) {
    layout::Desc ld;
    ld.tiling = layout::Tiling::kGpu;
    ld.width = w, ld.height = h, ld.depth = d, ld.levels = levels;
    ld.bytes = f.bytes, ld.block_w = ld.block_h = f.block, ld.zs = f.zs;
    return ld;
}

// Allocation sizes and level offsets measured on Metal (Mesa src/asahi/layout/tests/*.txt)
void t_mesa_tables(const std::string& dir) {
    struct Tab {
        const char* file;
        int kind; // 0 size uncompressed, 1 size compressed, 2 miptree offsets, 3 msaa
    };
    const Tab tabs[] = {{"uncomp-twiddled.txt", 0}, {"comp-twiddled.txt", 1}, {"miptree.txt", 2}, {"msaa.txt", 3}};
    for (const Tab& t : tabs) {
        const auto rs = rows(dir + "/" + t.file, t.kind == 2 ? 5 : t.kind == 3 ? 9 : 6);
        int bad = 0, done = 0;
        for (const auto& r : rs) {
            MesaFmt f;
            if (!mesa_fmt(r[0], f)) { ++bad; std::printf("unknown format %s\n", r[0].c_str()); continue; }
            layout::Layout l;
            std::string what = std::string(t.file) + " " + r[0] + " " + r[1] + "x" + r[2];
            bool ok;
            if (t.kind == 2) {
                const uint32_t levels = static_cast<uint32_t>(num(r[3]));
                ok = layout::make(desc_of(f, uint32_t(num(r[1])), uint32_t(num(r[2])), 1, levels), l);
                for (uint32_t lv = 0; ok && lv < levels; ++lv) ok = l.level_offset[lv] == num(r[4 + lv]);
            } else if (t.kind == 3) {
                layout::Desc d = desc_of(f, uint32_t(num(r[1])), uint32_t(num(r[2])), uint32_t(num(r[3])), uint32_t(num(r[4])));
                d.samples = uint32_t(num(r[5])), d.compressed = num(r[6]) != 0;
                ok = layout::make(d, l) && l.size == num(r[8]) && (!d.compressed || l.metadata_offset == num(r[7]));
                what += "x" + r[3] + " " + r[4] + "L " + r[5] + "S";
            } else {
                layout::Desc d = desc_of(f, uint32_t(num(r[1])), uint32_t(num(r[2])), uint32_t(num(r[3])), uint32_t(num(r[4])));
                d.compressed = t.kind == 1;
                ok = layout::make(d, l) && l.size == num(r[5]);
                what += "x" + r[3] + " " + r[4] + "L";
            }
            ++done;
            if (!ok && ++bad <= 5) std::printf("  mismatch %s: size 0x%llx\n", what.c_str(), (unsigned long long)l.size);
        }
        std::printf("mesa table %s: %d rows, %d mismatches\n", t.file, done, bad);
        check(std::string("mesa table ") + t.file + " read", done > 50);
        check(std::string("mesa table ") + t.file, bad == 0);
    }
}

// Morton index of square power-of-two tiles by recursive quadrant split, independent of layout.cc's interleave
uint32_t morton_ref(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (w == 1 && h == 1) return 0;
    const uint32_t hw = w / 2, hh = h / 2;
    const uint32_t q = (x >= hw ? 1u : 0u) | (y >= hh ? 2u : 0u);
    return q * hw * hh + morton_ref(x % hw, y % hh, hw, hh);
}

void t_twiddle() {
    // Square power-of-two tiles of 4x4 elements: quadrant order x, y
    check_eq("morton ref", morton_ref(3, 1, 4, 4), 7);
    struct T {
        uint32_t bytes, w, h, levels;
        bool twiddled;
    };
    const T ts[] = {{4, 200, 130, 1, false}, {1, 300, 260, 1, false}, {2, 129, 65, 1, false}, {16, 70, 33, 1, false},
                    {8, 256, 256, 9, false}, {4, 37, 19, 6, true}, {4, 64, 64, 7, false}};
    for (const T& t : ts) {
        layout::Desc d;
        d.tiling = t.twiddled ? layout::Tiling::kTwiddled : layout::Tiling::kGpu;
        d.width = t.w, d.height = t.h, d.levels = t.levels, d.bytes = t.bytes;
        layout::Layout l;
        const std::string name = "twiddle " + std::to_string(t.bytes) + "B " + std::to_string(t.w) + "x" + std::to_string(t.h);
        check(name + " layout", layout::make(d, l));
        bool unique = true, inside = true, ref = true;
        for (uint32_t lv = 0; lv < l.levels; ++lv) {
            const uint32_t w = layout::el_w(l, lv), h = layout::el_h(l, lv);
            const uint64_t lsize = l.level_offset[lv + 1] - l.level_offset[lv];
            std::vector<bool> used(lsize / t.bytes + 1);
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    const uint64_t o = layout::tiled_offset(l, lv, x, y);
                    if (o % t.bytes || o + t.bytes > lsize) { inside = false; continue; }
                    if (used[o / t.bytes]) unique = false;
                    used[o / t.bytes] = true;
                    const uint32_t tw = l.tile_w[lv], th = l.tile_h[lv];
                    if (tw == th) {
                        const uint64_t tile = uint64_t(y / th) * ((l.stride_el[lv] + tw - 1) / tw) + x / tw;
                        if (o / t.bytes != tile * tw * th + morton_ref(x % tw, y % th, tw, th)) ref = false;
                    }
                }
        }
        check(name + " offsets inside levels", inside);
        check(name + " offsets unique", unique);
        check(name + " square tiles in Morton order", ref);
        // Round trip of level 0 through tile and detile
        std::vector<uint8_t> img(l.size), src(size_t(t.w) * t.h * t.bytes), back(src.size());
        for (size_t i = 0; i < src.size(); ++i) src[i] = static_cast<uint8_t>(i * 131 + (i >> 8));
        layout::tile(l, img.data(), 0, 0, src.data(), t.w * t.bytes, 0, 0, t.w, t.h);
        layout::detile(l, img.data(), 0, 0, back.data(), t.w * t.bytes, 0, 0, t.w, t.h);
        check(name + " tile round trip", src == back);
    }
    // 128x64 tiles of 2-byte elements: x bits on even, y bits on odd positions (layout.c ail_space_mask)
    layout::Desc d;
    d.width = 256, d.height = 128, d.bytes = 2;
    layout::Layout l;
    layout::make(d, l);
    check_eq("tile 128x64 w", l.tile_w[0], 128);
    check_eq("tile 128x64 h", l.tile_h[0], 64);
    check_eq("tile 128x64 x=127", layout::tiled_offset(l, 0, 127, 0) / 2, 0x1555);
    check_eq("tile 128x64 y=63", layout::tiled_offset(l, 0, 0, 63) / 2, 0xaaa);
    check_eq("tile 128x64 next tile", layout::tiled_offset(l, 0, 128, 0) / 2, 8192);
    check_eq("tile 128x64 next row", layout::tiled_offset(l, 0, 0, 64) / 2, 2 * 8192);
    // Linear layout
    layout::Desc ld;
    ld.tiling = layout::Tiling::kLinear, ld.width = 100, ld.height = 10, ld.bytes = 4;
    check("linear layout", layout::make(ld, l) && l.linear_stride == 512 && l.size == 5120);
    check_eq("linear offset", layout::offset(l, 0, 0, 3, 2), 2 * 512 + 12);
    ld.levels = 2;
    check("linear mipmaps refused", !layout::make(ld, l));
    layout::Desc cd;
    cd.width = 8, cd.height = 64, cd.compressed = true;
    check("compression below 16 refused", !layout::make(cd, l));
}

} // namespace

int main(int argc, char** argv) {
    std::string mesa_dir;
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "-m") && i + 1 < argc) mesa_dir = argv[++i];
    t_texture();
    t_pbe();
    t_sampler();
    t_misc_arrays();
    t_ppp();
    t_vdm();
    t_usc();
    t_formats();
    t_tilebuffer();
    t_cdm();
    t_twiddle();
    if (!mesa_dir.empty()) t_mesa_tables(mesa_dir);
    else std::printf("Mesa layout tables not given (-m dir): skipped\n");
    std::printf("desc_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
