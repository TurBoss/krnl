// Model of kelvin, the 3D class of the GeForce3 and GeForce4 Ti (NV20, NV25, NV28), for the host test: the PGRAPH
// setup and channel context nouveau writes, the immediate vertex methods, transform by the projection matrix,
// rasterisation, four texture units, the register combiners, fog, alpha, stencil and depth tests, blending, logic
// operations, polygon stipple and CLEAR_BUFFERS
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-riva/riva_kelvin_regs.h"
#include "drivers/nv-riva/test/emu.h"

namespace emu {

namespace KV = fb::riva::kv;

struct Kelvin {
    Card* c = nullptr;
    std::vector<uint32_t> m = std::vector<uint32_t>(0x2000 / 4);
    std::vector<bool> known = std::vector<bool>(0x2000 / 4);
    bool dma_tex = false, dma_color = false, dma_zeta = false, bound = false, in_prim = false;
    struct Vtx {
        double pos[4], tex[KV::kUnits][4], fog;
        uint32_t col, col2;
    };
    std::vector<Vtx> prim;
    uint64_t clears = 0;

    void attach(Card& card) {
        c = &card;
        card.kelvin_method = [this](uint32_t mth, uint32_t v) { method(mth, v); };
        card.kelvin_dma = [this](uint32_t mth, uint32_t at) { dma(mth, at); };
        card.kelvin_bind = [this] { bind(); };
        auto range = [&](uint32_t at, uint32_t n) {
            for (uint32_t i = 0; i < n; ++i) known[at / 4 + i] = true;
        };
        range(KV::kNotify, 1), range(KV::kFlipSetRead, 3), range(KV::kRtHoriz, 6), range(KV::kHierzPitch, 2), range(KV::kRcInAlpha, 8);
        range(KV::kRcFinal0, 3), range(KV::kLightModel, 1), range(KV::kFogMode, 4), range(KV::kClipMode, 1), range(KV::kClipHoriz, 16);
        range(KV::kAlphaFuncEnable, 6), range(KV::kPointParamsEnable, 2), range(KV::kLineSmoothEnable, 2), range(KV::kStencilEnable, 5), range(KV::kAlphaFunc, 19);
        range(KV::kPolyOffsetFactor, 4), range(KV::kDepthRangeNear, 2), range(KV::kCullFace, 2), range(KV::kNormalizeEnable, 1);
        range(KV::kSeparateSpecular, 2), range(KV::kTexGenMode, 16), range(KV::kTexMatrixEnable, 4), range(KV::kPointSize, 1);
        range(KV::kProjection, 16), range(KV::kFogCoeff, 3), range(KV::kUnk9f8, 2), range(KV::kUnka1c, 1), range(KV::kViewportTranslate, 4);
        range(KV::kRcConstColor0, 32), range(KV::kViewportScale, 4), range(KV::kPolyStippleEnable, 33), range(KV::kVtxPos4f, 4);
        range(KV::kVtxCol4i, 1), range(KV::kVtxCol23i, 1), range(KV::kVtxFog1f, 1), range(KV::kEdgeflagEnable, 1), range(KV::kLightTwoSide, 1);
        range(KV::kLogicOpEnable, 2), range(KV::kUnk17cc, 1), range(KV::kUnk17e0, 3), range(KV::kUnk17ec, 3), range(KV::kTexShaderCull, 2);
        range(KV::kVtxAttr4f + 16, 60), range(KV::kDepthClamp, 3), range(KV::kUnk1d84, 2), range(KV::kClearDepthValue, 3);
        range(KV::kUnk1da4, 1), range(KV::kRcColor0, 2), range(KV::kRcOutRgb, 8), range(KV::kRcEnable, 1), range(KV::kUnk1e68, 3);
        range(KV::kEngine, 2);
        for (uint32_t u = 0; u < KV::kUnits; ++u) range(KV::vtx_tex4f(u), 4), range(KV::tex_offset(u), 6), range(KV::tex_border(u), 1);
    }
    double f(uint32_t mth) const {
        float v;
        memcpy(&v, &m[mth / 4], 4);
        return v;
    }
    void fail(const char* s, uint32_t a = 0, uint32_t b = 0) { c->fail(s, a, b); }

    // The PGRAPH setup and context of channel 0 as nouveau's nv20_gr_init and channel setup leave them
    void bind() {
        if (bound) return;
        bound = true;
        const bool nv25 = c->chipset >= 0x25;
        auto reg = [&](uint32_t off) { return c->reg[off / 4]; };
        const uint32_t table = reg(KV::kGrCtxTable) * 16, ctx = c->inst(table) * 16;
        if (table != KV::kCtxTable || ctx != KV::kGrCtx) return fail("context table %x, context %x", table, ctx);
        struct W {
            uint32_t off, v;
        };
        static constexpr W k20[] = {{0x0000, 1}, {0x033c, 0xffff0000}, {0x05a4, 0x4b7fffff}, {0x1c1c, 0x10700ff9}, {0x2494, 0x000c001b}, {0x2880, 0xbf800000}, {0x3578, 0x001c527c}};
        static constexpr W k25[] = {{0x0028, 1}, {0x035c, 0xffff0000}, {0x0630, 0xf0e0d0c0}, {0x1b04, 0x10700ff9}, {0x237c, 0x000c001b}, {0x2768, 0xbf800000}, {0x34a0, 0x001c527c}};
        const W* list = nv25 ? k25 : k20;
        for (uint32_t i = 0; i < 7; ++i)
            if (c->inst(ctx + list[i].off) != list[i].v) fail("channel context word %x: %x", list[i].off, c->inst(ctx + list[i].off));
        if (reg(R::kGrDebug3) != KV::kDebug3AutoCtx || reg(KV::kGrCtxControl) != 0x10000100 || reg(R::kGrIntrEn) != ~0u)
            fail("PGRAPH debug 3 %x, context control %x", reg(R::kGrDebug3), reg(KV::kGrCtxControl));
        if (reg(0x400864) != static_cast<uint32_t>(c->vram.size()) - 2 || reg(0x400868) != reg(0x400864)) fail("PGRAPH memory limit %x", reg(0x400864));
        if (nv25 ? reg(0x400b80) != 0x1cbd3883 || reg(0x400890) != 0x00a8cfff : reg(0x400b80) != 0x45eae20e || reg(0x400880) != 0x0008c7df)
            fail("PGRAPH setup of the chipset %x", reg(0x400b80));
    }
    void dma(uint32_t mth, uint32_t at) {
        const bool vram_dma = (c->inst(at) & 0x00033fffu) == 0x3000 && c->inst(at + 4) + 1 == c->vram.size();
        if (!vram_dma) return fail("kelvin DMA object at %x for method %x", at, mth);
        if (mth == KV::kDmaTex0 || mth == KV::kDmaTex1) dma_tex = true;
        else if (mth == KV::kDmaColor) dma_color = true;
        else if (mth == KV::kDmaZeta) dma_zeta = true;
        else if ((mth == KV::kDmaHierz || mth == KV::kUnk1ac) && c->chipset >= 0x25) {}
        else fail("kelvin object method %x", mth);
    }

    void method(uint32_t mth, uint32_t v) {
        if (!bound) fail("kelvin method %x before the object", mth);
        if (mth >= 0x2000 || !known[mth / 4]) return fail("kelvin method %x", mth);
        if ((mth == KV::kHierzPitch || mth == KV::kHierzOffset) && c->chipset < 0x25) return fail("NV25 method %x on NV20", mth);
        m[mth / 4] = v;
        if (mth == KV::kBeginEnd) {
            if (v == KV::kBeginTriangles) {
                if (in_prim) fail("begin inside a primitive");
                in_prim = true, prim.clear();
            } else if (v == KV::kBeginStop) {
                if (!in_prim || prim.size() % 3) fail("end of %u vertices", static_cast<uint32_t>(prim.size()));
                in_prim = false;
            } else {
                fail("primitive %x", v);
            }
        } else if (mth == KV::kVtxPos4f + 12) {
            vertex();
        } else if (mth == KV::kClearBuffers) {
            clear(v);
        } else if (in_prim && !((mth >= KV::kVtxPos4f && mth < 0x1700))) {
            fail("state method %x inside a primitive", mth);
        }
    }

    void vertex() {
        if (!in_prim) return fail("vertex outside a primitive");
        Vtx x;
        for (int i = 0; i < 4; ++i) x.pos[i] = f(KV::kVtxPos4f + 4 * i);
        for (uint32_t u = 0; u < KV::kUnits; ++u)
            for (int i = 0; i < 4; ++i) x.tex[u][i] = f(KV::vtx_tex4f(u) + 4 * i);
        x.col = m[KV::kVtxCol4i / 4], x.col2 = m[KV::kVtxCol23i / 4], x.fog = f(KV::kVtxFog1f);
        prim.push_back(x);
        if (prim.size() % 3 == 0) triangle(&prim[prim.size() - 3]);
    }

    // --- the render target ---
    struct Target {
        uint32_t type, cfmt, zfmt, cpp, zcpp, w, h, color, zeta, cpitch, zpitch;
        bool swz;
    };
    bool target(Target& t) {
        const uint32_t fmt = m[KV::kRtFormat / 4];
        t.type = fmt >> 8 & 15, t.cfmt = fmt & 15, t.zfmt = fmt >> 4 & 3, t.swz = t.type == 2;
        t.cpp = t.cfmt == KV::kRtR5G6B5 ? 2 : 4, t.zcpp = t.zfmt == 1 ? 2 : 4;
        t.color = m[KV::kColorOffset / 4], t.zeta = m[KV::kZetaOffset / 4], t.cpitch = m[KV::kRtPitch / 4] & 0xffff, t.zpitch = m[KV::kRtPitch / 4] >> 16;
        t.w = 1u << (fmt >> KV::kRtLog2WShift & 0xff), t.h = 1u << (fmt >> KV::kRtLog2HShift & 0xff);
        if ((t.type != 1 && t.type != 2) || (t.cfmt != KV::kRtR5G6B5 && t.cfmt != KV::kRtA8R8G8B8) || !t.zfmt || (t.color & 63) || (t.zeta & 63) ||
            (!t.swz && (fmt >> 16)))
            return fail("render target format %x at %x", fmt, t.color), false;
        if (!t.swz && ((t.cpitch & 63) || (t.zpitch & 63) || !t.cpitch)) return fail("render target pitch %x", m[KV::kRtPitch / 4]), false;
        if (!dma_color || !dma_zeta) return fail("render target without DMA objects"), false;
        if (!c->zcomp_fits(t.color, false, false)) return fail("colour buffer %x in a compressed region", t.color), false;
        return true;
    }
    uint32_t color_at(const Target& t, uint32_t x, uint32_t y) { return t.swz ? t.color + Card::swz(t.w, t.h, x, y) * t.cpp : t.color + y * t.cpitch + x * t.cpp; }
    uint32_t zeta_at(const Target& t, uint32_t x, uint32_t y) { return t.swz ? t.zeta + Card::swz(t.w, t.h, x, y) * t.zcpp : t.zeta + y * t.zpitch + x * t.zcpp; }
    // Pixels the scissor rectangle and window clip leave
    void bounds(const Target& t, int& x0, int& y0, int& x1, int& y1) {
        const uint32_t hz = m[KV::kRtHoriz / 4], vt = m[KV::kRtVert / 4], ch = m[KV::kClipHoriz / 4], cv = m[KV::kClipVert / 4];
        x0 = std::max<int>(hz & 0xffff, ch & 0xfff), y0 = std::max<int>(vt & 0xffff, cv & 0xfff);
        x1 = std::min<int>((hz & 0xffff) + (hz >> 16), (ch >> 16 & 0xfff) + 1) - 1, y1 = std::min<int>((vt & 0xffff) + (vt >> 16), (cv >> 16 & 0xfff) + 1) - 1;
        if (t.swz) x1 = std::min<int>(x1, static_cast<int>(t.w) - 1), y1 = std::min<int>(y1, static_cast<int>(t.h) - 1);
    }

    void clear(uint32_t bits) {
        Target t;
        if (!target(t)) return;
        if (bits & ~0xf3u) fail("clear bits %x", bits);
        int x0, y0, x1, y1;
        bounds(t, x0, y0, x1, y1);
        ++clears;
        const uint32_t cv = m[KV::kClearValue / 4], zv = m[KV::kClearDepthValue / 4];
        uint32_t cmask = 0;
        for (int k = 0; k < 4; ++k)
            if (bits >> (4 + k) & 1)
                cmask |= t.cpp == 4 ? 0xffu << (k == 3 ? 24 : 16 - 8 * k) : k == 0 ? 0xf800u : k == 1 ? 0x07e0u : k == 2 ? 0x001fu : 0u;
        if ((bits & 3) && !c->zcomp_fits(t.zeta, true, t.zcpp == 4)) fail("depth buffer %x in a region compressed for another format", t.zeta);
        const uint32_t zmask = (bits & 1 ? (t.zcpp == 4 ? 0xffffff00u : 0xffffu) : 0u) | (bits & 2 && t.zcpp == 4 ? 0xffu : 0u);
        if ((bits & 2) && t.zcpp != 4) fail("stencil clear of a 16 bit depth buffer");
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                if (cmask) {
                    const uint32_t at = color_at(t, x, y);
                    c->store(at, (c->load(at, t.cpp) & ~cmask) | (cv & cmask), t.cpp);
                }
                if (zmask) {
                    const uint32_t at = zeta_at(t, x, y);
                    c->store(at, (c->load(at, t.zcpp) & ~zmask) | (zv & zmask), t.zcpp);
                }
            }
    }

    // --- textures ---
    struct Tex {
        uint32_t off, fmt, cpp, levels, lw, lh, ws, wt, minf, magf, border;
        double min_lod, max_lod, bias;
    };
    bool tex_of(uint32_t u, Tex& t) {
        const uint32_t fm = m[KV::tex_format(u) / 4], en = m[KV::tex_enable(u) / 4], fl = m[KV::tex_filter(u) / 4], wr = m[KV::tex_wrap(u) / 4];
        t.off = m[KV::tex_offset(u) / 4], t.fmt = fm >> 8 & 0xff, t.levels = fm >> 16 & 15, t.lw = fm >> 20 & 15, t.lh = fm >> 24 & 15;
        t.cpp = t.fmt == KV::kTfA8R8G8B8 || t.fmt == KV::kTfX8R8G8B8 ? 4 : 2;
        t.ws = wr & 0xff, t.wt = wr >> 8 & 0xf, t.minf = fl >> 16 & 0x3f, t.magf = fl >> 24 & 15, t.border = m[KV::tex_border(u) / 4];
        t.max_lod = (en >> KV::kTeMaxLodShift & 0xfff) / 256.0, t.min_lod = (en >> KV::kTeMinLodShift & 0xfff) / 256.0;
        t.bias = static_cast<int32_t>((fl & 0x1fff) << 19) / (256.0 * 524288.0);
        const bool fmt_ok = t.fmt == KV::kTfA8R8G8B8 || t.fmt == KV::kTfX8R8G8B8 || t.fmt == KV::kTfR5G6B5 || t.fmt == KV::kTfA4R4G4B4 || t.fmt == KV::kTfA1R5G5B5;
        if (!(en & KV::kTeEnable) || (fm & 0xff) != (KV::kTfDma0 | KV::kTfBorderColor | KV::kTf2d) || !fmt_ok || (fm >> 28) || !t.levels ||
            t.levels > std::max(t.lw, t.lh) + 1 || (t.off & 127) || !dma_tex || (fl & 0xe000) != KV::kTfiKernel || !t.minf || t.minf > 6 || !t.magf ||
            t.magf > 2 || !t.ws || t.ws > 5 || !t.wt || t.wt > 5 || (wr >> 16 & 15) != KV::kWrapEdge || (en & 0x8000003f))
            return fail("texture %u: format %x", u, fm), false;
        if (t.max_lod > t.levels - 1) fail("texture %u: largest level of detail beyond its levels", u);
        return true;
    }
    Card::Rgba decode(const Tex& t, uint32_t v) {
        auto f = [v](int shift, uint32_t bits) { return Card::widen(v >> shift & ((1u << bits) - 1), bits); };
        switch (t.fmt) {
        case KV::kTfA8R8G8B8: return Card::argb(v);
        case KV::kTfX8R8G8B8: return Card::argb(v | 0xff000000u);
        case KV::kTfR5G6B5: return {{f(11, 5), f(5, 6), f(0, 5), 255}};
        case KV::kTfA4R4G4B4: return {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        default: return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        }
    }
    uint32_t level_at(const Tex& t, uint32_t level) {
        uint32_t at = t.off;
        for (uint32_t l = 0;; ++l) {
            const uint32_t size = std::max(1u << t.lw >> l, 1u) * std::max(1u << t.lh >> l, 1u) * t.cpp;
            if (size > 16) at = (at + 63) & ~63u;
            if (l == level) return at;
            at += size;
        }
    }
    // A texel, or the border colour where the wrap mode leaves the image
    bool texel(const Tex& t, uint32_t level, int x, int y, Card::Rgba& o) {
        const int w = static_cast<int>(std::max(1u << t.lw >> level, 1u)), h = static_cast<int>(std::max(1u << t.lh >> level, 1u));
        auto wrap = [](int v, int n, uint32_t mode, bool& border) {
            switch (mode) {
            case KV::kWrapRepeat: return v & (n - 1);
            case KV::kWrapMirror: {
                const int k = v & (2 * n - 1);
                return k >= n ? 2 * n - 1 - k : k;
            }
            case KV::kWrapEdge: return std::clamp(v, 0, n - 1);
            default:
                if (v < 0 || v >= n) border = true;
                return std::clamp(v, 0, n - 1);
            }
        };
        bool border = false;
        const int tx = wrap(x, w, t.ws, border), ty = wrap(y, h, t.wt, border);
        if (border) return o = Card::argb(t.border), true;
        o = decode(t, c->load(level_at(t, level) + Card::swz(w, h, tx, ty) * t.cpp, t.cpp));
        return true;
    }
    // GL_CLAMP clamps the coordinate to [0, 1]: a linear filter reaches the border at the edges
    void filter(const Tex& t, uint32_t level, double s, double tt, bool linear, double* o) {
        const double w = std::max(1u << t.lw >> level, 1u), h = std::max(1u << t.lh >> level, 1u);
        if (t.ws == KV::kWrapClampGl) s = std::clamp(s, 0.0, 1.0);
        if (t.wt == KV::kWrapClampGl) tt = std::clamp(tt, 0.0, 1.0);
        const double x = s * w, y = tt * h;
        Card::Rgba q;
        if (!linear) {
            int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
            if (t.ws == KV::kWrapClampGl) ix = std::min(ix, static_cast<int>(w) - 1);
            if (t.wt == KV::kWrapClampGl) iy = std::min(iy, static_cast<int>(h) - 1);
            texel(t, level, ix, iy, q);
            for (int k = 0; k < 4; ++k) o[k] = q.c[k];
            return;
        }
        const int x0 = static_cast<int>(std::floor(x - 0.5)), y0 = static_cast<int>(std::floor(y - 0.5));
        const double fx = x - 0.5 - x0, fy = y - 0.5 - y0;
        for (int k = 0; k < 4; ++k) o[k] = 0;
        for (int i = 0; i < 4; ++i) {
            texel(t, level, x0 + (i & 1), y0 + (i >> 1), q);
            for (int k = 0; k < 4; ++k) o[k] += q.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
    }
    // The level of detail clamped, then magnification at 0 and below; *_MIPMAP_NEAREST rounds to the nearest level
    void sample(const Tex& t, double s, double tt, double rho, double* o) {
        const double lambda = std::clamp(std::log2(std::max(rho, 1e-12)) + t.bias, t.min_lod, t.max_lod);
        if (lambda <= 0) return filter(t, 0, s, tt, t.magf == KV::kFilterLinear, o);
        const bool lin = t.minf == 2 || t.minf == 4 || t.minf == 6;
        if (t.minf <= 2) return filter(t, 0, s, tt, lin, o);
        const uint32_t last = t.levels - 1;
        if (t.minf <= 4) return filter(t, std::min(static_cast<uint32_t>(std::max(std::ceil(lambda + 0.5) - 1, 0.0)), last), s, tt, lin, o);
        const uint32_t a = std::min(static_cast<uint32_t>(lambda), last);
        if (a == last) return filter(t, a, s, tt, lin, o);
        const double fr = lambda - std::floor(lambda);
        double p[4], q[4];
        filter(t, a, s, tt, lin, p), filter(t, a + 1, s, tt, lin, q);
        for (int k = 0; k < 4; ++k) o[k] = p[k] * (1 - fr) + q[k] * fr;
    }

    // --- register combiners, values in [-1, 1] in steps of 1/255 ---
    struct V {
        double c[4];
    };
    static double q8(double v) { return std::round(std::clamp(v, -1.0, 1.0) * 255.0) / 255.0; }
    static double mapping(double x, uint32_t map) {
        switch (map) {
        case 0: return std::max(0.0, x);
        case 1: return 1 - std::clamp(x, 0.0, 1.0);
        case 2: return 2 * std::max(0.0, x) - 1;
        case 3: return -2 * std::max(0.0, x) + 1;
        case 4: return std::max(0.0, x) - 0.5;
        case 5: return -std::max(0.0, x) + 0.5;
        case 6: return x;
        default: return -x;
        }
    }
    struct Regs {
        V r[16] = {};
        bool written[16] = {};
    };
    // One input: three components for the RGB portion (alpha replicated by the usage), one (alpha or blue) for alpha
    void input(const Regs& g, uint32_t byte, bool alpha, double* o, uint32_t stage) {
        const uint32_t src = byte & 15, map = byte >> 5 & 7;
        if (src == 6 || src == 7 || (src >= KV::kRcSpare0 && src != 0xe && !g.written[src]) || src == 0xf || src == 0xe)
            fail("combiner %u: input %x", stage, byte);
        const V& v = g.r[src];
        for (int k = 0; k < (alpha ? 1 : 3); ++k) o[k] = mapping(byte & KV::kRcAlpha ? v.c[3] : alpha ? v.c[2] : v.c[k], map);
    }
    void stage(Regs& g, uint32_t s, uint32_t in_rgb, uint32_t out_rgb, uint32_t in_a, uint32_t out_a, uint32_t mux_src) {
        double in[2][4][3];
        for (int i = 0; i < 4; ++i) input(g, in_rgb >> (24 - 8 * i) & 0xff, false, in[0][i], s), input(g, in_a >> (24 - 8 * i) & 0xff, true, in[1][i], s);
        V res[2][3] = {}; // ab, cd, sum of each portion
        for (int p = 0; p < 2; ++p) {
            const uint32_t out = p ? out_a : out_rgb, n = p ? 1 : 3;
            if ((out & 0x40000u) || (p && (out & (KV::kRcAbDot | KV::kRcCdDot | KV::kRcAbBlueToAlpha))) || (out >> 20)) fail("combiner %u output %x", s, out);
            for (uint32_t k = 0; k < n; ++k) {
                double ab = in[p][0][k] * in[p][1][k], cd = in[p][2][k] * in[p][3][k];
                if (out & KV::kRcAbDot) ab = in[p][0][0] * in[p][1][0] + in[p][0][1] * in[p][1][1] + in[p][0][2] * in[p][1][2];
                if (out & KV::kRcCdDot) cd = in[p][2][0] * in[p][3][0] + in[p][2][1] * in[p][3][1] + in[p][2][2] * in[p][3][2];
                double sum = out & KV::kRcMux ? (g.r[mux_src].c[3] >= 0.5 ? cd : ab) : ab + cd;
                const double bias = out & KV::kRcBias ? -0.5 : 0, scale[4] = {1, 2, 4, 0.5};
                const double sc = scale[out >> 16 & 3];
                res[p][0].c[k] = q8((ab + bias) * sc), res[p][1].c[k] = q8((cd + bias) * sc), res[p][2].c[k] = q8((sum + bias) * sc);
            }
        }
        V nr[16];
        memcpy(nr, g.r, sizeof(nr));
        bool wrote[16][4] = {};
        auto put = [&](uint32_t reg, const V& v, int k0, int k1, uint32_t out) {
            if (!reg) return;
            if (reg < 4 || reg == 6 || reg == 7 || reg > 13) return fail("combiner %u: output register %x", s, out);
            for (int k = k0; k < k1; ++k) {
                if (wrote[reg][k]) fail("combiner %u: two outputs to register %x", s, reg);
                wrote[reg][k] = true, nr[reg].c[k] = v.c[k - k0];
            }
            g.written[reg] = true;
        };
        for (int p = 0; p < 2; ++p) {
            const uint32_t out = p ? out_a : out_rgb;
            for (int o = 0; o < 3; ++o) {
                const uint32_t reg = out >> (o == 0 ? KV::kRcOutAbShift : o == 1 ? KV::kRcOutCdShift : KV::kRcOutSumShift) & 15;
                p ? put(reg, res[1][o], 3, 4, out) : put(reg, res[0][o], 0, 3, out);
                if (!p && o == 0 && (out & KV::kRcAbBlueToAlpha)) {
                    const V b = {{res[0][0].c[2]}};
                    put(reg, b, 3, 4, out);
                }
            }
        }
        memcpy(g.r, nr, sizeof(nr));
    }
    // x = A * B + (1 - A) * C + D with D = E * F possible, alpha G; unsigned inputs only
    void final(const Regs& g, double* out) {
        const uint64_t w = uint64_t{m[KV::kRcFinal1 / 4]} << 32 | m[KV::kRcFinal0 / 4];
        if (w & 0x7f) fail("final combiner flags %x", static_cast<uint32_t>(w & 0x7f));
        Regs h = g;
        const bool clamp = w >> 32 & KV::kRcFinalClampSum;
        for (int k = 0; k < 4; ++k) {
            const double sum = std::max(0.0, g.r[KV::kRcSpare0].c[k]) + std::max(0.0, g.r[KV::kRcSecondary].c[k]);
            h.r[KV::kRcSpare0PlusSecondary].c[k] = clamp ? std::min(sum, 1.0) : sum;
        }
        h.written[KV::kRcSpare0PlusSecondary] = g.written[KV::kRcSpare0];
        auto get = [&](int shift, bool alpha, double* o) {
            const uint32_t b = static_cast<uint32_t>(w >> shift & 0xff), src = b & 15;
            if ((b >> 5) > 1 || src == 6 || src == 7 || src == 0xf || (src >= 0xc && !h.written[src])) fail("final combiner input %x", b);
            for (int k = 0; k < (alpha ? 1 : 3); ++k) {
                const double v = std::clamp(b & KV::kRcAlpha ? h.r[src].c[3] : alpha ? h.r[src].c[2] : h.r[src].c[k], 0.0, 1.0);
                o[k] = b >> 5 ? 1 - v : v;
            }
        };
        double a[3], b[3], cc[3], dd[3], gg[1];
        get(24, false, a), get(16, false, b), get(8, false, cc), get(0, false, dd), get(40, true, gg);
        if (w >> 48 & 0xffff) fail("final combiner E and F %x", static_cast<uint32_t>(w >> 48));
        for (int k = 0; k < 3; ++k) out[k] = std::clamp(a[k] * b[k] + (1 - a[k]) * cc[k] + dd[k], 0.0, 1.0);
        out[3] = gg[0];
    }

    static bool compare(uint32_t gl, uint32_t a, uint32_t b) {
        switch (gl) {
        case 0x200: return false;
        case 0x201: return a < b;
        case 0x202: return a == b;
        case 0x203: return a <= b;
        case 0x204: return a > b;
        case 0x205: return a != b;
        case 0x206: return a >= b;
        default: return true;
        }
    }

    void triangle(const Vtx* v) {
        Target t;
        if (!target(t)) return;
        if (m[KV::kEngine / 4] != KV::kEngineFixed || m[KV::kShadeModel / 4] != KV::kShadeSmooth || m[KV::kCullEnable / 4] || m[KV::kDitherEnable / 4] ||
            m[KV::kLightingEnable / 4] || m[KV::kDepthClamp / 4] != 1 || m[KV::kPolyModeFront / 4] != KV::kPolyFill)
            return fail("kelvin raster state");
        if (c->chipset >= 0x25 && (m[KV::kDepthTestEnable / 4] || m[KV::kStencilEnable / 4])) {
            const uint32_t hp = m[KV::kHierzPitch / 4], ho = m[KV::kHierzOffset / 4];
            if (hp < ((t.swz ? t.w : t.cpitch / t.cpp) + 127) / 128 * 128 || !ho || uint64_t{ho} + hp * 2048 > c->vram.size() - R::kRaminReserve)
                return fail("hierarchical depth buffer %x pitch %x", ho, hp);
        }
        if ((m[KV::kDepthTestEnable / 4] || m[KV::kStencilEnable / 4]) && !c->zcomp_fits(t.zeta, true, t.zcpp == 4))
            return fail("depth buffer %x in a region compressed for another format", t.zeta);
        // transform: projection (as GL column major), divide, translation; positions on a 1/16 grid
        double p[3][5], inv_w[3];
        for (int i = 0; i < 3; ++i) {
            double o[4] = {};
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 4; ++k) o[r] += f(KV::kProjection + 4 * (4 * k + r)) * v[i].pos[k];
            if (!(o[3] > 0)) return fail("vertex with w %x", static_cast<uint32_t>(o[3]));
            inv_w[i] = 1 / o[3];
            for (int k = 0; k < 3; ++k) p[i][k] = o[k] * inv_w[i] + f(KV::kViewportTranslate + 4 * k);
            p[i][0] = std::round(p[i][0] * 16) / 16, p[i][1] = std::round(p[i][1] * 16) / 16;
            if (!(std::fabs(p[i][0]) <= 4096) || !(std::fabs(p[i][1]) <= 4096)) return fail("vertex outside the setup range");
        }
        auto edge = [](const double* a, const double* b, double x, double y) { return (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]); };
        const double area = edge(p[0], p[1], p[2][0], p[2][1]);
        if (area == 0) return;
        ++c->triangles;
        int x0, y0, x1, y1;
        bounds(t, x0, y0, x1, y1);
        x0 = std::max(x0, static_cast<int>(std::floor(std::min({p[0][0], p[1][0], p[2][0]})))), y0 = std::max(y0, static_cast<int>(std::floor(std::min({p[0][1], p[1][1], p[2][1]}))));
        x1 = std::min(x1, static_cast<int>(std::ceil(std::max({p[0][0], p[1][0], p[2][0]})))), y1 = std::min(y1, static_cast<int>(std::ceil(std::max({p[0][1], p[1][1], p[2][1]}))));
        x0 = std::max(x0, 0), y0 = std::max(y0, 0);
        // the units the texture shader samples
        const uint32_t op = m[KV::kTexShaderOp / 4];
        Tex tex[KV::kUnits];
        bool used[KV::kUnits] = {};
        if (op >> 20) fail("texture shader %x", op);
        for (uint32_t u = 0; u < KV::kUnits; ++u) {
            const uint32_t o = op >> 5 * u & 31;
            if (o && (o != KV::kShaderTexture2d || !tex_of(u, tex[u]))) return fail("texture shader %x", op);
            if (!o && (m[KV::tex_enable(u) / 4] & KV::kTeEnable)) fail("unit %u enabled without a shader", u);
            used[u] = o;
        }
        const uint32_t ctl = m[KV::kRcEnable / 4], n = ctl & 15;
        if (!n || n > KV::kMaxCombiners || (ctl & ~(15u | KV::kRcUniqueC0 | KV::kRcUniqueC1 | KV::kRcMuxMsb))) return fail("combiner control %x", ctl);
        auto weights = [&](double x, double y, double* w, bool persp) {
            double sum = 0;
            for (int i = 0; i < 3; ++i) w[i] = edge(p[(i + 1) % 3], p[(i + 2) % 3], x, y) / area * (persp ? inv_w[i] : 1), sum += w[i];
            if (persp)
                for (int i = 0; i < 3; ++i) w[i] /= sum;
        };
        auto stq = [&](double x, double y, uint32_t u, double& s, double& tt) {
            double w[3], ns = 0, nt = 0, nq = 0;
            weights(x, y, w, true);
            for (int i = 0; i < 3; ++i) ns += w[i] * v[i].tex[u][0], nt += w[i] * v[i].tex[u][1], nq += w[i] * v[i].tex[u][3];
            s = ns / nq, tt = nt / nq;
        };
        const bool stipple = m[KV::kPolyStippleEnable / 4];
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const double cx = x + 0.5, cy = y + 0.5;
                double w[3];
                weights(cx, cy, w, false);
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const double *a = p[(i + 1) % 3], *b = p[(i + 2) % 3];
                    const double ex = (b[0] - a[0]) * (area > 0 ? 1 : -1), ey = (b[1] - a[1]) * (area > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0)));
                }
                if (!in) continue;
                if (stipple && !(m[KV::kPolyStipple / 4 + (y & 31)] >> (31 - (x & 31)) & 1)) continue;
                double z = 0;
                for (int i = 0; i < 3; ++i) z += w[i] * p[i][2];
                Regs g;
                auto color = [&](int which, V& o) {
                    for (int k = 0; k < 4; ++k) {
                        double r = 0;
                        for (int i = 0; i < 3; ++i) r += w[i] * ((which ? v[i].col2 : v[i].col) >> (k == 3 ? 24 : 8 * k) & 255);
                        o.c[k] = (which && k == 3) ? 0 : std::round(r) / 255; // 8 bits from the interpolators
                    }
                };
                color(0, g.r[KV::kRcPrimary]), color(1, g.r[KV::kRcSecondary]);
                double fogc = 0;
                for (int i = 0; i < 3; ++i) fogc += w[i] * v[i].fog;
                if (m[KV::kFogEnable / 4]) {
                    if (m[KV::kFogMode / 4] != KV::kFogLinearSigned || m[KV::kFogCoord / 4] != KV::kFogCoordFog) fail("fog mode %x", m[KV::kFogMode / 4]);
                    const uint32_t fc = m[KV::kFogColor / 4];
                    g.r[KV::kRcFog] = {{(fc & 255) / 255.0, (fc >> 8 & 255) / 255.0, (fc >> 16 & 255) / 255.0,
                                        q8(std::clamp(f(KV::kFogCoeff) + f(KV::kFogCoeff + 4) * fogc - 1, 0.0, 1.0))}};
                }
                for (uint32_t u = 0; u < KV::kUnits; ++u) {
                    if (!used[u]) continue;
                    const double qx = (x & ~1) + 0.5, qy = (y & ~1) + 0.5, tw = 1u << tex[u].lw, th = 1u << tex[u].lh;
                    double s, tt, s0, t0, sx, tx, sy, ty;
                    stq(cx, cy, u, s, tt), stq(qx, qy, u, s0, t0), stq(qx + 1, qy, u, sx, tx), stq(qx, qy + 1, u, sy, ty);
                    const double rho = std::max(std::hypot((sx - s0) * tw, (tx - t0) * th), std::hypot((sy - s0) * tw, (ty - t0) * th));
                    double o[4];
                    sample(tex[u], s, tt, rho, o);
                    for (int k = 0; k < 4; ++k) g.r[KV::kRcTexture0 + u].c[k] = o[k] / 255;
                    if (c->dbg && c->dbg(x, y)) fprintf(stderr, "DBG unit %u s %.5f t %.5f rho %.4f -> %.0f %.0f %.0f %.0f\n", u, s, tt, rho, o[0], o[1], o[2], o[3]);
                }
                for (uint32_t s = 0; s < n; ++s) {
                    const uint32_t k0 = m[KV::kRcConstColor0 / 4 + ((ctl & KV::kRcUniqueC0) ? s : 0)], k1 = m[KV::kRcConstColor1 / 4 + ((ctl & KV::kRcUniqueC1) ? s : 0)];
                    for (int k = 0; k < 4; ++k) g.r[1].c[k] = Card::argb(k0).c[k] / 255.0, g.r[2].c[k] = Card::argb(k1).c[k] / 255.0;
                    stage(g, s, m[KV::kRcInRgb / 4 + s], m[KV::kRcOutRgb / 4 + s], m[KV::kRcInAlpha / 4 + s], m[KV::kRcOutAlpha / 4 + s], KV::kRcSpare0);
                }
                double out[4];
                final(g, out);
                Card::Rgba col;
                for (int k = 0; k < 4; ++k) col.c[k] = static_cast<uint32_t>(std::lround(std::clamp(out[k], 0.0, 1.0) * 255));
                if (c->dbg && c->dbg(x, y)) fprintf(stderr, "DBG %d,%d z %.3f c %u %u %u %u\n", x, y, z, col.c[0], col.c[1], col.c[2], col.c[3]);
                if (m[KV::kAlphaFuncEnable / 4] && !compare(m[KV::kAlphaFunc / 4], col.c[3], m[KV::kAlphaRef / 4] & 0xff)) continue;
                shade(t, static_cast<uint32_t>(x), static_cast<uint32_t>(y), z, col);
            }
    }

    // Stencil, depth, blending or the logic operation, the colour mask
    void shade(const Target& t, uint32_t x, uint32_t y, double z, Card::Rgba s) {
        const bool zt = m[KV::kDepthTestEnable / 4], st = m[KV::kStencilEnable / 4];
        if (zt || st) {
            const uint32_t za = zeta_at(t, x, y), zw = c->load(za, t.zcpp), bits = t.zcpp == 4 ? 24 : 16;
            uint32_t zv = t.zcpp == 4 ? zw >> 8 : zw, sv = t.zcpp == 4 ? zw & 0xff : 0;
            const uint32_t nz = static_cast<uint32_t>(std::llround(std::clamp(z, 0.0, static_cast<double>((1u << bits) - 1))));
            const bool zpass = !zt || compare(m[KV::kDepthFunc / 4], nz, zv);
            bool spass = true;
            if (st) {
                if (t.zcpp != 4) fail("stencil with a 16 bit depth buffer");
                const uint32_t ref = m[KV::kStencilRef / 4] & 0xff, mask = m[KV::kStencilFuncMask / 4] & 0xff, wm = m[KV::kStencilMask / 4] & 0xff;
                spass = compare(m[KV::kStencilFunc / 4], ref & mask, sv & mask);
                const uint32_t op = m[(!spass ? KV::kStencilOpFail : !zpass ? KV::kStencilOpZfail : KV::kStencilOpZpass) / 4];
                uint32_t ns = sv;
                switch (op) {
                case 0x1e00: break;
                case 0: ns = 0; break;
                case 0x1e01: ns = ref; break;
                case 0x1e02: ns = std::min(sv + 1, 255u); break;
                case 0x1e03: ns = sv ? sv - 1 : 0; break;
                case 0x150a: ns = ~sv & 0xff; break;
                case 0x8507: ns = (sv + 1) & 0xff; break;
                case 0x8508: ns = (sv - 1) & 0xff; break;
                default: fail("stencil operation %x", op);
                }
                sv = (sv & ~wm) | (ns & wm);
            }
            if (spass && zpass && zt && m[KV::kDepthWrite / 4]) zv = nz;
            c->store(za, t.zcpp == 4 ? zv << 8 | sv : zv, t.zcpp);
            if (!spass || !zpass) return;
        }
        const uint32_t ca = color_at(t, x, y), dv = c->load(ca, t.cpp);
        Card::Rgba d = t.cpp == 4 ? Card::argb(dv) : Card::Rgba{{Card::widen(dv >> 11, 5), Card::widen(dv >> 5 & 63, 6), Card::widen(dv & 31, 5), 255}};
        auto pack = [&](const Card::Rgba& v) {
            auto q = [](uint32_t c, uint32_t bits) { return (c * ((1u << bits) - 1) + 127) / 255; };
            return t.cpp == 4 ? v.c[3] << 24 | v.c[0] << 16 | v.c[1] << 8 | v.c[2] : q(v.c[0], 5) << 11 | q(v.c[1], 6) << 5 | q(v.c[2], 5);
        };
        uint32_t px;
        if (m[KV::kLogicOpEnable / 4]) {
            const uint32_t op = m[KV::kLogicOp / 4] - 0x1500, sp = pack(s);
            if (op > 15) fail("logic operation %x", m[KV::kLogicOp / 4]);
            px = 0;
            for (uint32_t b = 0; b < 32; ++b) {
                const uint32_t i = (sp >> b & 1) << 1 | (dv >> b & 1); // GL: bit 0 for source and destination set, bit 3 for none
                px |= (op >> (3 - i) & 1u) << b;
            }
        } else {
            if (m[KV::kBlendEnable / 4]) {
                const Card::Rgba k = Card::argb(m[KV::kBlendColor / 4]);
                auto factor = [&](uint32_t fct, int ch) -> double {
                    const double sa = s.c[3] / 255.0, da = d.c[3] / 255.0;
                    switch (fct) {
                    case 0: return 0;
                    case 1: return 1;
                    case 0x300: return s.c[ch] / 255.0;
                    case 0x301: return 1 - s.c[ch] / 255.0;
                    case 0x302: return sa;
                    case 0x303: return 1 - sa;
                    case 0x304: return da;
                    case 0x305: return 1 - da;
                    case 0x306: return d.c[ch] / 255.0;
                    case 0x307: return 1 - d.c[ch] / 255.0;
                    case 0x308: return ch == 3 ? 1 : std::min(sa, 1 - da);
                    case 0x8001: return k.c[ch] / 255.0;
                    case 0x8002: return 1 - k.c[ch] / 255.0;
                    case 0x8003: return k.c[3] / 255.0;
                    case 0x8004: return 1 - k.c[3] / 255.0;
                    default: fail("blend factor %x", fct); return 0;
                    }
                };
                Card::Rgba o;
                for (int ch = 0; ch < 4; ++ch) {
                    const double a = s.c[ch] * factor(m[KV::kBlendSrc / 4], ch), b = d.c[ch] * factor(m[KV::kBlendDst / 4], ch);
                    double r = 0;
                    switch (m[KV::kBlendEquation / 4]) {
                    case 0x8006: r = a + b; break;
                    case 0x800a: r = a - b; break;
                    case 0x800b: r = b - a; break;
                    case 0x8007: r = std::min(s.c[ch], d.c[ch]); break;
                    case 0x8008: r = std::max(s.c[ch], d.c[ch]); break;
                    default: fail("blend equation %x", m[KV::kBlendEquation / 4]);
                    }
                    o.c[ch] = static_cast<uint32_t>(std::lround(std::clamp(r, 0.0, 255.0)));
                }
                s = o;
            }
            px = pack(s);
        }
        const uint32_t cm = m[KV::kColorMask / 4];
        uint32_t keep = 0;
        if (t.cpp == 4) keep = (cm & 1u << 16 ? 0 : 0xff0000u) | (cm & 1u << 8 ? 0 : 0xff00u) | (cm & 1u ? 0 : 0xffu) | (cm & 1u << 24 ? 0 : 0xff000000u);
        else keep = (cm & 1u << 16 ? 0 : 0xf800u) | (cm & 1u << 8 ? 0 : 0x07e0u) | (cm & 1u ? 0 : 0x001fu);
        c->store(ca, (px & ~keep) | (dv & keep), t.cpp);
    }
};

} // namespace emu
