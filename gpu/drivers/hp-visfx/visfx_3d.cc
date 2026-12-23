// HP VISUALIZE-FX: fixed-function 3D as Mesa's window coordinate path drives the geometry accelerator: state words,
// one texture unit, Z24 with 4 stencil bits on the Z planes, clears, copies, texture and depth layouts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/hp-visfx/visfx.h"

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"

namespace fb::visfx {

namespace fm = gpu::fmath;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvSrc;
using abi::PipeStencilOp;
using abi::PipeWrap;

namespace {

constexpr uint32_t kInitCc1000Val = 0x38, kInitE00408Val = 0x02100000;
constexpr uint32_t kZGate = 0x80, kZTagMask = 0x70, kZFar = 0xffffff00u;
constexpr uint32_t kTrisPerPrim = 1024; // a primitive ends and the window is committed after these
constexpr uint32_t kMaxTex = 2048, kTexSlack = 0x3000, kTexAlign = 0x4000;

uint32_t fui(float f) { return fm::bits(f); }

// --- texture layout: one type 4 surface per level, 32-bit ARGB texels (format code 1) ---

struct TexLayout {
    uint32_t levels = 0;
    uint64_t off[16] = {}; // from the base aligned to 16 KB
    uint32_t bmap_rel[16] = {};
    uint64_t total = 0;
};

bool tex_format(PipeFmt f) {
    return f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kB5G6R5Unorm || f == PipeFmt::kB4G4R4A4Unorm ||
           f == PipeFmt::kB5G5R5A1Unorm;
}
bool tex_alpha(PipeFmt f) { return f != PipeFmt::kB5G6R5Unorm; }

bool tex_layout(const pipe::Texture& t, TexLayout& o) {
    if (t.target != abi::PipeTexTarget::k2D || !tex_format(t.fmt) || t.samples > 1 || t.depth != 1 || !t.width || !t.height ||
        t.width > kMaxTex || t.height > kMaxTex || !fixed::pow2(t.width) || !fixed::pow2(t.height))
        return false;
    const uint32_t full = fixed::log2_floor(t.width > t.height ? t.width : t.height) + 1;
    o.levels = t.levels < full ? t.levels : full;
    if (!o.levels || o.levels > 16) return false;
    uint64_t at = 0;
    for (uint32_t l = 0; l < o.levels; ++l) {
        Layout ly;
        const uint32_t w = t.width >> l ? t.width >> l : 1, h = t.height >> l ? t.height >> l : 1;
        if (!surface_layout(SurfType::kTexture, 4, w, h, ly)) return false;
        at = (at + ly.align - 1) & ~uint64_t{ly.align - 1};
        o.off[l] = at, o.bmap_rel[l] = bmap(0, ly), at += ly.size;
    }
    o.total = at;
    return true;
}

uint64_t tex_base(uint64_t vram) { return (vram + kTexAlign - 1) & ~uint64_t{kTexAlign - 1}; }

Surface level_surface(const pipe::Texture& t, const TexLayout& o, uint32_t l) {
    Surface s;
    s.off = tex_base(t.mem.vram) + o.off[l];
    s.bmap = static_cast<uint32_t>(s.off >> 12) << 17 | o.bmap_rel[l];
    s.w = t.width >> l ? t.width >> l : 1, s.h = t.height >> l ? t.height >> l : 1, s.fmt = kFmtImage;
    return s;
}

uint32_t expand(uint32_t v, uint32_t bits) { return bits == 8 ? v : bits == 1 ? v * 255 : (v << (8 - bits)) | (v >> (2 * bits - 8)); }

// Texel of the format as 0xAARRGGBB
uint32_t to_argb(PipeFmt f, const uint8_t* p) {
    switch (f) {
    case PipeFmt::kR8G8B8A8Unorm: return uint32_t{p[3]} << 24 | uint32_t{p[0]} << 16 | uint32_t{p[1]} << 8 | p[2];
    case PipeFmt::kB5G6R5Unorm: {
        const uint32_t v = abi::rd_le16(p);
        return 0xff000000u | expand(v >> 11, 5) << 16 | expand(v >> 5 & 63, 6) << 8 | expand(v & 31, 5);
    }
    case PipeFmt::kB4G4R4A4Unorm: {
        const uint32_t v = abi::rd_le16(p);
        return (v >> 12) * 17 << 24 | (v >> 8 & 15) * 17 << 16 | (v >> 4 & 15) * 17 << 8 | (v & 15) * 17;
    }
    case PipeFmt::kB5G5R5A1Unorm: {
        const uint32_t v = abi::rd_le16(p);
        return (v >> 15) * 255 << 24 | expand(v >> 10 & 31, 5) << 16 | expand(v >> 5 & 31, 5) << 8 | expand(v & 31, 5);
    }
    default: return abi::rd_le32(p);
    }
}
void from_argb(PipeFmt f, uint32_t c, uint8_t* p) {
    const uint32_t a = c >> 24, r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
    switch (f) {
    case PipeFmt::kR8G8B8A8Unorm: p[0] = static_cast<uint8_t>(r), p[1] = static_cast<uint8_t>(g), p[2] = static_cast<uint8_t>(b), p[3] = static_cast<uint8_t>(a); break;
    case PipeFmt::kB5G6R5Unorm: abi::wr_le16(p, static_cast<uint16_t>((r >> 3) << 11 | (g >> 2) << 5 | b >> 3)); break;
    case PipeFmt::kB4G4R4A4Unorm: abi::wr_le16(p, static_cast<uint16_t>((a >> 4) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | b >> 4)); break;
    case PipeFmt::kB5G5R5A1Unorm: abi::wr_le16(p, static_cast<uint16_t>((a >> 7) << 15 | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3)); break;
    default: abi::wr_le32(p, c); break;
    }
}

uint64_t tex_size(FbDev*, const pipe::Texture& t) {
    TexLayout o;
    return tex_layout(t, o) ? o.total + kTexSlack : 0;
}

// --- depth: a type 2 surface of 32-bit words Z24 << 8 | gate | tag | stencil (4 bits), the colour target's tile pitch ---

bool zs_layout(const VisfxDev* d, uint32_t w, uint32_t h, Layout& l) { return surface_layout(SurfType::kDepth, 4, pitch_w(d, w), h, l); }

uint64_t zs_size(FbDev* self, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t) {
    Layout l;
    return fmt == PipeFmt::kZ24UnormS8Uint && w <= kMaxTex && h <= kMaxTex && zs_layout(dev_of(self), w, h, l) ? l.size + kTexSlack : 0;
}

bool zs_surface(const VisfxDev* d, const pipe::Surface& s, Surface& z) {
    Layout l;
    if (!s.driver_zs || s.fmt != PipeFmt::kZ24UnormS8Uint || !zs_layout(d, s.width, s.height, l)) return false;
    const uint64_t off = tex_base(s.mem.vram);
    if (off + l.size > s.mem.vram + s.mem.size) return false;
    z.off = off, z.bmap = bmap(off, l), z.w = s.width, z.h = s.height, z.fmt = kFmtZ, z.size = l.size;
    return true;
}

// A new depth surface: gate and far plane over all of it before its first use (Mesa's visfx_rb_z_paint)
void zs_paint(VisfxDev* d, const Surface& z) {
    for (const uint64_t o : d->zs_painted)
        if (o == z.off) return;
    fill(d, z, 0, 0, z.w, z.h, kZFar | kZGate, ~0u);
    d->zs_painted.push(z.off);
}

bool zs_texture(const VisfxDev* d, const pipe::Texture& t, Surface& z) {
    pipe::Surface s;
    s.fmt = t.fmt, s.width = t.width, s.height = t.height, s.driver_zs = t.driver_zs, s.mem = t.mem;
    return zs_surface(d, s, z);
}

bool tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    VisfxDev* d = dev_of(self);
    if (d->dead || layer) return false;
    const uint8_t* src = static_cast<const uint8_t*>(data);
    gpu::Vec<uint8_t> words;
    if (!words.resize(size_t{w} * h * 4)) return false;
    if (t.driver_zs) {
        Surface z;
        if (level || !zs_texture(d, t, z) || x + w > z.w || y + h > z.h) return false;
        for (size_t i = 0; i < size_t{w} * h; ++i) {
            const uint32_t v = abi::rd_le32(src + 4 * i);
            abi::wr_le32(&words[4 * i], (v & 0xffffff) << 8 | kZGate | (v >> 24 & 15)); // Z24S8: depth low, stencil high
        }
        bool painted = false;
        for (const uint64_t o : d->zs_painted) painted |= o == z.off;
        if (!painted && (x || y || w != z.w || h != z.h)) zs_paint(d, z);
        else if (!painted) d->zs_painted.push(z.off);
        upload(d, z, x, y, w, h, words.data(), w * 4);
        return true;
    }
    TexLayout o;
    if (!tex_layout(t, o) || level >= o.levels) return false;
    const Surface s = level_surface(t, o, level);
    if (x + w > s.w || y + h > s.h) return false;
    const uint32_t n = pipe::fmt_info(t.fmt).bytes;
    end_3d(d);
    // kdsmTexelWritePrep for code 1: texels as the bytes R, G, B, A under byte lanes 0xc6c6c6c6
    const uint32_t clip[2] = {0, kClipTexel};
    put(d, kRop, 0), put(d, kPmask, ~0u), put(d, kPixOffset, 0), put(d, kOrigin3d, 0), put(d, kClipRec, 0), put(d, kOpMark, 0);
    put(d, kCmd, kCmdTexRgba), put(d, kByteLaneW, kLaneTexRgba), put(d, kDstBmap, s.bmap), put_n(d, kClipMin, clip, 2);
    uint32_t row[kTexBurst];
    for (uint32_t r = 0; r < h; ++r) {
        put(d, kHostWrite, xy(y + r, x)); // y << 16 | x
        for (uint32_t i = 0; i < w; i += kTexBurst) {
            const uint32_t k = w - i < kTexBurst ? w - i : kTexBurst;
            for (uint32_t j = 0; j < k; ++j) {
                const uint32_t c = to_argb(t.fmt, src + (size_t{r} * w + i + j) * n);
                row[j] = (c >> 16 & 255) << 24 | (c >> 8 & 255) << 16 | (c & 255) << 8 | c >> 24;
            }
            put_n(d, kHostData, row, k);
        }
    }
    put(d, kByteLaneW, kLaneDefault);
    ++d->uploads, d->up_bytes += uint64_t{w} * h * 4;
    return true;
}

bool tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    VisfxDev* d = dev_of(self);
    if (d->dead || layer) return false;
    gpu::Vec<uint8_t> words;
    if (!words.resize(size_t{w} * h * 4)) return false;
    uint8_t* dst = static_cast<uint8_t*>(data);
    if (t.driver_zs) {
        Surface z;
        if (level || !zs_texture(d, t, z) || x + w > z.w || y + h > z.h || !download(d, z, x, y, w, h, words.data(), w * 4)) return false;
        for (size_t i = 0; i < size_t{w} * h; ++i) {
            const uint32_t v = abi::rd_le32(&words[4 * i]);
            abi::wr_le32(dst + 4 * i, v >> 8 | (v & 15) << 24);
        }
        return true;
    }
    TexLayout o;
    if (!tex_layout(t, o) || level >= o.levels) return false;
    const Surface s = level_surface(t, o, level);
    if (x + w > s.w || y + h > s.h || !download(d, s, x, y, w, h, words.data(), w * 4)) return false;
    const uint32_t n = pipe::fmt_info(t.fmt).bytes;
    for (size_t i = 0; i < size_t{w} * h; ++i) from_argb(t.fmt, abi::rd_le32(&words[4 * i]), dst + i * n);
    return true;
}

// --- texture environments: the card's four modes, found by evaluating the client's ---

enum Mode : uint32_t { kModeReplace, kModeModulate, kModeBlend, kModeDecal, kModes };
constexpr uint32_t kEnvMask[kModes] = {0x33003300, 0x33303370, 0x33303370, 0x33003370};
constexpr uint32_t kEnvValue[kModes] = {0x01000100, 0x13101310, 0x13103210, 0x00003150};

struct EnvIn {
    float t[4], p[4], c[4];
};

float env_arg(const abi::PipeTexEnv& e, uint32_t i, uint32_t ch, const EnvIn& in) {
    const bool a = ch == 3;
    const uint32_t src = a ? e.src_a[i] : e.src_rgb[i], op = a ? e.operand_a[i] : e.operand_rgb[i];
    const float* s = src == static_cast<uint32_t>(PipeEnvSrc::kTexture) || src == static_cast<uint32_t>(PipeEnvSrc::kTexture0) ? in.t
                     : src == static_cast<uint32_t>(PipeEnvSrc::kConstant)                                                     ? in.c
                                                                                                                                : in.p;
    const float v = a || op >= 2 ? s[3] : s[ch];
    return op & 1 ? 1 - v : v;
}

float env_eval(const abi::PipeTexEnv& e, uint32_t ch, const EnvIn& in) {
    const auto rgb = static_cast<PipeEnvOp>(e.op_rgb);
    const auto op = ch == 3 && rgb != PipeEnvOp::kDot3Rgba ? static_cast<PipeEnvOp>(e.op_a) : rgb;
    const float a = env_arg(e, 0, ch, in), b = env_arg(e, 1, ch, in), c = env_arg(e, 2, ch, in);
    float r = 0;
    switch (op) {
    case PipeEnvOp::kReplace: r = a; break;
    case PipeEnvOp::kModulate: r = a * b; break;
    case PipeEnvOp::kAdd: r = a + b; break;
    case PipeEnvOp::kAddSigned: r = a + b - 0.5f; break;
    case PipeEnvOp::kInterpolate: r = a * c + b * (1 - c); break;
    case PipeEnvOp::kSubtract: r = a - b; break;
    case PipeEnvOp::kDot3Rgb:
    case PipeEnvOp::kDot3Rgba:
        for (uint32_t k = 0; k < 3; ++k) r += 4 * (env_arg(e, 0, k, in) - 0.5f) * (env_arg(e, 1, k, in) - 0.5f);
        return fm::clamp(r * static_cast<float>(1u << e.shift_rgb), 0.0f, 1.0f);
    default: return -1;
    }
    return fm::clamp(r * static_cast<float>(1u << (ch == 3 ? e.shift_a : e.shift_rgb)), 0.0f, 1.0f);
}

float mode_eval(uint32_t m, uint32_t ch, const EnvIn& in) {
    const float t = in.t[ch], p = in.p[ch], ta = in.t[3];
    switch (m) {
    case kModeReplace: return t;
    case kModeModulate: return p * t;
    case kModeBlend: return ch == 3 ? p * t : p * (1 - t) + in.c[ch] * t;
    default: return ch == 3 ? p : p * (1 - ta) + t * ta;
    }
}

// The card mode the environment equals for textures with or without alpha; kModes: none
uint32_t classify_env(const abi::PipeTexEnv& e, bool alpha) {
    static constexpr float kProbe[] = {0.0f, 1.0f, 0.25f, 0.8f, 0.5f, 0.1f, 0.65f, 0.95f, 0.33f, 0.71f, 0.05f, 0.42f, 0.9f};
    for (uint32_t m = 0; m < kModes; ++m) {
        bool same = true;
        for (uint32_t s = 0; s < 8 && same; ++s) {
            EnvIn in;
            for (uint32_t k = 0; k < 4; ++k)
                in.t[k] = kProbe[(s + k) % 13], in.p[k] = kProbe[(3 * s + 2 * k + 1) % 13], in.c[k] = kProbe[(5 * s + k + 4) % 13];
            if (!alpha) in.t[3] = 1;
            for (uint32_t ch = 0; ch < 4 && same; ++ch) same = fm::fabs(env_eval(e, ch, in) - mode_eval(m, ch, in)) < 1e-4f;
        }
        if (same) return m;
    }
    return kModes;
}

// --- fragment state ---

int blend_code(PipeBlendFactor f, bool src) {
    switch (f) {
    case PipeBlendFactor::kZero: return 0;
    case PipeBlendFactor::kOne: return 1;
    case PipeBlendFactor::kSrcColor: return src ? -1 : 2; // a colour factor of its own operand renders 0 (Mesa)
    case PipeBlendFactor::kOneMinusSrcColor: return src ? -1 : 3;
    case PipeBlendFactor::kSrcAlpha: return 4;
    case PipeBlendFactor::kOneMinusSrcAlpha: return 5;
    case PipeBlendFactor::kDstAlpha: return 6;
    case PipeBlendFactor::kOneMinusDstAlpha: return 7;
    case PipeBlendFactor::kDstColor: return src ? 8 : -1;
    case PipeBlendFactor::kOneMinusDstColor: return src ? 9 : -1;
    case PipeBlendFactor::kSrcAlphaSaturate: return src ? 10 : -1;
    default: return -1;
    }
}

uint32_t stencil_op(PipeStencilOp op, const FbDev* dev) {
    switch (op) {
    case PipeStencilOp::kZero: return 0;
    case PipeStencilOp::kReplace: return 2;
    case PipeStencilOp::kIncrSat: return 3;
    case PipeStencilOp::kDecrSat: return 4;
    case PipeStencilOp::kInvert: return 5;
    case PipeStencilOp::kIncrWrap: fixed::note(dev, "stencil operation"); return 3;
    case PipeStencilOp::kDecrWrap: fixed::note(dev, "stencil operation"); return 4;
    default: return 1;
    }
}

uint32_t wrap_code(PipeWrap w, const FbDev* dev) {
    switch (w) {
    case PipeWrap::kRepeat: return kWrapRepeat;
    case PipeWrap::kClampToBorder: return kWrapBorder;
    case PipeWrap::kClamp: return kWrapClamp;
    case PipeWrap::kClampToEdge: return kWrapEdge;
    case PipeWrap::kMirroredRepeat: fixed::note(dev, "mirrored repeat"); return kWrapRepeat;
    default: fixed::note(dev, "mirrored clamp"); return kWrapEdge;
    }
}

uint32_t min_code(const pipe::Sampler& s, bool mips) {
    const bool lin = tnl::min_filter(s) == abi::PipeFilter::kLinear; // a level of detail clamped to 0 always magnifies
    if (!mips || s.mip == abi::PipeMipFilter::kNone) return lin ? 1 : 0;
    return s.mip == abi::PipeMipFilter::kNearest ? (lin ? 3 : 2) : (lin ? 5 : 4);
}

// The card state of one draw
struct Draw {
    Surface color, z;
    bool depth = false, tex = false, persp = false;
    uint32_t h = 0;
    uint32_t blend = 0, depthw = 0, stencil = 0, alpha = 0, polymode = 0, rast = 0, rctl = 0, rena = 0, cmask = 0;
    uint32_t scissor[2] = {};
    uint32_t frag = kFragSrcDefault;
    pipe::Rect clip;
    // texture
    uint32_t tparam = 0, tenv_mode = 0, tlevels = 0, tbase_k = 0, tfirst = 0, tcolor = 0, tborder = 0;
    uint32_t tlevel_bmap[16] = {};
    float tscale[2] = {};
    bool fog_fold = false, sum = false;
    float fog_color[3] = {};
};

bool make_state(VisfxDev* d, const pipe::State& st, Draw& w) {
    const FbDev* dev = &d->base;
    const pipe::Fixed& f = *st.ff;
    // depth and stencil on the Z planes
    if (st.zs.valid() && (st.ds.depth_test || st.ds.depth_write || st.ds.stencil)) {
        if (zs_surface(d, st.zs, w.z) && w.z.w >= w.color.w && w.z.h >= w.color.h && (w.z.bmap >> 5 & 0xfff) == (w.color.bmap >> 5 & 0xfff))
            w.depth = true;
        else
            fixed::note(dev, "depth buffer of another layout");
    }
    const pipe::Blend& b = st.blend[0];
    uint32_t v = (w.depth && st.ds.depth_test ? kBlendDepth : 0) | (w.depth && st.ds.stencil ? kBlendStencil : 0);
    if (b.logic) {
        v |= kBlendEnable | (static_cast<uint32_t>(b.logic_op) & 15);
    } else if (!b.enable) {
        v |= static_cast<uint32_t>(abi::PipeLogicOp::kCopy) & 15;
    } else {
        if (b.eq_rgb != abi::PipeBlendEq::kAdd || b.eq_a != abi::PipeBlendEq::kAdd) fixed::note(dev, "blend equation");
        if (b.src_rgb != b.src_a || b.dst_rgb != b.dst_a) fixed::note(dev, "separate alpha blend factors");
        int s = blend_code(b.src_rgb, true), t = blend_code(b.dst_rgb, false);
        if (s < 0 || t < 0) fixed::note(dev, "blend factor");
        v |= kBlendEnable | kBlendModeBlend | static_cast<uint32_t>(s < 0 ? 1 : s) << 4 | static_cast<uint32_t>(t < 0 ? 0 : t);
    }
    w.blend = v;
    const uint32_t func = static_cast<uint32_t>(st.ds.depth_test ? st.ds.depth_func : PipeCompare::kAlways) & 7;
    const bool dwrite = w.depth && st.ds.depth_test && st.ds.depth_write, stencil = w.depth && st.ds.stencil;
    v = func << 28 | (dwrite ? kDepthWrite : 0) | (w.depth ? st.ds.front.writemask & 15u : 0);
    if (!stencil) {
        if (dwrite ? func != 2 : (func == 0 || func == 7)) v |= kDepthBit9;
        if (func != 5) v |= kDepthBit8;
    }
    w.depthw = v;
    if (stencil) {
        const pipe::Stencil& s = st.ds.front, &k = st.ds.back;
        if (s.func != k.func || s.fail != k.fail || s.zfail != k.zfail || s.zpass != k.zpass || s.ref != k.ref || s.mask != k.mask || s.writemask != k.writemask)
            fixed::note(dev, "two-sided stencil");
        w.stencil = stencil_op(s.fail, dev) << 28 | stencil_op(s.zfail, dev) << 24 | stencil_op(s.zpass, dev) << 20 |
                    (static_cast<uint32_t>(s.func) & 7) << 16 | (s.mask & 15u) << 8 | (s.ref < 15u ? s.ref : 15u); // GL clamps the reference to the planes
    } else {
        w.stencil = 1u << 28 | 1u << 24 | 1u << 20 | 7u << 16 | 15u << 8;
    }
    if (st.ds.bounds) fixed::note(dev, "depth bounds test");
    w.alpha = f.alpha_func != PipeCompare::kAlways
                  ? (static_cast<uint32_t>(f.alpha_func) & 7) << 16 | (static_cast<uint32_t>(fm::clamp(f.alpha_ref, 0.0f, 1.0f) * 65280.0f) & 0xffff)
                  : 7u << 16;
    w.cmask = fixed::plane_mask(PipeFmt::kB8G8R8A8Unorm, b.color_mask);
    w.polymode = kPolyBase | (b.enable || f.alpha_func != PipeCompare::kAlways ? kPolyDstRead : 0);
    w.rast = kRastBase;
    w.rctl = kRctlBase;
    w.rena = st.rs.flags & abi::kPipeRsPolyStipple ? kRenaPstipple : 0;
    if (f.alpha_func != PipeCompare::kAlways) w.rena |= kRenaAlpha;
    if (!fixed::clip_rect(st, w.color.w, w.color.h, w.clip)) return false;
    w.scissor[0] = xy(w.clip.x, w.clip.y), w.scissor[1] = xy(w.clip.x + w.clip.w, w.clip.y + w.clip.h);
    return true;
}

// Unit 0 as the card samples it; units beyond and what the card has not are reported and drawn the closest way
bool make_texture(VisfxDev* d, const pipe::State& st, Draw& w) {
    const FbDev* dev = &d->base;
    const pipe::Fixed& f = *st.ff;
    const uint32_t units = tnl::tex_units(st);
    if (units & ~1u) fixed::note(dev, "texture units beyond the first");
    if (!(units & 1)) return true;
    const pipe::TexBinding& tb = st.tex[1][0];
    TexLayout o;
    if (!tb.tex.driver_layout || !tex_layout(tb.tex, o)) {
        fixed::note(dev, "texture format or size");
        return true;
    }
    const pipe::Sampler& s = tb.samp;
    const bool alpha = tex_alpha(tb.tex.fmt);
    uint32_t mode = classify_env(f.unit[0].env, alpha);
    if (mode == kModes) fixed::note(dev, "texture environment"), mode = kModeModulate;
    if (s.lod_bias != 0.0f) fixed::note(dev, "LOD bias");
    if (s.compare != abi::kPipeNone) fixed::note(dev, "shadow comparison");
    for (uint32_t k = 0; k < 4; ++k)
        if (tb.tex.swizzle[k] != (k == 0 ? abi::kPipeSwzR : k == 1 ? abi::kPipeSwzG : k == 2 ? abi::kPipeSwzB : abi::kPipeSwzA)) {
            fixed::note(dev, "texture swizzle");
            break;
        }
    // the levels sent: base level to the clamps of the level of detail, whole levels only (Mesa's visfx_tex_levels)
    const bool mips = s.mip != abi::PipeMipFilter::kNone;
    const uint32_t base = tb.tex.base_level < o.levels ? tb.tex.base_level : o.levels - 1;
    uint32_t top = tb.tex.max_level < o.levels - 1 ? tb.tex.max_level : o.levels - 1, lo = base, hi = base;
    if (top < base) top = base;
    if (mips) {
        const float mn = fm::clamp(s.min_lod, 0.0f, 32.0f), mx = fm::clamp(s.max_lod, 0.0f, 32.0f);
        if ((mn != 0.0f && mn != fm::floor(mn)) || (mx < static_cast<float>(top - base) && mx != fm::floor(mx))) fixed::note(dev, "LOD clamp");
        lo = base + static_cast<uint32_t>(mn + 0.5f), hi = base + static_cast<uint32_t>(mx + 0.5f);
        if (hi > top) hi = top;
        if (lo > hi) lo = hi;
    }
    const uint32_t tw = tb.tex.width >> lo ? tb.tex.width >> lo : 1, th = tb.tex.height >> lo ? tb.tex.height >> lo : 1;
    const uint32_t lw = fixed::log2_floor(tw), lh = fixed::log2_floor(th), k0 = lw > lh ? lw : lh;
    w.tex = true, w.tfirst = lo, w.tlevels = hi - lo + 1, w.tbase_k = k0, w.tenv_mode = mode;
    for (uint32_t i = 0; i < w.tlevels; ++i) w.tlevel_bmap[i] = level_surface(tb.tex, o, lo + i).bmap;
    w.tparam = texp_target(1) | kTexpBit22 | texp_min(min_code(s, w.tlevels > 1 || mips)) | (s.mag == abi::PipeFilter::kLinear ? kTexpMagLinear : 0) |
               texp_fmt(1, 5) | texp_wrap(wrap_code(s.wrap[0], dev), wrap_code(s.wrap[1], dev), kWrapRepeat);
    w.frag = texf(2, lw, lh, 0) | (tnl::min_filter(s) == s.mag ? texf_log2max(k0) : 0) | (tw >= 1024 ? kTexfWide : 0);
    const float mx = static_cast<float>(1u << k0);
    w.tscale[0] = static_cast<float>(tw) / mx, w.tscale[1] = static_cast<float>(th) / mx;
    w.tcolor = fixed::pack_constant(f.unit[0].env.constant), w.tborder = fixed::pack_constant(s.border);
    if (!alpha) w.tborder |= 0xff000000u; // textures without alpha sample alpha 1, their border too
    w.polymode |= poly_tex_coords(2) | kPolyTexState | (tnl::min_filter(s) != s.mag ? kPolyTexMinMag : 0);
    w.rctl |= kRctlTex, w.rena |= kRenaTex;
    w.persp = true;
    return true;
}

// HP's one-time GL init (Mesa's visfx_hw_init_emit) in send order
void gl_init(VisfxDev* d, bool depth) {
    static constexpr uint32_t kRastParams3[3] = {0x08080608, 0x04040806, 0x00000406};
    const uint32_t zword = depth ? kZFar : 0x100, zero3[3] = {0, 0, 0};
    put(d, kByteLaneW, kLaneDefault), put(d, kByteLaneR, kLaneDefault), put(d, kInitCc1000, kInitCc1000Val), put(d, kInitD0013c, 0);
    put(d, kOpMark, 0), put(d, kClipRec, 0), put(d, kInitD01208, 0), put(d, kZmaxReg, zword), put(d, kInitE00408, kInitE00408Val);
    put(d, kEngineCtrl, 0), put(d, kFcMode, 0);
    for (uint32_t i = 1; i <= 4; ++i) put(d, kZbuf0 + 4 * i, 0);
    put(d, kZclear, zword), put(d, kInit8e5290, 0x20), put(d, kInit8e52e0, 0), put(d, kInit8e5070, 0);
    put_rep(d, kRastCullPre, zero3, 3), put(d, kRastCull, kRcullNotPolygon);
    for (uint32_t i = 0; i < 3; ++i) put(d, kRastParams + 4 * i, kRastParams3[i]);
    put(d, kGaPolymode, kPolyBase), put(d, kGaLightFog, kLfBase), put(d, kRastCullPre, 0), put(d, kGaRast, kRastBase), put(d, kGaEdgeFlag, 1);
    put(d, kInitCb4000, 0), put(d, kGaDepthRange, 0), put(d, kGaDepthRange + 4, fui(depth ? kZmax : 1.0f));
    put(d, kGaSnapNeg, 0xcbc00000), put(d, kGaSnapPos, 0x4bc00000), put(d, kGaSubpix, fui(16.0f)), put(d, kGaSubpixInv, fui(0.125f));
    put(d, kInitC80774, 0x00330401), put(d, kInitC80778, 1), put(d, kInitC80e7c, 0x34000000);
    for (uint32_t i = 0; i < 8; ++i) put(d, kInitOnes + 4 * i, fui(1.0f));
    const uint32_t tex[4] = {0, 0, 0, fui(1.0f)};
    put_n(d, kGaTex4, tex, 4);
}

void emit_state(VisfxDev* d, const pipe::State& st, const Draw& w) {
    put(d, kGlBlend, w.blend), put(d, kGlDepth, w.depthw), put(d, kGlStencil, w.stencil), put(d, kGlAlpha, w.alpha);
    put(d, kGaPolymode, w.polymode), put(d, kGaRast, w.rast), put(d, kRastCtrl, w.rctl), put(d, kRastCtrlLatch, 2);
    put(d, kGlRastEnable, w.rena), put(d, kGaEdgeFlag, 1);
    if (w.rena & kRenaPstipple) {
        // card row j is the window row from the bottom; pattern rows count from the top unless kPipeRsFragCoordLowerLeft
        const bool up = st.rs.flags & abi::kPipeRsFragCoordLowerLeft;
        uint32_t rows[32];
        for (uint32_t j = 0; j < 32; ++j) rows[j] = st.rs.poly_stipple[up ? j : (w.h - 1 - j) & 31];
        for (uint32_t k = 0; k < 4; ++k) put_n(d, gl_pstipple(k), rows + 8 * k, 8);
    }
    put(d, kScissorMin, w.scissor[0]), put(d, kScissorMax, w.scissor[1]);
    put(d, kTexCtrl, w.tex ? kTexcEnable : 0);
    // legoSetupHardwareAccess: the target as 2D destination, the origin at its bottom row
    const uint32_t origin = (w.h - 1) << 16;
    put(d, kCmd, kCmd3d), put(d, kSrcFmt, cmd_fmt(w.color.fmt)), put(d, kReg9211e8, 0);
    put(d, kDstBmap, w.color.bmap & ~3u), put(d, kDstDesc, w.color.bmap);
    put(d, kFragSrc, w.frag), put(d, kPixOffset, origin), put(d, kOrigin3d, origin);
    put(d, kZmaxReg, w.depth ? kZFar : 0x100);
    if (!w.depth) {
        put(d, kZclear, 0x100);
    } else {
        const uint32_t z[5] = {0, 0, 0, 0, 0};
        put_n(d, kZbuf0, z, 5), put(d, kReg9211e8, 0), put(d, kClipBmap, w.z.bmap);
        put(d, kZclear, kZFar | kZGate), put(d, kFg, kZFar | kZGate), put(d, kFcMode, kFcTags);
        d->zbind_moved = true;
    }
    // window coordinates: x - 0.5, -y + 0.5, z scaled, so that pixel centres fall on whole numbers
    const float zmax = w.depth ? kZmax : 1.0f, hh = static_cast<float>(w.h), ww = static_cast<float>(w.color.w);
    const float m[16] = {1, 0, 0, 0, 0, -1, 0, 0, 0, 0, zmax, 0, -0.5f, 0.5f, 0, 1};
    const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float box[4] = {-0.5f, ww - 0.5f, 0.5f - hh, 0.5f};
    uint32_t words[16];
    const uint32_t open[2] = {0, kClipOpen};
    put_n(d, kClipMin, open, 2);
    for (uint32_t i = 0; i < 16; ++i) words[i] = fui(m[i]);
    put_n(d, kGaMatrixA, words, 16);
    for (uint32_t i = 0; i < 16; ++i) words[i] = fui(ident[i]);
    put_n(d, kGaMatrixB, words, 16);
    const uint32_t zr[2] = {0, fui(zmax)};
    put_n(d, kGaDepthRange, zr, 2);
    for (uint32_t i = 0; i < 4; ++i) words[i] = fui(box[i]);
    put_n(d, kGaViewport, words, 4);
    put(d, kGaLightFog, kLfBase), put(d, kGlCmask, w.cmask);
    if (!w.tex) return;
    for (uint32_t i = 0; i < 16; ++i) words[i] = fui(ident[i]);
    put_n(d, kGaTexMatrix, words, 16);
    put(d, kTexParam, w.tparam);
    d->tex_env = (d->tex_env & ~kEnvMask[w.tenv_mode]) | kEnvValue[w.tenv_mode];
    put(d, kTexEnv, d->tex_env), put(d, kTexEnvColor, w.tcolor), put(d, kTexBorder, w.tborder);
    put(d, kGaTexScale, fui(w.tscale[0])), put(d, kGaTexScale + 4, fui(w.tscale[1])), put(d, kGaTexScale + 8, 0);
    for (uint32_t k = 0; k < 3; ++k) put(d, kGaTexOffset + 4 * k, 0);
    put(d, kTexFrag, w.frag), put(d, kTexLevels, (w.tlevels - 1) << 24);
    for (uint32_t i = 0; i < w.tlevels; ++i) put(d, tex_level(w.tbase_k - i), w.tlevel_bmap[i]);
    put(d, kTexCommit0, 0), put(d, kTexCommit1, 1); // the closing pair of every texture update (Mesa)
}

// legoHandleInterlocks before each primitive
void prim_begin(VisfxDev* d, const Draw& w) {
    static constexpr uint32_t kZero3[3] = {0, 0, 0};
    put(d, kRastCtrl, w.rctl), put(d, kRastCtrlLatch, 2), put(d, kGaPolymode, w.polymode);
    put_rep(d, kRastCullPre, kZero3, 3), put(d, kRastCull, kRcullNotPolygon);
    put(d, kGaPrim, kPrimTriangles);
}

uint32_t fold_fog(uint32_t argb, uint32_t f8, const float* fc) {
    const float f = static_cast<float>(f8) / 255.0f;
    uint32_t r = argb & 0xff000000u;
    for (uint32_t k = 0; k < 3; ++k) {
        const float c = static_cast<float>(argb >> (16 - 8 * k) & 255) / 255.0f;
        r |= fixed::unorm8(c * f + fc[k] * (1 - f)) << (16 - 8 * k);
    }
    return r;
}

void emit_vertex(VisfxDev* d, const Draw& w, const tnl::Batch& b, uint32_t i) {
    const tnl::Vertex& v = b.vertex(i);
    uint32_t argb = w.sum ? tnl::color_with_spec(v) : v.argb;
    if (w.fog_fold) argb = fold_fog(argb, v.spec >> 24, w.fog_color);
    const float yg = static_cast<float>(w.h) - v.y;
    if (w.tex) {
        const float* t = b.tex(i, 0);
        const uint32_t tw[4] = {fui(t[0]), fui(t[1]), fui(t[2]), fui(t[3])};
        put_n(d, kGaTex4, tw, 4);
    }
    const uint32_t c[4] = {fui(static_cast<float>(argb >> 16 & 255) / 255.0f), fui(static_cast<float>(argb >> 8 & 255) / 255.0f),
                           fui(static_cast<float>(argb & 255) / 255.0f), fui(static_cast<float>(argb >> 24) / 255.0f)};
    put_n(d, kGaRgba, c, 4);
    if (w.persp) {
        const float q = v.rhw > 0.0f ? 1.0f / v.rhw : 1.0f;
        const uint32_t p[4] = {fui(v.x * q), fui(yg * q), fui(v.z * q), fui(q)};
        put_n(d, kGaPos4, p, 4);
    } else {
        const uint32_t p[3] = {fui(v.x), fui(yg), fui(v.z)};
        put_n(d, kGaPos3, p, 3);
    }
}

// Bits of what the per vertex sum and fog fold make of a triangle that GL's per fragment ones would not
enum : uint32_t { kInexactSum = 1, kInexactFog = 2 };
uint32_t tri_inexact(const Draw& w, const tnl::Batch& b, uint32_t t) {
    const tnl::Vertex* v[3] = {&b.vertex(t), &b.vertex(t + 1), &b.vertex(t + 2)};
    const bool sum = w.sum && !w.tex; // with textures the sum is noted as such
    uint32_t r = 0, c[3];
    for (uint32_t i = 0; i < 3; ++i) c[i] = w.sum ? tnl::color_with_spec(*v[i]) : v[i]->argb;
    for (uint32_t k = 0; k < 24 && sum; k += 8) { // clamped at some vertices, below 1 at others
        bool over = false, under = false;
        for (uint32_t i = 0; i < 3; ++i) {
            const uint32_t s = (v[i]->argb >> k & 255u) + (v[i]->spec >> k & 255u);
            over |= s > 255, under |= s < 255;
        }
        if (over && under) r |= kInexactSum;
    }
    const bool smooth = ((c[0] ^ c[1]) | (c[0] ^ c[2])) & 0xffffffu, varying = ((v[0]->spec ^ v[1]->spec) | (v[0]->spec ^ v[2]->spec)) >> 24;
    if (w.fog_fold && smooth && varying) r |= kInexactFog;
    return r;
}

bool target_mirror(VisfxDev* d, const pipe::Surface& c, Mirror*& m) {
    if (c.fmt != PipeFmt::kB8G8R8A8Unorm || !c.pitch || c.tiling || c.samples > 1 || c.width > kMaxTex || c.height > kMaxTex)
        return pipe_decline(d->base, "colour target");
    m = mirror_get(d, c.mem.vram, c.pitch, c.width, c.height);
    if (!m || !mirror_card(d, *m)) return pipe_decline(d->base, "no card memory for the target");
    return true;
}

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    VisfxDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "device lost");
    if (!st.ncolor || !st.color[0].valid() || !st.ff) return pipe_decline(*self, "no colour target");
    if (st.ncolor > 1) fixed::note(self, "several colour targets");
    Mirror* m = nullptr;
    if (!target_mirror(d, st.color[0], m)) return false;
    Draw w;
    w.color = m->card, w.color.w = m->w, w.h = m->h;
    if (!make_state(d, st, w)) return true;
    if (!w.depth && (m->w > d->statics[kStaticClip].w || m->h > d->statics[kStaticClip].h))
        return pipe_decline(*self, "target beyond the clip planes"); // without Z the static clip planes gate the pixels
    if (!make_texture(d, st, w)) return false;
    const pipe::Fixed& f = *st.ff;
    w.sum = pipe::color_sum(f);
    if (w.sum && w.tex) fixed::note(self, "secondary colour with textures");
    if (f.fog != abi::PipeFog::kOff) {
        if (w.tex) fixed::note(self, "fog with textures");
        else w.fog_fold = true, w.fog_color[0] = f.fog_color[0], w.fog_color[1] = f.fog_color[1], w.fog_color[2] = f.fog_color[2];
    }
    if (!b.verts) return true;
    if (!mirror_prepare(d, *m, w.clip.y, w.clip.y + w.clip.h)) return pipe_decline(*self, "target upload");
    if (w.depth) zs_paint(d, w.z);
    if (!d->gl_ready) gl_init(d, w.depth), d->gl_ready = true;
    emit_state(d, st, w);
    d->in_3d = true, d->tex_used |= w.tex;
    uint32_t inexact = 0;
    for (uint32_t t = 0; t + 3 <= b.verts; t += 3) {
        if (!(t / 3 % kTrisPerPrim)) {
            if (t) put(d, kGaEnd, kGaEndWord), commit(d);
            prim_begin(d, w);
        }
        if (w.sum || w.fog_fold) inexact |= tri_inexact(w, b, t);
        for (uint32_t k = 0; k < 3; ++k) emit_vertex(d, w, b, t + k);
        ++d->triangles;
    }
    put(d, kGaEnd, kGaEndWord);
    commit(d);
    if (inexact & kInexactSum) fixed::note(self, "secondary colour above 1 (added per vertex)");
    if (inexact & kInexactFog) fixed::note(self, "fog of smooth colours (folded per vertex)");
    ++d->draws;
    m = mirror_find(d, st.color[0].mem.vram, st.color[0].pitch);
    if (m) mirror_drawn(d, *m, w.clip.x, w.clip.y, w.clip.x + w.clip.w, w.clip.y + w.clip.h);
    return !d->dead;
}

bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    VisfxDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "device lost");
    const bool all = c.mask & abi::kPipeClearNoMasks;
    if ((c.mask & abi::kPipeClearColor) && st.ncolor) {
        for (uint32_t i = 0; i < st.ncolor; ++i) {
            const pipe::Surface& s = st.color[i];
            if (!s.valid()) continue;
            Mirror* m = nullptr;
            if (!target_mirror(d, s, m)) return false;
            pipe::Rect r;
            const uint32_t mask = all ? 15u : st.blend[i].color_mask;
            if (!fixed::clip_rect(st, m->w, m->h, r) || !(mask & 15)) continue;
            if (!mirror_prepare(d, *m, r.y, r.y + r.h)) return pipe_decline(*self, "target upload");
            fill(d, m->card, r.x, r.y, r.w, r.h, fixed::pack_constant(c.color), fixed::plane_mask(PipeFmt::kB8G8R8A8Unorm, mask));
            m = mirror_find(d, s.mem.vram, s.pitch);
            if (m) mirror_drawn(d, *m, r.x, r.y, r.x + r.w, r.y + r.h);
        }
    }
    if ((c.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) && st.zs.valid()) {
        Surface z;
        if (!zs_surface(d, st.zs, z)) return pipe_decline(*self, "depth layout");
        pipe::Rect r;
        if (fixed::clip_rect(st, z.w, z.h, r)) {
            const bool depth = (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write);
            const uint32_t smask = c.mask & abi::kPipeClearStencil ? (all ? 15u : st.ds.front.writemask & 15u) : 0u;
            const uint32_t word = static_cast<uint32_t>(fm::clamp(c.depth, 0.0f, 1.0f) * 16777215.0f + 0.5f) << 8 | kZGate | (c.stencil & 15u);
            const bool whole = !r.x && !r.y && r.w == z.w && r.h == z.h;
            bool painted = false;
            for (const uint64_t o : d->zs_painted) painted |= o == z.off;
            if (!painted && depth && smask == 15 && whole) d->zs_painted.push(z.off), painted = true;
            if (!painted) zs_paint(d, z);
            if (depth || smask) fill(d, z, r.x, r.y, r.w, r.h, word, (depth ? kZFar | kZGate | kZTagMask : 0u) | smask);
        }
    }
    commit(d);
    return !d->dead;
}

// Copies of one format at one size by the engine; scaled, mirrored and converting blits are declined
bool pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mx, bool my) {
    VisfxDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "device lost");
    if (mx || my || dr.w != sr.w || dr.h != sr.h || ds.fmt != ss.fmt) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    Mirror* s = nullptr;
    if (!target_mirror(d, ss, s) || !mirror_prepare(d, *s, sr.y, sr.y + sr.h)) return false;
    const Surface from = s->card;
    Mirror* m = nullptr;
    if (!target_mirror(d, ds, m) || !mirror_prepare(d, *m, dr.y, dr.y + dr.h)) return false;
    copy(d, m->card, dr.x, dr.y, from, sr.x, sr.y, sr.w, sr.h);
    mirror_drawn(d, *m, dr.x, dr.y, dr.x + dr.w, dr.y + dr.h);
    commit(d);
    return !d->dead;
}

void pipe_caps(FbDev*, abi::PipeCaps& c) {
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = kMaxTex, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kInterpolate);
    c.blend_src = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcAlpha) | bit(PipeBlendFactor::kOneMinusSrcAlpha) |
                  bit(PipeBlendFactor::kDstAlpha) | bit(PipeBlendFactor::kOneMinusDstAlpha) | bit(PipeBlendFactor::kDstColor) |
                  bit(PipeBlendFactor::kOneMinusDstColor) | bit(PipeBlendFactor::kSrcAlphaSaturate);
    c.blend_dst = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcAlpha) | bit(PipeBlendFactor::kOneMinusSrcAlpha) |
                  bit(PipeBlendFactor::kDstAlpha) | bit(PipeBlendFactor::kOneMinusDstAlpha) | bit(PipeBlendFactor::kSrcColor) |
                  bit(PipeBlendFactor::kOneMinusSrcColor);
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd);
    c.stencil_bits = 4; // planes 3..0 of the Z words
    c.stencil_ops = bit(PipeStencilOp::kKeep) | bit(PipeStencilOp::kZero) | bit(PipeStencilOp::kReplace) | bit(PipeStencilOp::kIncrSat) |
                    bit(PipeStencilOp::kDecrSat) | bit(PipeStencilOp::kInvert);
    c.tex_wraps = bit(PipeWrap::kRepeat) | bit(PipeWrap::kClampToEdge) | bit(PipeWrap::kClampToBorder) | bit(PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedPolyStipple | abi::kPipeFixedColorMask;
}

uint32_t pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (tex_format(f)) c |= abi::kFmtCapFilter;
    if (f == PipeFmt::kB8G8R8A8Unorm) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    if (f == PipeFmt::kZ24UnormS8Uint) c |= abi::kFmtCapRender;
    return c;
}

} // namespace

// After 3D, before 2D: X's fragment path and 2D aliases back, the static clip planes bound again, tag compare off
void end_3d(VisfxDev* d) {
    if (!d->in_3d) return;
    put(d, kFragSrc, 0), put(d, kTexCtrl2d, 0), put(d, kRastEnable2d, 1);
    if (d->tex_used) {
        put(d, kTexCtrl, 0), put(d, kGlRastEnable, 0), put(d, kRastCtrl, kRctlBase), put(d, kRastCtrlLatch, 2);
    }
    if (d->zbind_moved) put(d, kReg9211e8, 0), put(d, kClipBmap, d->statics[kStaticClip].bmap), put(d, kFcMode, 0);
    put(d, kOrigin3d, 0), put(d, kPixOffset, 0);
    d->in_3d = d->tex_used = d->zbind_moved = false;
}

void init_pipe(FbDev& b) {
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps;
    b.pipe_tex_size = tex_size, b.pipe_tex_write = tex_write, b.pipe_tex_read = tex_read, b.pipe_zs_size = zs_size;
    b.pipe_clear = pipe_clear, b.pipe_blit = pipe_blit, b.draw_tris = draw_tris;
}

} // namespace fb::visfx
