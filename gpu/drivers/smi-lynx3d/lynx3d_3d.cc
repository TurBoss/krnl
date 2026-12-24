// Silicon Motion Lynx3D family: fixed-function 3D (PipeLevel::kFixed) with the D3D vertex registers, tiled textures,
// clears and copies with the drawing engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// After the vendor's D3D HAL (docs/lynx3d/D3D-NOTES.md of mesa-remeber) and the mesa-remeber DRI driver: float
// vertices with pixel centres at integers, perspective by 1/W, the CPU clips to the target (the engine draws past it).

#include "drivers/smi-lynx3d/lynx3d.h"

#include "core/shader/fmath.h"
#include "core/util/sw_tex.h"

namespace fb::lynx3d {

namespace fm = gpu::fmath;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeWrap;
using fixed::clip_rect;
using fixed::note;

namespace {

// --- textures: 16 byte x 8 row tiles, levels from the largest down, each at least 8 x 8 texels ---
struct TexFmt {
    uint32_t code = 0, bytes = 0;
};
bool tex_fmt(PipeFmt f, TexFmt& o) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: o = {kTex8888, 4}; return true;
    case PipeFmt::kB4G4R4A4Unorm: o = {kTex4444, 2}; return true;
    case PipeFmt::kB5G5R5A1Unorm: o = {kTex1555, 2}; return true;
    case PipeFmt::kB5G6R5Unorm: o = {kTex565, 2}; return true;
    default: return false;
    }
}
uint32_t dim(uint32_t v, uint32_t level) { return v >> level ? v >> level : 1u; }
uint32_t stored(uint32_t v) { return v < 8u ? 8u : v; }
uint64_t level_bytes(const TexFmt& f, uint32_t w, uint32_t h) { return uint64_t{stored(w)} * stored(h) * f.bytes; }
uint64_t level_offset(const TexFmt& f, const pipe::Texture& t, uint32_t level) {
    uint64_t off = 0;
    for (uint32_t l = 0; l < level; ++l) off += level_bytes(f, dim(t.width, l), dim(t.height, l));
    return off;
}
constexpr uint32_t kPadMagic = 0x4c583350u; // the wrap mode the padding of small levels was made for, after the levels
uint32_t texel_offset(const TexFmt& f, uint32_t sw, uint32_t x, uint32_t y) {
    const uint32_t row = sw * f.bytes, bx = x * f.bytes;
    return (y / 8u) * 8u * row + (bx / 16u) * 128u + (y % 8u) * 16u + bx % 16u;
}

bool tex_ok(const pipe::Texture& t, TexFmt& f) {
    const bool flat = t.target == abi::PipeTexTarget::k2D || t.target == abi::PipeTexTarget::k1D;
    return flat && t.samples == 1 && t.depth == 1 && t.width && t.height && t.width <= (1u << kMaxTexLog2) && t.height <= (1u << kMaxTexLog2) &&
           fixed::pow2(t.width) && fixed::pow2(t.height) && t.levels && t.levels <= kMaxTexLog2 + 1u && !t.pitch && tex_fmt(t.fmt, f);
}
uint64_t tex_size(const TexFmt& f, const pipe::Texture& t) { return level_offset(f, t, t.levels) + 16u; }

uint64_t pipe_tex_size(FbDev*, const pipe::Texture& t) {
    TexFmt f;
    return tex_ok(t, f) ? tex_size(f, t) : 0;
}

uint8_t* vram(LxDev* d, uint64_t off) { return reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels)) + off; }

// The texel a padding position copies for a wrap mode: repeats, mirrors or the edge
uint32_t pad_source(uint32_t x, uint32_t n, uint32_t wrap) {
    if (x < n) return x;
    if (wrap == kWrapRepeat) return x % n;
    if (wrap == kWrapMirror) {
        const uint32_t m = x % (2u * n);
        return m < n ? m : 2u * n - 1u - m;
    }
    return n - 1u;
}
uint32_t pad_of(LxDev* d, const TexFmt& f, const pipe::Texture& t) {
    uint32_t rec[2];
    __builtin_memcpy(rec, vram(d, t.mem.vram + level_offset(f, t, t.levels)), sizeof rec);
    return rec[0] == kPadMagic && rec[1] <= kWrapMirror ? rec[1] : kWrapRepeat;
}

// The padding of the levels below 8 texels for a wrap mode, made from their texels
void repad(LxDev* d, const TexFmt& f, const pipe::Texture& t, uint32_t wrap) {
    lx_wait_idle(&d->base);
    for (uint32_t l = 0; l < t.levels; ++l) {
        const uint32_t w = dim(t.width, l), h = dim(t.height, l), sw = stored(w), sh = stored(h);
        if (w == sw && h == sh) continue;
        uint8_t* base = vram(d, t.mem.vram + level_offset(f, t, l));
        for (uint32_t y = 0; y < sh; ++y)
            for (uint32_t x = 0; x < sw; ++x)
                if (x >= w || y >= h)
                    __builtin_memcpy(base + texel_offset(f, sw, x, y), base + texel_offset(f, sw, pad_source(x, w, wrap), pad_source(y, h, wrap)), f.bytes);
    }
    const uint32_t rec[2] = {kPadMagic, wrap};
    __builtin_memcpy(vram(d, t.mem.vram + level_offset(f, t, t.levels)), rec, sizeof rec);
    d->state_ok = false;
}

bool tex_region(LxDev* d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    TexFmt f;
    if (!t.driver_layout || !tex_ok(t, f) || level >= t.levels) return false;
    const uint32_t lw = dim(t.width, level), lh = dim(t.height, level), sw = stored(lw), sh = stored(lh);
    if (t.mem.vram + tex_size(f, t) > d->base.vram_bytes || x + w > lw || y + h > lh) return false;
    lx_wait_idle(&d->base);
    uint8_t* base = vram(d, t.mem.vram + level_offset(f, t, level));
    const bool padded = lw < sw || lh < sh;
    const uint32_t wrap = write && padded ? pad_of(d, f, t) : kWrapRepeat;
    uint32_t cx[8], cy[8]; // the positions of a texel in a padded level, of at most 8 x 8 texels
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            uint8_t* px = data + (size_t{j} * w + i) * f.bytes;
            if (!write || !padded) {
                uint8_t* at = base + texel_offset(f, sw, x + i, y + j);
                __builtin_memcpy(write ? at : px, write ? px : at, f.bytes);
                continue;
            }
            uint32_t nx = 0, ny = 0;
            for (uint32_t p = 0; p < sw; ++p)
                if (pad_source(p, lw, wrap) == x + i && nx < 8) cx[nx++] = p;
            for (uint32_t p = 0; p < sh; ++p)
                if (pad_source(p, lh, wrap) == y + j && ny < 8) cy[ny++] = p;
            for (uint32_t b = 0; b < ny; ++b)
                for (uint32_t a = 0; a < nx; ++a) __builtin_memcpy(base + texel_offset(f, sw, cx[a], cy[b]), px, f.bytes);
        }
    if (write && padded) {
        const uint32_t rec[2] = {kPadMagic, wrap};
        __builtin_memcpy(vram(d, t.mem.vram + level_offset(f, t, t.levels)), rec, sizeof rec);
    }
    if (write) d->state_ok = false; // the next state block flushes the texture cache
    return true;
}

bool pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    return tex_region(dev_of(self), t, level, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    return tex_region(dev_of(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// --- surfaces: linear rows the engines reach ---
struct Target {
    uint32_t off = 0, pitch = 0, cpp = 0, fb = 0;
};
bool target(const LxDev* d, const pipe::Surface& s, Target& t) {
    if (!s.valid() || s.tiling || s.driver_zs || !s.pitch || s.samples > 1 || s.mem.vram & 7u) return false;
    t.off = static_cast<uint32_t>(s.mem.vram), t.pitch = s.pitch, t.cpp = pipe::fmt_info(s.fmt).bytes;
    return t.off + uint64_t{s.pitch} * s.height <= d->base.vram_bytes;
}
bool color_fmt(PipeFmt f, uint32_t& fb) {
    switch (f) {
    case PipeFmt::kB5G6R5Unorm: fb = kFb565; return true;
    case PipeFmt::kB5G5R5A1Unorm: fb = kFb1555; return true;
    case PipeFmt::kB8G8R8A8Unorm: fb = kFb8888; return true;
    default: return false;
    }
}
// DPRD8: colour stride in pixels at 16 bpp, in bytes at 32 bpp; Z16 in pixels
uint32_t color_stride(const Target& t) { return t.cpp == 4 ? t.pitch : t.pitch / 2u; }
bool color_target(const LxDev* d, const pipe::Surface& s, Target& t) {
    return target(d, s, t) && color_fmt(s.fmt, t.fb) && !(t.pitch % t.cpp) && color_stride(t) <= kMaxStride;
}
bool depth_target(const LxDev* d, const pipe::Surface& s, Target& t) {
    return s.fmt == PipeFmt::kZ16Unorm && target(d, s, t) && !(t.pitch & 1u) && t.pitch / 2u <= kMaxStride;
}

uint32_t pack_color(PipeFmt f, const float* c) {
    auto q = [&](uint32_t i, uint32_t max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c[i], 0.0f, 1.0f) * static_cast<float>(max))); };
    if (f == PipeFmt::kB5G6R5Unorm) return q(0, 31) << 11 | q(1, 63) << 5 | q(2, 31);
    if (f == PipeFmt::kB5G5R5A1Unorm) return q(3, 1) << 15 | q(0, 31) << 10 | q(1, 31) << 5 | q(2, 31);
    return fixed::pack_constant(c);
}

bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    LxDev* d = dev_of(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    Target t;
    if (const pipe::Surface& cs = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && cs.valid()) {
        if (!target(d, cs, t) || (t.cpp != 2 && t.cpp != 4)) return pipe_decline(*self, "clear: colour layout", static_cast<uint32_t>(cs.fmt));
        const uint32_t px = pack_color(cs.fmt, c.color), cm = all ? 0xfu : st.blend[0].color_mask & 0xfu;
        const bool has_alpha = cs.fmt != PipeFmt::kB5G6R5Unorm, full = (cm | (has_alpha ? 0u : 8u)) == 0xfu;
        if (cm && clip_rect(st, cs.width, cs.height, r)) {
            bool ok;
            if (t.cpp == 2) {
                ok = fill_2d(d, {t.off, t.pitch, 2}, r.x, r.y, r.w, r.h, px, fixed::plane_mask(cs.fmt, cm) & 0xffffu);
            } else if (px == (px & 0xffu) * 0x01010101u && full) {
                ok = fill_2d(d, {t.off, t.pitch, 1}, r.x * 4u, r.y, r.w * 4u, r.h, px & 0xffu); // the bytes of one value
            } else {
                // the 32 bpp fill leaves alpha alone (X driver): with alpha a rectangle of the 3D engine
                if ((cm & 7u) != 7u) return pipe_decline(*self, "clear: a part of the colours at 32 bpp");
                ok = cm & 8u ? fill_3d(d, {t.off, t.pitch, 4}, r.x, r.y, r.w, r.h, px) : fill_2d(d, {t.off, t.pitch, 4}, r.x, r.y, r.w, r.h, px & 0xffffffu);
            }
            if (!ok) return pipe_decline(*self, "clear: colour", t.pitch);
        }
    }
    if (const pipe::Surface& zs = st.zs; (c.mask & abi::kPipeClearDepth) && zs.valid() && (all || st.ds.depth_write)) {
        if (!depth_target(d, zs, t)) return pipe_decline(*self, "clear: depth layout", static_cast<uint32_t>(zs.fmt));
        // plain 16-bit depth (mesa-remeber lynx3d_span.c, lynx3d_ioctl.c:438)
        const auto zv = static_cast<uint32_t>(static_cast<double>(fm::clamp(c.depth, 0.0f, 1.0f)) * 65535.0 + 0.5);
        if (clip_rect(st, zs.width, zs.height, r) && !fill_2d(d, {t.off, t.pitch, 2}, r.x, r.y, r.w, r.h, zv))
            return pipe_decline(*self, "clear: depth", t.pitch);
    }
    return true;
}

bool pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x,
               bool mirror_y) {
    LxDev* d = dev_of(self);
    Target a, b;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (!target(d, ds, a) || !target(d, ss, b) || a.cpp > 4 || a.cpp == 3) return pipe_decline(*self, "blit: layout");
    if (!copy_2d(d, {a.off, a.pitch, a.cpp}, dr.x, dr.y, {b.off, b.pitch, b.cpp}, sr.x, sr.y, sr.w, sr.h)) return pipe_decline(*self, "blit: surfaces", a.pitch);
    return true;
}

// --- texture blend unit (DPRC8, 0720) ---
// One argument of a source and operand; the constant is the morph alpha of DPR9C, one grey value
bool env_arg(uint32_t src, uint32_t operand, bool alpha, uint32_t unit, const float* k, int& morph, uint32_t& out) {
    const auto s = static_cast<PipeEnvSrc>(src);
    if (s == PipeEnvSrc::kTexture || src == static_cast<uint32_t>(PipeEnvSrc::kTexture0) + unit) out = kArgTexture;
    else if (s == PipeEnvSrc::kPrimary || s == PipeEnvSrc::kPrevious) out = kArgDiffuse;
    else if (s == PipeEnvSrc::kConstant) {
        const auto o = static_cast<PipeEnvOperand>(operand);
        const bool use_alpha = alpha || o == PipeEnvOperand::kAlpha || o == PipeEnvOperand::kOneMinusAlpha;
        if (!use_alpha && (k[0] != k[1] || k[1] != k[2])) return false;
        const int m = static_cast<int>(fixed::unorm8(use_alpha ? k[3] : k[0]));
        if (morph >= 0 && morph != m) return false;
        morph = m, out = kArgFactor | (alpha ? 0u : kArgReplicate);
        switch (o) {
        case PipeEnvOperand::kColor: case PipeEnvOperand::kAlpha: return true;
        case PipeEnvOperand::kOneMinusColor: case PipeEnvOperand::kOneMinusAlpha: out |= kArgComplement; return true;
        }
        return false;
    } else return false;
    switch (static_cast<PipeEnvOperand>(operand)) {
    case PipeEnvOperand::kColor: return !alpha;
    case PipeEnvOperand::kOneMinusColor: out |= kArgComplement; return !alpha;
    case PipeEnvOperand::kAlpha: out |= alpha ? 0u : kArgReplicate; return true;
    case PipeEnvOperand::kOneMinusAlpha: out |= kArgComplement | (alpha ? 0u : kArgReplicate); return true;
    }
    return false;
}

bool env_channel(const abi::PipeTexEnv& e, bool alpha, uint32_t unit, int& morph, uint32_t& op, uint32_t& a1, uint32_t& a2) {
    const auto mode = static_cast<PipeEnvOp>(alpha ? e.op_a : e.op_rgb);
    const uint32_t* src = alpha ? e.src_a : e.src_rgb;
    const uint32_t* opd = alpha ? e.operand_a : e.operand_rgb;
    const uint32_t shift = alpha ? e.shift_a : e.shift_rgb;
    const uint32_t n = mode == PipeEnvOp::kReplace ? 1u : mode == PipeEnvOp::kInterpolate ? 3u : 2u;
    uint32_t arg[3] = {kArgDiffuse, kArgDiffuse, kArgDiffuse};
    for (uint32_t i = 0; i < n; ++i)
        if (!env_arg(src[i], opd[i], alpha, unit, e.constant, morph, arg[i])) return false;
    a1 = arg[0], a2 = n > 1 ? arg[1] : kArgDiffuse;
    switch (mode) {
    case PipeEnvOp::kReplace: op = kTopSelect1; return !shift;
    case PipeEnvOp::kModulate: op = kTopModulate + shift; return shift <= 2;
    case PipeEnvOp::kAdd: op = kTopAdd; return !shift;
    case PipeEnvOp::kAddSigned: op = kTopAddSigned; return !shift;
    case PipeEnvOp::kInterpolate: {
        // a0 * a2 + a1 * (1 - a2) with a2 the alpha of the texture, the diffuse colour or the constant
        const auto o2 = static_cast<PipeEnvOperand>(opd[2]);
        if (shift || (o2 != PipeEnvOperand::kAlpha && o2 != PipeEnvOperand::kOneMinusAlpha)) return false;
        const uint32_t sel = arg[2] & ~(kArgComplement | kArgReplicate);
        op = sel == kArgTexture ? kTopBlendTexture : sel == kArgDiffuse ? kTopBlendDiffuse : kTopBlendFactor;
        if (o2 == PipeEnvOperand::kOneMinusAlpha) a1 = arg[1], a2 = arg[0];
        return true;
    }
    default: return false;
    }
}

bool env_0720(const abi::PipeTexEnv& e, uint32_t unit, uint32_t& tb, int& morph) {
    uint32_t cop, c1, c2, aop, a1, a2;
    morph = -1;
    if (!env_channel(e, false, unit, morph, cop, c1, c2) || !env_channel(e, true, unit, morph, aop, a1, a2)) return false;
    tb = tex_blend(cop, c1, c2, aop, a1, a2);
    return true;
}

// The four combine modes of the 0820 as texture blend words
bool env_0820(const abi::PipeTexEnv& e, uint32_t unit, uint32_t& mode) {
    uint32_t tb;
    int morph;
    if (!env_0720(e, unit, tb, morph) || morph >= 0) return false;
    constexpr uint32_t T = kArgTexture, D = kArgDiffuse;
    struct Mode {
        uint32_t tb, code;
    };
    static constexpr Mode kModes[] = {
        {tex_blend(kTopSelect1, T, D, kTopSelect1, T, D), kC0820Decal},
        {tex_blend(kTopModulate, T, D, kTopSelect1, T, D), kC0820Modulate},
        {tex_blend(kTopBlendTexture, T, D, kTopSelect1, D, D), kC0820DecalAlpha},
        {tex_blend(kTopModulate, T, D, kTopModulate, T, D), kC0820ModulateAlpha},
    };
    for (const Mode& m : kModes)
        if (m.tb == tb) return mode = m.code, true;
    return false;
}

// --- state of a draw ---
uint32_t cmp_code(PipeCompare c) { // never, greater, equal, greater or equal, less, not equal, less or equal, always
    switch (c) {
    case PipeCompare::kNever: return 0;
    case PipeCompare::kGreater: return 1;
    case PipeCompare::kEqual: return 2;
    case PipeCompare::kGreaterEqual: return 3;
    case PipeCompare::kLess: return 4;
    case PipeCompare::kNotEqual: return 5;
    case PipeCompare::kLessEqual: return 6;
    default: return 7;
    }
}
uint32_t alpha_code(PipeCompare c) { // always, greater, equal, greater or equal, less, not equal, less or equal, never
    const uint32_t z = cmp_code(c);
    return z == 0 ? 7u : z == 7 ? 0u : z;
}

using F = abi::PipeBlendFactor;
bool src_factor(F f, bool dst_alpha, uint32_t& c) {
    switch (f) {
    case F::kZero: c = kSrcZero; return true;
    case F::kOne: c = kSrcOne; return true;
    case F::kDstColor: c = kSrcDstColor; return true;
    case F::kOneMinusDstColor: c = kSrcInvDstColor; return true;
    case F::kSrcAlpha: c = kSrcSrcAlpha; return true;
    case F::kOneMinusSrcAlpha: c = kSrcInvSrcAlpha; return true;
    case F::kDstAlpha: c = dst_alpha ? kSrcDstAlpha : kSrcOne; return true;
    case F::kOneMinusDstAlpha: c = dst_alpha ? kSrcInvDstAlpha : kSrcZero; return true;
    case F::kSrcAlphaSaturate: c = dst_alpha ? kSrcAlphaSat : kSrcZero; return true;
    case F::kSrcColor: c = kSrcSrcColor; return true;
    case F::kOneMinusSrcColor: c = kSrcInvSrcColor; return true;
    default: return false;
    }
}
bool dst_factor(F f, bool dst_alpha, uint32_t& c) {
    switch (f) {
    case F::kZero: c = kDstZero; return true;
    case F::kOne: c = kDstOne; return true;
    case F::kSrcColor: c = kDstSrcColor; return true;
    case F::kOneMinusSrcColor: c = kDstInvSrcColor; return true;
    case F::kSrcAlpha: c = kDstSrcAlpha; return true;
    case F::kOneMinusSrcAlpha: c = kDstInvSrcAlpha; return true;
    case F::kDstAlpha: c = dst_alpha ? kDstDstAlpha : kDstOne; return true;
    case F::kOneMinusDstAlpha: c = dst_alpha ? kDstInvDstAlpha : kDstZero; return true;
    case F::kDstColor: c = kDstDstColor; return true;
    case F::kOneMinusDstColor: c = kDstInvDstColor; return true;
    default: return false;
    }
}

uint32_t wrap_code(PipeWrap w) {
    switch (w) {
    case PipeWrap::kRepeat: return kWrapRepeat;
    case PipeWrap::kMirroredRepeat: return kWrapMirror;
    default: return kWrapClamp;
    }
}

enum : uint32_t { kRegZInit, kRegAlphaRef, kRegKeyMask, kRegClipTl, kRegClipBr, kRegTexBlend, kRegTexBase, kRegZBase, kRegFbBase, kRegStrides,
                  kRegCmd0, kRegCmd1, kRegCmd2, kRegKey, kRegFogColor, kRegs };
constexpr uintptr_t kRegAt[kRegs] = {kZInit, kAlphaRef, kKeyMask, kClipTl, kClipBr, kTexBlend, kTexBase, kZBase, kFbBase, kStrides, kCmd0, kCmd1, kCmd2, kKey, kFogColor};

struct Draw {
    uint32_t reg[kRegs] = {};
    pipe::Rect clip;             // pixels the CPU clips to
    bool tex = false, fog = false, sum = false, rebase = false, one_row = false;
    uint32_t unit = 0;
    float tw = 0, th = 0, texel_off = 0; // the base level's size, the texel centre of bilinear filters
};

uint32_t side8_level(uint32_t w, uint32_t h) { // the level whose smaller side is 8
    const uint32_t s = fixed::log2_floor(w < h ? w : h);
    return s > kMinTexLog2 ? s - kMinTexLog2 : 0u;
}

// The texture of a unit into CMD0, CMD2, DPRC8 and DPRCC; false: not with this texture. query: the padding stays
bool setup_texture(LxDev* d, const pipe::State& st, uint32_t u, Draw& g, uint32_t& cmd0, uint32_t& cmd2, bool query) {
    const FbDev* dev = &d->base;
    const pipe::TexBinding& b = st.tex[1][u];
    const pipe::Texture& t = b.tex;
    const pipe::Sampler& m = b.samp;
    TexFmt f;
    if (!b.bound() || !t.driver_layout || !tex_ok(t, f) || t.mem.vram & ((1u << d->chip->tex_shift) - 1u) ||
        t.mem.vram + tex_size(f, t) > d->base.vram_bytes)
        return note(dev, "texture of this size or format"), false;
    if (d->caps3d & (1u << 12)) return note(dev, "texture"), false;
    const uint32_t top = t.levels - 1u, first = t.base_level < top ? t.base_level : top;
    const uint32_t last = t.max_level < top ? (t.max_level > first ? t.max_level : first) : top;
    const uint32_t bw = dim(t.width, first), bh = dim(t.height, first);
    const bool one_d = t.target == abi::PipeTexTarget::k1D;

    // one address mode for both axes: a repeating axis wins
    uint32_t ws = wrap_code(m.wrap[0]), wt = one_d ? ws : wrap_code(m.wrap[1]);
    if (ws != wt) note(dev, "different wrap modes for s and t"), ws = ws != kWrapClamp ? ws : wt;
    const bool linear = m.min == abi::PipeFilter::kLinear || m.mag == abi::PipeFilter::kLinear;
    for (uint32_t i = 0; i < (one_d ? 1u : 2u); ++i) {
        if (m.wrap[i] == PipeWrap::kClampToBorder || m.wrap[i] == PipeWrap::kMirrorClampToEdge) note(dev, "texture wrap mode");
        if (m.wrap[i] == PipeWrap::kClamp && linear) note(dev, "GL_CLAMP with a linear filter");
    }
    // one filter within a level for minification and magnification
    bool mip = m.mip != abi::PipeMipFilter::kNone && last > first && m.max_lod > 0.0f;
    const abi::PipeFilter filt = tnl::min_filter(m);
    if (m.min != m.mag && m.max_lod > 0.0f && m.min_lod <= 0.0f) note(dev, "different minification and magnification filters");
    bool bilinear = filt == abi::PipeFilter::kLinear;
    if (bilinear && (d->caps3d & (1u << 15))) note(dev, "bilinear filter"), bilinear = false;
    if (mip && (d->caps3d & (1u << 17))) note(dev, "mipmaps"), mip = false;
    if (m.max_aniso > 1) note(dev, "anisotropic filter");
    if (m.lod_bias != 0.0f) note(dev, "texture level of detail bias");
    if (mip && (m.min_lod > 0.0f || m.max_lod < static_cast<float>(last - first))) note(dev, "texture level of detail clamp");
    uint32_t code = bilinear ? kFiltLinear : kFiltNearest;
    if (mip) {
        const bool between = m.mip == abi::PipeMipFilter::kLinear;
        code = between ? (bilinear ? kFiltTrilinear : kFiltMipLinear) : (bilinear ? kFiltLinearMipNearest : kFiltMipNearest);
        cmd0 |= kC0Mipmap;
        // the vendor's chains end at the level whose smaller side is 8: the level of detail stops there (INFERRED)
        const uint32_t s8 = side8_level(bw, one_d ? bw : bh), n = last - first < s8 ? last - first : s8;
        if (d->c0720() && last - first > s8 && m.max_lod > static_cast<float>(s8)) note(dev, "texture levels below 8 texels");
        if (d->c0720()) cmd2 |= kC2LodClamp | (n < 15 ? n : 15u);
        else if (last < top) note(dev, "texture level of detail clamp");
    }
    const uint32_t lw = fixed::log2_floor(bw), lh = fixed::log2_floor(one_d ? 1u : bh);
    cmd0 |= kC0Texture | c0_wrap(ws) | c0_filter(code) | c0_texfmt(f.code) | c0_log2(lw > kMinTexLog2 ? lw : kMinTexLog2, lh > kMinTexLog2 ? lh : kMinTexLog2);
    if (!query && pad_of(d, f, t) != ws) {
        bool small = false;
        for (uint32_t l = 0; l < t.levels; ++l) small |= dim(t.width, l) < 8u || dim(t.height, l) < 8u;
        if (small) repad(d, f, t, ws);
    }
    const uint64_t at = t.mem.vram + level_offset(f, t, first);
    g.reg[kRegTexBase] = d->c0720() ? static_cast<uint32_t>(at >> 4) | 1u << 30 : static_cast<uint32_t>(at >> 3);

    // the texture environment
    const abi::PipeTexEnv& e = st.ff->unit[u].env;
    if (d->c0720()) {
        uint32_t tb;
        int morph;
        if (!env_0720(e, u, tb, morph)) {
            note(dev, "texture environment");
            tb = tex_blend(kTopModulate, kArgTexture, kArgDiffuse, kTopModulate, kArgTexture, kArgDiffuse), morph = 0;
        }
        g.reg[kRegTexBlend] = tb, g.reg[kRegAlphaRef] = (g.reg[kRegAlphaRef] & ~0xffu) | static_cast<uint32_t>(morph > 0 ? morph : 0);
    } else {
        uint32_t mode;
        if (!env_0820(e, u, mode)) note(dev, "texture environment"), mode = kC0820ModulateAlpha;
        cmd0 |= mode;
    }
    g.tex = true, g.unit = u, g.one_row = one_d;
    g.tw = static_cast<float>(bw), g.th = static_cast<float>(one_d ? 1u : bh);
    g.texel_off = bilinear ? 0.5f : 0.0f;
    g.rebase = ws == kWrapRepeat || ws == kWrapMirror;
    return true;
}

// False: nothing to draw, or with `failed` set nothing the hardware can do. query: no memory is written
bool prepare(LxDev* d, const pipe::State& st, Draw& g, bool& failed, bool query = false) {
    const FbDev* dev = &d->base;
    const pipe::Surface &cs = st.color[0], &zs = st.zs;
    Target ct, zt;
    failed = true;
    if (!st.ncolor || !cs.valid()) return pipe_decline(*dev, "draw: no colour target");
    if (!color_target(d, cs, ct)) return pipe_decline(*dev, "draw: target", static_cast<uint32_t>(cs.fmt));
    failed = false;
    const bool ztest = st.ds.depth_test && zs.valid() && (st.ds.depth_write || st.ds.depth_func != PipeCompare::kAlways);
    bool zuse = ztest;
    if (ztest && !depth_target(d, zs, zt)) note(dev, "depth buffer format"), zuse = false;
    if (zuse && (d->caps3d & (1u << 13))) note(dev, "depth buffer"), zuse = false;
    uint32_t w = cs.width, h = cs.height;
    if (zuse) w = w < zs.width ? w : zs.width, h = h < zs.height ? h : zs.height;
    if (!clip_rect(st, w, h, g.clip)) return false;
    if (ztest && st.ds.depth_func == PipeCompare::kNever) return false;
    if (st.ff->alpha_func == PipeCompare::kNever) return false;
    if (st.ds.stencil) note(dev, "stencil");
    if (st.rs.flags & abi::kPipeRsPolyStipple) note(dev, "polygon stipple");
    const pipe::Blend& bl = st.blend[0];
    if (bl.logic && bl.logic_op != abi::PipeLogicOp::kCopy) note(dev, "logic operation");
    const bool dst_alpha = cs.fmt != PipeFmt::kB5G6R5Unorm;
    const uint32_t cm = (bl.color_mask & 0xfu) | (dst_alpha ? 0u : 8u);

    uint32_t cmd0 = 0, cmd1 = c1_fbfmt(ct.fb), cmd2 = 0;
    if (zuse) {
        cmd0 |= kC0ZEnable | c0_zfunc(cmp_code(st.ds.depth_func));
        if (st.ds.depth_write) cmd0 |= kC0ZUpdate;
        else if (d->caps3d & (1u << 23)) note(dev, "depth test without depth writes"), cmd0 |= kC0ZUpdate; // the vendor's lockup workaround
    }
    // alpha test
    if (st.ff->alpha_func != PipeCompare::kAlways) {
        if (d->c0720()) cmd2 |= c2_alpha(alpha_code(st.ff->alpha_func)), g.reg[kRegAlphaRef] = fixed::unorm8(st.ff->alpha_ref) << 8;
        else note(dev, "alpha test");
    }
    // blending; no colour written as the target blended with itself
    if (!(cm & 7u) && (!dst_alpha || !(cm & 8u))) {
        cmd1 |= kC1Blend | c1_blend(kSrcZero, kDstOne);
    } else {
        if (cm != 0xfu) note(dev, "colour mask");
        if (bl.enable && !bl.logic) {
            uint32_t s, t;
            const bool same = bl.src_rgb == bl.src_a && bl.dst_rgb == bl.dst_a && bl.eq_rgb == bl.eq_a;
            if (bl.eq_rgb != abi::PipeBlendEq::kAdd || (dst_alpha && bl.eq_a != abi::PipeBlendEq::kAdd)) note(dev, "blend equation");
            if (!same && dst_alpha) note(dev, "separate alpha blend factors");
            if (!src_factor(bl.src_rgb, dst_alpha, s) || !dst_factor(bl.dst_rgb, dst_alpha, t)) note(dev, "blend factor");
            else if (d->caps3d & (1u << 14)) note(dev, "blending");
            else if (s != kSrcOne || t != kDstZero) cmd1 |= kC1Blend | c1_blend(s, t);
        }
    }

    // one texture unit
    const uint32_t units = tnl::tex_units(st);
    if (units) {
        const auto u = static_cast<uint32_t>(__builtin_ctz(units));
        if (units & (units - 1u)) note(dev, "second texture unit");
        setup_texture(d, st, u, g, cmd0, cmd2, query);
    }
    if (!g.tex) {
        if (!d->c0720()) cmd0 |= kC0820Untextured;
        g.reg[kRegTexBlend] = tex_blend(kTopSelect1, kArgDiffuse, kArgDiffuse, kTopSelect1, kArgDiffuse, kArgDiffuse);
    }
    g.sum = pipe::color_sum(*st.ff);
    if (g.sum) cmd1 |= kC1Specular;
    if (st.ff->fog != abi::PipeFog::kOff) g.fog = true, cmd1 |= kC1FogVertex;
    const float fc[4] = {st.ff->fog_color[0], st.ff->fog_color[1], st.ff->fog_color[2], 1.0f};
    g.reg[kRegFogColor] = fixed::pack_constant(fc) & 0xffffffu;
    g.reg[kRegZInit] = 0xffff, g.reg[kRegKeyMask] = 0, g.reg[kRegKey] = 0;
    g.reg[kRegClipTl] = 0, g.reg[kRegClipBr] = (cs.height - 1u) << 16 | (cs.width - 1u);
    g.reg[kRegZBase] = zuse ? zt.off >> 3 : 0u, g.reg[kRegFbBase] = ct.off >> 3;
    g.reg[kRegStrides] = color_stride(ct) << 16 | (zuse ? zt.pitch / 2u : 0u);
    g.reg[kRegCmd0] = cmd0, g.reg[kRegCmd1] = cmd1, g.reg[kRegCmd2] = cmd2;
    return true;
}

// The state block in the vendor's order, written when it changed; the 0820 has no DPR9C, DPRC8 and CMD2
bool emit_state(LxDev* d, const Draw& g) {
    bool same = d->state_ok;
    for (uint32_t i = 0; i < kRegs && same; ++i) same = d->state[(kRegAt[i] - kZInit) / 4] == g.reg[i];
    if (same) return true;
    if (!engine_3d_on(d) || !state_begin(d)) return false;
    for (uint32_t i = 0; i < kRegs; ++i) {
        if (!d->c0720() && (i == kRegAlphaRef || i == kRegTexBlend || i == kRegCmd2)) continue;
        state_reg(d, kRegAt[i], g.reg[i]);
    }
    d->state_ok = true;
    return true;
}

// --- triangles ---
struct Vert {
    double x, y, z, w, sw, tw; // w: 1/w times q; sw, tw: coordinates times w
    double c[8];               // diffuse and specular A R G B, linear in the window
};

// Sutherland-Hodgman against one edge of the clip rectangle, all attributes linear in the window
uint32_t clip_edge(const Vert* in, uint32_t n, Vert* out, int axis, double bound, bool keep_below) {
    uint32_t k = 0;
    auto inside = [&](const Vert& v) { const double p = axis ? v.y : v.x; return keep_below ? p <= bound : p >= bound; };
    for (uint32_t i = 0; i < n; ++i) {
        const Vert &a = in[i], &b = in[(i + 1) % n];
        const bool ia = inside(a), ib = inside(b);
        if (ia) out[k++] = a;
        if (ia != ib) {
            const double pa = axis ? a.y : a.x, pb = axis ? b.y : b.x, t = (bound - pa) / (pb - pa);
            Vert& v = out[k++];
            auto mix = [t](double p, double q) { return p + (q - p) * t; };
            v.x = axis ? mix(a.x, b.x) : bound, v.y = axis ? bound : mix(a.y, b.y);
            v.z = mix(a.z, b.z), v.w = mix(a.w, b.w), v.sw = mix(a.sw, b.sw), v.tw = mix(a.tw, b.tw);
            for (int c = 0; c < 8; ++c) v.c[c] = mix(a.c[c], b.c[c]);
        }
    }
    return k;
}

double even_floor(double u) { return 2.0 * fm::floor_d(u * 0.5); }

uint32_t argb(const double* c) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        const double x = c[i] < 0 ? 0 : c[i] > 255 ? 255 : c[i];
        v |= static_cast<uint32_t>(x + 0.5) << (24 - 8 * i);
    }
    return v;
}
uint32_t bits(float f) { return fm::bits(f); }

// One triangle into the three vertex sets, the Go register of the last one draws
void emit_tri(LxDev* d, const Draw& g, const Vert* const (&v)[3]) {
    double bu = 0, bv = 0, wmax = 0;
    bool affine = true;
    for (int i = 0; i < 3; ++i) {
        wmax = v[i]->w > wmax ? v[i]->w : wmax;
        affine &= v[i]->w == v[0]->w;
    }
    if (g.tex && g.rebase) {
        // repeats and mirrors start at an even period near the coordinates: fewer bits lost to large ones
        double umin = 1e300, vmin = 1e300, umax = -1e300, vmax = -1e300;
        for (int i = 0; i < 3; ++i) {
            const double u = v[i]->sw / v[i]->w, t = v[i]->tw / v[i]->w;
            umin = u < umin ? u : umin, vmin = t < vmin ? t : vmin, umax = u > umax ? u : umax, vmax = t > vmax ? t : vmax;
        }
        if (umin < 0 || umax >= 2) bu = even_floor(umin);
        if (vmin < 0 || vmax >= 2) bv = even_floor(vmin);
    }
    // 1/W in [16, 32): a power of two times the largest; 16 without perspective
    double scale = 0;
    if (!affine) {
        const uint32_t e = bits(static_cast<float>(wmax)) >> 23 & 0xffu, sb = (258u - (e < 4u ? 4u : e)) << 23;
        float f;
        __builtin_memcpy(&f, &sb, sizeof f);
        scale = f;
    }
    const uintptr_t r = d->regs;
    for (uint32_t i = 0; i < 3; ++i) {
        const Vert& p = *v[i];
        const double hx = p.x - 0.5, hy = p.y - 0.5;
        const double cx = hx < 0 ? 0 : hx, cy = hy < 2.45e-4 ? 0 : hy; // the vendor skips the top line above
        w32(r, vtx(i, kVx), bits(static_cast<float>(cx))), w32(r, vtx(i, kVy), bits(static_cast<float>(cy)));
        const double z = p.z * 65535.0;
        w32(r, vtx(i, kVz), bits(static_cast<float>(z < 0 ? 0 : z > 65535.0 ? 65535.0 : z)));
        const double rw = affine ? kAffineW : p.w * scale;
        w32(r, vtx(i, kVrhw), bits(static_cast<float>(rw)));
        w32(r, vtx(i, kVdiffuse), argb(p.c)), w32(r, vtx(i, kVspecular), argb(p.c + 4));
        if (g.tex) {
            const double u = p.sw / p.w - bu, t = g.one_row ? 0.5 : p.tw / p.w - bv;
            w32(r, vtx(i, kVs), bits(static_cast<float>((u * g.tw - g.texel_off) * rw)));
            w32(r, vtx(i, kVt), bits(static_cast<float>((t * g.th - g.texel_off) * rw)));
        } else {
            w32(r, vtx(i, kVs), 0), w32(r, vtx(i, kVt), 0);
        }
    }
    w32(r, vtx(2, kVgo), kGoAll | (affine ? kGoPerspOff : 0u));
    ++d->prims;
}

// The clip rectangle in window coordinates; at 0 on the first pixel centre, as the vertices may not go below it
void clip_bounds(const pipe::Rect& c, double& x0, double& x1, double& y0, double& y1) {
    x0 = c.x ? c.x : 0.5, y0 = c.y ? c.y : 0.5, x1 = c.x + c.w, y1 = c.y + c.h;
}

} // namespace

// A rectangle of one 8888 colour with the 3D engine: the 32 bpp fill of the drawing engine leaves alpha (X driver)
bool fill_3d(LxDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t argb) {
    const uint32_t off = s.off & ~7u, sx = x + (s.off & 7u) / 4u;
    if (s.cpp != 4 || (s.off & 3u) || (s.pitch & 7u) || s.pitch > kMaxStride || sx + w > kMaxStride + 1u || y + h > 0x10000u || !w || !h ||
        off + uint64_t{s.pitch} * (y + h) > d->base.vram_bytes)
        return false;
    Draw g;
    g.reg[kRegTexBlend] = tex_blend(kTopSelect1, kArgDiffuse, kArgDiffuse, kTopSelect1, kArgDiffuse, kArgDiffuse);
    g.reg[kRegZInit] = 0xffff, g.reg[kRegClipTl] = y << 16 | sx, g.reg[kRegClipBr] = (y + h - 1u) << 16 | (sx + w - 1u);
    g.reg[kRegFbBase] = off >> 3, g.reg[kRegStrides] = s.pitch << 16; // bytes at 32 bpp
    g.reg[kRegCmd0] = d->c0720() ? 0u : kC0820Untextured, g.reg[kRegCmd1] = c1_fbfmt(kFb8888);
    if ((d->busy_2d && !wait_2d(d)) || !emit_state(d, g)) return false;
    double x0, x1, y0, y1;
    clip_bounds({sx, y, w, h}, x0, x1, y0, y1);
    Vert v[4] = {};
    for (int i = 0; i < 4; ++i) {
        v[i].x = i & 1 ? x1 : x0, v[i].y = i & 2 ? y1 : y0, v[i].w = 1;
        for (int k = 0; k < 4; ++k) v[i].c[k] = argb >> (24 - 8 * k) & 255u;
        v[i].c[4] = 255;
    }
    const Vert* const a[3] = {&v[0], &v[1], &v[2]};
    const Vert* const b[3] = {&v[1], &v[3], &v[2]};
    emit_tri(d, g, a), emit_tri(d, g, b);
    d->busy_3d = true;
    return true;
}

namespace {

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    LxDev* d = dev_of(self);
    Draw g;
    bool failed;
    if (!prepare(d, st, g, failed)) return !failed;
    if (b.verts < 3) return true;
    if (d->busy_2d && !wait_2d(d)) return false;
    if (!emit_state(d, g)) return false;
    double x0, x1, y0, y1;
    clip_bounds(g.clip, x0, x1, y0, y1);
    Vert poly[2][9];
    for (uint32_t first = 0; first + 3 <= b.verts; first += 3) {
        bool outside = false;
        for (uint32_t k = 0; k < 3; ++k) {
            const tnl::Vertex& tv = b.vertex(first + k);
            Vert& o = poly[0][k];
            o.x = tv.x, o.y = tv.y, o.z = tv.z, o.w = tv.rhw, o.sw = o.tw = 0;
            for (int c = 0; c < 4; ++c) o.c[c] = tv.argb >> (24 - 8 * c) & 255u, o.c[4 + c] = tv.spec >> (24 - 8 * c) & 255u;
            if (!g.fog) o.c[4] = 255;
            if (g.tex && g.unit < b.units) {
                const float* tc = b.tex(first + k, g.unit);
                o.w = static_cast<double>(tv.rhw) * tc[3], o.sw = static_cast<double>(tc[0]) * tv.rhw, o.tw = static_cast<double>(tc[1]) * tv.rhw;
            }
            outside |= !(o.w > 0.0) || !(o.x == o.x) || !(o.y == o.y);
        }
        if (outside) continue;
        uint32_t n = 3;
        n = clip_edge(poly[0], n, poly[1], 0, x0, false), n = clip_edge(poly[1], n, poly[0], 0, x1, true);
        n = clip_edge(poly[0], n, poly[1], 1, y0, false), n = clip_edge(poly[1], n, poly[0], 1, y1, true);
        for (uint32_t i = 1; i + 1 < n; ++i) {
            const Vert* const tri[3] = {&poly[0][0], &poly[0][i], &poly[0][i + 1]};
            emit_tri(d, g, tri);
        }
        ++d->triangles;
    }
    d->busy_3d = true;
    return true;
}

void pipe_caps(FbDev* self, abi::PipeCaps& c) {
    const LxDev* d = dev_of(self);
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMaxTexLog2, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate);
    if (d->chip->c0720) c.env_ops |= bit(PipeEnvOp::kAdd) | bit(PipeEnvOp::kAddSigned) | bit(PipeEnvOp::kInterpolate);
    c.blend_src = bit(F::kZero) | bit(F::kOne) | bit(F::kDstColor) | bit(F::kOneMinusDstColor) | bit(F::kSrcAlpha) | bit(F::kOneMinusSrcAlpha) |
                  bit(F::kDstAlpha) | bit(F::kOneMinusDstAlpha) | bit(F::kSrcAlphaSaturate) | bit(F::kSrcColor) | bit(F::kOneMinusSrcColor);
    c.blend_dst = bit(F::kZero) | bit(F::kOne) | bit(F::kSrcColor) | bit(F::kOneMinusSrcColor) | bit(F::kSrcAlpha) | bit(F::kOneMinusSrcAlpha) |
                  bit(F::kDstAlpha) | bit(F::kOneMinusDstAlpha) | bit(F::kDstColor) | bit(F::kOneMinusDstColor);
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd), c.stencil_ops = 0;
    c.tex_wraps = bit(PipeWrap::kRepeat) | bit(PipeWrap::kMirroredRepeat) | bit(PipeWrap::kClampToEdge) | bit(PipeWrap::kClamp);
    c.fixed_flags = 0, c.target_align = 0;
}

uint32_t pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    TexFmt tf;
    uint32_t fb;
    if (tex_fmt(f, tf)) c |= abi::kFmtCapFilter;
    if (color_fmt(f, fb)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm ? c | abi::kFmtCapRender : c;
}

} // namespace

// FbDev::fixed_exact: the notes of prepare, except closest modes of common paths (docs/gpu-3d-interface.md); units a
// chip lacks (caps3d) stay closest modes
bool fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"texture", "depth buffer", "bilinear filter", "mipmaps", "blending", "depth test without depth writes",
                                        "texture levels below 8 texels", "GL_CLAMP with a linear filter", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        Draw g;
        bool failed;
        prepare(dev_of(self), st, g, failed, true);
    }, kKept);
}

// A texel of a level in tiles of 16 bytes by 8 rows
void tile_texel(const pipe::TexelView& v, uint32_t x, uint32_t y, uint32_t, float out[4]) {
    TexFmt f;
    tex_fmt(v.fmt, f);
    const uint8_t* at = vram(static_cast<LxDev*>(const_cast<void*>(v.ctx)), v.off) + texel_offset(f, stored(v.width), x, y);
    if (!gpu::sw::texel_unpack(v.fmt, at, out)) out[0] = out[1] = out[2] = 0.0f, out[3] = 1.0f;
}

// FbDev::cpu_tex_view: levels of at least 8 x 8 texels in tiles, decoded per texel
bool cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    TexFmt f;
    if (!t.driver_layout || !tex_ok(t, f) || level >= t.levels || t.mem.vram + tex_size(f, t) > self->vram_bytes) return false;
    v.off = t.mem.vram + level_offset(f, t, level), v.width = dim(t.width, level), v.height = dim(t.height, level), v.fmt = t.fmt;
    v.slice = level_bytes(f, v.width, v.height), v.texel = tile_texel, v.ctx = dev_of(self);
    return true;
}

void init_pipe(FbDev& b) {
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps;
    b.pipe_tex_size = pipe_tex_size, b.pipe_tex_write = pipe_tex_write, b.pipe_tex_read = pipe_tex_read;
    b.pipe_clear = pipe_clear, b.pipe_blit = pipe_blit, b.draw_tris = draw_tris;
    b.fixed_exact = fixed_exact, b.cpu_tex_view = cpu_tex_view;
    b.tex_pitch_align = 16;
}

} // namespace fb::lynx3d
