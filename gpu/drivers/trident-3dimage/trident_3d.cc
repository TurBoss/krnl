// Trident 3DImage 9750 / 9850: fixed-function triangles of the shared T&L layer, textures, clears and copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The render state of the mesa-remeber DRM encoder (trident_encode.c) and the policy of its Mesa driver: one texture of
// the target's pixel format, no vertex alpha next to a texture, a constant alpha per triangle for untextured blending,
// texture alpha at 16 bpp as a colour key.

#include "drivers/trident-3dimage/trident.h"

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"
#include "drivers/trident-3dimage/trident_setup.h"

namespace fb::trident {

namespace fm = gpu::fmath;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeFilter;
using abi::PipeTexTarget;
using abi::PipeWrap;
using fixed::note;

namespace {

constexpr uint32_t bit(auto e) { return 1u << static_cast<uint32_t>(e); }
constexpr uint32_t kMaxTarget = kMaxCoord + 1;

// --- texture layout: tight rows (the engine has no texture pitch), levels 8 byte aligned ---

struct Layout {
    uint32_t cpp = 0, w = 0, h = 0, levels = 0;
    uint32_t off[kMaxLevels + 1] = {};
    bool init(uint32_t bytes, uint32_t width, uint32_t height, uint32_t n) {
        cpp = bytes, w = width, h = height, levels = n;
        if (!w || !h || !n || n > kMaxLevels) return false;
        for (uint32_t l = 0; l < n; ++l) off[l + 1] = off[l] + fixed::align_to(pitch(l) * lh(l), 8);
        return true;
    }
    uint32_t lw(uint32_t l) const { return w >> l ? w >> l : 1u; }
    uint32_t lh(uint32_t l) const { return h >> l ? h >> l : 1u; }
    uint32_t pitch(uint32_t l) const { return lw(l) * cpp; }
};

bool tex_format(PipeFmt f) {
    return f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kB5G6R5Unorm || f == PipeFmt::kB4G4R4A4Unorm || f == PipeFmt::kB5G5R5A1Unorm;
}
bool target_format(PipeFmt f, uint32_t& cpp) {
    if (f == PipeFmt::kB8G8R8A8Unorm) return cpp = 4, true;
    if (f == PipeFmt::kB5G6R5Unorm) return cpp = 2, true;
    return false;
}
PipeFmt target_of(uint32_t cpp) { return cpp == 4 ? PipeFmt::kB8G8R8A8Unorm : PipeFmt::kB5G6R5Unorm; }

uint32_t ch(uint32_t v, uint32_t at, uint32_t bits) {
    const uint32_t c = v >> at & ((1u << bits) - 1u);
    return bits == 1 ? c * 255u : bits == 4 ? c * 17u : (c << (8 - bits)) | (c >> (2 * bits - 8));
}
uint32_t texel_argb(PipeFmt f, uint32_t v) {
    switch (f) {
    case PipeFmt::kB5G6R5Unorm: return 0xff000000u | ch(v, 11, 5) << 16 | ch(v, 5, 6) << 8 | ch(v, 0, 5);
    case PipeFmt::kB4G4R4A4Unorm: return ch(v, 12, 4) << 24 | ch(v, 8, 4) << 16 | ch(v, 4, 4) << 8 | ch(v, 0, 4);
    case PipeFmt::kB5G5R5A1Unorm: return ch(v, 15, 1) << 24 | ch(v, 10, 5) << 16 | ch(v, 5, 5) << 8 | ch(v, 0, 5);
    default: return v;
    }
}
uint32_t round_to(uint32_t c, uint32_t bits) { return (c * ((1u << bits) - 1u) + 127u) / 255u; }
uint32_t argb_565(uint32_t c) { return round_to(c >> 16 & 255, 5) << 11 | round_to(c >> 8 & 255, 6) << 5 | round_to(c & 255, 5); }

uint32_t field(float v, uint32_t max) { return static_cast<uint32_t>(fm::iround(fm::clamp(v, 0.0f, 1.0f) * static_cast<float>(max))); }
uint32_t pack_pixel(PipeFmt fmt, const float* c) {
    if (fmt == PipeFmt::kB5G6R5Unorm) return field(c[0], 31) << 11 | field(c[1], 63) << 5 | field(c[2], 31);
    return fixed::pack_constant(c);
}

// Origin and pitch of a linear surface or a level of a texture in the driver's layout
bool surface_at(const pipe::Surface& s, uint32_t& off, uint32_t& pitch) {
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
    if (s.tiling || s.driver_zs || s.samples > 1 || s.layer || s.mem.vram > UINT32_MAX || !cpp) return false;
    if (s.pitch) {
        off = static_cast<uint32_t>(s.mem.vram), pitch = s.pitch;
    } else {
        Layout l;
        if (!l.init(cpp, s.tex_width, s.tex_height, s.levels ? s.levels : 1) || s.level >= l.levels) return false;
        off = static_cast<uint32_t>(s.mem.vram) + l.off[s.level], pitch = l.pitch(s.level);
    }
    return s.width && s.height && s.width <= kMaxTarget && s.height <= kMaxTarget && pitch >= s.width * cpp;
}

// 2D and 3D take pitches of whole 8 pixels and 8 byte aligned bases
bool engine_surface(const pipe::Surface& s, uint32_t& off, uint32_t& pitch) {
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
    return surface_at(s, off, pitch) && (cpp == 2 || cpp == 4) && !(pitch % (8 * cpp)) && pitch / cpp <= kMaxPitchPx && !(off & 7u);
}

// --- texture copies ---

uint8_t vram_rd8(const TrDev* d, uint64_t at) { return reinterpret_cast<const volatile uint8_t*>(d->base.pixels)[at]; }
void vram_wr8(TrDev* d, uint64_t at, uint8_t v) { reinterpret_cast<volatile uint8_t*>(d->base.pixels)[at] = v; }
uint32_t vram_rd(const TrDev* d, uint64_t at, uint32_t n) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v |= uint32_t{vram_rd8(d, at + i)} << 8 * i;
    return v;
}
void vram_wr(TrDev* d, uint64_t at, uint32_t v, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) vram_wr8(d, at + i, static_cast<uint8_t>(v >> 8 * i));
}

uint32_t swizzle_bits(const pipe::Texture& t) { return t.swizzle[0] | t.swizzle[1] << 4 | t.swizzle[2] << 8 | t.swizzle[3] << 12; }
constexpr uint32_t kIdentity = abi::kPipeSwzR | abi::kPipeSwzG << 4 | abi::kPipeSwzB << 8 | abi::kPipeSwzA << 12;

uint32_t apply_swizzle(uint32_t argb, uint32_t swz) {
    if (swz == kIdentity) return argb;
    const uint32_t c[4] = {argb >> 16 & 255, argb >> 8 & 255, argb & 255, argb >> 24};
    uint32_t o[4];
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t s = swz >> 4 * i & 15;
        o[i] = s < 4 ? c[s] : s == abi::kPipeSwz1 ? 255u : 0u;
    }
    return o[3] << 24 | o[0] << 16 | o[1] << 8 | o[2];
}

bool alpha_test(PipeCompare f, uint32_t a, uint32_t ref) {
    switch (f) {
    case PipeCompare::kNever: return false;
    case PipeCompare::kLess: return a < ref;
    case PipeCompare::kEqual: return a == ref;
    case PipeCompare::kLessEqual: return a <= ref;
    case PipeCompare::kGreater: return a > ref;
    case PipeCompare::kNotEqual: return a != ref;
    case PipeCompare::kGreaterEqual: return a >= ref;
    default: return true;
    }
}

struct TexReq {
    const pipe::Texture* t;
    uint32_t base, levels; // of the texture
    uint32_t cpp;          // of the target
    uint32_t cut;          // (alpha function + 1) << 8 | reference, 0: no key
    uint32_t shift;        // enlargement by replication
};

// Alpha of a texture over the levels: bit 0 some below 255, bit 1 some between 0 and 255
uint32_t alpha_kinds(const TrDev* d, const pipe::Texture& t, uint32_t base, uint32_t levels) {
    if (t.fmt == PipeFmt::kB5G6R5Unorm && swizzle_bits(t) == kIdentity) return 0;
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes, swz = swizzle_bits(t);
    Layout l;
    if (!l.init(cpp, t.width, t.height, t.levels)) return 0;
    uint32_t r = 0;
    for (uint32_t lv = base; lv < base + levels; ++lv)
        for (uint32_t i = 0, n = l.lw(lv) * l.lh(lv); i < n && r != 3; ++i) {
            const uint32_t a = apply_swizzle(texel_argb(t.fmt, vram_rd(d, t.mem.vram + l.off[lv] + i * cpp, cpp)), swz) >> 24;
            r |= (a < 255 ? 1u : 0u) | (a && a < 255 ? 2u : 0u);
        }
    return r;
}

// Sides below 16 texels are enlarged; nearest texels up to 4 times as well, for finer 12.4 coordinates, as long as
// the levels stay within 256 texels and the LOD exponent clamp of 7
uint32_t enlarge_shift(uint32_t w, uint32_t h, uint32_t levels, bool sharp) {
    const uint32_t big = fixed::log2_floor(w > h ? w : h), small = big < kMinTexLog2 ? kMinTexLog2 - big : 0;
    uint32_t fine = sharp ? 2 : 0;
    fine = fine < kMaxTexLog2 - big ? fine : kMaxTexLog2 - big;
    if (levels > 1) fine = levels >= 8 ? 0 : fine < 8 - levels ? fine : 8 - levels;
    return small > fine ? small : fine;
}

// Fills a copy: the levels in the target's format, enlarged by replication, texels the cut rejects as the key
bool fill_copy(TrDev* d, TexCopy& c, const pipe::Texture& t, uint32_t base) {
    wait_idle(d);
    const uint32_t scpp = pipe::fmt_info(t.fmt).bytes;
    Layout sl, dl;
    if (!sl.init(scpp, t.width, t.height, t.levels) || !dl.init(c.cpp, c.w << c.shift, c.h << c.shift, c.levels)) return false;
    auto src_texel = [&](uint32_t lv, uint32_t x, uint32_t y) {
        return apply_swizzle(texel_argb(t.fmt, vram_rd(d, t.mem.vram + sl.off[lv] + (y * sl.lw(lv) + x) * scpp, scpp)), c.swizzle);
    };
    auto kept = [&](uint32_t argb) { return !c.cut || alpha_test(static_cast<PipeCompare>((c.cut >> 8) - 1), argb >> 24, c.cut & 255); };
    // the key: a 565 value no kept texel has
    c.keyed = false;
    if (c.cut) {
        gpu::Vec<uint32_t> used;
        if (!used.resize(2048)) return false;
        for (uint32_t i = 0; i < 2048; ++i) used[i] = 0;
        for (uint32_t j = 0; j < c.levels; ++j) {
            const uint32_t lv = base + (j > c.shift ? j - c.shift : 0);
            for (uint32_t y = 0; y < sl.lh(lv); ++y)
                for (uint32_t x = 0; x < sl.lw(lv); ++x) {
                    const uint32_t a = src_texel(lv, x, y);
                    if (kept(a)) used[argb_565(a) >> 5] |= 1u << (argb_565(a) & 31);
                    else c.keyed = true;
                }
        }
        c.key = 0;
        while (c.key < 0xffff && (used[c.key >> 5] >> (c.key & 31) & 1)) ++c.key;
    }
    for (uint32_t j = 0; j < c.levels; ++j) {
        const uint32_t lv = base + (j > c.shift ? j - c.shift : 0), up = j < c.shift ? c.shift - j : 0;
        for (uint32_t y = 0; y < dl.lh(j); ++y)
            for (uint32_t x = 0; x < dl.lw(j); ++x) {
                const uint32_t a = src_texel(lv, (x >> up) % sl.lw(lv), (y >> up) % sl.lh(lv));
                const uint32_t v = c.keyed && !kept(a) ? c.key : c.cpp == 2 ? argb_565(a) : a;
                vram_wr(d, c.off + dl.off[j] + (y * dl.lw(j) + x) * c.cpp, v, c.cpp);
            }
    }
    c.stale = false;
    return true;
}

TexCopy* get_copy(TrDev* d, const TexReq& r) {
    const pipe::Texture& t = *r.t;
    const uint32_t w = t.width >> r.base ? t.width >> r.base : 1u, h = t.height >> r.base ? t.height >> r.base : 1u;
    const uint32_t shift = r.shift, levels = r.levels + (r.levels > 1 ? shift : 0), swz = swizzle_bits(t);
    const uint64_t src = t.mem.vram;
    for (TexCopy& c : d->copies_)
        if (c.src == src && c.fmt == t.fmt && c.w == w && c.h == h && c.levels == levels && c.shift == shift && c.swizzle == swz && c.cpp == r.cpp && c.cut == r.cut) {
            if (c.stale && !fill_copy(d, c, t, r.base)) return nullptr;
            return &c;
        }
    Layout dl;
    if (!dl.init(r.cpp, w << shift, h << shift, levels) || !d->base.vram_take) return nullptr;
    TexCopy c;
    c.src = src, c.src_bytes = t.mem.size, c.fmt = t.fmt, c.w = w, c.h = h, c.levels = levels, c.swizzle = swz, c.cpp = r.cpp, c.shift = shift, c.cut = r.cut;
    c.bytes = dl.off[levels];
    if (!d->base.vram_take(&d->base, c.bytes, 8, c.off)) {
        drop_copies(d, 0, ~0ull, true); // the copies of earlier draws make room
        if (!d->base.vram_take(&d->base, c.bytes, 8, c.off)) return nullptr;
    }
    if (!d->copies_.push(c)) {
        d->base.vram_give(&d->base, c.off, c.bytes);
        return nullptr;
    }
    TexCopy& n = d->copies_[d->copies_.size() - 1];
    if (!fill_copy(d, n, t, r.base)) return nullptr;
    return &n;
}

// --- render state ---

uint32_t blend_code(PipeBlendFactor f, bool dst_alpha, bool src_alpha_one) {
    switch (f) {
    case PipeBlendFactor::kZero: return 0;
    case PipeBlendFactor::kOne: return 1;
    case PipeBlendFactor::kSrcColor: return 2;
    case PipeBlendFactor::kOneMinusSrcColor: return 3;
    case PipeBlendFactor::kSrcAlpha: return src_alpha_one ? 1 : 4;
    case PipeBlendFactor::kOneMinusSrcAlpha: return src_alpha_one ? 0 : 5;
    case PipeBlendFactor::kDstAlpha: return dst_alpha ? 6 : 1; // no destination alpha: 1
    case PipeBlendFactor::kOneMinusDstAlpha: return dst_alpha ? 7 : 0;
    case PipeBlendFactor::kDstColor: return 8;
    case PipeBlendFactor::kOneMinusDstColor: return 9;
    case PipeBlendFactor::kSrcAlphaSaturate: return dst_alpha ? (src_alpha_one ? 7 : 10) : 0;
    default: return 1;
    }
}
constexpr uint32_t kBlendFactors = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcColor) |
                                   bit(PipeBlendFactor::kOneMinusSrcColor) | bit(PipeBlendFactor::kSrcAlpha) | bit(PipeBlendFactor::kOneMinusSrcAlpha) |
                                   bit(PipeBlendFactor::kDstAlpha) | bit(PipeBlendFactor::kOneMinusDstAlpha) | bit(PipeBlendFactor::kDstColor) |
                                   bit(PipeBlendFactor::kOneMinusDstColor);
constexpr uint32_t kSrcFactors = kBlendFactors | bit(PipeBlendFactor::kSrcAlphaSaturate), kDstFactors = kBlendFactors;
bool reads_alpha(PipeBlendFactor f) {
    return f == PipeBlendFactor::kSrcAlpha || f == PipeBlendFactor::kOneMinusSrcAlpha || f == PipeBlendFactor::kSrcAlphaSaturate;
}
// Whether blending changes what is written; the alpha terms only on a target with alpha
bool blends(const pipe::Blend& b, bool alpha) {
    const bool rgb = b.src_rgb != PipeBlendFactor::kOne || b.dst_rgb != PipeBlendFactor::kZero || b.eq_rgb != abi::PipeBlendEq::kAdd;
    const bool a = b.src_a != PipeBlendFactor::kOne || b.dst_a != PipeBlendFactor::kZero || b.eq_a != abi::PipeBlendEq::kAdd;
    return b.enable && !b.logic && (rgb || (alpha && a));
}

bool is_primary(uint32_t s) { return s == static_cast<uint32_t>(PipeEnvSrc::kPrimary) || s == static_cast<uint32_t>(PipeEnvSrc::kPrevious); }
bool is_texture(uint32_t s) { return s == static_cast<uint32_t>(PipeEnvSrc::kTexture) || s == static_cast<uint32_t>(PipeEnvSrc::kTexture0); }
constexpr uint32_t kOpColor = static_cast<uint32_t>(PipeEnvOperand::kColor), kOpAlpha = static_cast<uint32_t>(PipeEnvOperand::kAlpha);

enum class Env { kNone, kReplace, kModulate, kOther };
Env env_kind(const abi::PipeTexEnv& e) {
    const auto rgb = static_cast<PipeEnvOp>(e.op_rgb), a = static_cast<PipeEnvOp>(e.op_a);
    if (e.shift_rgb || e.shift_a) return Env::kOther;
    auto modulate = [](const uint32_t* src, const uint32_t* op, uint32_t want) {
        return op[0] == want && op[1] == want && ((is_texture(src[0]) && is_primary(src[1])) || (is_primary(src[0]) && is_texture(src[1])));
    };
    const bool rgb_tex = rgb == PipeEnvOp::kReplace && e.operand_rgb[0] == kOpColor && is_texture(e.src_rgb[0]);
    const bool rgb_prim = rgb == PipeEnvOp::kReplace && e.operand_rgb[0] == kOpColor && is_primary(e.src_rgb[0]);
    const bool rgb_mod = rgb == PipeEnvOp::kModulate && modulate(e.src_rgb, e.operand_rgb, kOpColor);
    const bool a_tex = a == PipeEnvOp::kReplace && e.operand_a[0] == kOpAlpha && is_texture(e.src_a[0]);
    const bool a_prim = a == PipeEnvOp::kReplace && e.operand_a[0] == kOpAlpha && is_primary(e.src_a[0]);
    const bool a_mod = a == PipeEnvOp::kModulate && modulate(e.src_a, e.operand_a, kOpAlpha);
    if (rgb_prim && a_prim) return Env::kNone;
    if (rgb_tex && a_tex) return Env::kReplace;
    if (rgb_mod && a_mod) return Env::kModulate;
    return Env::kOther;
}

struct Ctx {
    uint32_t dst = 0, pitch_px = 0, cpp = 0, width = 0, height = 0;
    uint32_t clip0 = 0, clip1 = 0; // y << 16 | x of the clip window
    bool none = false;
    bool depth = false;
    uint32_t zbase = 0, zstate = kOpZState | 7u;
    uint32_t pixel = kOpPixelPlain;
    bool const_alpha = false, fog = false, spec = false, logic = false;
    uint32_t fog_color = 0, rop = kRopCopy;
    // texture
    bool tex = false, modulate = false, modulate_white = false, key = false, clamp = false, mip = false;
    bool blend_alpha = false, atest = false;
    uint32_t key_color = 0, log2w = 0, log2h = 0, levels = 1, shift = 0, sent = 1;
    uint32_t base[kMaxLevels] = {};
    float tw = 1, th = 1, bias = 0, min_lod = 0, max_lod = 0, c_lod = 0;
    PipeFilter mag = PipeFilter::kNearest, min = PipeFilter::kNearest;
    bool enlarged = false, short_chain = false;
};

// GL's level of detail of a triangle at its centre, in texels of the base level
float lambda(const Ctx& c, const SetupVertex* v) {
    const float x1 = v[1].x - v[0].x, y1 = v[1].y - v[0].y, x2 = v[2].x - v[0].x, y2 = v[2].y - v[0].y;
    const float det = x1 * y2 - x2 * y1;
    if (fm::fabs(det) < 1e-12f) return 0.0f;
    float a[3][3], gx[3], gy[3];
    for (uint32_t i = 0; i < 3; ++i) a[0][i] = v[i].u * c.tw * v[i].rhw, a[1][i] = v[i].v * c.th * v[i].rhw, a[2][i] = v[i].rhw;
    for (uint32_t j = 0; j < 3; ++j) {
        gx[j] = ((a[j][1] - a[j][0]) * y2 - (a[j][2] - a[j][0]) * y1) / det;
        gy[j] = ((a[j][2] - a[j][0]) * x1 - (a[j][1] - a[j][0]) * x2) / det;
    }
    const float q = (a[2][0] + a[2][1] + a[2][2]) / 3.0f;
    if (!(q > 0.0f)) return 0.0f;
    const float u = (a[0][0] + a[0][1] + a[0][2]) / 3.0f / q, t = (a[1][0] + a[1][1] + a[1][2]) / 3.0f / q;
    const float dudx = (gx[0] - u * gx[2]) / q, dvdx = (gx[1] - t * gx[2]) / q, dudy = (gy[0] - u * gy[2]) / q, dvdy = (gy[1] - t * gy[2]) / q;
    const float rho2 = fm::max(dudx * dudx + dvdx * dvdx, dudy * dudy + dvdy * dvdy);
    return rho2 > 0.0f ? 0.5f * fm::log2(rho2) : -1000.0f;
}

float tri_lod(const Ctx& c, const SetupVertex* v) { return fm::clamp(lambda(c, v) + c.bias, c.min_lod, c.max_lod); }

// The triangle at i as the setup takes it: u = s / q with perspective over w = 1 / (rhw q)
void vertices(const Ctx& c, const tnl::Batch& b, uint32_t i, SetupVertex v[3]) {
    for (uint32_t k = 0; k < 3; ++k) {
        const tnl::Vertex& t = b.vertex(i + k);
        SetupVertex& o = v[k];
        o.x = t.x, o.y = t.y, o.z = t.z, o.rhw = t.rhw > 0.0f ? t.rhw : 1.0f, o.u = o.v = 0.0f, o.spec = t.spec;
        o.argb = t.argb;
        if (c.fog) o.argb = (o.argb & 0xffffffu) | (t.spec & 0xff000000u); // the fog factor lerps in the colour alpha
        if (c.tex) {
            const float* tc = b.tex(i + k, 0);
            const float q = tc[3] != 0.0f ? tc[3] : 1.0f;
            o.u = tc[0] / q, o.v = tc[1] / q, o.rhw = t.rhw * q;
            if (!(o.rhw > 0.0f)) o.rhw = 1.0f / 65536.0f;
        }
    }
}

// The engine state of a draw; false: declined. Notes name what is drawn otherwise.
bool build(TrDev* d, const pipe::State& st, const tnl::Batch& batch, Ctx& c) {
    const FbDev* dev = &d->base;
    c = {};
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*dev, "trident: no colour target");
    const pipe::Surface& cs = st.color[0];
    if (!target_format(cs.fmt, c.cpp) || !engine_surface(cs, c.dst, c.pitch_px)) return pipe_decline(*dev, "trident: colour target", static_cast<uint32_t>(cs.fmt));
    c.pitch_px /= c.cpp, c.width = cs.width, c.height = cs.height;
    const pipe::Fixed& f = *st.ff;

    if (st.zs.valid() && st.ds.depth_test) {
        uint32_t zoff, zpitch;
        // no depth pitch register: it follows the target's pixel pitch
        if (st.zs.fmt != PipeFmt::kZ16Unorm || !engine_surface(st.zs, zoff, zpitch) || zpitch != c.pitch_px * 2 || st.zs.width < cs.width || st.zs.height < cs.height)
            note(dev, "depth buffer other than 16 bits at the pitch of the colour pixels");
        else
            c.depth = true, c.zbase = zoff, c.zstate = kOpZState | (static_cast<uint32_t>(st.ds.depth_func) & kZFuncMask) | (st.ds.depth_write ? 0u : kZWriteOff);
    }
    if (st.ds.stencil && st.zs.valid()) note(dev, "stencil");
    if (st.rs.flags & abi::kPipeRsPolyStipple) note(dev, "polygon stipple");

    pipe::Rect r;
    if (!fixed::clip_rect(st, cs.width, cs.height, r)) c.none = true;
    else c.clip0 = r.y << 16 | r.x, c.clip1 = (r.y + r.h - 1) << 16 | (r.x + r.w - 1);

    // texture environment
    const uint32_t units = tnl::tex_units(st);
    if (units & ~1u) note(dev, "texture units");
    Env env = units & 1u ? env_kind(f.unit[0].env) : Env::kNone;
    if (env == Env::kOther) note(dev, "texture environment"), env = Env::kModulate;
    c.tex = env != Env::kNone;
    c.modulate = env == Env::kModulate;

    const pipe::Blend& b = st.blend[0];
    const uint32_t channels = c.cpp == 2 ? 7u : 15u, mask = b.color_mask & channels;
    const bool blend = blends(b, c.cpp == 4) && mask;
    c.atest = f.alpha_func != PipeCompare::kAlways;
    c.blend_alpha = blend && (reads_alpha(b.src_rgb) || reads_alpha(b.dst_rgb));
    if (blend && (b.eq_rgb != abi::PipeBlendEq::kAdd || b.eq_a != abi::PipeBlendEq::kAdd)) note(dev, "blend equation");
    if (blend && (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb)) note(dev, "separate alpha blending");
    if (blend && (!(kSrcFactors & bit(b.src_rgb)) || !(kDstFactors & bit(b.dst_rgb)))) note(dev, "blend factor");

    // modulate and blending or the alpha test share the pixel word: white vertices make it a replace
    if (c.tex && c.modulate && (blend || c.atest)) {
        bool white = true;
        for (uint32_t i = 0; i < batch.verts && white; ++i) white = batch.vertex(i).argb == ~0u;
        if (!white) note(dev, "texture modulate with blending or alpha test");
        c.modulate = false, c.modulate_white = white;
    }

    // fog and the secondary colour
    const bool fog = f.fog != abi::PipeFog::kOff;
    if (fog) {
        if (c.tex || blend || c.atest) note(dev, "fog with textures, blending or alpha test");
        else if (c.cpp == 4) note(dev, "fog on a target with alpha");
        else c.fog = true;
        c.fog_color = fixed::unorm8(f.fog_color[0]) << 16 | fixed::unorm8(f.fog_color[1]) << 8 | fixed::unorm8(f.fog_color[2]);
    }
    if (pipe::color_sum(f)) {
        if (c.tex) note(dev, "secondary colour with textures");
        else c.spec = true;
    }

    // the texture as the engine samples it
    bool src_alpha_one = false;
    if (c.tex) {
        const pipe::TexBinding& tb = st.tex[1][0];
        const pipe::Texture& t = tb.tex;
        const pipe::Sampler& sm = tb.samp;
        if (!tex_format(t.fmt) || (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D) || !t.driver_layout || t.levels > kMaxLevels)
            return pipe_decline(*dev, "trident: texture", static_cast<uint32_t>(t.fmt));
        const uint32_t base = t.base_level < t.levels ? t.base_level : t.levels - 1;
        const uint32_t last = t.max_level < t.levels ? (t.max_level > base ? t.max_level : base) : t.levels - 1;
        const uint32_t w = t.width >> base ? t.width >> base : 1u, h = t.height >> base ? t.height >> base : 1u;
        c.tw = static_cast<float>(w), c.th = static_cast<float>(h);
        // levels beyond the largest level of detail are never sampled
        const float top = fm::max(sm.max_lod, 0.0f);
        uint32_t used = top < static_cast<float>(last - base) ? base + static_cast<uint32_t>(fm::ceil_d(top)) : last;
        // the engine draws 7 levels, one texel wide levels of taller textures only by their first row
        while (used > base && (used - base > 6 || ((t.width >> used) <= 1 && (t.height >> used) > 1))) --used, c.short_chain = true;
        c.mip = sm.mip != abi::PipeMipFilter::kNone && used > base;
        if (c.mip && sm.mip == abi::PipeMipFilter::kLinear) note(dev, "trilinear filter");
        c.levels = c.mip ? used - base + 1 : 1;
        c.bias = sm.lod_bias, c.min_lod = sm.min_lod, c.max_lod = sm.max_lod;
        c.mag = sm.mag, c.min = sm.min;
        c.c_lod = sm.mag == PipeFilter::kLinear && sm.min == PipeFilter::kNearest && sm.mip != abi::PipeMipFilter::kNone ? 0.5f : 0.0f;
        // one wrap mode for both axes, no border
        const bool one_d = t.target == PipeTexTarget::k1D || h == 1;
        bool clamp[2] = {};
        for (uint32_t i = 0; i < 2; ++i) {
            const PipeWrap wr = i && one_d ? sm.wrap[0] : sm.wrap[i];
            clamp[i] = wr != PipeWrap::kRepeat;
            if (wr == PipeWrap::kMirroredRepeat || wr == PipeWrap::kMirrorClampToEdge) note(dev, "mirrored texture wrap");
            else if (wr == PipeWrap::kClampToBorder) note(dev, "texture border");
            else if (wr == PipeWrap::kClamp && (sm.mag != PipeFilter::kNearest || tnl::min_filter(sm) != PipeFilter::kNearest)) note(dev, "GL_CLAMP with a linear filter");
        }
        if (clamp[0] != clamp[1]) note(dev, "different wraps of the two texture axes");
        c.clamp = clamp[0];

        // texture alpha: the texels at 32 bpp; at 16 bpp a colour key of what the alpha test or blending drops
        const bool alpha = c.atest || c.blend_alpha;
        // nearest texels only (no triangle minified with a linear filter): an enlarged copy gives finer coordinates
        bool sharp = d->exact && sm.mag == PipeFilter::kNearest && (c.levels == 1 || sm.min == PipeFilter::kNearest);
        if (sharp && tnl::min_filter(sm) != PipeFilter::kNearest)
            for (uint32_t i = 0; i + 3 <= batch.verts && sharp; i += 3) {
                SetupVertex v[3];
                vertices(c, batch, i, v);
                sharp = tri_lod(c, v) <= c.c_lod;
            }
        TexReq req{&t, base, c.levels, c.cpp, 0, enlarge_shift(w, h, c.levels, sharp)};
        if (c.cpp == 2 && alpha) {
            const uint32_t kinds = alpha_kinds(d, t, base, c.levels);
            src_alpha_one = true;
            if (c.atest) {
                req.cut = (static_cast<uint32_t>(f.alpha_func) + 1) << 8 | fixed::unorm8(f.alpha_ref);
                c.atest = false;
            } else if (kinds) {
                req.cut = (static_cast<uint32_t>(PipeCompare::kGreaterEqual) + 1) << 8 | 128;
            }
            if (c.blend_alpha && (kinds & 2)) note(dev, "blending with partial texture alpha at 16 bits per pixel");
        }
        const uint32_t swz = swizzle_bits(t);
        const bool direct = !req.cut && t.fmt == target_of(c.cpp) && swz == kIdentity && !req.shift;
        Layout sl;
        if (!sl.init(pipe::fmt_info(t.fmt).bytes, t.width, t.height, t.levels)) return pipe_decline(*dev, "trident: texture layout");
        if (direct) {
            for (uint32_t i = 0; i < c.levels; ++i) c.base[i] = static_cast<uint32_t>(t.mem.vram) + sl.off[base + i];
            c.log2w = fixed::log2_floor(w), c.log2h = fixed::log2_floor(h), c.sent = c.levels;
        } else {
            const TexCopy* cp = get_copy(d, req);
            if (!cp) return pipe_decline(*dev, "trident: no video memory for a texture copy");
            Layout dl;
            dl.init(cp->cpp, cp->w << cp->shift, cp->h << cp->shift, cp->levels);
            for (uint32_t i = 0; i < cp->levels; ++i) c.base[i] = static_cast<uint32_t>(cp->off) + dl.off[i];
            c.log2w = fixed::log2_floor(cp->w << cp->shift), c.log2h = fixed::log2_floor(cp->h << cp->shift);
            c.shift = cp->levels > 1 ? cp->shift : 0, c.sent = cp->levels, c.enlarged = cp->shift != 0;
            c.key = cp->keyed, c.key_color = cp->key;
            if (c.key && (sm.mag != PipeFilter::kNearest || tnl::min_filter(sm) != PipeFilter::kNearest)) note(dev, "linear filter of a keyed texture");
        }
        if (c.key) c.mag = c.min = PipeFilter::kNearest; // the key drops the bilinear filter
    }

    // blending, the alpha test and logic operations in the pixel word and the raster operation
    if (b.logic) {
        c.logic = true, c.rop = fixed::logic_rop(b.logic_op) * 0x11u;
    } else if (blend) {
        const bool dst_alpha = c.cpp == 4;
        const uint32_t s = blend_code(b.src_rgb, dst_alpha, src_alpha_one), dd = blend_code(b.dst_rgb, dst_alpha, src_alpha_one);
        c.pixel = kOpPixel | dd << 4 | s | (s != 1 || dd != 0 ? kPixelBlend : 0u);
        c.const_alpha = !c.tex && c.blend_alpha && (c.pixel & kPixelBlend); // the blender has no vertex alpha: one per triangle
    }
    if (!mask) c.logic = true, c.rop = 0xaa;
    else if (mask != channels) note(dev, "colour mask");
    if (c.atest) c.pixel |= kPixelAlphaTest | (static_cast<uint32_t>(f.alpha_func) & 7u) << 16 | fixed::unorm8(f.alpha_ref) << 8;
    if (c.tex && c.modulate && (c.pixel & (kPixelBlend | kPixelAlphaTest))) c.modulate = false;
    return true;
}

void prelude(TrDev* d) {
    out(d, kCmd, kOpInit3d);
    out(d, kFire, kFire3dInit);
    out(d, kSetup, kSetupPrelude);
    out(d, kSetupData, kSetupPreludeXy);
    out(d, kSetupData + 4, 0);
    out(d, kSetupData + 8, 0);
    out(d, kCmd, kOpInit);
}

void emit_state(TrDev* d, const Ctx& c) {
    prelude(d);
    out(d, kCmd, kOpPitch | c.pitch_px << 16);
    out(d, kDstBase, c.dst);
    out(d, kCmd, kOpInit);
    out(d, kCmd, kOpCommit | c.clip0);
    out(d, kExtent, c.clip1);
    out(d, kCmd, kOpDstBpp | bpp_sel(c.cpp));
    out(d, kCmd, kOp3dSetup);
    out(d, kCmd, kOpState | 0x200);
    out(d, kCmd, kOpRop | (c.logic ? c.rop : kRopCopy));
    if (c.tex && c.key) {
        out(d, kColorFg, c.key_color | c.key_color << 16);
        out(d, kCmd, kOpTexKey | kTexKeyOn);
    }
    if (c.fog) {
        out(d, kColorBg, c.fog_color);
        out(d, kCmd, kOpPixelFog);
    } else {
        out(d, kCmd, c.tex && c.modulate ? kOpPixelModulate : c.pixel);
    }
    if (c.depth) out(d, kZBase, c.zbase);
    out(d, kCmd, c.zstate);
    if (c.tex) {
        out(d, kCmd, kOpTexFmt | (c.clamp ? kTexFmtClamp : kTexFmtWrap) | (c.sent - 1) << 8 | c.log2h << 4 | c.log2w);
        out(d, kCmd, kOpTexWidth | ((1u << c.log2w) - 1) << 16);
        out(d, kExtent, ((1u << c.log2h) - 1) << 16);
        for (uint32_t i = 0; i < c.sent; ++i) out(d, kTexBase + 4 * i, c.base[i]);
        out(d, kCmd, kOpTexMode | (c.sent > 1 ? kTexModeMipmap : 0u) | kTexModePerspective);
        out(d, kTexCtrl, 0);
    }
    d->state_3d = true;
}

// Vertices beyond the 12 bit fields and left of or above the target are clipped here, as the vendor HAL does: a polygon of
// up to 7 vertices, colours and depth linear on the screen, texture coordinates over 1/w
constexpr uint32_t kClipMax = 7;
constexpr float kClipX = static_cast<float>(kMaxCoord * 2 + 1), kClipY = static_cast<float>(kMaxTarget);

SetupVertex lerp(const SetupVertex& a, const SetupVertex& b, float t) {
    SetupVertex o;
    o.x = a.x + (b.x - a.x) * t, o.y = a.y + (b.y - a.y) * t, o.z = a.z + (b.z - a.z) * t;
    o.rhw = a.rhw + (b.rhw - a.rhw) * t;
    const float wa = a.rhw * (1 - t), wb = b.rhw * t, ws = wa + wb > 0.0f ? wa + wb : 1.0f;
    o.u = (a.u * wa + b.u * wb) / ws, o.v = (a.v * wa + b.v * wb) / ws;
    auto mix = [t](uint32_t p, uint32_t q) {
        uint32_t r = 0;
        for (uint32_t s = 0; s < 32; s += 8) r |= static_cast<uint32_t>(static_cast<float>(p >> s & 255) * (1 - t) + static_cast<float>(q >> s & 255) * t + 0.5f) << s;
        return r;
    };
    o.argb = mix(a.argb, b.argb), o.spec = mix(a.spec, b.spec);
    return o;
}

// Clips against one bound: axis 0 x, 1 y; keep >= v (lower) or <= v
uint32_t clip_plane(const SetupVertex* in, uint32_t n, SetupVertex* out, uint32_t axis, float bound, bool lower) {
    uint32_t m = 0;
    auto inside = [&](const SetupVertex& p) { const float c = axis ? p.y : p.x; return lower ? c >= bound : c <= bound; };
    for (uint32_t i = 0; i < n; ++i) {
        const SetupVertex &a = in[i], &b = in[(i + 1) % n];
        const bool ia = inside(a), ib = inside(b);
        if (ia) out[m++] = a;
        if (ia != ib && m < kClipMax) {
            const float ca = axis ? a.y : a.x, cb = axis ? b.y : b.x;
            out[m++] = lerp(a, b, (bound - ca) / (cb - ca));
        }
    }
    return m;
}

struct Draw {
    TrDev* d;
    const Ctx& c;
    SetupState st;
    uint32_t fire;
    bool vtx = false; // the triangle may go through the vertex setup
    bool dropped = false;
};

void close_vtx(TrDev* d) {
    if (d->vtx_open) out(d, kVtxMode, kVtxClose), d->vtx_open = false;
}

// The vendor's vertex setup for small triangles: one fire word per batch, the mode word and the vertices
bool emit_vtx(Draw& dr, const SetupVertex* c) {
    TrDev* d = dr.d;
    uint32_t w[kVtxMaxWords];
    const uint32_t n = setup_vtx(dr.st, c, w);
    if (!n) return false;
    if (d->vtx_open && d->vtx_fire != dr.fire) close_vtx(d);
    if (!d->vtx_open) out(d, kFire, dr.fire), d->vtx_open = true, d->vtx_fire = dr.fire;
    out(d, kVtxMode, w[0]);
    const uint32_t per = (n - 1) / 3;
    for (uint32_t i = 1; i < n; ++i) {
        const uint32_t k = (i - 1) % per;
        uint32_t reg = kVtxXy;
        if (k + 1 < per) { // Z, colour, texture, W in register order, the present ones
            uint32_t regs[4], m = 0;
            if (dr.st.z) regs[m++] = kVtxZ;
            if (dr.st.color) regs[m++] = kVtxColor;
            if (dr.st.tex) regs[m++] = kVtxUv;
            if (dr.st.tex && dr.st.perspective) regs[m++] = kVtxW;
            reg = regs[k];
        }
        out(d, reg, w[i]);
    }
    ++d->vtx_setups;
    return true;
}

uint32_t emit_piece(void* ctx, const SetupVertex* v, const SetupVertex* planes, uint32_t sat) {
    Draw& dr = *static_cast<Draw*>(ctx);
    TrDev* d = dr.d;
    uint32_t w[kSetupMaxWords], n;
    if (!d->exact) {
        SetupVertex c[3] = {v[0], v[1], v[2]};
        setup_snap(dr.st, c, planes, dr.st.spec_add);
        for (SetupVertex& p : c) p.argb = setup_color(dr.st, p, sat);
        if (dr.vtx && planes == v && emit_vtx(dr, c)) return 0;
        n = setup_vendor(dr.st, c, w);
    } else {
        n = setup_gl(dr.st, v, w, nullptr, planes, sat);
    }
    if (n == kSetupRows || n == kSetupCols) return n;
    if (!n) return 0;
    close_vtx(d);
    ++d->edge_setups;
    const uint32_t len = 1 + 3 + setup_attr_words(dr.st) + 3;
    if (dr.c.const_alpha) {
        uint32_t a = 0;
        for (uint32_t i = 0; i < 3; ++i) a += v[i].argb >> 24;
        prelude(d);
        out(d, kConstAlpha, (a + 1) / 3 << 8);
        out(d, kCmd, dr.c.pixel | kPixelConstAlpha);
    }
    out(d, kFire, dr.fire);
    out(d, kSetup, w[0]);
    for (uint32_t i = 1; i < len; ++i) out(d, kSetupData + 4 * (i - 1), w[i]);
    uint32_t at = len;
    if ((w[at] & kHdrKindMask) == (kHdrNext & kHdrKindMask)) {
        out(d, kSetup, w[at]);
        for (uint32_t i = 0; i < 3; ++i) out(d, kSetupData + 4 * i, w[at + 1 + i]);
        at += 4;
    }
    out(d, kSetup, w[at]);
    // blocks of 18 words and more overwrite the key colour and the fog colour
    if (len > 18 && dr.c.key) out(d, kColorFg, dr.c.key_color | dr.c.key_color << 16);
    return 0;
}

} // namespace

void drop_copies(TrDev* d, uint64_t off, uint64_t bytes, bool give) {
    for (uint32_t i = 0; i < d->copies_.size();) {
        TexCopy& c = d->copies_[i];
        if (c.src < off + bytes && off < c.src + c.src_bytes) {
            if (!give) {
                c.stale = true;
            } else {
                wait_idle(d);
                if (d->base.vram_give) d->base.vram_give(&d->base, c.off, c.bytes);
                d->copies_[i] = d->copies_[d->copies_.size() - 1];
                d->copies_.pop();
                continue;
            }
        }
        ++i;
    }
}

namespace {

bool tr_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    TrDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "trident: engine locked up");
    Ctx c;
    if (!build(d, st, b, c)) return false;
    if (c.none || b.verts < 3) return true;
    drop_copies(d, c.dst, uint64_t{c.pitch_px} * c.cpp * c.height, false);
    emit_state(d, c);
    Draw dr{d, c, {}, 0};
    SetupState& ss = dr.st;
    ss.z = c.depth, ss.color = !c.tex || c.modulate, ss.tex = c.tex, ss.clamp = c.clamp;
    ss.log2w = c.log2w, ss.log2h = c.log2h, ss.levels = c.sent, ss.perspective = c.tex, ss.spec_add = c.spec, ss.fog = c.fog;
    uint32_t fire = kFireTri | (c.depth ? kFireZ : 0u) | (c.logic ? kFireRop : 0u);
    if (c.tex) fire |= kFireTex | (c.modulate ? kFireModulate : 0u);
    bool varying = false, small_linear = false, deep = false;
    for (uint32_t i = 0; i + 3 <= b.verts; i += 3) {
        SetupVertex v[3];
        vertices(c, b, i, v);
        if (c.const_alpha && (v[0].argb >> 24 != v[1].argb >> 24 || v[0].argb >> 24 != v[2].argb >> 24)) varying = true;
        uint32_t f = fire;
        dr.vtx = !d->exact && !c.const_alpha && !c.key;
        if (c.tex) { // level and filter of the triangle
            const float lam = tri_lod(c, v);
            // the vertex setup finds its own level, of the texture as sent: not past 64 texels per pixel, not enlarged
            if (c.mip && (c.enlarged || lam >= 5.0f)) dr.vtx = false;
            if (c.clamp) // its rebase by whole repeats from 2 on would move clamped coordinates
                for (uint32_t k = 0; k < 3; ++k) dr.vtx &= fm::fabs(v[k].u) < 2.0f && fm::fabs(v[k].v) < 2.0f;
            const bool minify = lam > c.c_lod;
            uint32_t level = 0;
            if (minify && c.mip && lam > 0.5f) level = static_cast<uint32_t>(fm::ceil(lam + 0.5f)) - 1u;
            if (level >= c.levels && c.short_chain) deep = true;
            level = fm::min(level, c.levels - 1);
            const bool linear = (minify ? c.min : c.mag) == PipeFilter::kLinear;
            if (linear) f |= kFireBilinear;
            ss.tex_drift = linear ? 1.0f / 8 : 1.0f / 16; // nearest texels flip at their borders, bilinear ones blend
            ss.level = level + c.shift;
            if (linear && c.enlarged && c.levels == 1) small_linear = true; // replicated texels are no GL filter
        }
        dr.fire = f;
        ++d->triangles;
        bool outside = false;
        for (uint32_t k = 0; k < 3; ++k) outside |= v[k].x < 0.0f || v[k].y < 0.0f || v[k].x > kClipX || v[k].y > kClipY;
        if (!outside) {
            dr.dropped |= !setup_pieces(ss, v, d->exact, emit_piece, &dr);
            continue;
        }
        SetupVertex p[kClipMax], q[kClipMax];
        uint32_t n = 3;
        for (uint32_t k = 0; k < 3; ++k) p[k] = v[k];
        n = clip_plane(p, n, q, 0, 0.0f, true), n = clip_plane(q, n, p, 1, 0.0f, true);
        n = clip_plane(p, n, q, 0, kClipX, false), n = clip_plane(q, n, p, 1, kClipY, false);
        for (uint32_t k = 1; k + 1 < n; ++k) {
            const SetupVertex t3[3] = {p[0], p[k], p[k + 1]};
            dr.dropped |= !setup_pieces(ss, t3, d->exact, emit_piece, &dr, v); // the planes of the whole triangle
        }
    }
    close_vtx(d);
    for (int i = 0; i < 6; ++i) out(d, kColorBg, c.fog_color); // pushes the setup pipeline
    if (varying) note(self, "vertex alpha varying in a blended untextured triangle");
    if (small_linear) note(self, "linear filter of a texture smaller than 16 texels");
    if (deep) note(self, "mip level beyond the 7th or one texel wide");
    if (dr.dropped) note(self, "triangle beyond the range of the setup");
    return true;
}

// Colour and depth by 2D fills inside the scissor, the masks as logic operations
bool tr_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& clr) {
    TrDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "trident: engine locked up");
    const bool all = clr.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    if (const pipe::Surface& s = st.color[0]; (clr.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        uint32_t off, pitch, cpp;
        if (!target_format(s.fmt, cpp) || !engine_surface(s, off, pitch)) return pipe_decline(*self, "trident: clear target", static_cast<uint32_t>(s.fmt));
        const uint32_t mask = fixed::plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask);
        if (fixed::clip_rect(st, s.width, s.height, r)) {
            drop_copies(d, off, uint64_t{pitch} * s.height, false);
            if (!fill_2d(d, {off, pitch, cpp}, r.x, r.y, r.w, r.h, pack_pixel(s.fmt, clr.color), mask)) return pipe_decline(*self, "trident: clear");
        }
    }
    if (const pipe::Surface& s = st.zs; (clr.mask & abi::kPipeClearDepth) && s.valid() && (all || st.ds.depth_write)) {
        uint32_t off, pitch;
        if (s.fmt != PipeFmt::kZ16Unorm || !engine_surface(s, off, pitch)) return pipe_decline(*self, "trident: clear depth target");
        const uint32_t z = static_cast<uint32_t>(fm::clamp(clr.depth, 0.0f, 1.0f) * 65535.0f + 0.5f);
        if (fixed::clip_rect(st, s.width, s.height, r) && !fill_2d(d, {off, pitch, 2}, r.x, r.y, r.w, r.h, z, ~0u)) return pipe_decline(*self, "trident: clear depth");
    }
    return true;
}

uint64_t tr_pipe_tex_size(FbDev*, const pipe::Texture& t) {
    if (t.depth != 1 || t.samples > 1 || (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D)) return 0;
    if (t.fmt == PipeFmt::kZ16Unorm) { // render targets only
        if (t.levels != 1 || t.width > kMaxTarget || t.height > kMaxTarget) return 0;
        return uint64_t{t.width} * 2 * t.height;
    }
    const uint32_t max = 1u << kMaxTexLog2;
    Layout l;
    if (!tex_format(t.fmt) || !fixed::pow2(t.width) || !fixed::pow2(t.height) || t.width > max || t.height > max ||
        t.levels > fixed::log2_floor(t.width > t.height ? t.width : t.height) + 1 || !l.init(pipe::fmt_info(t.fmt).bytes, t.width, t.height, t.levels))
        return 0;
    return l.off[t.levels];
}

// Rows of a level through the memory window, after the engine finished
bool tex_rows(TrDev* d, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    uint32_t pitch, base = 0;
    if (t.pitch || !t.driver_layout) {
        pitch = t.pitch ? t.pitch : t.width * cpp;
    } else {
        Layout l;
        if (!l.init(cpp, t.width, t.height, t.levels) || level >= t.levels) return false;
        pitch = l.pitch(level), base = l.off[level];
    }
    const uint64_t start = t.mem.vram + base;
    if (layer || !w || !h || start + uint64_t{y + h - 1} * pitch + uint64_t{x + w} * cpp > d->base.vram_bytes) return false;
    wait_idle(d);
    for (uint32_t j = 0; j < h; ++j, data += w * cpp)
        for (uint32_t i = 0; i < w * cpp; ++i) {
            const uint64_t at = start + uint64_t{y + j} * pitch + x * cpp + i;
            if (write) vram_wr8(d, at, data[i]);
            else data[i] = vram_rd8(d, at);
        }
    if (write) drop_copies(d, start, uint64_t{y + h} * pitch, false);
    return true;
}

bool tr_pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool tr_pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size by the 2D engine; gpu-srv does the others
bool tr_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x, bool mirror_y) {
    TrDev* d = dev_of(self);
    uint32_t doff, dpitch, soff, spitch;
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (!surface_at(ds, doff, dpitch) || !surface_at(ss, soff, spitch)) return pipe_decline(*self, "blit: layout");
    drop_copies(d, doff, uint64_t{dpitch} * ds.height, false);
    if (!copy_2d(d, {doff, dpitch, cpp}, dr.x, dr.y, {soff, spitch, cpp}, sr.x, sr.y, sr.w, sr.h)) return pipe_decline(*self, "blit: 2D engine");
    return true;
}

void tr_pipe_caps(FbDev* self, abi::PipeCaps& c) {
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    if (self->bpp == 16) c.fixed_tex_rgb = static_cast<uint32_t>(PipeFmt::kB5G6R5Unorm); // texels in the target's format
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMaxTexLog2, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate);
    c.blend_src = kSrcFactors, c.blend_dst = kDstFactors;
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd);
    c.stencil_ops = 0;
    c.tex_wraps = bit(PipeWrap::kRepeat) | bit(PipeWrap::kClampToEdge) | bit(PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedLogicOp;
}

uint32_t tr_pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    uint32_t cpp;
    if (tex_format(f)) c |= abi::kFmtCapFilter;
    if (target_format(f, cpp)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm ? c | abi::kFmtCapRender : c;
}

void tr_vram_free(FbDev* self, uint64_t off, uint64_t bytes) { drop_copies(dev_of(self), off, bytes, true); }

bool tr_vram_reclaim(FbDev* self) {
    TrDev* d = dev_of(self);
    const bool any = d->copies_.size() != 0;
    drop_copies(d, 0, ~0ull, true);
    return any;
}

// exact_setup = 1: GL's edges and the precision cuts (a quality and debug switch, 2 to 4 times the setups)
bool tr_hw_set(FbDev* self, const char* key, size_t len, uint32_t value) {
    constexpr char kExact[] = "exact_setup";
    if (len != sizeof(kExact) - 1 || __builtin_memcmp(key, kExact, len)) return false;
    dev_of(self)->exact = value != 0;
    return true;
}

} // namespace

void init_pipe(FbDev& b) {
    b.hw_3d_accel = true;
    b.tnl_coord_min = 0.0f, b.tnl_coord_max = static_cast<float>(kMaxTarget); // 12 bit rows and columns of the setup
    b.pipe_caps = tr_pipe_caps, b.pipe_fmt_caps = tr_pipe_fmt_caps;
    b.pipe_tex_size = tr_pipe_tex_size, b.pipe_tex_write = tr_pipe_tex_write, b.pipe_tex_read = tr_pipe_tex_read;
    b.pipe_clear = tr_pipe_clear, b.pipe_blit = tr_pipe_blit, b.draw_tris = tr_draw_tris;
    b.hw_vram_free = tr_vram_free, b.hw_vram_reclaim = tr_vram_reclaim, b.hw_set = tr_hw_set;
}

} // namespace fb::trident
