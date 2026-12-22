// S3 Savage family: tiled layouts of targets and textures, and fixed-function state as 3D register values
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Texture tiles as the DRI1 Mesa driver uploads them (savagetex.c), the only description there is.
#pragma once

#include "core/shader/fmath.h"
#include "drivers/s3-common/s3_env.h"
#include "drivers/s3-savage/savage.h"

namespace fb::savage {

namespace fm = gpu::fmath;
using abi::PipeEnvOp;
using s3::Env;
using namespace fb::fixed;

// --- draw targets and depth: 2 KiB tiles of 128 bytes by 16 rows, rows of tiles over the pitch ---
inline uint32_t tile_pitch(uint32_t width, uint32_t cpp) { return align_to(width * cpp, kTilePitch); }
inline uint64_t tile_bytes(uint32_t pitch, uint32_t height) { return uint64_t{pitch} * align_to(height, kTileRows); }
inline uint64_t tile_at(uint32_t x, uint32_t y, uint32_t pitch, uint32_t cpp) {
    const uint32_t bx = x * cpp;
    return uint64_t{y / kTileRows} * pitch * kTileRows + uint64_t{bx / kTilePitch} * kTileBytes + (y % kTileRows) * kTilePitch + bx % kTilePitch;
}

// --- textures ---
struct TileInfo {
    uint32_t w, h;         // of a tile, in texels or 4x4 blocks
    uint32_t w_sub, h_sub; // subtiles of a tile
    uint32_t sub_w, sub_h; // of a subtile
    uint32_t tiny[2];      // where levels of 1 and 2 texels lie in the last subtiles
};
// DXT1, 8-bit, 16-bit, DXT3/5, 32-bit
inline constexpr TileInfo kTilesS4[5] = {{16, 16, 16, 8, 1, 2, {0x18, 0x10}}, {64, 32, 16, 4, 4, 8, {0x30, 0x20}}, {64, 16, 16, 2, 4, 8, {0x60, 0x40}},
                                         {16, 8, 16, 4, 1, 2, {0x30, 0x20}}, {32, 16, 8, 2, 4, 8, {0xc0, 0x80}}};
inline constexpr TileInfo kTilesPro[5] = {{16, 16, 16, 8, 1, 2, {0x18, 0x10}}, {64, 32, 16, 4, 4, 8, {0x30, 0x20}}, {64, 16, 8, 2, 8, 8, {0x48, 0x08}},
                                          {16, 8, 16, 4, 1, 2, {0x30, 0x20}}, {32, 16, 4, 2, 8, 8, {0x90, 0x10}}};

struct TexFmt {
    uint32_t tft = 0, bytes = 0; // bytes of a texel or block
    bool block = false;
    const TileInfo* tile = nullptr;
    bool s3d = false;
};
inline bool tex_fmt(const SavageDev* s, PipeFmt f, TexFmt& out) {
    uint32_t i;
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: out.tft = kTftArgb8888, out.bytes = 4, i = 4; break;
    case PipeFmt::kB5G6R5Unorm: out.tft = kTftRgb565, out.bytes = 2, i = 2; break;
    case PipeFmt::kB4G4R4A4Unorm: out.tft = kTftArgb4444, out.bytes = 2, i = 2; break;
    case PipeFmt::kB5G5R5A1Unorm: out.tft = kTftArgb1555, out.bytes = 2, i = 2; break;
    case PipeFmt::kBc1Unorm: out.tft = kTftDxt1, out.bytes = 8, i = 0; break;
    case PipeFmt::kBc2Unorm: out.tft = kTftDxt3, out.bytes = 16, i = 3; break;
    case PipeFmt::kBc3Unorm: out.tft = kTftDxt5, out.bytes = 16, i = 3; break;
    default: return false;
    }
    if (s->s3d() && out.tft > 7) return false; // the Savage3D has the first 8 formats
    out.block = out.bytes >= 8, out.tile = s->pro_tiles() ? &kTilesPro[i] : &kTilesS4[i], out.s3d = s->s3d();
    return true;
}

inline uint32_t dim(uint32_t d, uint32_t l) { return d >> l ? d >> l : 1u; }

// Bytes of a level; the levels up to 4x4 take none, the hardware finds them in 64 texels after the others
inline uint32_t tex_level_size(const TexFmt& f, uint32_t pw, uint32_t ph) {
    const uint32_t w = f.block ? (pw + 3u) / 4u : pw, h = f.block ? (ph + 3u) / 4u : ph, full = f.block ? 2u : 8u;
    if (w >= full && h >= full) return w * h * f.bytes;
    if (w <= full / 2u && h <= full / 2u) return 0;
    if (w >= full) return w * full * f.bytes;
    if (h >= full) return full * h * f.bytes;
    return full * full * f.bytes;
}
inline uint32_t tex_level_offset(const TexFmt& f, const pipe::Texture& t, uint32_t l) {
    uint32_t o = 0;
    for (uint32_t i = 0; i < l; ++i) o += tex_level_size(f, dim(t.width, i), dim(t.height, i));
    return o;
}
inline uint64_t tex_size(const TexFmt& f, const pipe::Texture& t) {
    uint32_t o = tex_level_offset(f, t, t.levels);
    if (!tex_level_size(f, dim(t.width, t.levels - 1u), dim(t.height, t.levels - 1u))) o += (f.block ? 4u : 64u) * f.bytes;
    return align_to(o, kTileBytes);
}

// Offset of texel or block (x, y) in a level of pw x ph texels, in its first copy
inline uint32_t tex_texel(const TexFmt& f, uint32_t pw, uint32_t ph, uint32_t x, uint32_t y) {
    const TileInfo& ti = *f.tile;
    const uint32_t w = f.block ? (pw + 3u) / 4u : pw, h = f.block ? (ph + 3u) / 4u : ph, n = f.bytes;
    const uint32_t sub = ti.sub_w * ti.sub_h * n, stride = ti.sub_w * n, in = (y % ti.sub_h) * stride + (x % ti.sub_w) * n;
    if (pw >= 8 && ph >= 8) {
        if (w >= ti.w && h >= ti.h)
            return ((y / ti.h) * (w / ti.w) + x / ti.w) * kTileBytes + (((y % ti.h) / ti.sub_h) * ti.w_sub + (x % ti.w) / ti.sub_w) * sub + in;
        if (w >= ti.w) {
            // the Savage3D family has 2 KiB between such tiles at 32 bits
            const uint32_t tstride = n == 4 && f.s3d ? kTileBytes : ti.w * n * h;
            return (x / ti.w) * tstride + ((y / ti.sub_h) * ti.w_sub + (x % ti.w) / ti.sub_w) * sub + in;
        }
        return ((y / ti.sub_h) * (w / ti.sub_w) + x / ti.sub_w) * sub + in;
    }
    const uint32_t size = pw > ph ? pw : ph;
    if (w > ti.sub_w) return (x / ti.sub_w) * sub + y * stride + (x % ti.sub_w) * n;
    if (size > 4) return y * stride + (y / ti.sub_h) * (ti.sub_w <= 4 ? sub : 0u) + x * n;
    return (size <= 2 ? ti.tiny[size - 1u] : 0u) + y * stride + x * n;
}
// Small levels repeat to fill a subtile or 4x4 texels: offsets of the copies, after the first at 0
inline uint32_t tex_copies(const TexFmt& f, uint32_t pw, uint32_t ph, uint32_t* out, uint32_t max) {
    const TileInfo& ti = *f.tile;
    const uint32_t w = f.block ? (pw + 3u) / 4u : pw, h = f.block ? (ph + 3u) / 4u : ph;
    if (pw >= 8 && ph >= 8) return out[0] = 0, 1;
    uint32_t mw = f.block ? 1u : 4u, mh = mw;
    if (w > mw || h > mh) mw = ti.sub_w, mh = ti.sub_h;
    const uint32_t hr = w >= mw ? 1u : mw / w, vr = h >= mh ? 1u : mh / h;
    uint32_t n = 0;
    for (uint32_t j = 0; j < vr; ++j)
        for (uint32_t i = 0; i < hr && n < max; ++i) out[n++] = j * ti.sub_w * h * f.bytes + i * w * f.bytes;
    return n;
}

// --- texture stages ---
// Colour arguments of TexBlendCtrl: arg1 (2 bits) and arg2 (3 bits)
enum : uint32_t { kA1Tex = 0, kA1Diffuse = 1, kA1Factor = 2, kA1Current = 3 };
enum : uint32_t { kA2Current = 0, kA2Diffuse = 1, kA2Factor = 2, kA2Specular = 3, kA2Tex = 4 };
enum : uint32_t { kM2Arg2 = 0, kM2Alpha = 1, kM2One = 2 };
enum : uint32_t { kAddZero = 0, kAddArg2 = 1 };
constexpr uint32_t kTbcBlendAlpha = 1u << 13; // the adder weighted by one minus the alpha of CBAS
constexpr uint32_t kTbcAlphaAdd = 1u << 24;

// A colour or alpha term: arg1 * (arg2, its alpha or one) plus arg2
struct Term {
    uint32_t a1 = kA1Diffuse, a2 = kA2Diffuse, m2 = kM2One, add = kAddZero;
    bool blend = false;
};
inline uint32_t tbc(const Term& c, const Term& a) {
    return c.a1 | c.a2 << 2 | c.m2 << 9 | c.add << 11 | (c.blend ? kTbcBlendAlpha : 0u) | a.a1 << 16 | a.a2 << 18 | a.m2 << 22 | (a.add ? kTbcAlphaAdd : 0u);
}

struct Combine {
    uint32_t stages = 0, unit[2] = {};
    uint32_t tbc[2] = {};  // Savage4
    uint32_t s3d_mode = 0; // Savage3D: DrawCtrl texBlendCtrl
};

// Savage4: stage i takes the diffuse colour (first) or the current one
inline bool stage_s4(const Env& v, uint32_t i, uint32_t& out) {
    const uint32_t p1 = i ? kA1Current : kA1Diffuse, p2 = i ? kA2Current : kA2Diffuse;
    Term c, a;
    switch (v.color()) {
    case Env::kRgbTex: c = {kA1Tex, kA2Tex, kM2One, kAddZero, false}; break;
    case Env::kRgbPrev: c = {p1, p2, kM2One, kAddZero, false}; break;
    case Env::kRgbModulate: c = {p1, kA2Tex, kM2Arg2, kAddZero, false}; break;
    case Env::kRgbDecal: c = {kA1Tex, p2, kM2Alpha, kAddArg2, true}; break;
    case Env::kRgbAdd: c = {p1, kA2Tex, kM2One, kAddArg2, false}; break;
    default: return false;
    }
    switch (v.alpha_op()) {
    case Env::kATex: a = {kA1Tex, kA2Tex, kM2One, kAddZero, false}; break;
    case Env::kAPrev: a = {p1, p2, kM2One, kAddZero, false}; break;
    case Env::kAModulate: a = {p1, kA2Tex, kM2Arg2, kAddZero, false}; break;
    case Env::kAAdd: a = {p1, kA2Tex, kM2One, kAddArg2, false}; break;
    default: return false;
    }
    return out = tbc(c, a), true;
}

// Savage3D: the modes of its one stage that the Mesa driver names
enum : uint32_t { kS3dDecal = 0, kS3dModulate = 1, kS3dDecalAlpha = 2, kS3dModulateAlpha = 3, kS3dCopy = 4 };
inline bool stage_s3d(const Env& v, uint32_t& out) {
    const Env::Rgb c = v.color();
    const Env::A a = v.alpha_op();
    if (c == Env::kRgbTex && a == Env::kATex) return out = kS3dCopy, true;
    if (c == Env::kRgbTex && a == Env::kAPrev) return out = kS3dDecal, true;
    if (c == Env::kRgbModulate && a == Env::kAModulate) return out = kS3dModulateAlpha, true;
    if (c == Env::kRgbModulate && a == Env::kAPrev) return out = kS3dModulate, true;
    if (c == Env::kRgbDecal && a == Env::kAPrev) return out = kS3dDecalAlpha, true;
    return false;
}

inline Combine combine(const SavageDev* s, const pipe::State& st, uint32_t units) {
    const FbDev* dev = &s->base;
    Combine c;
    const uint32_t most = s->s3d() ? 1u : 2u;
    for (uint32_t m = units; m; m &= m - 1) {
        const auto u = static_cast<uint32_t>(__builtin_ctz(m));
        if (c.stages == most) {
            note(dev, "another texture unit");
            break;
        }
        const uint32_t i = c.stages++;
        const abi::PipeTexEnv& e = st.ff->unit[u].env;
        const Env v{e, u};
        c.unit[i] = u;
        if (e.shift_rgb || e.shift_a) note(dev, "texture environment scale");
        const bool ok = s->s3d() ? stage_s3d(v, c.s3d_mode) : stage_s4(v, i, c.tbc[i]);
        if (!ok) {
            note(dev, "texture environment");
            c.s3d_mode = kS3dModulateAlpha, c.tbc[i] = tbc({i ? kA1Current : kA1Diffuse, kA2Tex, kM2Arg2, kAddZero, false},
                                                           {i ? kA1Current : kA1Diffuse, kA2Tex, kM2Arg2, kAddZero, false});
        }
    }
    return c;
}

// --- texture registers ---
struct TexRegs {
    uint32_t ctl = 0, addr = 0, descr = 0; // descr: the fields of this unit
};
inline uint32_t wrap_mode(const FbDev* dev, abi::PipeWrap w, bool linear) {
    switch (w) {
    case abi::PipeWrap::kRepeat: return 0;
    case abi::PipeWrap::kMirroredRepeat: return 2;
    case abi::PipeWrap::kClampToEdge: return 1;
    case abi::PipeWrap::kClamp:
        if (linear) note(dev, "GL_CLAMP with a linear filter");
        return 1;
    default: note(dev, "texture wrap mode"); return 1;
    }
}
inline TexRegs texture_regs(const SavageDev* s, const pipe::TexBinding& b) {
    const FbDev* dev = &s->base;
    const pipe::Texture& t = b.tex;
    const pipe::Sampler& m = b.samp;
    TexFmt f;
    (void)tex_fmt(s, t.fmt, f);
    TexRegs r;
    const uint32_t top = t.levels - 1u, first = t.base_level < top ? t.base_level : top;
    uint32_t last = t.max_level < top ? t.max_level : top;
    last = last > first ? last : first;
    const bool mip = m.mip != abi::PipeMipFilter::kNone && last > first;
    // one filter for both directions; between levels linear filters linearly in them as well
    const bool lin = m.mip == abi::PipeMipFilter::kLinear || tnl::min_filter(m) == abi::PipeFilter::kLinear;
    if (m.mag != tnl::min_filter(m) && mip) note(dev, "different filters for minification and magnification");
    if (m.mip == abi::PipeMipFilter::kLinear && tnl::min_filter(m) == abi::PipeFilter::kNearest) note(dev, "nearest filter with linear mipmapping");
    if (m.max_aniso > 1) note(dev, "anisotropic filter");
    if (m.min_lod > 0.0f || m.max_lod < static_cast<float>(last - first)) note(dev, "texture LOD clamp");
    const uint32_t filter = mip && m.mip == abi::PipeMipFilter::kLinear ? 3u : lin ? 1u : 0u;
    const uint32_t lw = log2_floor(dim(t.width, first)), lh = log2_floor(dim(t.height, first));
    const uint32_t u = wrap_mode(dev, m.wrap[0], lin), v = wrap_mode(dev, m.wrap[1], lin);
    r.addr = ((static_cast<uint32_t>(t.mem.vram) + tex_level_offset(f, t, first)) & ~7u) | kTexAddrVram;
    if (s->s3d()) {
        if (mip && (last != top || dim(t.width, last) > 1u || dim(t.height, last) > 1u)) note(dev, "mipmaps without the smallest levels");
        if (u != v) note(dev, "different wrap modes for s and t");
        if (u == 2) note(dev, "mirrored repeat");
        const int32_t bias = fm::iround(fm::clamp(m.lod_bias * 16.0f, -256.0f, 255.0f));
        r.ctl = filter | (mip ? 0u : 4u) | (static_cast<uint32_t>(bias) & 0x1ffu) << 3 | (u ? 1u : 0u) << 14 | 1u << 16;
        r.descr = lw | lh << 8 | f.tft << 16;
        return r;
    }
    // the engine's level of detail runs 1/8 ahead of log2 (SAVAGE4_LOD_OFFSET)
    const int32_t bias = fm::iround(fm::clamp(m.lod_bias * 16.0f - 2.0f, -256.0f, 255.0f));
    r.ctl = filter | (mip ? 4u : 0u) | (static_cast<uint32_t>(bias) & 0x1ffu) << 3 | (mip ? last - first : 0u) << 12 | u << 16 | v << 18;
    r.descr = lw | lh << 4 | f.tft << 8;
    return r;
}

// --- per-pixel operations ---
// Savage4 DrawLocalCtrl and DrawCtrl blend fields; false: a factor the engine has not
inline bool blend_factors(const FbDev* dev, const pipe::State& st, uint32_t& src, uint32_t& dst, bool& reads_dst) {
    using F = abi::PipeBlendFactor;
    const pipe::Blend& b = st.blend[0];
    src = 1, dst = 0, reads_dst = false;
    if (b.logic) note(dev, "logic operation");
    if (!b.enable || b.logic) return true;
    constexpr uint8_t kNo = 0xff;
    constexpr uint8_t kSrc[10] = {0, 1, kNo, kNo, 2, 3, 4, 5, 6, 7}, kDst[10] = {0, 1, 2, 3, kNo, kNo, 4, 5, 6, 7};
    auto pick = [&](const uint8_t* map, F f, uint32_t& out) {
        const auto i = static_cast<uint32_t>(f);
        if (i < 10 && map[i] != kNo) return out = map[i], true;
        return note(dev, "blend factor"), false;
    };
    pick(kSrc, b.src_rgb, src), pick(kDst, b.dst_rgb, dst);
    if (b.eq_rgb != abi::PipeBlendEq::kAdd) note(dev, "blend equation");
    if (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb || b.eq_a != b.eq_rgb) note(dev, "separate alpha blending");
    reads_dst = dst || src == 2 || src == 3 || src == 6 || src == 7;
    return true;
}

// The compare functions of depth, alpha and stencil have the order of PipeCompare
inline uint32_t cmp(abi::PipeCompare f) { return static_cast<uint32_t>(f) & 7u; }

} // namespace fb::savage
