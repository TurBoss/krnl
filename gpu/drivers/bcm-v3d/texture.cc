// Broadcom V3D textures in the native layouts: size, CPU access and TMU state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/texture.h"
#include "drivers/bcm-v3d/format.h"
#include "drivers/bcm-v3d/records.h"

namespace fb::v3d {

namespace P = gpu::pipe;
using abi::PipeTexTarget;

namespace {

bool desc_of(const P::Texture& t, ImageDesc& d) {
    const P::FmtInfo& fi = P::fmt_info(t.fmt);
    if (!fi.bytes || t.samples > 1 || t.target == PipeTexTarget::kBuffer) return false;
    d = {};
    d.type = t.target == PipeTexTarget::k3D ? ImageType::T3D
             : t.target == PipeTexTarget::k1D || t.target == PipeTexTarget::k1DArray ? ImageType::T1D
                                                                                       : ImageType::T2D;
    d.width = t.width, d.height = t.height;
    if (d.type == ImageType::T3D) d.depth = t.depth;
    else d.layers = t.depth ? t.depth : 1;
    d.levels = t.levels ? t.levels : 1;
    d.cpp = fi.bytes;
    if (fi.compressed) d.block_w = d.block_h = 4;
    return true;
}

float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// Border colour in the channel order of the texture in memory and the TMU's return format (Mesa v3dx_state.c)
void border(uint32_t ver, abi::PipeFmt fmt, const float in[4], tex::Sampler& s) {
    const tex::Format f = tex::format(fmt);
    const P::FmtInfo& fi = P::fmt_info(fmt);
    float gl[4];
    P::fmt_border(fmt, in, gl);
    uint32_t bits[4];
    for (uint32_t i = 0; i < 4; ++i) bits[i] = __builtin_bit_cast(uint32_t, in[i]);
    float hw[4] = {};
    uint32_t hw_bits[4] = {};
    for (uint32_t c = 0; c < 4; ++c)
        for (uint32_t j = 0; j < 4; ++j)
            if (f.swz[j] == tex::kR + c) hw[c] = gl[j], hw_bits[c] = bits[j];
    s.border_mode = 7;
    const bool integer = fi.kind == P::kUint || fi.kind == P::kSint;
    // The compiler always asks for 32-bit returns (Mesa's V3D_DEBUG_TMU_32BIT mode): 4.2 takes the border of 16-bit
    // normalized formats in their own encoding, the others as floats
    const bool wide16 = fi.comps && fi.bytes / fi.comps == 2;
    for (uint32_t c = 0; c < 4; ++c) {
        float v = hw[c];
        if (fi.kind == P::kUnorm || fi.kind == P::kDepth) v = clampf(v, 0.0f, 1.0f);
        else if (fi.kind == P::kSnorm) v = clampf(v, -1.0f, 1.0f);
        uint32_t w = __builtin_bit_cast(uint32_t, v);
        if (integer) w = hw_bits[c];
        else if (ver < 71 && wide16 && fi.kind == P::kUnorm) w = static_cast<uint32_t>(v * 65535.0f + 0.5f);
        else if (ver < 71 && wide16 && fi.kind == P::kSnorm)
            w = static_cast<uint32_t>(static_cast<int32_t>(v * 32767.0f + (v < 0 ? -0.5f : 0.5f)));
        s.border[c] = w;
    }
}

} // namespace

bool tex_layout(uint32_t ver, const P::Texture& t, Layout& l) {
    ImageDesc d;
    return tex::format(t.fmt).ok() && desc_of(t, d) && setup_layout(ver, d, l);
}

bool color_layout_of(uint32_t ver, abi::PipeFmt fmt, uint32_t width, uint32_t height, Layout& l) {
    P::Texture t;
    t.fmt = fmt, t.width = width, t.height = height;
    return tex_layout(ver, t, l);
}

bool tex_copy(const Layout& l, uint8_t* tiled, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h, void* rows, bool to_tex) {
    if (level >= l.levels) return false;
    // Compressed formats: the copy works on blocks
    const uint32_t bx = x / l.block_w, by = y / l.block_h;
    const uint32_t bw = (w + l.block_w - 1) / l.block_w, bh = (h + l.block_h - 1) / l.block_h;
    const Surface s = level_surface(l, level);
    if (bx + bw > s.width || by + bh > s.height) return false;
    uint8_t* base = tiled + layer_offset(l, level, layer);
    const Rect r{bx, by, bw, bh};
    return to_tex ? store_rect(s, base, rows, bw * l.cpp, r) : load_rect(s, base, rows, bw * l.cpp, r);
}

bool tex_state(uint32_t ver, const P::Texture& t, const Layout& l, uint32_t base, tex::State& s) {
    const tex::Format f = tex::view_format(t.fmt, t.stencil);
    if (!f.ok() || (base & 63u)) return false;
    s = {};
    s.base = base;
    s.array_stride = l.layers > 1 ? l.layer_stride : 0;
    s.width = t.width, s.height = t.height;
    s.depth = t.target == PipeTexTarget::k3D ? t.depth : view_layers(t);
    s.type = f.type;
    tex::view_swizzle(f, t.swizzle, s.swz);
    const uint32_t top = l.levels ? l.levels - 1 : 0;
    s.base_level = t.base_level < top ? t.base_level : top;
    s.max_level = t.max_level < top ? t.max_level : top;
    s.srgb = f.srgb;
    const TexLevel0 l0 = tex_level0(l);
    s.level0_uif = l0.strictly_uif, s.level0_xor = l0.xor_enable;
    if (l0.strictly_uif) s.ub_pad = l.level[0].ub_pad;
    if (t.first_layer && t.target != PipeTexTarget::k3D) s.base += t.first_layer * l.layer_stride;
    (void)ver;
    return true;
}

void sampler(uint32_t ver, const P::Sampler& in, const P::Texture& t, tex::Sampler& s) {
    s = {};
    s.mag_nearest = in.mag == abi::PipeFilter::kNearest;
    s.min_nearest = in.min == abi::PipeFilter::kNearest;
    s.mip_nearest = in.mip != abi::PipeMipFilter::kLinear;
    s.wrap_s = tex::wrap(in.wrap[0]), s.wrap_t = tex::wrap(in.wrap[1]), s.wrap_r = tex::wrap(in.wrap[2]);
    s.min_lod = clampf(in.min_lod, 0.0f, 15.0f);
    s.max_lod = clampf(in.max_lod > in.min_lod ? in.max_lod : in.min_lod, 0.0f, 15.0f);
    // No mip filter: the base level, with the LOD a little above it to choose min or mag filter (Mesa v3dx_state.c)
    if (in.mip == abi::PipeMipFilter::kNone) {
        constexpr float kStep = 1.0f / 256.0f;
        s.min_lod = s.min_lod < kStep ? s.min_lod : kStep, s.max_lod = s.max_lod < kStep ? s.max_lod : kStep;
    }
    s.bias = in.lod_bias;
    if (in.compare != abi::kPipeNone) s.compare = in.compare;
    if (in.max_aniso > 1) {
        s.aniso = true;
        s.max_aniso = in.max_aniso > 8 ? 3u : in.max_aniso > 4 ? 2u : in.max_aniso > 2 ? 1u : 0u;
    }
    border(ver, t.stencil ? abi::PipeFmt::kR8Uint : t.fmt, in.border, s);
}

// Filtering as tex.h (Mesa v3dvx_formats.c supports_filtering); no multisampling (PipeCaps::sample_counts 1), no
// texel buffers (max_texel_buffer 0)
uint32_t fmt_caps(abi::PipeFmt f) {
    const tex::Format t = tex::format(f);
    const RtFormat rt = rt_format(f);
    rec::Attr a;
    uint32_t c = rec::attr_format(f, a) ? abi::kFmtCapVertex : 0u;
    if (t.ok() && t.filter) c |= abi::kFmtCapFilter;
    if ((t.ok() && rt.ok()) || zs_format(f).ok) c |= abi::kFmtCapRender;
    // Mesa v3dvx_formats.c:347 format_supports_blending: 8-bit unorm or 16-bit float tile buffers only
    const bool ints = rt.num == kSint || rt.num == kUint;
    if (t.ok() && rt.ok() && (rt.type == k8 || rt.type == k16F) && !ints) c |= abi::kFmtCapBlend;
    const bool stencil = f == abi::PipeFmt::kS8Uint && tex::view_format(abi::PipeFmt::kZ24UnormS8Uint, true).ok();
    if (gpu::pipe::fmt_texture_by_caps(f) && (t.ok() || stencil)) c |= abi::kFmtCapTexture;
    return c;
}

} // namespace fb::v3d
