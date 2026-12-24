// Vivante GC textures: TE formats, the driver's texture layout and the sampler states of the texture engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vivante-gc/tex.h"
#include "drivers/vivante-gc/cg.h"
#include "core/shader/fmath.h"

namespace fb::viv {

namespace P = gpu::pipe;

TexUnits tex_units(const Ident& id) {
    TexUnits u;
    if (id.halti() >= 1) u.fs = 16, u.vs = 16, u.vs_base = 16, u.total = te::kNUnits;
    else u.fs = 8, u.vs = id.model == 0x400 ? 0 : 4, u.vs_base = 8, u.total = te::kUnits;
    return u;
}

// Formats and their gates from Mesa src/etnaviv/layout/eil_format_table.yaml; sRGB needs HALTI0 (etnaviv_screen.c:440)
bool tex_format(const Ident& id, abi::PipeFmt f, TexFmt& o) {
    using F = abi::PipeFmt;
    const int halti = id.halti();
    const bool dxt = id.has(Feat::kDxt) && !id.has(Feat::kNoDxt);
    auto set = [&](uint32_t fmt, uint32_t bytes, bool ok, bool ext = false, bool block = false, bool srgb = false) {
        o = TexFmt{};
        o.fmt = fmt, o.bytes = bytes, o.ext = ext, o.block = block, o.srgb = srgb;
        return ok && (!srgb || halti >= 0);
    };
    switch (f) {
    case F::kB8G8R8A8Unorm: return set(0x07, 4, true);
    case F::kB8G8R8A8Srgb: return set(0x07, 4, true, false, false, true);
    case F::kR8G8B8A8Unorm: return set(0x09, 4, true);
    case F::kR8G8B8A8Srgb: return set(0x09, 4, true, false, false, true);
    case F::kB5G6R5Unorm: return set(0x0b, 2, true);
    case F::kB4G4R4A4Unorm: return set(0x05, 2, true);
    case F::kB5G5R5A1Unorm: return set(0x0c, 2, true);
    case F::kR8Unorm: // L8 with green and blue swizzled to 0
        if (!set(0x02, 1, halti >= 0)) return false;
        o.swz[1] = o.swz[2] = 4;
        return true;
    case F::kZ16Unorm: // depth in R as the pipe reads it: (d, 0, 0, 1)
    case F::kZ24UnormS8Uint:
        set(f == F::kZ16Unorm ? 0x10 : 0x11, f == F::kZ16Unorm ? 2 : 4, true);
        o.swz[1] = o.swz[2] = 4, o.swz[3] = 5, o.d24 = f == F::kZ24UnormS8Uint;
        return true;
    case F::kR8G8Unorm: return set(0x06, 2, halti >= 0, true);
    case F::kR10G10B10A2Unorm: return set(0x0c, 4, halti >= 0, true);
    case F::kR8Snorm: return set(0x0e, 1, halti >= 1, true);
    case F::kR8G8Snorm: return set(0x0f, 2, halti >= 1, true);
    case F::kR8G8B8A8Snorm: return set(0x11, 4, halti >= 1, true);
    case F::kBc1Unorm: return set(0x13, 8, dxt, false, true);
    case F::kBc1Srgb: return set(0x13, 8, dxt, false, true, true);
    case F::kBc2Unorm: return set(0x14, 16, dxt, false, true);
    case F::kBc2Srgb: return set(0x14, 16, dxt, false, true, true);
    case F::kBc3Unorm: return set(0x15, 16, dxt, false, true);
    case F::kBc3Srgb: return set(0x15, 16, dxt, false, true, true);
    case F::kEtc2Rgb8Unorm: return set(0x00, 8, halti >= 0, true, true);
    case F::kEtc2Rgb8Srgb: return set(0x00, 8, halti >= 0, true, true, true);
    case F::kEtc2Rgb8A1Unorm: return set(0x01, 8, halti >= 0, true, true);
    case F::kEtc2Rgb8A1Srgb: return set(0x01, 8, halti >= 0, true, true, true);
    case F::kEtc2Rgba8Unorm: return set(0x02, 16, halti >= 0, true, true);
    case F::kEtc2Rgba8Srgb: return set(0x02, 16, halti >= 0, true, true, true);
    case F::kEacR11Unorm: return set(0x03, 8, halti >= 0, true, true);
    case F::kEacRg11Unorm: return set(0x04, 16, halti >= 0, true, true);
    case F::kEacRg11Snorm: return set(0x05, 16, halti >= 1, true, true);
    case F::kEacR11Snorm: return set(0x0d, 8, halti >= 1, true, true);
    default: return false;
    }
}

namespace {

uint32_t minify(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1; }
uint64_t align64(uint64_t v) { return (v + 63) & ~uint64_t{63}; }

// Rows of 4x4 blocks without padding (Mesa etnaviv_resource.c etna_layout_multiple: compressed)
Surf block_surf(uint32_t w, uint32_t h, uint32_t bytes) {
    Surf s;
    s.tiling = Tiling::kLinear, s.cpp = bytes;
    s.width = s.padded_w = (w + 3) / 4, s.height = s.padded_h = (h + 3) / 4;
    s.stride = s.padded_w * bytes, s.size = uint64_t{s.stride} * s.padded_h;
    return s;
}

bool pot(uint32_t v) { return !(v & (v - 1)); }

bool wrap_mode(abi::PipeWrap w, uint32_t& out) {
    switch (w) {
    case abi::PipeWrap::kRepeat: out = te::kWrapRepeat; return true;
    case abi::PipeWrap::kMirroredRepeat: out = te::kWrapMirror; return true;
    case abi::PipeWrap::kClampToEdge: out = te::kWrapClamp; return true;
    default: return false;
    }
}

// 5.5 fixed point, truncated as Mesa's etna_float_to_fixp55
int32_t fixp55(float v) { return static_cast<int32_t>(v * 32.0f); }

} // namespace

bool tex_layout(const Ident& id, const P::Texture& t, TexLayout& l) {
    l = TexLayout{};
    using T = abi::PipeTexTarget;
    const uint32_t max = id.has(Feat::kTexture8k) ? 8192 : 2048;
    if (t.driver_zs || t.stencil || !t.levels || t.levels > te::kLevels) return false;
    if (t.target != T::k1D && t.target != T::k2D && t.target != T::k3D && t.target != T::kCube && t.target != T::k1DArray &&
        t.target != T::k2DArray && t.target != T::kRect)
        return false;
    if (!t.width || !t.height || !t.depth || t.width > max || t.height > max || t.depth > max || !tex_format(id, t.fmt, l.fmt))
        return false;
    // Multisampled render targets: the samples of a pixel in a 2x1 or 2x2 block of the target layout, padded so that
    // the RS resolves whole rows of 16 x 4 pixels (Mesa etnaviv_resource.c:357-358, 417-428)
    if (t.samples > 1) {
        if ((t.samples != 2 && t.samples != 4) || t.target != T::k2D || t.levels != 1 || t.depth != 1 || l.fmt.block) return false;
        const Tiling k = target_tiling(id);
        const uint32_t xs = ms_x(t.samples), ys = ms_y(t.samples), py = 4 * (multi(k) ? id.pixel_pipes : 1);
        if (!surf_init(l.lv[0], k, l.fmt.bytes, align_up(t.width, 16) * xs, align_up(t.height, py) * ys, id.pixel_pipes, true))
            return false;
        l.lv[0].width = t.width * xs, l.lv[0].height = t.height * ys;
        l.samples = t.samples, l.levels = 1, l.size = l.lv[0].size;
        return true;
    }
    // Supertiles where the TE reads them, for textures that fill one (Mesa etnaviv_resource.c:735-741)
    const bool super = !l.fmt.block && id.has(Feat::kSuperTiled) && id.has(Feat::kSupertiledTexture) && t.width >= 64 &&
                       t.height >= 64;
    l.halign = super ? te::kHalignSuper : te::kHalignFour;
    l.levels = t.levels, l.layers = t.depth, l.is3d = t.target == T::k3D;
    uint64_t at = 0;
    for (uint32_t i = 0; i < t.levels; ++i) {
        const uint32_t w = minify(t.width, i), h = minify(t.height, i);
        if (l.fmt.block) l.lv[i] = block_surf(w, h, l.fmt.bytes);
        else if (!surf_init(l.lv[i], super ? Tiling::kSuperTiled : Tiling::kTiled, l.fmt.bytes, w, h, 1, false)) return false;
        l.off[i] = at, at += align64(l.lv[i].size * l.images(i));
    }
    l.size = at;
    return true;
}

bool target_tex_layout(const Ident& id, abi::PipeFmt fmt, const Surf& s, TexLayout& l) {
    l = TexLayout{};
    if (!tex_format(id, fmt, l.fmt) || multi(s.tiling) || !tiled(s.tiling)) return false;
    // Tiled rows padded to 16 for the RS need TEXTURE_HALIGN (Mesa etnaviv_texture.c etna_resource_sampler_compatible)
    if (super(s.tiling)) {
        if (!id.has(Feat::kSupertiledTexture)) return false;
        l.halign = te::kHalignSuper;
    } else if (s.padded_w == align_up(s.width, 4)) {
        l.halign = te::kHalignFour;
    } else if (s.padded_w == align_up(s.width, 16) && id.has(Feat::kTextureHalign)) {
        l.halign = te::kHalignSixteen;
    } else {
        return false;
    }
    l.levels = 1, l.lv[0] = s, l.size = s.size;
    return true;
}

void tex_rows(const TexLayout& l, uint8_t* img, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h, uint8_t* rows, bool to_img) {
    const Surf& s = l.lv[level];
    uint8_t* at = img + l.off[level] + s.size * layer;
    if (!l.fmt.block) return surf_copy(s, at, x, y, w, h, rows, w * s.cpp, to_img);
    const uint32_t bx = x / 4, by = y / 4, bw = (x + w + 3) / 4 - bx, bh = (y + h + 3) / 4 - by;
    surf_copy(s, at, bx, by, bw, bh, rows, bw * s.cpp, to_img);
}

uint32_t tex_fix(const Ident& id, const P::TexBinding& b) {
    TexFmt f;
    if (!tex_format(id, b.tex.fmt, f)) return 0;
    uint8_t swz[4];
    bool identity = true;
    for (uint32_t k = 0; k < 4; ++k) {
        const uint8_t sel = b.tex.swizzle[k];
        swz[k] = sel <= abi::kPipeSwzA ? f.swz[sel] : sel == abi::kPipeSwz0 ? 4 : 5;
        identity &= swz[k] == k;
    }
    // Unnormalized coordinates scaled in the shader; border colour, GL_CLAMP and mirror-clamp emulated there, the
    // shader then applying the swizzle
    uint32_t un = b.samp.unnormalized ? kTexUnnormalized : 0;
    using W = abi::PipeWrap;
    using T = abi::PipeTexTarget;
    const bool cmp = b.samp.compare <= static_cast<uint32_t>(abi::PipeCompare::kAlways);
    const bool linear = (b.samp.min == abi::PipeFilter::kLinear || b.samp.mag == abi::PipeFilter::kLinear) && !(cmp && id.halti() < 2);
    const T tt = b.tex.target;
    const uint32_t naxes = tt == T::k1D || tt == T::k1DArray ? 1 : tt == T::k3D ? 3 : 2;
    for (uint32_t k = 0; k < naxes; ++k) {
        const W w = b.samp.wrap[k];
        if (w == W::kClampToBorder || (w == W::kClamp && linear)) un |= kTexBorder << k;
        if (w == W::kClamp && linear) un |= kTexGlClamp << k;
        if (w == W::kMirrorClampToEdge) un |= kTexMirror << k;
    }
    if (un & (kTexBorder * 7)) {
        // Levels or filters that change with the LOD change the weight inside the level: the shader picks them
        const bool one_texel = cmp && id.halti() < 2;
        const bool lmin = b.samp.min == abi::PipeFilter::kLinear && !one_texel, lmag = b.samp.mag == abi::PipeFilter::kLinear && !one_texel;
        const P::Texture& t = b.tex;
        const uint32_t base = t.base_level < t.levels ? t.base_level : t.levels - 1;
        const uint32_t last = t.max_level < t.levels - 1 ? t.max_level : t.levels - 1;
        const bool levels = b.samp.mip != abi::PipeMipFilter::kNone && last > base;
        un |= tex_swizzle(swz);
        if (tt != T::kCube && (lmin != lmag || levels))
            un |= kTexLevels | (lmag ? kTexLinear : 0) | (lmin ? kTexMinLinear : 0) |
                  (levels && b.samp.mip == abi::PipeMipFilter::kLinear && !one_texel ? kTexMipLinear : 0);
        else
            un |= linear ? kTexLinear : 0;
    }
    // HALTI2 compares in the TE (Mesa etnaviv_context.c etna_get_fs), the shader the border colour
    if (cmp)
        return un | (id.halti() >= 2 && !(un & kTexBorder * 7) ? kTexHwCompare : b.samp.compare << 16 |
                     (id.halti() >= 2 ? kTexHwCompare : kTexCompare | tex_swizzle(swz)));
    return un | (!identity && id.halti() < 0 ? tex_swizzle(swz) : 0);
}

const char* tex_state(const Ident& id, const P::TexBinding& b, const TexLayout& l, uint32_t gpu, uint32_t fix,
                      TexState& s) {
    using T = abi::PipeTexTarget;
    const P::Texture& t = b.tex;
    const P::Sampler& sm = b.samp;
    s = TexState{};
    if (t.base_level >= l.levels) return "texture base level";
    uint32_t last = t.max_level < l.levels - 1 ? t.max_level : l.levels - 1;
    last = last < t.base_level ? t.base_level : last;
    const bool cube = t.target == T::kCube, arr = t.target == T::k1DArray || t.target == T::k2DArray, vol = t.target == T::k3D;
    const bool one = t.target == T::k1D || t.target == T::k1DArray;
    // Views pick their layers of layered storage by the address
    const uint32_t first = vol ? 0 : t.first_layer, count = vol ? l.layers : P::view_layers(t);
    if (vol != l.is3d || !count || first > l.layers || count > l.layers - first || count != (cube ? 6 : arr || vol ? count : 1))
        return "texture view";
    if ((vol || arr) && id.halti() < 0) return "3D and array textures before HALTI0";
    const uint32_t w = minify(t.width, t.base_level), h = one ? 1 : minify(t.height, t.base_level);
    const uint32_t d = vol ? minify(t.depth, t.base_level) : arr ? count : 1;
    // Composed swizzle: the format's own, then the texture's; the shader applies it where the TE has none (before
    // HALTI0, Mesa: R8 needs HALTI0) or compares
    uint32_t swz[4];
    for (uint32_t k = 0; k < 4; ++k) {
        const uint8_t sel = t.swizzle[k];
        swz[k] = fix & kTexSwizzle ? k : sel <= abi::kPipeSwzA ? l.fmt.swz[sel] : sel == abi::kPipeSwz0 ? 4u : 5u;
    }
    if (id.halti() < 0 && (swz[0] != 0 || swz[1] != 1 || swz[2] != 2 || swz[3] != 3)) return "texture swizzle";
    // Seamless cube maps clamp on each face; the state TE has no border colour (that comes with the texture
    // descriptors of HALTI5)
    const bool seamless = cube && !sm.cube_faces;
    uint32_t wu = te::kWrapClamp, wv = te::kWrapClamp, wr = te::kWrapClamp;
    // the shader's wraps (border, GL_CLAMP, mirror-clamp) clamp to the edge in the TE
    auto wrap = [&](uint32_t k, uint32_t& out) {
        using W = abi::PipeWrap;
        if (sm.wrap[k] == W::kClampToBorder || sm.wrap[k] == W::kClamp || sm.wrap[k] == W::kMirrorClampToEdge)
            return out = te::kWrapClamp, (fix & ((kTexBorder | kTexMirror) << k)) || sm.wrap[k] == W::kClamp;
        return wrap_mode(sm.wrap[k], out);
    };
    if (!seamless && (!wrap(0, wu) || (!one && !wrap(1, wv)) || (vol && !wrap(2, wr)))) return "texture wrap mode";
    // The shader compares one texel: nearest filters (Mesa etnaviv_texture_state.c:160-168), and nearest levels
    const bool one_texel = fix & kTexCompare;
    const bool lmin = sm.min == abi::PipeFilter::kLinear && !one_texel, lmag = sm.mag == abi::PipeFilter::kLinear && !one_texel;
    if (cube && !seamless && (fix & ((kTexBorder | kTexMirror) * 7))) return "border colour or mirror-clamp on cube map faces";
    // kTexLevels: TEXLDL at the levels the shader picks, nearest between them, without bias or LOD clamps
    const bool own_levels = !cube && (fix & kTexLevels);
    if (!cube && (fix & (kTexBorder * 7)) && !own_levels && (lmin != lmag || (sm.mip != abi::PipeMipFilter::kNone && last > t.base_level)))
        return "border colour without the shader's levels";
    const bool lin = lmin || lmag;
    if (seamless && lin && !id.has(Feat::kSeamlessCubeMap)) return "seamless cube filtering without SEAMLESS_CUBE_MAP";
    const uint32_t nlod = last - t.base_level + 1;
    const bool mip = sm.mip != abi::PipeMipFilter::kNone && nlod > 1;
    // Without NON_POWER_OF_TWO only clamped, unmipmapped such textures work (Mesa etnaviv_texture_state.c:323-334)
    if (!id.has(Feat::kNonPowerOfTwo) && (!pot(t.width) || !pot(t.height) || (vol && !pot(t.depth))) &&
        (wu != te::kWrapClamp || wv != te::kWrapClamp || wr != te::kWrapClamp || mip))
        return "non-power-of-two texture with repeat or mipmaps";
    const uint32_t min = lmin ? te::kFilterLinear : te::kFilterNearest, mag = lmag ? te::kFilterLinear : te::kFilterNearest;
    const uint32_t mipf = !mip ? te::kFilterNone
                          : sm.mip == abi::PipeMipFilter::kLinear && !one_texel && !own_levels ? te::kFilterLinear : te::kFilterNearest;
    // LOD range in levels from the base: without mipmaps 0 or 1/32, so that the sign of the LOD still picks the filter
    int32_t lo = 0, hi = 0;
    if (!mip) {
        lo = sm.min_lod > 0.0f, hi = sm.max_lod > 0.0f;
    } else {
        const int32_t top = static_cast<int32_t>(nlod - 1) * 32;
        auto lod = [&](float v) { return v <= 0.0f ? 0 : v >= static_cast<float>(nlod) ? top : fixp55(v) ? fixp55(v) : 1; };
        lo = lod(sm.min_lod), hi = lod(sm.max_lod);
        lo = lo < top ? lo : top, hi = hi < top ? hi : top;
    }
    if (own_levels) lo = 0, hi = mip ? static_cast<int32_t>(nlod - 1) * 32 : 1;
    hi = hi < lo ? lo : hi;
    const float bias = own_levels ? 0.0f : sm.lod_bias < -16.0f ? -16.0f : sm.lod_bias > 15.96875f ? 15.96875f : sm.lod_bias;
    const uint32_t fbias = static_cast<uint32_t>(fixp55(bias)) & 0x3ffu;
    const uint32_t type = cube ? te::kTypeCube : vol || arr ? te::kType3d : te::kType2d;
    s.config0 = type | wu << 3 | wv << 5 | min << 7 | mipf << 9 | mag << 11 | (l.fmt.ext ? 0u : l.fmt.fmt << 13);
    s.size = w | h << 16;
    namespace fm = gpu::fmath;
    auto log55 = [](uint32_t v) { return static_cast<uint32_t>(fixp55(fm::log2(static_cast<float>(v)))); };
    s.log_size = log55(w) | log55(h) << 10 | (l.fmt.srgb ? 0x80000000u : 0u);
    s.lod = (fbias ? 1u : 0u) | static_cast<uint32_t>(hi) << 1 | static_cast<uint32_t>(lo) << 11 | fbias << 21;
    s.config3d = d | log55(d) << 16 | wr << 28;
    s.config1 = (l.fmt.ext ? l.fmt.fmt : 0u) | swz[0] << 8 | swz[1] << 12 | swz[2] << 16 | swz[3] << 20 | l.halign << 26 |
                (arr ? te::kArray : 0u) | (seamless && id.has(Feat::kSeamlessCubeMap) ? te::kSeamless : 0u);
    if (fix & kTexHwCompare) {
        static constexpr uint8_t kFunc[] = {7, 2, 4, 0, 3, 5, 1, 6}; // PipeCompare to TEXTURE_COMPARE_FUNC
        s.baselod = te::kCompareEnable | uint32_t{kFunc[sm.compare & 7]} << te::kCompareShift;
    }
    s.nlod = nlod;
    for (uint32_t i = 0; i < nlod; ++i) {
        // LOD addresses 64-byte aligned, as Mesa places its levels (etnaviv_resource.c setup_miptree)
        const uint64_t at = l.off[t.base_level + i] + l.lv[t.base_level + i].size * first;
        if (at & 63u) return "texture view of layers that do not start 64-byte aligned";
        s.addr[i] = gpu + static_cast<uint32_t>(at);
    }
    return nullptr;
}

} // namespace fb::viv
