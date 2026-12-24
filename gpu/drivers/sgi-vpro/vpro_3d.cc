// SGI VPro (Odyssey) 3D: fixed-function triangles of the shared T&L layer on the raster engine, clears, depth and
// stencil in the 8-byte pixels of the board objects, textures in texture memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Words of the Mesa odyssey driver of mesa-remeber (odyssey_state.c, odyssey_ge.c, odyssey_tex.c, odyssey_pixel.c,
// odyssey_depth.c) and of the 3D and texture references; docs/VPRO.md has the grades.

#include "drivers/sgi-vpro/vpro.h"

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"

namespace fb::vpro {

namespace fm = gpu::fmath;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeStencilOp;
using abi::PipeTexTarget;
using abi::PipeWrap;
using fixed::note;

namespace {

constexpr uint32_t bit(auto e) { return 1u << static_cast<uint32_t>(e); }

// libGLcore's K_FAR: the GE depth of window depth 1, stored as EyeZ24 (Mesa odyssey_ge.c, S)
constexpr double kDepthScale = 8589901824.0;
// The board samples 1/256 pixel right of and below the centre (Mesa, T): the vertices go 1/256 - 1/4096 right and down,
// samples 1/4096 off the centre keep the top-left rule (Mesa ODY_BIAS_Y; Mesa leaves x for its GE clip planes)
constexpr float kBias = 1.0f / 256.0f - 1.0f / 4096.0f;
constexpr double kTie = 1.0 / 256.0 - kBias;

constexpr uint32_t kEnBase = 0x02002200, kEnStipple = 1u << 4, kEnAlpha = 1u << 14, kEnStencil = 1u << 15, kEnDepth = 1u << 16;
constexpr uint32_t kEnBlend = 1u << 17, kEnLogic = 1u << 20;
constexpr uint32_t kEnClear = 0x0201b200, kEnPixDepth = 0x02012200, kEnPixStencil = 0x00008000;
constexpr uint32_t kEn2 = 0x2000, kEn2Tex = 0x400, kEn2Tex1d = 0x08, kEn2Tex2d = 0x10;
constexpr uint32_t kStencilDefault = 0x0e00ff00, kBlendDefault = 0x200, kMaskDepth = 1u << 24;
constexpr uint32_t kTexSetupOff[7] = {0x08000000, 0, 0, 0, 0x82, 0, 0};

// The basic GE programs: unlit lists without texgen or clip planes (3D reference 10a, reverse notes, T)
constexpr uint32_t kGeList[2][6] = {{0x28008000, 0x6080801e, 0x28008001, 0x60008203, 0x28008002, 0x60808062},
                                    {0x28008000, 0x60808037, 0x28008001, 0x60008203, 0x28008002, 0x60808062}};
// SetProgram: the 0x462 stub's own record and its patch, 29:203 and the 0x33 pair, the entries (Mesa
// ody_ge_put_trailer, T)
constexpr uint32_t kGeStub[] = {0x27808062, 0x40008002, 0x40008008, 0x40008000, 0x40008000, 0x40008000, 0x40008000};
constexpr uint32_t kGeTrailer[] = {0x29008203, 0x33008002, 0x90808800, 0, 0, 0x33008000};
constexpr uint32_t kGeEntry[2][3] = {{0x290080d6, 0x2a0080e0, 0x2c0080ea}, {0x290080f3, 0x2a008100, 0x2c00810c}};

uint32_t f32(float v) { return fm::bits(v); }

// EyeZ24: exponent - 0x60 in bits 23..18, the upper 18 mantissa bits (texture reference 3.1, Mesa ody_eyez24_word)
uint32_t eyez24(float v) {
    const uint32_t u = fm::bits(v), e = u >> 23 & 0xff;
    if (u >> 31 || e < 0x60) return 0;
    return (e - 0x60 > 0x3f ? 0x3f : e - 0x60) << 18 | (u & 0x7fffff) >> 5;
}
float eyez24_value(uint32_t w) { // the middle of the step
    return fm::from_bits(((w >> 18 & 0x3f) + 0x60) << 23 | (w & 0x3ffff) << 5 | 0x10);
}
uint32_t depth_word(double z) { return eyez24(static_cast<float>(kDepthScale * (z < 0 ? 0 : z > 1 ? 1 : z))); }
uint32_t unorm24(uint32_t w) {
    if (!(w & 0xffffff)) return 0;
    const double v = eyez24_value(w) / kDepthScale * 16777215.0 + 0.5;
    return v >= 16777215.0 ? 16777215u : static_cast<uint32_t>(v);
}

uint32_t c12(float c) { return c <= 0.0f ? 0 : c >= 1.0f ? 0xfff : static_cast<uint32_t>(c * 4095.0f); }
uint32_t c12_4096(float c) { return c <= 0.0f ? 0 : fm::min(4095.0f, c * 4096.0f) >= 4095.0f ? 4095 : static_cast<uint32_t>(c * 4096.0f); }
uint32_t s58(float v) { return static_cast<uint32_t>(static_cast<int32_t>(fm::clamp(v, -15.0f, 15.0f) * 256.0f)) & 0x3fff; }
uint32_t sc_word(uint32_t lo, uint32_t hi) { return (lo > 0xfff ? 0xfff : lo) << 12 | (hi > 0xfff ? 0xfff : hi); }

// --- blending (Mesa ody_blend_src / dst / eq) ---

uint32_t blend_src(PipeBlendFactor f) {
    switch (f) {
    case PipeBlendFactor::kZero: return 0;
    case PipeBlendFactor::kOne: return 8;
    case PipeBlendFactor::kSrcAlpha: return 0x18;
    case PipeBlendFactor::kOneMinusSrcAlpha: return 0x39;
    case PipeBlendFactor::kDstAlpha: return 0x20;
    case PipeBlendFactor::kOneMinusDstAlpha: return 0x3a;
    case PipeBlendFactor::kDstColor: return 0x10;
    case PipeBlendFactor::kOneMinusDstColor: return 0x38;
    case PipeBlendFactor::kSrcAlphaSaturate: return 0x40;
    case PipeBlendFactor::kConstColor: return 0x28;
    case PipeBlendFactor::kOneMinusConstColor: return 0x3b;
    case PipeBlendFactor::kConstAlpha: return 0x30;
    case PipeBlendFactor::kOneMinusConstAlpha: return 0x3c;
    default: return ~0u;
    }
}
uint32_t blend_dst(PipeBlendFactor f) {
    switch (f) {
    case PipeBlendFactor::kSrcColor: return 0x10;
    case PipeBlendFactor::kOneMinusSrcColor: return 0x38;
    case PipeBlendFactor::kDstColor:
    case PipeBlendFactor::kOneMinusDstColor:
    case PipeBlendFactor::kSrcAlphaSaturate: return ~0u;
    default: return blend_src(f);
    }
}
uint32_t blend_eq(abi::PipeBlendEq e) {
    constexpr uint8_t kEq[5] = {0, 6, 7, 1, 2}; // add, subtract, reverse subtract, min, max
    return static_cast<uint32_t>(e) < 5 ? kEq[static_cast<uint32_t>(e)] : ~0u;
}
uint32_t factor_bits(uint32_t (*code)(PipeBlendFactor)) {
    uint32_t m = 0;
    for (uint32_t f = 0; f <= static_cast<uint32_t>(PipeBlendFactor::kSrcAlphaSaturate); ++f)
        if (code(static_cast<PipeBlendFactor>(f)) != ~0u) m |= 1u << f;
    return m;
}

uint32_t stencil_op(PipeStencilOp op, bool& exact) {
    switch (op) {
    case PipeStencilOp::kIncrWrap: exact = false; return 3;
    case PipeStencilOp::kDecrWrap: exact = false; return 4;
    default: return static_cast<uint32_t>(op); // KEEP 0, ZERO 1, REPLACE 2, INCR 3, DECR 4, INVERT 5
    }
}

// --- texture environments (Mesa ody_tex_validate: REPLACE 1, MODULATE 2, DECAL 3, BLEND 4, ADD 5) ---

bool is_prev(uint32_t s) { return s == static_cast<uint32_t>(PipeEnvSrc::kPrimary) || s == static_cast<uint32_t>(PipeEnvSrc::kPrevious); }
bool is_tex(uint32_t s) { return s == static_cast<uint32_t>(PipeEnvSrc::kTexture) || s == static_cast<uint32_t>(PipeEnvSrc::kTexture0); }
constexpr uint32_t kOpColor = static_cast<uint32_t>(PipeEnvOperand::kColor), kOpAlpha = static_cast<uint32_t>(PipeEnvOperand::kAlpha);

uint32_t env_mode(const abi::PipeTexEnv& e) {
    const auto rgb = static_cast<PipeEnvOp>(e.op_rgb), a = static_cast<PipeEnvOp>(e.op_a);
    if (e.shift_rgb || e.shift_a) return 0;
    auto pair = [](const uint32_t* s, const uint32_t* o, uint32_t want) {
        return o[0] == want && o[1] == want && ((is_tex(s[0]) && is_prev(s[1])) || (is_prev(s[0]) && is_tex(s[1])));
    };
    const bool a_tex = a == PipeEnvOp::kReplace && is_tex(e.src_a[0]) && e.operand_a[0] == kOpAlpha;
    const bool a_prev = a == PipeEnvOp::kReplace && is_prev(e.src_a[0]) && e.operand_a[0] == kOpAlpha;
    const bool a_mod = a == PipeEnvOp::kModulate && pair(e.src_a, e.operand_a, kOpAlpha);
    if (rgb == PipeEnvOp::kReplace && is_tex(e.src_rgb[0]) && e.operand_rgb[0] == kOpColor && a_tex) return 1;
    if (rgb == PipeEnvOp::kModulate && pair(e.src_rgb, e.operand_rgb, kOpColor) && a_mod) return 2;
    if (rgb == PipeEnvOp::kInterpolate && is_tex(e.src_rgb[0]) && is_prev(e.src_rgb[1]) && is_tex(e.src_rgb[2]) && e.operand_rgb[0] == kOpColor &&
        e.operand_rgb[1] == kOpColor && e.operand_rgb[2] == kOpAlpha && a_prev)
        return 3;
    if (rgb == PipeEnvOp::kInterpolate && e.src_rgb[0] == static_cast<uint32_t>(PipeEnvSrc::kConstant) && is_prev(e.src_rgb[1]) && is_tex(e.src_rgb[2]) &&
        e.operand_rgb[0] == kOpColor && e.operand_rgb[1] == kOpColor && e.operand_rgb[2] == kOpColor && a_mod)
        return 4;
    if (rgb == PipeEnvOp::kAdd && pair(e.src_rgb, e.operand_rgb, kOpColor) && a_mod) return 5;
    return 0;
}

// --- texture formats: host levels in the gpu-srv format, the board's copy RGBA8 ---

bool tex_fmt_ok(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: case PipeFmt::kR8G8B8A8Unorm: case PipeFmt::kB5G6R5Unorm: case PipeFmt::kB4G4R4A4Unorm:
    case PipeFmt::kB5G5R5A1Unorm: case PipeFmt::kBc1Unorm: case PipeFmt::kBc2Unorm: case PipeFmt::kBc3Unorm: return true;
    default: return false;
    }
}
bool zs_fmt(PipeFmt f) { return f == PipeFmt::kZ24UnormS8Uint || f == PipeFmt::kZ16Unorm; }

// Linear rows of each level, 4-byte aligned rows, 16-byte aligned levels
struct Layout {
    uint32_t n = 0, bw = 1, bb = 0; // levels, block width, bytes per block
    uint64_t off[kTexLevels + 1] = {};
    uint32_t pitch[kTexLevels] = {}, rows[kTexLevels] = {};
};
bool layout(PipeFmt f, uint32_t w, uint32_t h, uint32_t levels, Layout& l) {
    const pipe::FmtInfo& fi = pipe::fmt_info(f);
    if (!w || !h || !levels || levels > kTexLevels) return false;
    l.n = levels, l.bw = fi.compressed ? 4 : 1, l.bb = fi.bytes;
    for (uint32_t i = 0; i < levels; ++i) {
        const uint32_t lw = fm::max(w >> i, 1u), lh = fm::max(h >> i, 1u);
        l.pitch[i] = fixed::align_to((lw + l.bw - 1) / l.bw * l.bb, 4), l.rows[i] = (lh + l.bw - 1) / l.bw;
        l.off[i + 1] = (l.off[i] + uint64_t{l.pitch[i]} * l.rows[i] + 15) & ~uint64_t{15};
    }
    return true;
}

uint8_t n5(uint32_t v) { return static_cast<uint8_t>(v << 3 | v >> 2); }
uint8_t n6(uint32_t v) { return static_cast<uint8_t>(v << 2 | v >> 4); }

// BC1 - BC3 palettes as the software pipe decodes them (core/util/bc.cc)
uint8_t mix(uint32_t a, uint32_t b, uint32_t wa, uint32_t wb, uint32_t max) {
    const uint32_t den = (wa + wb) * max;
    return static_cast<uint8_t>(((a * wa + b * wb) * 510u + den) / (2u * den));
}
void bc_block(PipeFmt f, const uint8_t* b, uint8_t rgba[64]) {
    const uint8_t* c = f == PipeFmt::kBc1Unorm ? b : b + 8;
    const uint32_t c0 = c[0] | c[1] << 8, c1 = c[2] | c[3] << 8, sel = c[4] | c[5] << 8 | c[6] << 16 | static_cast<uint32_t>(c[7]) << 24;
    const bool four = f != PipeFmt::kBc1Unorm || c0 > c1;
    static constexpr uint32_t kShift[3] = {11, 5, 0}, kMax[3] = {31, 63, 31};
    uint8_t pal[4][4];
    for (int k = 0; k < 3; ++k) {
        const uint32_t x = c0 >> kShift[k] & kMax[k], y = c1 >> kShift[k] & kMax[k], m = kMax[k];
        pal[0][k] = mix(x, y, 1, 0, m), pal[1][k] = mix(x, y, 0, 1, m);
        pal[2][k] = four ? mix(x, y, 2, 1, m) : mix(x, y, 1, 1, m), pal[3][k] = four ? mix(x, y, 1, 2, m) : 0;
    }
    pal[0][3] = pal[1][3] = pal[2][3] = 255, pal[3][3] = four ? 255 : 0;
    for (uint32_t i = 0; i < 16; ++i)
        for (int k = 0; k < 4; ++k) rgba[4 * i + k] = pal[sel >> (2 * i) & 3][k];
    if (f == PipeFmt::kBc2Unorm)
        for (uint32_t i = 0; i < 16; ++i) rgba[4 * i + 3] = static_cast<uint8_t>((b[i / 2] >> (4 * (i & 1)) & 15) * 17);
    if (f == PipeFmt::kBc3Unorm) {
        const uint32_t a0 = b[0], a1 = b[1], n = a0 > a1 ? 7 : 5;
        uint8_t ap[8] = {static_cast<uint8_t>(a0), static_cast<uint8_t>(a1)};
        for (uint32_t i = 1; i < n; ++i) ap[1 + i] = static_cast<uint8_t>(((n - i) * a0 + i * a1 + n / 2) / n);
        if (n == 5) ap[6] = 0, ap[7] = 255;
        uint64_t bits = 0;
        for (int i = 0; i < 6; ++i) bits |= uint64_t{b[2 + i]} << (8 * i);
        for (uint32_t i = 0; i < 16; ++i) rgba[4 * i + 3] = ap[bits >> (3 * i) & 7];
    }
}

// Rows [y0, y0 + n) of level i as R, G, B, A bytes
void level_rgba(const uint8_t* lv, const Layout& l, uint32_t i, PipeFmt f, uint32_t lw, uint32_t y0, uint32_t n, uint8_t* out) {
    for (uint32_t y = y0; y < y0 + n; ++y) {
        uint8_t* o = out + size_t{y - y0} * lw * 4;
        if (l.bw > 1) {
            const uint8_t* row = lv + uint64_t{y / 4} * l.pitch[i];
            for (uint32_t x = 0; x < lw; x += 4) {
                uint8_t t[64];
                bc_block(f, row + (x / 4) * l.bb, t);
                for (uint32_t k = x; k < x + 4 && k < lw; ++k) __builtin_memcpy(o + 4 * k, t + 4 * ((y & 3) * 4 + (k & 3)), 4);
            }
            continue;
        }
        const uint8_t* p = lv + uint64_t{y} * l.pitch[i];
        for (uint32_t x = 0; x < lw; ++x, o += 4) {
            const uint32_t v = l.bb == 2 ? p[2 * x] | p[2 * x + 1] << 8 : 0;
            switch (f) {
            case PipeFmt::kB8G8R8A8Unorm: o[0] = p[4 * x + 2], o[1] = p[4 * x + 1], o[2] = p[4 * x], o[3] = p[4 * x + 3]; break;
            case PipeFmt::kR8G8B8A8Unorm: __builtin_memcpy(o, p + 4 * x, 4); break;
            case PipeFmt::kB5G6R5Unorm: o[0] = n5(v >> 11), o[1] = n6(v >> 5 & 63), o[2] = n5(v & 31), o[3] = 255; break;
            case PipeFmt::kB4G4R4A4Unorm:
                o[0] = static_cast<uint8_t>((v >> 8 & 15) * 17), o[1] = static_cast<uint8_t>((v >> 4 & 15) * 17), o[2] = static_cast<uint8_t>((v & 15) * 17);
                o[3] = static_cast<uint8_t>((v >> 12) * 17);
                break;
            default: o[0] = n5(v >> 10 & 31), o[1] = n5(v >> 5 & 31), o[2] = n5(v & 31), o[3] = v >> 15 ? 255 : 0; break;
            }
        }
    }
}

uint32_t level_units(uint32_t w, uint32_t h) { return tex_cols(w) * ((h + kTilePx - 1) / kTilePx) * kTilePx * 4; }

// --- the context of a draw ---

struct Ctx {
    bool none = false;
    // colour target in host memory, the rectangle the scissor leaves
    uint64_t c_off = 0;
    uint32_t c_pitch = 0, c_w = 0, c_h = 0;
    PipeFmt c_fmt = PipeFmt::kNone;
    pipe::Rect clip;
    // depth and stencil
    bool zs = false, z_write = false, s_write = false;
    uint64_t z_off = 0;
    uint32_t z_w = 0, z_h = 0;
    PipeFmt z_fmt = PipeFmt::kNone;
    // words
    uint32_t w2 = kBufFmt8 | kBufNoDstRead, enables = kEnBase, enables2 = kEn2, depthfunc = 1, stencil = kStencilDefault, alpha = 0;
    uint32_t logicop = 3, blend[3] = {kBlendDefault, 0, 0}, masks = 0, stipple[32] = {}, texenv[5] = {2, 0, 0, 0, 0};
    uint32_t texsetup[7] = {}, tex13[4] = {}, level[kTexLevels][3] = {};
    bool sum = false;
    // texture
    bool tex = false;
    const pipe::Texture* t = nullptr;
    uint32_t first = 0, count = 0, log2w = 0, log2h = 0;
};

// Host offset and pitch of a colour target: linear rows, or a level of a texture in the driver's layout
bool color_at(const pipe::Surface& s, uint64_t& off, uint32_t& pitch) {
    if (s.tiling || s.driver_zs || s.samples > 1 || s.layer || !color_fmt_ok(s.fmt) || !s.width || !s.height) return false;
    if (s.pitch) return off = s.mem.vram, pitch = s.pitch, true;
    Layout l;
    if ((s.target != PipeTexTarget::k2D && s.target != PipeTexTarget::k1D) || !layout(s.fmt, s.tex_width, s.tex_height, s.levels, l) || s.level >= l.n) return false;
    off = s.mem.vram + l.off[s.level], pitch = l.pitch[s.level];
    return true;
}

// Depth and stencil in the driver's layout: a window's (driver_zs) or a depth texture's level 0
bool zs_at(const pipe::Surface& s, uint64_t& off, uint32_t& w, uint32_t& h) {
    if (!zs_fmt(s.fmt) || s.samples > 1 || s.layer || s.level || (s.pitch && !s.driver_zs)) return false;
    off = s.mem.vram, w = s.pitch ? s.width : s.tex_width, h = s.pitch ? s.height : s.tex_height;
    return s.width <= w && s.height <= h;
}

bool build(VproDev* d, const pipe::State& st, Ctx& c, bool fill) {
    const FbDev* dev = &d->base;
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*dev, "VPro: no colour target");
    const pipe::Surface& cs = st.color[0];
    if (!color_at(cs, c.c_off, c.c_pitch)) return pipe_decline(*dev, "VPro: colour target", static_cast<uint32_t>(cs.fmt));
    c.c_w = cs.width, c.c_h = cs.height, c.c_fmt = cs.fmt;
    if (!fixed::clip_rect(st, c.c_w, c.c_h, c.clip)) c.none = true;
    const pipe::Fixed& f = *st.ff;
    const bool c565 = cs.fmt == PipeFmt::kB5G6R5Unorm;

    // depth and stencil: with their tests only, in the object of the colour
    const pipe::DepthStencil& ds = st.ds;
    const bool stencil = ds.stencil && st.zs.valid() && st.zs.fmt == PipeFmt::kZ24UnormS8Uint;
    if (st.zs.valid() && (ds.depth_test || stencil)) {
        if (!zs_at(st.zs, c.z_off, c.z_w, c.z_h)) return pipe_decline(*dev, "VPro: depth buffer layout", static_cast<uint32_t>(st.zs.fmt));
        c.zs = true, c.z_fmt = st.zs.fmt;
    }
    if (c.zs && ds.depth_test) {
        c.enables |= kEnDepth, c.depthfunc = static_cast<uint32_t>(ds.depth_func) & 7;
        if (ds.depth_write) c.masks |= kMaskDepth, c.z_write = true;
    }
    if (c.zs && stencil) {
        const pipe::Stencil& s = ds.front;
        bool exact = true;
        if (__builtin_memcmp(&ds.front, &ds.back, sizeof(s)) && st.rs.cull == abi::PipeCull::kNone) note(dev, "two-sided stencil");
        const uint32_t fail = stencil_op(s.fail, exact), zfail = stencil_op(s.zfail, exact), zpass = stencil_op(s.zpass, exact);
        if (!exact) note(dev, "stencil operation");
        uint32_t wm = s.writemask;
        // Buzz A minor 1: libGLcore writes a partial stencil mask as the full one (Mesa, T)
        if (d->buzz_major == 0 && d->buzz_minor == 1 && wm && wm != 0xff) note(dev, "stencil write mask"), wm = 0xff;
        c.enables |= kEnStencil;
        c.stencil = (static_cast<uint32_t>(s.func) & 7) << 25 | fail << 22 | zfail << 19 | zpass << 16 | uint32_t{s.mask} << 8 | s.ref;
        c.masks |= wm << 12, c.s_write = wm != 0;
    } else if (ds.stencil && st.zs.valid() && st.zs.fmt != PipeFmt::kZ24UnormS8Uint) {
        note(dev, "stencil");
    }

    // alpha test, blending or a logic operation, the colour mask
    if (f.alpha_func != PipeCompare::kAlways)
        c.enables |= kEnAlpha, c.alpha = (static_cast<uint32_t>(f.alpha_func) & 7) << 12 | static_cast<uint32_t>(fm::clamp(f.alpha_ref, 0.0f, 1.0f) * 4095.0f + 0.5f);
    const pipe::Blend& b = st.blend[0];
    bool reads = false;
    if (b.logic) {
        c.enables |= kEnLogic, c.logicop = static_cast<uint32_t>(b.logic_op) & 15;
        reads = c.logicop != 0 && c.logicop != 3 && c.logicop != 12 && c.logicop != 15;
    } else if (b.enable) {
        if (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb || b.eq_a != b.eq_rgb) note(dev, "separate alpha blending");
        uint32_t s = blend_src(b.src_rgb), t = blend_dst(b.dst_rgb), e = blend_eq(b.eq_rgb);
        if (s == ~0u || t == ~0u) note(dev, "blend factor"), s = s == ~0u ? 8 : s, t = t == ~0u ? 0 : t;
        if (e == ~0u) note(dev, "blend equation"), e = 0;
        c.enables |= kEnBlend, c.blend[0] = e << 13 | s << 6 | t, reads = true;
    }
    c.blend[1] = c12(st.blend_color[0]) << 12 | c12(st.blend_color[1]), c.blend[2] = c12(st.blend_color[2]) << 12 | c12(st.blend_color[3]);
    // a 565 target keeps alpha 1 on the board
    const uint32_t cm = b.color_mask & (c565 ? 7u : 15u);
    c.masks |= cm << 20;
    if (cm != 15u || (c.enables & (kEnDepth | kEnStencil)) || reads) c.w2 &= ~kBufNoDstRead;

    // the polygon stipple, its rows from the bottom of the target (0x10456 the height, texture reference 4, I)
    if ((st.rs.flags & abi::kPipeRsPolyStipple) && fill) {
        c.enables |= kEnStipple, c.w2 &= ~kBufNoDstRead;
        const bool up = st.rs.flags & abi::kPipeRsFragCoordLowerLeft;
        for (uint32_t r = 0; r < 32; ++r) c.stipple[r] = st.rs.poly_stipple[up ? r : (c.c_h - 1 - r) & 31];
    }
    if (f.fog != abi::PipeFog::kOff) note(dev, "fog");
    if (pipe::color_sum(f)) note(dev, "colour sum"), c.sum = true;
    __builtin_memcpy(c.texsetup, kTexSetupOff, sizeof(c.texsetup));
    c.texenv[1] = c12(f.unit[0].env.constant[0]) << 12 | c12(f.unit[0].env.constant[1]);
    c.texenv[2] = c12(f.unit[0].env.constant[2]) << 12 | c12(f.unit[0].env.constant[3]);

    // the texture of unit 0
    const uint32_t units = tnl::tex_units(st);
    if (units & ~1u) note(dev, "texture units");
    if (!(units & 1u)) return true;
    const pipe::TexBinding& tb = st.tex[1][0];
    const pipe::Texture& t = tb.tex;
    const pipe::Sampler& sm = tb.samp;
    uint32_t env = env_mode(f.unit[0].env);
    if (!env) note(dev, "texture environment"), env = 2;
    const bool d1 = t.target == PipeTexTarget::k1D;
    if (!tex_fmt_ok(t.fmt) || (!d1 && t.target != PipeTexTarget::k2D) || !t.driver_layout || t.depth != 1 || t.samples > 1 || !fixed::pow2(t.width) ||
        !fixed::pow2(t.height) || t.width > d->max_tex || t.height > d->max_tex)
        return pipe_decline(*dev, "VPro: texture", static_cast<uint32_t>(t.fmt));
    c.tex = true, c.t = &t, c.enables2 |= kEn2Tex | (d1 ? kEn2Tex1d : kEn2Tex2d), c.texenv[0] = env;
    // ADD: libGLcore sends white instead of the environment colour (texture reference 2.2, T)
    if (env == 5) c.texenv[1] = c.texenv[2] = 0x00ffffff;
    c.first = t.base_level < t.levels ? t.base_level : t.levels - 1;
    const uint32_t w = fm::max(t.width >> c.first, 1u), h = fm::max(t.height >> c.first, 1u);
    c.log2w = fixed::log2_floor(w), c.log2h = fixed::log2_floor(h);
    const uint32_t lmax = c.log2w > c.log2h ? c.log2w : c.log2h;
    // clamps of the level of detail that fix the filter choose it here: the board's choice of minification is open (I)
    const bool never_min = sm.max_lod <= 0.0f && sm.min_lod <= 0.0f, always_min = sm.min_lod > 0.0f;
    const bool mip = sm.mip != abi::PipeMipFilter::kNone && !never_min;
    const abi::PipeFilter minf = never_min ? sm.mag : sm.min, magf = always_min ? sm.min : sm.mag;
    c.count = 1;
    if (mip) {
        const uint32_t last = fm::min(t.levels - 1, t.max_level);
        c.count = last >= c.first ? fm::min(last - c.first + 1, lmax + 1) : 1;
    }
    uint32_t mf = minf == abi::PipeFilter::kLinear ? 1 : 0;
    if (mip) mf = (sm.mip == abi::PipeMipFilter::kNearest ? 2 : 4) + mf;
    uint32_t wraps[2] = {0, 0}, inset[2] = {0, 0};
    for (uint32_t k = 0; k < 2; ++k) {
        const PipeWrap m = k && d1 ? PipeWrap::kRepeat : sm.wrap[k];
        switch (m) {
        case PipeWrap::kClampToEdge: wraps[k] = 1, inset[k] = 0x04; break;
        case PipeWrap::kClamp: wraps[k] = 2; break;
        case PipeWrap::kClampToBorder: wraps[k] = 3, inset[k] = 0xfc; break;
        case PipeWrap::kMirroredRepeat: note(dev, "mirrored texture wrap"); break;
        case PipeWrap::kMirrorClampToEdge: note(dev, "mirrored texture clamp"), wraps[k] = 1, inset[k] = 0x04; break;
        default: break;
        }
    }
    const pipe::FmtInfo& fi = pipe::fmt_info(t.fmt);
    float bc[4];
    for (uint32_t k = 0; k < 4; ++k) bc[k] = k < fi.comps ? sm.border[k] : k == 3 ? 1.0f : 0.0f;
    c.texsetup[0] = 1u << 27 | c.log2w << 10 | c.log2h << 5;
    c.texsetup[1] = w | inset[0] << 16, c.texsetup[2] = h | inset[1] << 16, c.texsetup[3] = 1;
    c.texsetup[4] = 1u << 28 | 6u << 23 | wraps[0] << 12 | wraps[1] << 10 | mf << 5 | (magf == abi::PipeFilter::kLinear ? 2u : 0u);
    c.texsetup[5] = c12_4096(bc[0]) << 12 | c12_4096(bc[1]), c.texsetup[6] = c12_4096(bc[2]) << 12 | c12_4096(bc[3]);
    c.tex13[0] = c.tex13[1] = s58(sm.lod_bias), c.tex13[2] = s58(sm.min_lod);
    c.tex13[3] = mip ? static_cast<uint32_t>(fm::min(fm::clamp(sm.max_lod, 0.0f, 15.0f), static_cast<float>(c.count - 1)) * 256.0f) & 0xfff : 0;
    for (uint32_t i = 0; i < kTexLevels; ++i)
        if (i < c.count) c.level[i][1] = kTexLevelFmt << 16 | tex_cols(fm::max(w >> i, 1u));
        else if (i <= lmax) c.level[i][1] = kTexLevelFmt << 16;
    return true;
}

// FbDev::fixed_exact: the state as the board draws it, no closest mode
bool vpro_fixed_exact(FbDev* self, const pipe::State& st) {
    return fixed_exact_by_notes(*self, [&] {
        Ctx c;
        build(dev_of(self), st, c, true);
    });
}

// FbDev::cpu_tex_view: the host copy of a level in rows, of blocks for BC1 - BC3
bool vpro_cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    Layout l;
    if (!t.driver_layout || t.depth != 1 || !tex_fmt_ok(t.fmt) || !layout(t.fmt, t.width, t.height, t.levels, l) || level >= l.n) return false;
    v.off = t.mem.vram + l.off[level], v.pitch = l.pitch[level], v.slice = uint64_t{v.pitch} * l.rows[level];
    v.width = fm::max(t.width >> level, 1u), v.height = fm::max(t.height >> level, 1u), v.fmt = t.fmt;
    return v.off + v.slice <= self->vram_bytes;
}

// --- board words ---

// The drawable of the GL paths with the flush and preamble (Mesa ody_emit_buffer); a window names its base in w3
void gl_buffer(VproDev* d, const Obj& o, uint32_t w2) {
    const uint32_t w[4] = {o.base, o.pitch16, w2, o.main ? o.base : 0};
    if (!__builtin_memcmp(w, d->cur_buf, sizeof(w))) return;
    put_n(d, kFlush);
    put(d, kCmdPreBuffer, kCmdBuffer, w[0], w[1], w[2], w[3]);
    put_n(d, kPre);
    __builtin_memcpy(d->cur_buf, w, sizeof(w));
}

uint32_t entry0(const VproDev* d) { return kGeEntry[d->hw.ge == 1][0]; }

// Program list, transform, texture matrix, SetProgram (Mesa ody_emit_ge). Window coordinates come in as they are:
// x and y + kBias, the depth row K_FAR z, W and the divisor 1
void ge_program(VproDev* d, uint32_t tex) {
    static constexpr float kComb[16] = {1, 0, 0, kBias, 0, 1, 0, kBias, 0, 0, static_cast<float>(kDepthScale), 0, 0, 0, 0, 1};
    put_n(d, kSync);
    put_n(d, kGeList[tex]);
    put(d, kGeSelComb, kGeMatrix);
    for (float v : kComb) put(d, f32(v));
    put(d, kGeSel1df, kGeVec1df, 0u, 0u, 0u, f32(1.0f), kGeSelComb);
    if (tex) {
        put(d, kGeSelTexMat, kGeMatrix);
        for (uint32_t i = 0; i < 16; ++i) put(d, f32(i % 5 ? 0.0f : 1.0f));
        put(d, kGeSelComb);
    }
    put_n(d, kGeStub);
    put_n(d, kGeStub);
    put_n(d, kGeTrailer);
    put_n(d, kGeEntry[tex]);
    d->hw.ge = static_cast<int32_t>(tex);
}

// The raster and texture words of c that the board does not hold (Mesa ody_emit_raster, ody_emit_tex)
void emit_state(VproDev* d, const Obj& o, const Ctx& c) {
    Hw3d& h = d->hw;
    const bool all = !h.valid;
    const uint32_t tex = c.tex ? 1 : 0;
    const bool tables = c.tex && (h.ge != 1 || !h.tables);
    if (h.ge != static_cast<int32_t>(tex)) ge_program(d, tex);
    gl_buffer(d, o, c.w2);
    put_n(d, kSync);
    if (all) put(d, kCmdStippleCtl, 0u, kCmdWidths, 0x80u, 0x80u, kCmdPolyMode, 0xau);
    auto one = [&](uint32_t reg, uint32_t& shadow, uint32_t v) {
        if (all || shadow != v) put(d, reg, v), shadow = v;
    };
    one(kCmdEnables, h.enables, c.enables);
    one(kCmdEnables2, h.enables2, c.enables2);
    one(kCmdDepthFunc, h.depthfunc, c.depthfunc);
    one(kCmdStencil, h.stencil, c.stencil);
    one(kCmdAlpha, h.alpha, c.alpha);
    one(kCmdAlu, h.logicop, c.logicop);
    if (all || __builtin_memcmp(h.blend, c.blend, sizeof(h.blend))) put(d, kCmdBlend, c.blend[0], c.blend[1], c.blend[2]), __builtin_memcpy(h.blend, c.blend, sizeof(h.blend));
    one(kCmdMasks, h.masks, c.masks);
    const uint32_t sc[2] = {sc_word(c.clip.x, c.clip.x + c.clip.w - 1), sc_word(c.clip.y, c.clip.y + c.clip.h - 1)};
    if (all || __builtin_memcmp(h.scissor, sc, sizeof(sc))) put(d, kCmdScissor, sc[0], sc[1]), __builtin_memcpy(h.scissor, sc, sizeof(sc));
    one(kCmdHeight, h.height, c.c_h);
    if ((c.enables & kEnStipple) && (all || __builtin_memcmp(h.stipple, c.stipple, sizeof(h.stipple)))) {
        put(d, kCmdStipple0);
        d->cmd.append(c.stipple, 16);
        put(d, kCmdStipple1);
        d->cmd.append(c.stipple + 16, 16);
        __builtin_memcpy(h.stipple, c.stipple, sizeof(h.stipple));
    }
    if (all || __builtin_memcmp(h.texenv, c.texenv, sizeof(h.texenv))) {
        put(d, kCmdTexEnv);
        d->cmd.append(c.texenv, 5);
        __builtin_memcpy(h.texenv, c.texenv, sizeof(h.texenv));
    }
    const bool levels = c.tex && __builtin_memcmp(h.level, c.level, sizeof(h.level));
    if (all || tables || levels || __builtin_memcmp(h.texsetup, c.texsetup, sizeof(h.texsetup)) || (c.tex && __builtin_memcmp(h.tex13, c.tex13, sizeof(h.tex13)))) {
        put_n(d, kSync);
        put(d, kCmdTexSetup);
        d->cmd.append(c.texsetup, 7);
        __builtin_memcpy(h.texsetup, c.texsetup, sizeof(h.texsetup));
        if (c.tex) {
            put(d, kCmdTexLod);
            d->cmd.append(c.tex13, 4);
            __builtin_memcpy(h.tex13, c.tex13, sizeof(h.tex13));
            // the constant LUT and the tables at an untextured -> textured change (Mesa ody_emit_tex, T)
            if (tables) {
                for (uint32_t i = 0; i < 16; ++i) {
                    put(d, kCmdTexLut + i);
                    for (uint32_t j = 0; j < 16; ++j) put(d, 16 * i + j < 128 ? (16 * i + j) << 17 : 0x00fff000u);
                }
                put(d, kCmdR3e, 0u, 0u, 0u, kCmdR3b, 0x1000u, 0u, 0x1000u, 0u, 0x1000u, 0u, 0x1000u, 0u);
                h.tables = true;
            }
            // all 64 entries: with only the changed ones a texture switch samples the texels before (Mesa, T)
            for (uint32_t i = 0; i < kTexLevels; ++i) put(d, kCmdTexLevel + i, c.level[i][0], c.level[i][1], c.level[i][2]);
            __builtin_memcpy(h.level, c.level, sizeof(h.level));
            put(d, kCmdR06, 0u, kCmdR18, kCmdTex1c, 0x00333333u, 0x03333aaau, 0x000002aau);
        }
    }
    h.valid = true;
    d->state_3d = true;
}

// The pixel path for depth or stencil words (Mesa ody_ds_draw_state, ody_emit_pixel_state); the drawable without
// w2 bit 29, the whole object in the scissor
void pixel_state(VproDev* d, const Obj& o, bool depth) {
    if (depth) put(d, kCmdDepthFunc, 7u);
    else put(d, kCmdStencil, kStencilDefault);
    put_n(d, kSync);
    put(d, kCmdSep, kCmdSep, kCmdSep, kCmdPixMode, 6u, 0u, 0u, 0u, 0u);
    put_n(d, kSync);
    put(d, kCmdPixFmt, kPixFmtWords, kCmdEnables, depth ? kEnPixDepth : kEnPixStencil, kCmdEnables2, kEn2);
    put_n(d, kFlush);
    put(d, kCmdPreBuffer, kCmdBuffer, o.base, o.pitch16, kBufFmt8, o.main ? o.base : 0u);
    put_n(d, kPre);
    put(d, kCmdTexSetup, 0u, 0u, 0u, 0u, 0x03640000u, 0u, 0u);
    put(d, kCmdBlend, 0u, 0u, 0u);
    put(d, kCmdTexEnv, 1u, 0u, 0u, 0u, 0u, kCmdR3e, 0u, 0u, 0u, kCmdR3b, 0x1000u, 0u, 0x1000u, 0u, 0x1000u, 0u, 0x1000u, 0u);
    put(d, kCmdR38);
    for (uint32_t i = 0; i < 16; ++i) put(d, 0u);
    put_n(d, kSync);
    put(d, kCmdR18);
    put_n(d, kSync);
    put(d, kCmdMasks, depth ? kMaskDepth : 0xffu << 12, kCmdScissor, sc_word(0, o.w - 1), sc_word(0, o.h - 1), kCmdR51, 1u, kCmdPolyMode, 0xau, kSectionPixel);
    d->cur_buf[0] = ~0u, d->hw.valid = false, d->state_3d = true;
}

// The GE section of the current program, the pixel mode off (Mesa ody_pixel_end_words); textures sync around it
void pixel_end(VproDev* d, bool tex) {
    if (tex) put_n(d, kSync);
    put(d, entry0(d));
    if (tex) put_n(d, kSync);
    put(d, kCmdSep, kCmdSep, kCmdSep, kCmdPixMode, 0u, 0u, 0u, 0u, 0u);
    put_n(d, kSync);
}

// --- depth and stencil: EyeZ24 words 00EEEEEE (w h), then stencil bytes (w h), both with rows from the bottom ---

uint64_t zs_bytes(uint32_t w, uint32_t h) { return uint64_t{w} * h * 5; }

Xfer gl_xfer(const Obj& o, uint32_t y, uint32_t w, uint32_t h, uint32_t fmt, uint32_t dir, bool read) {
    Xfer x;
    x.board = read ? kGlReadBuf : kGlDrawBuf, x.pitch16 = o.pitch16, x.y = y, x.w = w, x.h = h, x.fmt = fmt, x.dir = dir, x.bottom_up = true;
    return x;
}

// Host depth or stencil of the object to the board by the traced DrawPixels DEPTH and STENCIL path (3D reference 12n)
bool zs_load(VproDev* d, uint32_t i, bool depth) {
    Obj& o = d->objs[i];
    const Cache& z = o.zs;
    (void)select(d, &o, 1);
    pixel_state(d, o, depth);
    bool ok = true;
    if (depth) {
        HostRows hr;
        hr.off = z.off, hr.pitch = z.w * 4;
        ok = dma(d, gl_xfer(o, 0, z.w, z.h, kDepthDrawFmt, kZsDrawDir, false), hr);
    } else {
        const uint32_t rows = d->stage.bytes / (z.w * 4);
        const uint8_t* s = host(d, z.off + uint64_t{z.w} * z.h * 4);
        for (uint32_t r0 = 0; ok && r0 < z.h; r0 += rows) {
            const uint32_t n = z.h - r0 < rows ? z.h - r0 : rows;
            if (!idle(d)) return false;
            for (uint32_t k = 0; k < n * z.w; ++k) abi::wr_be32(d->stage.va + size_t{k} * 4, uint32_t{s[size_t{r0} * z.w + k]} << 16);
            HostRows hr;
            hr.stage = true, hr.pitch = z.w * 4;
            ok = dma(d, gl_xfer(o, z.h - r0 - n, z.w, n, kStencilDrawFmt, kZsDrawDir, false), hr);
        }
    }
    pixel_end(d, false);
    (depth ? o.z_ok : o.s_ok) = ok;
    return ok && !d->dead;
}

// The object i holds the depth and stencil at off; covered: the caller overwrites them whole
bool zs_bind(VproDev* d, uint32_t i, uint64_t off, uint32_t w, uint32_t h, PipeFmt fmt, bool cover_z, bool cover_s) {
    for (size_t k = 0; k < d->objs.size(); ++k) {
        Obj& p = d->objs[k];
        if (!p.live || !p.zs.used || (k == i && p.zs.off == off && p.zs.w == w && p.zs.h == h && p.zs.fmt == fmt)) continue;
        if (k != i && p.zs.off != off) continue;
        if (!flush_zs(d, static_cast<uint32_t>(k))) return false;
        p.zs = Cache{}, p.z_ok = p.s_ok = false;
        if (!p.main && !p.color.used) obj_free(d, static_cast<uint32_t>(k));
    }
    Obj& o = d->objs[i];
    if (w > o.w || h > o.h) return false;
    if (!o.zs.used) {
        o.zs.used = true, o.zs.off = off, o.zs.pitch = w * 5, o.zs.w = w, o.zs.h = h, o.zs.fmt = fmt;
        o.z_ok = o.s_ok = false;
    }
    if (cover_z) o.z_ok = true;
    if (cover_s || fmt != PipeFmt::kZ24UnormS8Uint) o.s_ok = true;
    if (!o.z_ok && !zs_load(d, i, true)) return false;
    if (!o.s_ok && !zs_load(d, i, false)) return false;
    o.used_at = ++d->clock;
    return true;
}

// The colour object of a target with rows [y0, y1) current; zs: depth and stencil attached
int32_t target(VproDev* d, const Ctx& c, uint32_t y0, uint32_t y1, bool covered) {
    const int32_t i = color_obj(d, c.c_off, c.c_pitch, c.c_fmt, c.c_w, c.c_h, true);
    if (i < 0 || !color_rows(d, static_cast<uint32_t>(i), y0, y1, covered)) return -1;
    d->objs[i].used_at = ++d->clock;
    return i;
}

// --- textures ---

int32_t tex_find(VproDev* d, const pipe::Texture& t, uint32_t first, uint32_t count) {
    for (size_t i = 0; i < d->texs.size(); ++i) {
        const TexObj& o = d->texs[i];
        if (o.live && o.off == t.mem.vram && o.fmt == t.fmt && o.w == t.width && o.h == t.height && o.levels == t.levels && o.first == first && o.count == count)
            return static_cast<int32_t>(i);
    }
    return -1;
}

// The upload pixel state into a level (Mesa ody_tex_pio_state, texture reference 1.4, T): the null clip, the level as
// the drawable
void tex_state(VproDev* d, uint32_t addr, uint32_t cols, uint32_t w, uint32_t h) {
    put_n(d, kFlush);
    put(d, kCmdUnitSel, 0x00120000u, kCmdSep, kCmdSep, kCmdSep, kCmdPixMode, 2u, 0u, 0u, 0u, 0u);
    put_n(d, kSync);
    put(d, kCmdPixFmt, kPixFmtTex, kCmdEnables, 0u, kCmdEnables2, 0x2400u);
    put_n(d, kFlush);
    put(d, kCmdOrigin, 0u, 0u, kCmdBounds, 0u, 0x00ffffffu, 0u, 0u, 0u, 0u, 0u, 0u, kCmdDidCmp, 0u, 0u);
    put(d, kCmdBuffer, addr, cols, kTexBufFmt, 0u);
    put_n(d, kPre);
    put(d, kCmdTexSetup, 0u, 0u, 0u, 0u, 0x03644000u, 0u, 0u, kCmdBlend, 0u, 0u, 0u);
    put(d, kCmdTexEnv, 1u, 0u, 0u, 0u, 0u, kCmdR3e, 0u, 0u, 0u, kCmdR3b, 0x1000u, 0u, 0x1000u, 0u, 0x1000u, 0u, 0x1000u, 0u);
    put(d, kCmdR38);
    for (uint32_t i = 0; i < 16; ++i) put(d, 0u);
    put_n(d, kSync);
    put(d, kCmdR18);
    put_n(d, kSync);
    put(d, kCmdMasks, 0x01ffffffu, kCmdScissor, w, h, kCmdR51, 1u, kCmdPolyMode, 0xau, kSectionPixel);
    // the clip of the selected drawable goes again at the next select
    d->sel_d = ~0u, d->sel_clip = true, d->cur_buf[0] = ~0u, d->hw.valid = false, d->state_3d = true;
}

// Levels [first, first + count) of t in texture memory, by texture DMA from host RGBA or BGRA rows, other formats
// converted through the staging buffer
bool tex_load(VproDev* d, const pipe::Texture& t, uint32_t first, uint32_t count, uint64_t keep, int32_t& index) {
    Layout l;
    if (!layout(t.fmt, t.width, t.height, t.levels, l) || t.mem.vram + l.off[l.n] > d->base.vram_bytes) return false;
    int32_t i = tex_find(d, t, first, count);
    if (i >= 0 && d->texs[i].loaded) {
        d->texs[i].used_at = ++d->clock;
        return index = i, true;
    }
    // drawn levels go to host memory first
    for (size_t k = 0; k < d->objs.size(); ++k) {
        const Obj& o = d->objs[k];
        if (o.live && o.color.used && o.color.dirty() && o.color.off < t.mem.vram + l.off[l.n] && t.mem.vram < o.color.end() && !flush_obj(d, static_cast<uint32_t>(k)))
            return false;
    }
    if (i < 0) {
        uint32_t units = 0, at[kTexLevels];
        for (uint32_t k = 0; k < count; ++k) at[k] = units, units += level_units(fm::max(t.width >> (first + k), 1u), fm::max(t.height >> (first + k), 1u));
        uint32_t base = 0;
        while (!board_alloc(d, units, 0x400, base))
            if (!evict_one(d, keep)) return false;
        size_t s = 0;
        while (s < d->texs.size() && d->texs[s].live) ++s;
        if (s == d->texs.size() && !d->texs.push(TexObj{})) {
            board_free(d, base, units);
            return false;
        }
        TexObj& o = d->texs[s];
        o = TexObj{};
        o.live = true, o.off = t.mem.vram, o.bytes = l.off[l.n], o.fmt = t.fmt, o.w = t.width, o.h = t.height, o.levels = t.levels;
        o.first = first, o.count = count, o.base = base, o.units = units;
        __builtin_memcpy(o.level_at, at, count * sizeof(at[0]));
        i = static_cast<int32_t>(s);
    }
    TexObj& o = d->texs[i];
    const bool direct = t.fmt == PipeFmt::kB8G8R8A8Unorm || t.fmt == PipeFmt::kR8G8B8A8Unorm;
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t lv = first + k, w = fm::max(t.width >> lv, 1u), h = fm::max(t.height >> lv, 1u), addr = o.base + o.level_at[k], cols = tex_cols(w);
        tex_state(d, addr, cols, w, h);
        Xfer x;
        x.board = addr, x.pitch16 = cols, x.w = w, x.fmt = kTexFmt;
        bool ok = true;
        if (direct) {
            HostRows hr;
            hr.off = t.mem.vram + l.off[lv], hr.pitch = l.pitch[lv];
            x.h = h, x.dir = t.fmt == PipeFmt::kB8G8R8A8Unorm ? kTexDirBgra : kTexDirRgba;
            ok = dma(d, x, hr);
        } else {
            uint32_t rows = d->stage.bytes / (w * 4);
            rows = l.bw > 1 && rows > 4 ? rows & ~3u : rows;
            x.dir = kTexDirRgba;
            for (uint32_t y = 0; ok && y < h; y += rows) {
                const uint32_t n = h - y < rows ? h - y : rows;
                if (!idle(d)) return false;
                level_rgba(host(d, t.mem.vram + l.off[lv]), l, lv, t.fmt, w, y, n, d->stage.va);
                HostRows hr;
                hr.stage = true, hr.pitch = w * 4;
                x.y = y, x.h = n;
                ok = dma(d, x, hr);
            }
        }
        pixel_end(d, true);
        if (!ok) return false;
    }
    o.loaded = true, o.used_at = ++d->clock;
    index = i;
    return !d->dead;
}

// --- draws ---

bool vpro_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    VproDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "VPro: board locked up");
    Ctx c;
    if (!build(d, st, c, b.fill)) return false;
    if (c.none || b.verts < 3) return true;
    // the rectangle the triangles touch
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (uint32_t i = 0; i < b.verts; ++i) {
        const tnl::Vertex& v = b.vertex(i);
        x0 = fm::min(x0, v.x), y0 = fm::min(y0, v.y), x1 = fm::max(x1, v.x), y1 = fm::max(y1, v.y);
    }
    const int32_t rx0 = fm::max(static_cast<int32_t>(fm::floor(x0)) - 1, static_cast<int32_t>(c.clip.x));
    const int32_t ry0 = fm::max(static_cast<int32_t>(fm::floor(y0)) - 1, static_cast<int32_t>(c.clip.y));
    const int32_t rx1 = fm::min(static_cast<int32_t>(fm::ceil(x1)) + 1, static_cast<int32_t>(c.clip.x + c.clip.w));
    const int32_t ry1 = fm::min(static_cast<int32_t>(fm::ceil(y1)) + 1, static_cast<int32_t>(c.clip.y + c.clip.h));
    // triangles beyond the target go to the board too, which clips them
    const bool any = rx0 < rx1 && ry0 < ry1;
    const uint32_t ux0 = static_cast<uint32_t>(rx0), uy0 = static_cast<uint32_t>(ry0), ux1 = any ? static_cast<uint32_t>(rx1) : ux0, uy1 = any ? static_cast<uint32_t>(ry1) : uy0;

    const uint64_t keep = d->clock + 1;
    const int32_t i = target(d, c, uy0 < c.c_h ? uy0 : c.c_h, uy1 < c.c_h ? uy1 : c.c_h, false);
    if (i < 0) return pipe_decline(*self, "VPro: colour target object");
    if (c.zs) {
        if (d->objs[i].main) return pipe_decline(*self, "VPro: depth buffer of the shown surface");
        if (!zs_bind(d, static_cast<uint32_t>(i), c.z_off, c.z_w, c.z_h, c.z_fmt, false, false)) return pipe_decline(*self, "VPro: depth buffer object");
    }
    if (c.tex) {
        int32_t ti;
        if (!tex_load(d, *c.t, c.first, c.count, keep, ti)) return pipe_decline(*self, "VPro: texture memory");
        for (uint32_t k = 0; k < c.count; ++k) c.level[k][0] = d->texs[ti].base + d->texs[ti].level_at[k];
    }
    // a texture the target overlaps goes stale
    for (TexObj& t : d->texs)
        if (t.live && t.off < c.c_off + uint64_t{c.c_pitch} * c.c_h && c.c_off < t.off + t.bytes) t.loaded = false;
    Obj& o = d->objs[i];
    (void)select(d, &o, 1);
    emit_state(d, o, c);

    put(d, kCmdBegin, kPrimTris);
    for (uint32_t k = 0; k + 3 <= b.verts; k += 3) {
        // colour, projective coordinates times 1/w (the board divides by q per pixel, I) and depth, all linear on the
        // screen: their planes go back to the pixel centre from the sample point kTie right of and below it
        float at[3][9];
        for (uint32_t j = 0; j < 3; ++j) {
            const tnl::Vertex& v = b.vertex(k + j);
            const uint32_t argb = c.sum ? tnl::color_with_spec(v) : v.argb;
            for (uint32_t m = 0; m < 4; ++m) at[j][m] = static_cast<float>(argb >> (m == 3 ? 24 : 16 - 8 * m) & 255) / 255.0f;
            const float* tc = c.tex ? b.tex(k + j, 0) : nullptr;
            for (uint32_t m = 0; m < 4; ++m) at[j][4 + m] = tc ? tc[m] * v.rhw : 0.0f;
            at[j][8] = fm::clamp(v.z, 0.0f, 1.0f);
        }
        const tnl::Vertex &p0 = b.vertex(k), &p1 = b.vertex(k + 1), &p2 = b.vertex(k + 2);
        const double ax = double(p1.x) - p0.x, ay = double(p1.y) - p0.y, bx = double(p2.x) - p0.x, by = double(p2.y) - p0.y, den = ax * by - bx * ay;
        const double w1 = den != 0.0 ? (by - bx) / den * kTie : 0.0, w2 = den != 0.0 ? (ax - ay) / den * kTie : 0.0;
        float shift[9];
        for (uint32_t m = 0; m < 9; ++m) shift[m] = static_cast<float>((double(at[1][m]) - at[0][m]) * w1 + (double(at[2][m]) - at[0][m]) * w2);
        for (uint32_t j = 0; j < 3; ++j) {
            const tnl::Vertex& v = b.vertex(k + j);
            const float* a = at[j];
            put(d, kCmdColor4f, f32(a[0] - shift[0]), f32(a[1] - shift[1]), f32(a[2] - shift[2]), f32(a[3] - shift[3]));
            if (c.tex) put(d, kCmdTexCoord4f, f32(a[4] - shift[4]), f32(a[5] - shift[5]), f32(a[6] - shift[6]), f32(a[7] - shift[7]));
            put(d, kCmdVertex4f, f32(v.x), f32(v.y), f32(a[8] - shift[8]), f32(1.0f));
        }
    }
    put(d, kCmdEnd);
    d->triangles += b.verts / 3;
    if (any) o.color.touch(ux0, uy0, ux1, uy1);
    if (any && (c.z_write || c.s_write)) o.zs.touch(ux0, uy0, ux1, uy1);
    if (d->cmd.size() > 16384 && !submit(d)) return false;
    return !d->dead;
}

// Colour, depth and stencil by CLEAR_RECT with the clear pass of Mesa ody_clear_pass (3D reference 12n, T)
bool vpro_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& clr) {
    VproDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "VPro: board locked up");
    const bool all = clr.mask & abi::kPipeClearNoMasks;
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*self, "VPro: clear without a colour target");
    Ctx c;
    const pipe::Surface& cs = st.color[0];
    if (!color_at(cs, c.c_off, c.c_pitch)) return pipe_decline(*self, "VPro: clear target", static_cast<uint32_t>(cs.fmt));
    c.c_w = cs.width, c.c_h = cs.height, c.c_fmt = cs.fmt;
    const bool c565 = cs.fmt == PipeFmt::kB5G6R5Unorm;
    pipe::Rect r;
    if (!fixed::clip_rect(st, c.c_w, c.c_h, r)) return true;
    uint32_t cm = (clr.mask & abi::kPipeClearColor) ? (all ? 15u : st.blend[0].color_mask) : 0u;
    // a 565 target keeps alpha 1 on the board
    if (c565 && (cm & 7u)) cm |= 8u;
    const bool zs = st.zs.valid() && zs_at(st.zs, c.z_off, c.z_w, c.z_h);
    const bool depth = zs && (clr.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write);
    const uint32_t sm = zs && st.zs.fmt == PipeFmt::kZ24UnormS8Uint && (clr.mask & abi::kPipeClearStencil) ? (all ? 0xffu : st.ds.front.writemask) : 0u;
    if (!cm && !depth && !sm) return true;
    if (st.zs.valid() && ((clr.mask & abi::kPipeClearDepth) || (clr.mask & abi::kPipeClearStencil)) && !zs) return pipe_decline(*self, "VPro: depth buffer layout");
    const bool whole = !r.x && !r.y && r.w == c.c_w && r.h == c.c_h;
    const int32_t i = target(d, c, r.y, r.y + r.h, cm == 15u && r.x == 0 && r.w == c.c_w);
    if (i < 0) return pipe_decline(*self, "VPro: colour target object");
    Obj& o = d->objs[i];
    if (depth || sm) {
        if (o.main) return pipe_decline(*self, "VPro: depth buffer of the shown surface");
        const bool zwhole = whole && r.w == c.z_w && r.h == c.z_h;
        if (!zs_bind(d, static_cast<uint32_t>(i), c.z_off, c.z_w, c.z_h, st.zs.fmt, depth && zwhole, sm == 0xff && zwhole)) return pipe_decline(*self, "VPro: depth buffer object");
    }
    (void)select(d, &o, 1);
    if (d->hw.ge < 0) ge_program(d, 0);
    const uint32_t sc[2] = {sc_word(r.x, r.x + r.w - 1), sc_word(r.y, r.y + r.h - 1)};
    const uint32_t stencil = 7u << 25 | 2u << 22 | 2u << 19 | 2u << 16 | 0xffu << 8 | clr.stencil;
    const uint32_t masks = cm << 20 | (depth ? kMaskDepth : 0u) | sm << 12;
    put_n(d, kSync);
    put(d, kCmdScissor, sc[0], sc[1], kCmdDepthFunc, 7u, kCmdStencil, stencil, kCmdPolyMode, 0xau, kCmdEnables, kEnClear, kCmdEnables2, kEn2);
    gl_buffer(d, o, kBufFmt8 | kBufNoDstRead);
    put(d, kCmdMasks, masks);
    float col[4];
    for (uint32_t k = 0; k < 4; ++k) col[k] = fm::clamp(clr.color[k], 0.0f, 1.0f);
    if (c565) col[3] = 1.0f;
    const uint32_t z = f32(static_cast<float>(kDepthScale * fm::clamp(clr.depth, 0.0f, 1.0f)));
    put(d, kCmdBegin, kPrimQuads, kCmdClearRect, f32(col[0]), f32(col[1]), f32(col[2]), f32(col[3]), f32(static_cast<float>(r.x)), f32(static_cast<float>(r.y)), z);
    put(d, f32(static_cast<float>(r.x + r.w)), f32(static_cast<float>(r.y + r.h)), z, kCmdEnd);
    put_n(d, kSync);
    Hw3d& h = d->hw;
    __builtin_memcpy(h.scissor, sc, sizeof(sc));
    h.depthfunc = 7, h.stencil = stencil, h.enables = kEnClear, h.enables2 = kEn2, h.masks = masks, d->state_3d = true;
    if (cm) o.color.touch(r.x, r.y, r.x + r.w, r.y + r.h);
    if (depth || sm) o.zs.touch(r.x, r.y, r.x + r.w, r.y + r.h);
    ++d->clears;
    return !d->dead;
}

// --- texture memory of gpu-srv: levels in linear rows of their format, depth and stencil in the zs layout ---

uint64_t vpro_pipe_tex_size(FbDev* self, const pipe::Texture& t) {
    const VproDev* d = dev_of(self);
    if (t.depth != 1 || t.samples > 1 || (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D)) return 0;
    if (zs_fmt(t.fmt)) return t.levels == 1 && t.width <= 4096 && t.height <= 4096 ? zs_bytes(t.width, t.height) : 0;
    Layout l;
    if (!tex_fmt_ok(t.fmt) || !fixed::pow2(t.width) || !fixed::pow2(t.height) || t.width > d->max_tex || t.height > d->max_tex ||
        t.levels > fixed::log2_floor(t.width > t.height ? t.width : t.height) + 1 || !layout(t.fmt, t.width, t.height, t.levels, l))
        return 0;
    return l.off[l.n];
}

uint64_t vpro_pipe_zs_size(FbDev*, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t) { return zs_fmt(fmt) && w <= 4096 && h <= 4096 ? zs_bytes(w, h) : 0; }

// Depth texels of the gpu-srv formats to and from the zs layout
void zs_rows(VproDev* d, const pipe::Texture& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    const uint32_t tw = t.width, th = t.height;
    uint8_t* z = host(d, t.mem.vram);
    uint8_t* s = z + uint64_t{tw} * th * 4;
    const bool z16 = t.fmt == PipeFmt::kZ16Unorm;
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            const size_t at = size_t{th - 1 - (y + j)} * tw + x + i;
            uint8_t* p = data + (size_t{j} * w + i) * (z16 ? 2 : 4);
            if (!write) {
                const uint32_t u = unorm24(abi::rd_be32(z + at * 4));
                const uint32_t v = z16 ? (u * 65535u + 8388607u) / 16777215u : u | uint32_t{s[at]} << 24;
                __builtin_memcpy(p, &v, z16 ? 2 : 4);
                continue;
            }
            uint32_t v = 0;
            __builtin_memcpy(&v, p, z16 ? 2 : 4);
            const double depth = z16 ? (v & 0xffff) / 65535.0 : (v & 0xffffff) / 16777215.0;
            abi::wr_be32(z + at * 4, depth_word(depth));
            if (!z16) s[at] = static_cast<uint8_t>(v >> 24);
        }
}

// EyeZ24 words as the software pipe takes them (FbDev::pipe_zs_words), the stencil of Z24S8 in bits 31:24 of the CPU's
// word only; the board has words 00EEEEEE and a stencil plane (mesa-remeber odyssey_depth.c:38, :325, :329)
uint32_t eyez24_enc(float z) { return depth_word(z); }
float eyez24_dec(uint32_t w) { return w & 0xffffff ? static_cast<float>(eyez24_value(w) / kDepthScale) : 0.0f; }
const pipe::DepthCodec kEyeZ24S8{eyez24_enc, eyez24_dec, 0xffffffu, 24, 8, true}, kEyeZ24{eyez24_enc, eyez24_dec, 0xffffffu, 0, 0, true};

// FbDev::pipe_zs_words: rows of the host planes from the top, depth and stencil in one word
const pipe::DepthCodec* vpro_pipe_zs_words(FbDev* self, const pipe::Texture& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t* words, bool write) {
    VproDev* d = dev_of(self);
    const uint32_t tw = t.width, th = t.height;
    const uint64_t size = zs_bytes(tw, th);
    if (!zs_fmt(t.fmt) || !(t.driver_zs || t.driver_layout) || x + w > tw || y + h > th || t.mem.vram + size > d->base.vram_bytes) return nullptr;
    hw_wait_idle_hook(self);
    uint8_t* z = host(d, t.mem.vram);
    uint8_t* s = z + uint64_t{tw} * th * 4;
    const bool z24 = t.fmt == PipeFmt::kZ24UnormS8Uint;
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            const size_t at = size_t{th - 1 - (y + j)} * tw + x + i;
            uint32_t& v = words[size_t{j} * w + i];
            if (!write) {
                v = (abi::rd_be32(z + at * 4) & 0xffffff) | (z24 ? uint32_t{s[at]} << 24 : 0u);
                continue;
            }
            abi::wr_be32(z + at * 4, v & 0xffffff);
            if (z24) s[at] = static_cast<uint8_t>(v >> 24);
        }
    if (write) cpu_wrote(d, t.mem.vram, size);
    return d->dead ? nullptr : z24 ? &kEyeZ24S8 : &kEyeZ24;
}

bool tex_rows(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data,
              bool write) {
    VproDev* d = dev_of(self);
    if (layer || !w || !h) return false;
    hw_wait_idle_hook(self);
    uint64_t start, size;
    if (zs_fmt(t.fmt) && (t.driver_zs || t.driver_layout)) {
        size = zs_bytes(t.width, t.height);
        if (level || x + w > t.width || y + h > t.height || t.mem.vram + size > d->base.vram_bytes) return false;
        zs_rows(d, t, x, y, w, h, data, write);
        start = t.mem.vram;
    } else {
        Layout l;
        if (!t.driver_layout || !layout(t.fmt, t.width, t.height, t.levels, l) || level >= l.n) return false;
        const uint32_t bx = x / l.bw, by = y / l.bw, bw = (w + l.bw - 1) / l.bw, bh = (h + l.bw - 1) / l.bw, row = bw * l.bb;
        start = t.mem.vram + l.off[level] + uint64_t{by} * l.pitch[level] + bx * l.bb;
        size = uint64_t{bh - 1} * l.pitch[level] + row;
        if (by + bh > l.rows[level] || bx * l.bb + row > l.pitch[level] || start + size > d->base.vram_bytes) return false;
        for (uint32_t j = 0; j < bh; ++j) {
            uint8_t* m = host(d, start + uint64_t{j} * l.pitch[level]);
            if (write) __builtin_memcpy(m, data + size_t{j} * row, row);
            else __builtin_memcpy(data + size_t{j} * row, m, row);
        }
    }
    if (write) cpu_wrote(d, start, size);
    return !d->dead;
}

bool vpro_pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    return tex_rows(self, t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool vpro_pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    return tex_rows(self, t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size in linear rows by the 2D engine's 0x2031 between board objects
bool vpro_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x,
                    bool mirror_y) {
    VproDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "VPro: board locked up");
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (!ds.pitch || !ss.pitch || ds.driver_zs || ss.driver_zs || ds.tiling || ss.tiling || ds.samples > 1 || ss.samples > 1 || !color_fmt_ok(ds.fmt))
        return pipe_decline(*self, "blit: layout");
    if (!dr.w || !dr.h) return true;
    leave_3d(d);
    int32_t si = color_obj(d, ss.mem.vram, ss.pitch, ss.fmt, ss.width, sr.y + sr.h, false);
    if (si >= 0) d->objs[si].used_at = ++d->clock;
    const int32_t di = color_obj(d, ds.mem.vram, ds.pitch, ds.fmt, ds.width, dr.y + dr.h, true);
    if (di < 0 || !color_rows(d, static_cast<uint32_t>(di), dr.y, dr.y + dr.h, !dr.x && dr.w == d->objs[di].color.w)) return pipe_decline(*self, "blit: object");
    d->objs[di].used_at = ++d->clock;
    // the destination's claim may have flushed and dropped the source
    si = color_obj(d, ss.mem.vram, ss.pitch, ss.fmt, ss.width, sr.y + sr.h, false);
    if (si >= 0 && !color_rows(d, static_cast<uint32_t>(si), sr.y, sr.y + sr.h, false)) return pipe_decline(*self, "blit: object");
    d->objs[di].color.touch(dr.x, dr.y, dr.x + dr.w, dr.y + dr.h);
    const uint32_t cpp = pipe::fmt_info(ss.fmt).bytes;
    const bool ok = si >= 0 ? copy(d, static_cast<uint32_t>(si), sr.x, sr.y, static_cast<uint32_t>(di), dr.x, dr.y, dr.w, dr.h)
                            : put_color(d, d->objs[di], host(d, ss.mem.vram + uint64_t{sr.y} * ss.pitch + sr.x * cpp), ss.pitch, ss.fmt, dr.x, dr.y, dr.w, dr.h);
    return ok || pipe_decline(*self, "blit: 2D engine");
}

void vpro_pipe_caps(FbDev* self, abi::PipeCaps& c) {
    const VproDev* d = dev_of(self);
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = d->max_tex, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = f32(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kAdd) | bit(PipeEnvOp::kInterpolate);
    c.blend_src = factor_bits(blend_src), c.blend_dst = factor_bits(blend_dst);
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd) | bit(abi::PipeBlendEq::kSubtract) | bit(abi::PipeBlendEq::kReverseSubtract) | bit(abi::PipeBlendEq::kMin) |
                  bit(abi::PipeBlendEq::kMax);
    c.stencil_ops = bit(PipeStencilOp::kKeep) | bit(PipeStencilOp::kZero) | bit(PipeStencilOp::kReplace) | bit(PipeStencilOp::kIncrSat) |
                    bit(PipeStencilOp::kDecrSat) | bit(PipeStencilOp::kInvert);
    c.tex_wraps = bit(PipeWrap::kRepeat) | bit(PipeWrap::kClampToEdge) | bit(PipeWrap::kClampToBorder) | bit(PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedPolyStipple | abi::kPipeFixedColorMask;
}

uint32_t vpro_pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (tex_fmt_ok(f)) c |= abi::kFmtCapFilter;
    if (f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kB5G6R5Unorm) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return zs_fmt(f) ? c | abi::kFmtCapRender : c;
}

} // namespace

// Depth and stencil the board holds newer go back to the host planes by the traced ReadPixels DEPTH / STENCIL words
// (3D reference 12n); whole rows, IRIX never reads with a host gap
bool flush_zs(VproDev* d, uint32_t i) {
    Obj& o = d->objs[i];
    Cache& z = o.zs;
    if (!z.used || !z.dirty() || d->dead) {
        z.clean();
        return !d->dead;
    }
    const uint32_t y0 = z.dy0, y1 = z.dy1 < z.h ? z.dy1 : z.h;
    z.clean();
    if (y0 >= y1) return true;
    (void)select(d, &o, 1);
    bool ok = true;
    if (o.z_ok) {
        HostRows hr;
        hr.off = z.off + uint64_t{z.h - y1} * z.w * 4, hr.pitch = z.w * 4;
        ok = dma(d, gl_xfer(o, y0, z.w, y1 - y0, kDepthReadFmt, kDepthReadDir, true), hr);
    }
    if (ok && o.s_ok && z.fmt == PipeFmt::kZ24UnormS8Uint) {
        HostRows hr;
        hr.off = z.off + uint64_t{z.w} * z.h * 4 + uint64_t{z.h - y1} * z.w, hr.pitch = z.w;
        ok = dma(d, gl_xfer(o, y0, z.w, y1 - y0, kStencilReadFmt, kStencilReadDir, true), hr);
    }
    ++d->readbacks;
    return ok && !d->dead;
}

void leave_3d(VproDev* d) {
    if (d->state_3d) x_restore(d);
}

void tex_free(VproDev* d, uint32_t i) {
    TexObj& t = d->texs[i];
    if (!t.live) return;
    board_free(d, t.base, t.units);
    t = TexObj{};
}

void init_pipe(FbDev& b) {
    VproDev* d = dev_of(&b);
    // 512 below 128 MiB, 2048 at 128 MiB (variants reference 3.2, Mesa)
    d->max_tex = d->mem_bytes >= (uint64_t{128} << 20) ? 2048 : 512;
    // the 12-bit range of the scissor and clip words, no guard band (I)
    b.tnl_coord_min = 0.0f, b.tnl_coord_max = 4095.0f;
    b.pipe_caps = vpro_pipe_caps, b.pipe_fmt_caps = vpro_pipe_fmt_caps;
    b.pipe_tex_size = vpro_pipe_tex_size, b.pipe_tex_write = vpro_pipe_tex_write, b.pipe_tex_read = vpro_pipe_tex_read;
    b.pipe_zs_size = vpro_pipe_zs_size;
    b.pipe_clear = vpro_pipe_clear, b.pipe_blit = vpro_pipe_blit, b.draw_tris = vpro_draw_tris;
    b.fixed_exact = vpro_fixed_exact, b.cpu_tex_view = vpro_cpu_tex_view, b.pipe_zs_words = vpro_pipe_zs_words;
}

} // namespace fb::vpro
