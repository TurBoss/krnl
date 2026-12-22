// SGI VPro (Odyssey) card model, GL paths: the GE program and transform, triangles through the raster engine's
// fragment operations, CLEAR_RECT, depth and stencil pixel DMA of the 8-byte pixels, texture DMA and sampling
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Words and their meaning from the Mesa odyssey driver and the 3D and texture references. Where these leave the
// behaviour open the model takes one reading and names it (I): the divisor of the 1DF vector, per-pixel division
// by q, quantized incoming depth, alpha compared in 12 bits, the stencil pattern rows from 0x10456, the level of
// detail and minification from the smallest level of detail only, destination reads of w2 bit 29 beyond depth and
// stencil. Fog is not modelled: drawing with it fails.

#pragma once

#include <cmath>
#include <cstring>

namespace emu {

namespace gl {

inline float uif(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}
inline uint32_t fbits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
// EyeZ24: exponent - 0x60 in 23..18, the upper 18 mantissa bits (texture reference 3.1)
inline uint32_t eyez24(float v) {
    const uint32_t u = fbits(v), e = u >> 23 & 0xff;
    if (u >> 31 || e < 0x60) return 0;
    return (e - 0x60 > 0x3f ? 0x3f : e - 0x60) << 18 | (u & 0x7fffff) >> 5;
}
inline bool compare(uint32_t f, double a, double b) { // GL order: a incoming, b stored
    switch (f & 7) {
    case 0: return false;
    case 1: return a < b;
    case 2: return a == b;
    case 3: return a <= b;
    case 4: return a > b;
    case 5: return a != b;
    case 6: return a >= b;
    default: return true;
    }
}
inline float c12(uint32_t v) { return static_cast<float>(v & 0xfff) / 4095.0f; }
inline float s58(uint32_t v) { return static_cast<float>(v & 0x2000 ? static_cast<int32_t>(v & 0x3fff) - 0x4000 : static_cast<int32_t>(v & 0x3fff)) / 256.0f; }
inline uint32_t unorm8(float v) { return static_cast<uint32_t>(std::lround(std::min(std::max(v, 0.0f), 1.0f) * 255.0f)); }
inline uint32_t cols(uint32_t w) { return w / kTilePx < 2 ? 2 : w / kTilePx; }

constexpr uint32_t kListPlain[3] = {0x41e, 0x203, 0x462}, kListTex[3] = {0x437, 0x203, 0x462};
constexpr uint32_t kEntryPlain = 0xd6, kEntryTex = 0xf3, kSectionPixel = 0x12f;
// The enables the model draws with: base, polygon stipple, alpha test, stencil, depth, blend, logic op
constexpr uint32_t kEnModel = 0x02002200 | 1u << 4 | 1u << 14 | 1u << 15 | 1u << 16 | 1u << 17 | 1u << 20;

} // namespace gl

// Microcode records of SetProgram (Mesa ody_ge_put_trailer): the 0x27 word of target 0 or 0x462 and up to six 0x40
// halfwords; the IRIX chains have them (reverse notes), the header table does not
inline bool Card::ge_record(uint32_t w) {
    if (ge_half && (w & ~0x1f8003ffu) == 0x40008000u) return --ge_half, true;
    ge_half = 0;
    if (w != 0x27008000u && w != 0x27808062u) return false;
    // the unit reset of the X state: GL sets its program again
    if (w == 0x27008000u) ge_set = false;
    ge_half = 6;
    return true;
}

inline uint32_t& Card::tex_word(uint64_t a) {
    static uint32_t none;
    if (a % 4 || a + 4 > mem_bytes) {
        fail("texel at %llx beyond board memory", static_cast<unsigned long long>(a));
        return none = 0;
    }
    return a & 4 ? color[a / 8] : zs[a / 8];
}

inline bool Card::gl_execute(uint32_t h, const uint32_t* a) {
    const uint32_t op = h >> 24, tgt = (h & 0x3ff) | (h >> 13 & 0x400);
    // GE control words without payload
    if ((h & 0x7c00) == 0 && (h & 0x8000) && op >= 0x28 && op <= 0x60) {
        switch (op) {
        case 0x28: ge_index = tgt; return true;
        case 0x60:
            if (ge_index > 2) fail("program word %08x at list index %u", h, ge_index);
            else ge_list[ge_index] = tgt;
            ge_set = false, ge_step = 0;
            return true;
        case 0x29:
            if (tgt == 0x203) {
                ge_step = 1;
                return true;
            }
            ge_section = tgt;
            if (ge_step == 4) {
                const bool plain = !memcmp(ge_list, gl::kListPlain, sizeof(ge_list)), tex = !memcmp(ge_list, gl::kListTex, sizeof(ge_list));
                ge_set = (plain && tgt == gl::kEntryPlain) || (tex && tgt == gl::kEntryTex);
            }
            ge_step = 0;
            return true;
        case 0x33:
            if (h == 0x33008002u && ge_step == 1) ge_step = 2;
            else if (h == 0x33008000u && ge_step == 3) ge_step = 4;
            return true;
        case 0x34: ge_sel = tgt; return true;
        default: return false;
        }
    }
    switch (h) {
    case 0x90808800u:
        if (ge_step == 2) ge_step = 3;
        return true;
    case kGeMatrix:
        if (ge_sel != 0 && ge_sel != 0x14) fail("matrix into GE selection %x", ge_sel);
        for (int i = 0; i < 16; ++i) (ge_sel ? texmat : comb)[i] = gl::uif(a[i]);
        return true;
    case kGeVec1df:
        if (ge_sel != 0x10) fail("1DF vector into GE selection %x", ge_sel);
        for (int i = 0; i < 4; ++i) v1df[i] = gl::uif(a[i]);
        return true;
    case kCmdDepthFunc: depthfunc = a[0]; return true;
    case kCmdStencil: stencil = a[0]; return true;
    case kCmdAlpha: alpha = a[0]; return true;
    case kCmdMasks: masks = a[0]; return true;
    case kCmdScissor: scissor[0] = a[0], scissor[1] = a[1]; return true;
    case kCmdHeight: height = a[0]; return true;
    case kCmdPolyMode: polymode = a[0]; return true;
    case kCmdPixMode: pixmode = a[0]; return true;
    case kCmdPixFmt: pixfmt = a[0]; return true;
    case kCmdTexEnv: std::copy(a, a + 5, texenv); return true;
    case kCmdTexSetup: std::copy(a, a + 7, texsetup); return true;
    case kCmdTexLod: std::copy(a, a + 4, tex13); return true;
    case kCmdColor4f:
        for (int i = 0; i < 4; ++i) cur_col[i] = gl::uif(a[i]);
        return true;
    case kCmdTexCoord4f:
        for (int i = 0; i < 4; ++i) cur_tc[i] = gl::uif(a[i]);
        return true;
    case kCmdVertex4f: {
        if (!in_prim || prim != kPrimTris) {
            fail("Vertex4f outside a triangle list");
            return true;
        }
        const float v[4] = {gl::uif(a[0]), gl::uif(a[1]), gl::uif(a[2]), gl::uif(a[3])};
        auto row = [&](const float* m) { return m[0] * v[0] + m[1] * v[1] + m[2] * v[2] + m[3] * v[3]; };
        // the 1DF vector gives the divisor (I)
        const float d = row(v1df);
        if (!(d > 0.0f)) fail("vertex divisor %g", static_cast<double>(d));
        GlVert g;
        g.x = row(comb) / d, g.y = row(comb + 4) / d, g.z = row(comb + 8) / d, g.q = 1.0f / d;
        std::copy(cur_col, cur_col + 4, g.c), std::copy(cur_tc, cur_tc + 4, g.t);
        gl_verts.push_back(g);
        return true;
    }
    case kCmdClearRect:
        if (!in_prim || prim != kPrimQuads) fail("CLEAR_RECT outside Begin QUADS");
        for (int i = 0; i < 10; ++i) clear_rect[i] = gl::uif(a[i]);
        have_clear = true;
        return true;
    case kCmdPixelRect:
        for (int i = 0; i < 10; ++i) pix_rect[i] = gl::uif(a[i]);
        rmw_frame = prev_hdr == kCmdUnitSel;
        return true;
    case kCmdBegin: gl_verts.clear(), have_clear = false; return false;
    default:
        if (h >= kCmdTexLevel && h < kCmdTexLevel + kTexLevels) {
            std::copy(a, a + 3, level[h - kCmdTexLevel]);
            return true;
        }
        return false;
    }
}

// --- pixel DMA of the GL buffer codes and of textures ---

inline bool Card::gl_desc(const Snap& s, uint32_t code, uint32_t x, uint32_t y, uint32_t pitch16, uint32_t cols, uint32_t rows, uint32_t fmt, uint32_t dir, uint32_t& cpp,
                          std::function<void(uint32_t, uint32_t, uint8_t* const*)>& pixel) {
    ++zs_descs;
    const bool read = code == kGlReadBuf;
    const uint32_t obj = (read ? s.sel_r : s.sel_d) & 0x0fffffff;
    if (s.sel_m != 1 || !(read ? s.sel_r : s.sel_d)) return fail("GL buffer code without a FRONT_LEFT select"), false;
    if (!read && (s.buf[0] != obj || s.buf[1] != pitch16)) return fail("GL draw code with drawable %x %x, selected %x pitch %u", s.buf[0], s.buf[1], obj, pitch16), false;
    // rows of a descriptor from the bottom: host row r is board row y + rows - 1 - r
    auto at = [this, obj, pitch16, x, y, rows](uint32_t c, uint32_t r) { return px(obj, pitch16, x + c, y + rows - 1 - r); };
    if (read) {
        if (s.rmw) return fail("GL read inside a read-modify-write strip"), false;
        if (fmt == kDepthReadFmt && dir == kDepthReadDir) {
            cpp = 4;
            pixel = [this, at](uint32_t c, uint32_t r, uint8_t* const* hb) {
                const uint32_t v = zs[at(c, r)] & 0xffffff;
                *hb[0] = 0, *hb[1] = static_cast<uint8_t>(v >> 16), *hb[2] = static_cast<uint8_t>(v >> 8), *hb[3] = static_cast<uint8_t>(v);
            };
            return true;
        }
        if (fmt == kStencilReadFmt && dir == kStencilReadDir) {
            cpp = 1;
            pixel = [this, at](uint32_t c, uint32_t r, uint8_t* const* hb) { *hb[0] = static_cast<uint8_t>(zs[at(c, r)] >> 24); };
            return true;
        }
        return fail("GL read format %x direction %x", fmt, dir), false;
    }
    const bool depth = fmt == kDepthDrawFmt;
    if ((!depth && fmt != kStencilDrawFmt) || dir != kZsDrawDir) return fail("GL draw format %x direction %x", fmt, dir), false;
    // the pixel path state of DrawPixels DEPTH / STENCIL (Mesa ody_ds_draw_state)
    const bool state = s.section == gl::kSectionPixel && s.pixmode == 6 && s.pixfmt == kPixFmtWords && !(s.buf[2] & kBufNoDstRead) &&
                       (depth ? s.enables == 0x02012200 && s.masks == 1u << 24 && s.depthfunc == 7 : s.enables == 0x00008000 && s.masks == 0xffu << 12 && s.stencil == 0x0e00ff00);
    if (!state) return fail("%s words without the pixel state (section %x mode %u enables %x masks %x)", depth ? "depth" : "stencil", s.section, s.pixmode, s.enables, s.masks), false;
    // the strip: the pixel rectangle around the descriptor, at most 128 columns
    const float x0 = std::min(s.rect[0], s.rect[2]), x1 = std::max(s.rect[0], s.rect[2]), y0 = std::min(s.rect[1], s.rect[3]), y1 = std::max(s.rect[1], s.rect[3]);
    if (!s.rmw || cols > 128 || x < x0 || x + cols > x1 || y < y0 || y + rows > y1)
        return fail("read-modify-write descriptor %u,%u %ux%u outside its strip %g,%g..%g,%g", x, y, cols, rows, double(x0), double(y0), double(x1), double(y1)), false;
    cpp = 4;
    pixel = [this, at, depth](uint32_t c, uint32_t r, uint8_t* const* hb) {
        const uint32_t w = uint32_t{*hb[0]} << 24 | uint32_t{*hb[1]} << 16 | uint32_t{*hb[2]} << 8 | *hb[3];
        uint32_t& z = zs[at(c, r)];
        z = depth ? (z & 0xff000000u) | (w & 0xffffff) : (z & 0xffffff) | (w >> 16 & 0xff) << 24;
    };
    return true;
}

// Texture DMA into a level (Mesa ody_tex_pio_state): RGBA8 texels in 16x16 tiles of 4-byte texels
inline bool Card::tex_desc(const Snap& s, uint32_t base, uint32_t x, uint32_t y, uint32_t pitch16, uint32_t cols, uint32_t rows, uint32_t dir,
                           std::function<void(uint32_t, uint32_t, uint8_t* const*)>& pixel) {
    ++tex_descs;
    const uint32_t ord = dir & 0xff;
    if ((dir & 0xffffff00u) != (kTexDirRgba & 0xffffff00u) || (ord != 0x4b && ord != 0x51 && ord != 0x4c)) return fail("texture direction %x", dir), false;
    const bool state = !s.rmw && s.section == gl::kSectionPixel && s.pixmode == 2 && s.pixfmt == kPixFmtTex && s.buf[0] == base && s.buf[1] == pitch16 &&
                       s.buf[2] == kTexBufFmt && !s.buf[3] && !s.enables && s.enables2 == 0x2400 && s.masks == 0x01ffffff;
    if (!state) return fail("texture DMA without the texture pixel state (section %x mode %u drawable %x %x %x)", s.section, s.pixmode, s.buf[0], s.buf[1], s.buf[2]), false;
    if (x + cols > s.scissor[0] || y + rows > s.scissor[1]) return fail("texture DMA %u,%u %ux%u beyond the level %ux%u", x, y, cols, rows, s.scissor[0], s.scissor[1]), false;
    pixel = [this, base, pitch16, x, y, ord](uint32_t c, uint32_t r, uint8_t* const* hb) {
        const uint32_t tx = x + c, ty = y + r;
        const uint64_t a = uint64_t{base} * kUnit + (uint64_t{ty / kTilePx} * pitch16 + tx / kTilePx) * 1024 + ((ty % kTilePx) * kTilePx + tx % kTilePx) * 4;
        const uint8_t p0 = *hb[0], p1 = *hb[1], p2 = *hb[2], p3 = *hb[3];
        tex_word(a) = ord == 0x4c ? uint32_t{p0} << 24 | p1 << 16 | p2 << 8 | p3 : ord == 0x4b ? uint32_t{p3} << 24 | p2 << 16 | p1 << 8 | p0 : uint32_t{p3} << 24 | p0 << 16 | p1 << 8 | p2;
    };
    return true;
}

// --- drawing ---

namespace gl {

struct Tex {
    uint32_t w = 0, h = 0, wrap[2] = {}, minf = 0, nlev = 0;
    bool mag_linear = false, d1 = false;
    float border[4] = {}, bias = 0, min_lod = 0, max_lod = 0;
};

} // namespace gl

struct GlDraw {
    explicit GlDraw(Card& card) : c(card) {}
    Card& c;
    bool tex = false;
    gl::Tex t;
    uint32_t obj = 0, pitch16 = 0;

    // The state of a draw: drawable, GE program, the words the model knows
    bool ready(bool clear) {
        if (!c.selected || !c.have_buf || c.sel_m != 1) return c.fail("GL drawing without a FRONT_LEFT select and drawable"), false;
        obj = c.buf[0], pitch16 = c.buf[1];
        if ((c.buf[2] & ~kBufNoDstRead) != kBufFmt8 || obj != (c.sel_d & 0x0fffffff) || (c.buf[3] && c.buf[3] != obj))
            return c.fail("GL drawable %x %x %x %x, selected %x", c.buf[0], c.buf[1], c.buf[2], c.buf[3], c.sel_d), false;
        if (c.pixmode || c.ge_section == gl::kSectionPixel) return c.fail("GL drawing in the pixel path"), false;
        if (c.polymode != 0xa || c.write_mask() != ~0u || c.stip_ctl) return c.fail("GL drawing with polygon mode %x, plane mask %x, stipple control %x", c.polymode, c.write_mask(), c.stip_ctl), false;
        if (clear) {
            const uint32_t st = c.stencil;
            if (c.enables != 0x0201b200 || c.depthfunc != 7 || (st >> 25 & 7) != 7 || (st >> 16 & 0x1ff) != 0x92) return c.fail("CLEAR_RECT without the clear pass state"), false;
            return true;
        }
        tex = c.enables2 & 0x400;
        const bool plain = !memcmp(c.ge_list, gl::kListPlain, sizeof(c.ge_list)), textured = !memcmp(c.ge_list, gl::kListTex, sizeof(c.ge_list));
        if (!c.ge_set || c.ge_section != (tex ? gl::kEntryTex : gl::kEntryPlain) || !(tex ? textured : plain))
            return c.fail("triangles without the %s GE program (list %x %x %x, section %x, set %d)", tex ? "textured" : "plain", c.ge_list[0], c.ge_list[1], c.ge_list[2], c.ge_section, c.ge_set), false;
        if (c.enables & ~gl::kEnModel) return c.fail("enables %x the model has not", c.enables), false;
        if ((c.enables2 & ~0x438u) != 0x2000) return c.fail("enables2 %x", c.enables2), false;
        // destination reads: depth and stencil (3D reference 12n, T), blending, logic ops, masks and the stipple (I)
        const uint32_t alu = c.alu;
        const bool reads = (c.enables & (1u << 4 | 1u << 15 | 1u << 16 | 1u << 17)) || ((c.enables & 1u << 20) && alu != 0 && alu != 3 && alu != 12 && alu != 15) ||
                           (c.masks >> 20 & 15) != 15;
        if (reads && (c.buf[2] & kBufNoDstRead)) return c.fail("drawable without destination reads for enables %x masks %x", c.enables, c.masks), false;
        return !tex || tex_ready();
    }

    bool tex_ready() {
        if (c.tex_pending) return c.fail("texture used before its DMA finished"), false;
        const uint32_t* s = c.texsetup;
        t.d1 = c.enables2 & 0x08;
        if (!(c.enables2 & (0x08 | 0x10)) || (c.enables2 & 0x20)) return c.fail("texture target in enables2 %x", c.enables2), false;
        const uint32_t lw = s[0] >> 10 & 31, lh = s[0] >> 5 & 31;
        t.w = s[1] & 0xffff, t.h = s[2] & 0xffff;
        if (!(s[0] >> 27 & 1) || t.w != 1u << lw || t.h != 1u << lh || s[3] != 1 || !(s[4] >> 28 & 1) || (s[4] >> 23 & 31) != 6)
            return c.fail("texture setup %x %x %x %x %x", s[0], s[1], s[2], s[3], s[4]), false;
        t.wrap[0] = s[4] >> 12 & 3, t.wrap[1] = s[4] >> 10 & 3, t.minf = s[4] >> 5 & 7, t.mag_linear = s[4] & 2;
        if (t.minf > 5) return c.fail("minification filter %u", t.minf), false;
        for (int k = 0; k < 2; ++k) {
            const uint32_t inset = (k ? s[2] : s[1]) >> 16 & 0xff, want = t.wrap[k] == 1 ? 0x04 : t.wrap[k] == 3 ? 0xfc : 0;
            if (inset != want) return c.fail("texture inset %x with wrap %u", inset, t.wrap[k]), false;
        }
        t.border[0] = gl::c12(s[5] >> 12), t.border[1] = gl::c12(s[5]), t.border[2] = gl::c12(s[6] >> 12), t.border[3] = gl::c12(s[6]);
        t.bias = gl::s58(c.tex13[0]), t.min_lod = gl::s58(c.tex13[2]), t.max_lod = static_cast<float>(c.tex13[3] & 0xfff) / 256.0f;
        if (c.tex13[0] != c.tex13[1]) return c.fail("texture biases %x %x", c.tex13[0], c.tex13[1]), false;
        t.nlev = 0;
        while (t.nlev < kTexLevels && c.level[t.nlev][0]) {
            const uint32_t lvw = std::max(t.w >> t.nlev, 1u);
            if (c.level[t.nlev][1] != (kTexLevelFmt << 16 | gl::cols(lvw)) || c.level[t.nlev][2]) return c.fail("level %u entry %x %x", t.nlev, c.level[t.nlev][1], c.level[t.nlev][2]), false;
            ++t.nlev;
        }
        if (!t.nlev || (t.minf >= 2 && t.max_lod > static_cast<float>(t.nlev - 1))) return c.fail("level table of %u levels, largest level of detail %g", t.nlev, double(t.max_lod)), false;
        return true;
    }

    void texel(uint32_t l, int32_t x, int32_t y, float o[4]) {
        if (x < 0 || y < 0) {
            std::copy(t.border, t.border + 4, o);
            return;
        }
        const uint32_t base = c.level[l][0], cl = c.level[l][1] & 0xffff, ux = static_cast<uint32_t>(x), uy = static_cast<uint32_t>(y);
        const uint32_t w = c.tex_word(uint64_t{base} * kUnit + (uint64_t{uy / kTilePx} * cl + ux / kTilePx) * 1024 + ((uy % kTilePx) * kTilePx + ux % kTilePx) * 4);
        for (int k = 0; k < 4; ++k) o[k] = static_cast<float>(w >> (8 * k) & 0xff) / 255.0f;
    }

    // Wrapped texel index, -1 for the border
    static int32_t wrap(int32_t i, int32_t n, uint32_t m) {
        switch (m) {
        case 0: return ((i % n) + n) % n;
        case 3: return i < 0 || i >= n ? -1 : i;
        default: return i < 0 ? 0 : i >= n ? n - 1 : i;
        }
    }

    void level_sample(uint32_t l, float u, float v, bool linear, float out[4]) {
        const int32_t n[2] = {static_cast<int32_t>(std::max(t.w >> l, 1u)), static_cast<int32_t>(t.d1 ? 1u : std::max(t.h >> l, 1u))};
        float co[2] = {u * static_cast<float>(n[0]), t.d1 ? 0.5f : v * static_cast<float>(n[1])};
        int32_t i0[2], i1[2];
        float f[2];
        for (int k = 0; k < 2; ++k) {
            const uint32_t m = t.d1 && k ? 0 : t.wrap[k];
            float x = std::isnan(co[k]) ? 0.0f : std::min(std::max(co[k], -16777216.0f), 16777216.0f);
            // GL_CLAMP: the coordinate clamps to [0, n], linear taps beyond the edge read the border
            if (m == 2) x = std::min(std::max(x, 0.0f), static_cast<float>(n[k]));
            if (linear) x -= 0.5f;
            const float fl = std::floor(x);
            const uint32_t mm = m == 2 ? (linear ? 3 : 1) : m;
            i0[k] = wrap(static_cast<int32_t>(fl), n[k], mm), i1[k] = wrap(static_cast<int32_t>(fl) + 1, n[k], mm), f[k] = x - fl;
        }
        if (!linear) return texel(l, i0[0], i0[1], out);
        float a[4], b[4], cc[4], d[4];
        texel(l, i0[0], i0[1], a), texel(l, i1[0], i0[1], b), texel(l, i0[0], i1[1], cc), texel(l, i1[0], i1[1], d);
        for (int k = 0; k < 4; ++k) {
            const float t0 = a[k] + (b[k] - a[k]) * f[0], t1 = cc[k] + (d[k] - cc[k]) * f[0];
            out[k] = t0 + (t1 - t0) * f[1];
        }
    }

    // Level of detail from the screen derivatives (I), bias, the smallest level of detail; mipmaps up to the largest
    void sample(float u, float v, float lam, float out[4]) {
        const float lb = lam + t.bias, lc = std::max(lb, t.min_lod);
        const bool minify = lc > 0.0f, mip = t.minf >= 2;
        const bool linear = minify ? (mip ? (t.minf - 2) & 1 : t.minf & 1) : t.mag_linear;
        uint32_t l0 = 0, l1 = 0;
        float frac = 0.0f;
        if (minify && mip) {
            const float lm = std::min(lc, t.max_lod), last = static_cast<float>(t.nlev - 1);
            if (t.minf < 4) {
                l0 = l1 = static_cast<uint32_t>(std::min(lm <= 0.5f ? 0.0f : std::ceil(lm + 0.5f) - 1.0f, last));
            } else {
                const float fl = std::floor(lm);
                if (fl >= last) l0 = l1 = t.nlev - 1;
                else l0 = static_cast<uint32_t>(fl), l1 = l0 + 1, frac = lm - fl;
            }
        }
        level_sample(l0, u, v, linear, out);
        if (l1 != l0 && frac > 0.0f) {
            float o2[4];
            level_sample(l1, u, v, linear, o2);
            for (int k = 0; k < 4; ++k) out[k] += (o2[k] - out[k]) * frac;
        }
    }

    // The texture environment of 0x1141b (Mesa: REPLACE 1, MODULATE 2, DECAL 3, BLEND 4, ADD 5)
    bool env(float f[4], const float tx[4]) {
        const float e[4] = {gl::c12(c.texenv[1] >> 12), gl::c12(c.texenv[1]), gl::c12(c.texenv[2] >> 12), gl::c12(c.texenv[2])};
        switch (c.texenv[0]) {
        case 1: std::copy(tx, tx + 4, f); return true;
        case 2:
            for (int k = 0; k < 4; ++k) f[k] *= tx[k];
            return true;
        case 3:
            for (int k = 0; k < 3; ++k) f[k] = f[k] * (1.0f - tx[3]) + tx[k] * tx[3];
            return true;
        case 4:
            for (int k = 0; k < 3; ++k) f[k] = f[k] * (1.0f - tx[k]) + e[k] * tx[k];
            f[3] *= tx[3];
            return true;
        case 5:
            for (int k = 0; k < 3; ++k) f[k] = std::min(1.0f, f[k] + tx[k]);
            f[3] *= tx[3];
            return true;
        default: return c.fail("texture environment %u", c.texenv[0]), false;
        }
    }

    float factor(uint32_t code, int k, const float* s, const float* d, const float* k4, bool src) {
        switch (code) {
        case 0: return 0.0f;
        case 8: return 1.0f;
        case 0x18: return s[3];
        case 0x39: return 1.0f - s[3];
        case 0x20: return d[3];
        case 0x3a: return 1.0f - d[3];
        case 0x10: return src ? d[k] : s[k];
        case 0x38: return 1.0f - (src ? d[k] : s[k]);
        case 0x40:
            if (!src) c.fail("SRC_ALPHA_SATURATE as destination factor");
            return k == 3 ? 1.0f : std::min(s[3], 1.0f - d[3]);
        case 0x28: return k4[k];
        case 0x3b: return 1.0f - k4[k];
        case 0x30: return k4[3];
        case 0x3c: return 1.0f - k4[3];
        default: c.fail("blend factor %x", code); return 0.0f;
        }
    }

    bool in_scissor(int32_t x, int32_t y) const {
        return x >= static_cast<int32_t>(c.scissor[0] >> 12) && x <= static_cast<int32_t>(c.scissor[0] & 0xfff) && y >= static_cast<int32_t>(c.scissor[1] >> 12) &&
               y <= static_cast<int32_t>(c.scissor[1] & 0xfff);
    }

    // One fragment through alpha test, stencil, depth, blending or the logic op and the masks
    void fragment(int32_t x, int32_t y, float f[4], float z) {
        ++c.fragments;
        const uint32_t en = c.enables;
        // alpha against the 12-bit reference in 12 bits (I)
        if ((en & 1u << 14) && !gl::compare(c.alpha >> 12, std::lround(std::min(std::max(f[3], 0.0f), 1.0f) * 4095.0f), c.alpha & 0xfff)) return;
        const size_t i = c.px(obj, pitch16, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        uint32_t& zw = c.zs[i];
        const uint32_t st = c.stencil, sref = st & 0xff, smask = st >> 8 & 0xff;
        uint32_t wmask = c.masks >> 12 & 0xff;
        // Buzz A minor 1 writes a partial stencil mask as the full one (Mesa, T)
        if (c.buzz_a1() && wmask) wmask = 0xff;
        auto sop = [&](uint32_t op) {
            const uint32_t s = zw >> 24;
            uint32_t n = s;
            switch (op) {
            case 0: break;
            case 1: n = 0; break;
            case 2: n = sref; break;
            case 3: n = s < 255 ? s + 1 : 255; break;
            case 4: n = s ? s - 1 : 0; break;
            case 5: n = ~s & 0xff; break;
            default: c.fail("stencil operation %u", op);
            }
            zw = (zw & 0xffffff) | ((s & ~wmask) | (n & wmask)) << 24;
        };
        if ((en & 1u << 15) && !gl::compare(st >> 25, sref & smask, (zw >> 24) & smask)) return sop(st >> 22 & 7);
        const uint32_t zin = gl::eyez24(z);
        const bool dpass = !(en & 1u << 16) || gl::compare(c.depthfunc, zin, zw & 0xffffff);
        if (en & 1u << 15) sop(dpass ? st >> 16 & 7 : st >> 19 & 7);
        if (!dpass) return;
        if ((en & 1u << 16) && (c.masks >> 24 & 1)) zw = (zw & 0xff000000u) | zin;
        uint32_t& cw = c.color[i];
        float d[4];
        for (int k = 0; k < 4; ++k) d[k] = static_cast<float>(cw >> (8 * k) & 0xff) / 255.0f;
        float s[4];
        for (int k = 0; k < 4; ++k) s[k] = std::min(std::max(f[k], 0.0f), 1.0f);
        uint32_t word;
        if (en & 1u << 20) {
            word = 0;
            for (int k = 0; k < 4; ++k) word |= gl::unorm8(s[k]) << (8 * k);
            word = Card::logic(c.alu, word, cw);
        } else if (en & 1u << 17) {
            const uint32_t eq = c.blend[0] >> 13 & 7, sf = c.blend[0] >> 6 & 0x7f, df = c.blend[0] & 0x3f;
            const float kc[4] = {gl::c12(c.blend[1] >> 12), gl::c12(c.blend[1]), gl::c12(c.blend[2] >> 12), gl::c12(c.blend[2])};
            word = 0;
            for (int k = 0; k < 4; ++k) {
                const float a = s[k] * factor(sf, k, s, d, kc, true), b = d[k] * factor(df, k, s, d, kc, false);
                float r;
                switch (eq) {
                case 0: r = a + b; break;
                case 1: r = std::min(s[k], d[k]); break;
                case 2: r = std::max(s[k], d[k]); break;
                case 6: r = a - b; break;
                case 7: r = b - a; break;
                default: c.fail("blend equation %u", eq); r = 0;
                }
                word |= gl::unorm8(r) << (8 * k);
            }
        } else {
            word = 0;
            for (int k = 0; k < 4; ++k) word |= gl::unorm8(s[k]) << (8 * k);
        }
        uint32_t m = 0;
        for (int k = 0; k < 4; ++k)
            if (c.masks >> (20 + k) & 1) m |= 0xffu << (8 * k);
        cw = (word & m) | (cw & ~m);
    }

    bool covered(int32_t x, int32_t y) {
        if (x < 0 || y < 0 || !in_scissor(x, y) || !c.in_clip(x, y)) return false;
        // the polygon stipple rows from the bottom of the drawable of height 0x10456 (I)
        if (c.enables & 1u << 4) {
            const int32_t h = static_cast<int32_t>(c.height);
            const uint32_t row = static_cast<uint32_t>(((h ? h - 1 - y : y) % 32 + 32) % 32);
            if (!(c.stip[row] >> (31 - x % 32) & 1)) return false;
        }
        return true;
    }

    // Edge functions at the sample point 1/256 pixel right of and below the centre, the top-left rule on ties
    void triangle(const GlVert& a, const GlVert& b, const GlVert& cc) {
        const double area = (double(b.x) - a.x) * (double(cc.y) - a.y) - (double(cc.x) - a.x) * (double(b.y) - a.y);
        if (area == 0.0 || !std::isfinite(area)) return;
        const GlVert* v[3] = {&a, &b, &cc};
        const double sg = area > 0 ? 1.0 : -1.0;
        auto edge = [&](int i, double x, double y) {
            const GlVert& p = *v[(i + 1) % 3];
            const GlVert& q = *v[(i + 2) % 3];
            return sg * ((double(q.x) - p.x) * (y - p.y) - (double(q.y) - p.y) * (x - p.x));
        };
        auto top_left = [&](int i) {
            const GlVert& p = *v[(i + 1) % 3];
            const GlVert& q = *v[(i + 2) % 3];
            const double dx = sg * (double(q.x) - p.x), dy = sg * (double(q.y) - p.y);
            return dy < 0 || (dy == 0 && dx > 0);
        };
        const float x0 = std::min({a.x, b.x, cc.x}), x1 = std::max({a.x, b.x, cc.x}), y0 = std::min({a.y, b.y, cc.y}), y1 = std::max({a.y, b.y, cc.y});
        const int32_t px0 = std::max(0, static_cast<int32_t>(std::floor(x0)) - 1), px1 = std::min(4095, static_cast<int32_t>(std::ceil(x1)) + 1);
        const int32_t py0 = std::max(0, static_cast<int32_t>(std::floor(y0)) - 1), py1 = std::min(4095, static_cast<int32_t>(std::ceil(y1)) + 1);
        const double off = 0.5 + 1.0 / 256.0, ar = std::fabs(area);
        // perspective-correct texture coordinates over q, the board dividing by the coordinate q per pixel (I)
        auto tc = [&](double x, double y, float o[2]) {
            double w[3], den = 0, n[4] = {};
            for (int i = 0; i < 3; ++i) w[i] = edge(i, x, y) / ar * v[i]->q, den += w[i];
            for (int i = 0; i < 3; ++i)
                for (int k = 0; k < 4; ++k) n[k] += w[i] * v[i]->t[k];
            const double q = n[3] / den;
            o[0] = static_cast<float>(n[0] / den / q), o[1] = static_cast<float>(n[1] / den / q);
        };
        for (int32_t y = py0; y <= py1; ++y)
            for (int32_t x = px0; x <= px1; ++x) {
                const double sx = x + off, sy = y + off;
                double e[3];
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) e[i] = edge(i, sx, sy), in = e[i] > 0 || (e[i] == 0 && top_left(i));
                if (!in || !covered(x, y)) continue;
                float f[4];
                double z = 0;
                for (int k = 0; k < 4; ++k) f[k] = static_cast<float>((e[0] * v[0]->c[k] + e[1] * v[1]->c[k] + e[2] * v[2]->c[k]) / ar);
                z = (e[0] * v[0]->z + e[1] * v[1]->z + e[2] * v[2]->z) / ar;
                if (tex) {
                    float t0[2], tx[2], ty[2], o[4];
                    tc(sx, sy, t0), tc(sx + 1, sy, tx), tc(sx, sy + 1, ty);
                    const double w = t.w, h = t.d1 ? 0 : t.h;
                    const double dx = (tx[0] - t0[0]) * w, dy = (ty[0] - t0[0]) * w, ex = (tx[1] - t0[1]) * h, ey = (ty[1] - t0[1]) * h;
                    const double r2 = std::max(dx * dx + ex * ex, dy * dy + ey * ey);
                    sample(t0[0], t0[1], r2 > 0 ? static_cast<float>(0.5 * std::log2(r2)) : -128.0f, o);
                    if (!env(f, o)) return;
                }
                fragment(x, y, f, static_cast<float>(z));
            }
    }
};

inline void Card::gl_triangles() {
    GlDraw g(*this);
    if (gl_verts.size() % 3) fail("triangle list of %zu vertices", gl_verts.size());
    if (g.ready(false))
        for (size_t i = 0; i + 3 <= gl_verts.size(); i += 3) g.triangle(gl_verts[i], gl_verts[i + 1], gl_verts[i + 2]), ++triangles;
    gl_verts.clear();
    ++draw_gen;
}

// CLEAR_RECT: R, G, B, A, x0, y0, z, x1, y1, z; the pixels [x0, x1) x [y0, y1) as fragments of the clear pass state
inline void Card::gl_clear() {
    GlDraw g(*this);
    have_clear = false;
    if (!verts.empty()) fail("CLEAR_RECT with vertices");
    if (!g.ready(true)) return;
    ++clears;
    const float* r = clear_rect;
    const int32_t x0 = static_cast<int32_t>(std::lround(std::min(r[4], r[7]))), x1 = static_cast<int32_t>(std::lround(std::max(r[4], r[7])));
    const int32_t y0 = static_cast<int32_t>(std::lround(std::min(r[5], r[8]))), y1 = static_cast<int32_t>(std::lround(std::max(r[5], r[8])));
    for (int32_t y = std::max(y0, 0); y < y1; ++y)
        for (int32_t x = std::max(x0, 0); x < x1; ++x) {
            if (!g.covered(x, y)) continue;
            float f[4] = {r[0], r[1], r[2], r[3]};
            g.fragment(x, y, f, r[6]);
        }
    ++draw_gen;
}

} // namespace emu
