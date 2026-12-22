// Model of the NV1 (STG2000) for the host test: VBIOS window, RAMDAC and palette, PMC rules, instance memory, channel 0
// with RAMHT binds and free count, the context load protocol, and the RECTANGLE, TRIANGLE, IMAGE_BLIT, BITMAP and texture
// patch classes drawing into the canvas, by the rules of NV1-HARDWARE-REFERENCE.md and the [HW] assumptions of docs/NV1.md
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-nv1/nv1_regs.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace emu {

namespace R = fb::nv1;

constexpr uint32_t kRamhtAt = 0x19000, kRamfcAt = 0x11000, kRamroAt = 0x10c00, kPraminAt = 0x10000; // below the top of memory

struct Card {
    std::vector<uint32_t> reg = std::vector<uint32_t>(R::kMmioSize / 4);
    std::vector<uint8_t> vram;  // the board's memory
    uint32_t variant = 2;       // memory width
    std::vector<uint8_t> rom;   // VBIOS in the on-chip window
    uint8_t dac[0x200] = {};
    uint32_t dac_idx = 0;
    uint32_t palette[256] = {}, pal_idx = 0, pal_phase = 0, pal_rgb[3] = {};
    bool erratum = false; // the bus master probe answers 0x4e
    std::function<void(const std::string&)> error;
    // channel 0
    uint32_t credit = 0;       // bytes the last free count read allows
    uint32_t sub_ctx[8] = {};  // context words bound
    struct Sub {
        uint32_t color = 0, color0 = 0, color1 = 0, v[3] = {}, point = 0, size = 0, sizein = 0, blit_in = 0, blit_out = 0;
        uint32_t subdiv = 0, cp[9] = {}, beta[5] = {}, seen = 0; // seen: bits of control points and betas written
        std::vector<uint32_t> stream; // words of BITMAP data or texels
        uint32_t want = 0;            // words the stream needs
    } sub[8];
    uint64_t words = 0, binds = 0, rects = 0, triangles = 0, blits = 0, bitmaps = 0, patches = 0, texels = 0, ctx_loads = 0, keyed = 0;

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char s[200];
        snprintf(s, sizeof(s), f, a, b);
        if (error) error(s);
    }
    uint32_t& r(uint32_t off) { return reg[off / 4]; }
    uint32_t r(uint32_t off) const { return reg[off / 4]; }
    uint32_t size() const { return static_cast<uint32_t>(vram.size()); }

    // Instance windows in the top of memory; ~0: none
    uint32_t inst(uint32_t off) const {
        if (off >= R::kPramin && off < R::kPramin + R::kInstWindow) return size() - kPraminAt + (off - R::kPramin);
        if (off >= R::kPramht && off < R::kPramht + 0x8000) return size() - kRamhtAt + (off - R::kPramht);
        if (off >= R::kPramfc && off < R::kPramfc + 0x400) return size() - kRamfcAt + (off - R::kPramfc);
        if (off >= R::kPramro && off < R::kPramro + 0x400) return size() - kRamroAt + (off - R::kPramro);
        return ~0u;
    }
    uint32_t ld(uint32_t at) const {
        uint32_t v;
        memcpy(&v, &vram[at], 4);
        return v;
    }
    void st(uint32_t at, uint32_t v) { memcpy(&vram[at], &v, 4); }
    uint32_t inst_lo() const { return size() - kRamhtAt; }

    // --- local memory through the frame buffer window, as the probes see it ---
    uint32_t fb_read(uint32_t off) {
        if ((r(R::kPdacBoot0) & 3u) > variant && off >= (4u << variant) && off < 16) return 0; // wider than the board
        return ld(off % size() & ~3u);
    }
    void fb_write(uint32_t off, uint32_t v) { st(off % size() & ~3u, v); }

    // --- registers ---
    bool loaded() const { return r(R::kGrCtxControl) == R::kCtxControlLoaded && r(R::kGrFifo) == R::kGrFifoEnableAll; }
    static bool context_reg(uint32_t off) {
        return (off >= R::kGrUclipXmin && off <= R::kGrUclipYmax) || (off >= R::kGrPatColorFormat && off <= R::kGrPipeConfig) ||
               (off >= R::kGrCanvasOffset && off <= R::kGrCliprectCtrl);
    }

    uint32_t read(uint32_t off) {
        if (off & 3u) return fail("unaligned read of %x", off), 0;
        if (off >= R::kUser) {
            const uint32_t m = off & 0x1fffu;
            if ((off - R::kUser) >> 16 || m != R::kUserFree) return fail("read of channel word %x", off), 0;
            if (!loaded()) return 0;
            return credit = R::kFifoGuaranteed;
        }
        if (const uint32_t at = inst(off); at != ~0u) return ld(at);
        if (off >= R::kProm && off < R::kProm + R::kPromSize) {
            if (!(r(R::kPdacRomConfig) >> 2 & 3u)) return ~0u;
            uint32_t v = 0;
            for (uint32_t k = 0; k < 4; ++k) v |= uint32_t{off - R::kProm + k < rom.size() ? rom[off - R::kProm + k] : 0xffu} << 8 * k;
            return v;
        }
        switch (off) {
        case R::kPdacIndexData: return dac[dac_idx++ & 0x1ffu];
        case R::kPfifoCache1Status: return R::kCache1Empty;
        case 0x002400: return 0x10; // RUNOUT empty
        case R::kGrBusy: return 0;
        case R::kPdacProbeA400: return erratum ? 0x4e | 0x08 : r(off) & ~0xffu;
        default: return r(off);
        }
    }

    void write(uint32_t off, uint32_t v) {
        if (off & 3u) return fail("unaligned write of %x", off);
        if (off >= R::kUser) return channel(off, v);
        if (const uint32_t at = inst(off); at != ~0u) return st(at, v);
        if (off >= R::kProm && off < R::kProm + R::kPromSize) return fail("write to the VBIOS at %x", off);
        if (context_reg(off) && r(R::kGrFifo) != R::kGrFifoRmAccess) return fail("context register %x written with the FIFO running", off);
        switch (off) {
        case R::kPmcEnable:
            for (uint32_t sh = 0; sh < 8; sh += 4)
                if ((r(off) >> sh & 15u) && !(v >> sh & 15u)) fail("PMC_ENABLE %x resets PAUDIO or PDMA", v);
            break;
        case R::kPdacIndexLo: dac_idx = (dac_idx & ~0xffu) | (v & 0xffu); return;
        case R::kPdacIndexHi: dac_idx = (dac_idx & 0xffu) | (v & 0xffu) << 8; return;
        case R::kPdacIndexData: dac[dac_idx++ & 0x1ffu] = static_cast<uint8_t>(v); return;
        case R::kPdacPalIndex: pal_idx = v & 0xffu, pal_phase = 0; return;
        case R::kPdacPalData:
            pal_rgb[pal_phase++] = v & 0xffu;
            if (pal_phase == 3) palette[pal_idx++ & 0xffu] = pal_rgb[0] << 16 | pal_rgb[1] << 8 | pal_rgb[2], pal_phase = 0;
            return;
        case R::kGrCanvasOffset:
            if (v) fail("canvas origin %x: the driver keeps 0", v);
            break;
        case R::kGrCtxControl:
            if (v == R::kCtxControlLoaded) ++ctx_loads;
            break;
        case R::kGrIntr0:
        case R::kGrIntr1:
        case R::kPfifoIntr0:
        case R::kPdmaIntr108:
        case R::kPdmaIntr110:
        case R::kPtimerIntr0: r(off) &= ~v; return; // write one to acknowledge
        default: break;
        }
        r(off) = v;
    }

    // --- channel 0 ---
    static uint32_t hash(uint32_t name) { return (name ^ name >> 8 ^ name >> 16 ^ name >> 24) & 0xffu; }

    void channel(uint32_t off, uint32_t v) {
        const uint32_t c = (off - R::kUser) >> 16, s = off >> 13 & 7u, m = off & 0x1fffu;
        if (c) return fail("channel %u written", c);
        if (!loaded()) return fail("channel written while PGRAPH holds no channel or the FIFO is stopped: %x", off);
        if (credit < 4) return fail("FIFO overflow: write to %x beyond the free count", off);
        credit -= 4, ++words;
        if (m == R::kUserObject) return bind(s, v);
        if (m < R::kUserMethods) return fail("write to the control area at %x", m);
        if (!sub_ctx[s]) return fail("method %x of subchannel %u without an object", m, s);
        method(s, m, v);
    }

    void bind(uint32_t s, uint32_t name) {
        const uint32_t base = size() - kRamhtAt + hash(name) * R::kRamhtWays * 8;
        for (uint32_t w = 0; w < R::kRamhtWays; ++w) {
            if (ld(base + w * 8) != name) continue;
            const uint32_t ctx = ld(base + w * 8 + 4);
            const uint32_t cls = ctx >> 16 & 0x7fu, op = ctx & 0x1fu, fmt = ctx >> 9 & 0xfu;
            if (ctx >> 24) return fail("object %x of channel %u", name, ctx >> 24);
            if (!(ctx & R::kCtxRender) || (cls != R::kHwTriangle && cls != R::kHwRect && cls != R::kHwTexBilinear && cls != R::kHwTexQuadratic &&
                                          cls != R::kHwBlit && cls != R::kHwBitmap && cls != R::kHwTexBilinearBeta && cls != R::kHwTexQuadraticBeta))
                return fail("context word %x: class not modelled", ctx);
            if (op != R::kOpPlain && op != R::kOpRopSrcDst && op != R::kOpBeta) return fail("context word %x: operation not modelled", ctx);
            if (fmt != R::kFmtX1R5G5B5 && fmt != R::kFmtX8R8G8B8 && fmt != R::kFmtY8) return fail("context word %x: colour format", ctx);
            if (sub[s].want) return fail("bind to subchannel %u with %u stream words missing", s, sub[s].want - static_cast<uint32_t>(sub[s].stream.size()));
            sub_ctx[s] = ctx, sub[s] = Sub{}, ++binds;
            return;
        }
        fail("hash failed: object %x not in RAMHT", name);
    }

    static bool in(uint32_t m, uint32_t lo, uint32_t hi) { return m >= lo && m <= hi; }
    bool legal(uint32_t cls, uint32_t m) const {
        switch (cls) {
        case R::kHwTriangle: return m == 0x304 || in(m, 0x310, 0x31b) || in(m, 0x320, 0x337) || in(m, 0x400, 0x5ff);
        case R::kHwRect: return m == 0x304 || in(m, 0x400, 0x47f);
        case R::kHwBlit: return in(m, 0x300, 0x30b);
        case R::kHwBitmap: return in(m, 0x308, 0x31b) || in(m, 0x400, 0x47f);
        case R::kHwTexBilinear: return m == 0x304 || in(m, 0x310, 0x31f) || in(m, 0x350, 0x35f) || in(m, 0x400, 0x47f);
        case R::kHwTexQuadratic: return m == 0x304 || in(m, 0x310, 0x333) || in(m, 0x350, 0x373) || in(m, 0x400, 0x47f);
        case R::kHwTexBilinearBeta: return legal(R::kHwTexBilinear, m) || in(m, 0x380, 0x387);
        case R::kHwTexQuadraticBeta: return legal(R::kHwTexQuadratic, m) || in(m, 0x380, 0x393);
        default: return false;
        }
    }

    void method(uint32_t s, uint32_t m, uint32_t v) {
        const uint32_t ctx = sub_ctx[s], cls = ctx >> 16 & 0x7fu;
        Sub& o = sub[s];
        if (!legal(cls, m)) return fail("method %x of class %x: reserved address", m, cls);
        const bool data = m >= 0x400 && m < 0x480 && (cls == R::kHwBitmap || cls == R::kHwTexBilinear || cls == R::kHwTexQuadratic ||
                                                      cls == R::kHwTexBilinearBeta || cls == R::kHwTexQuadraticBeta);
        if (o.want && !data) return fail("method %x while %u stream words are missing", m, o.want - static_cast<uint32_t>(o.stream.size()));
        switch (cls) {
        case R::kHwRect:
            if (m == R::kMthdColor) o.color = v;
            else if (!(m & 4u)) o.point = v;
            else rect(ctx, o.point, v, o.color);
            return;
        case R::kHwTriangle:
            if (m == R::kMthdColor) return void(o.color = v);
            if (!in(m, 0x310, 0x318)) return fail("TRIANGLE method %x not modelled", m);
            o.v[(m - 0x310) / 4] = v;
            if (m == 0x318) solid_triangle(ctx, o);
            return;
        case R::kHwBlit:
            if (m == R::kMthdBlitIn) o.blit_in = v;
            else if (m == R::kMthdBlitOut) o.blit_out = v;
            else if (m == R::kMthdBlitSize) blit(ctx, o.blit_in, o.blit_out, v);
            else fail("IMAGE_BLIT method %x", m);
            return;
        case R::kHwBitmap:
            if (data) return stream(ctx, o, v);
            if (m == R::kMthdMonoColor0) o.color0 = v;
            else if (m == R::kMthdMonoColor1) o.color1 = v;
            else if (m == R::kMthdMonoPoint) o.point = v;
            else if (m == R::kMthdMonoSize) o.size = v;
            else if (m == R::kMthdMonoSizeIn) {
                o.sizein = v;
                const uint32_t w = v & 0xffffu, h = v >> 16;
                if (w % 32 || (o.size & 0xffffu) > w || o.size >> 16 != h || !w || !h) return fail("BITMAP size %x in %x not modelled", o.size, v);
                o.want = w / 32 * h, o.stream.clear();
            } else {
                fail("BITMAP method %x", m);
            }
            return;
        default: // texture patches
            if (data) return stream(ctx, o, v);
            if (m == R::kMthdSubdivide) {
                for (uint32_t k = 0; k < 8; ++k) {
                    const uint32_t code = v >> 4 * k & 15u;
                    if ((k == 2 || k == 3) ? code != 0 : (code < R::kSubdivMinLog || code > R::kSubdivMaxLog)) return fail("SubdivideIn %x", v);
                }
                o.subdiv = v, o.seen = 0;
                return;
            }
            if (in(m, 0x350, 0x373)) {
                o.cp[(m - 0x350) / 4] = v, o.seen |= 1u << (m - 0x350) / 4;
            } else if (in(m, 0x380, 0x393)) {
                o.beta[(m - 0x380) / 4] = v, o.seen |= 1u << (16 + (m - 0x380) / 4);
            } else {
                return fail("patch method %x not modelled", m);
            }
            {
                const bool quad = cls == R::kHwTexQuadratic || cls == R::kHwTexQuadraticBeta, beta = cls == R::kHwTexBilinearBeta || cls == R::kHwTexQuadraticBeta;
                const uint32_t ncp = quad ? 9 : 4, nb = (ncp + 1) / 2, all = ((1u << ncp) - 1u) | (beta ? ((1u << nb) - 1u) << 16 : 0u);
                if (!o.subdiv) return fail("control points before SubdivideIn");
                if (o.seen == all) o.want = (1u << ((o.subdiv & 15u) + (o.subdiv >> 4 & 15u))) / 2, o.stream.clear();
            }
            return;
        }
    }

    void stream(uint32_t ctx, Sub& o, uint32_t v) {
        if (!o.want) return fail("stream word %x without its header", v);
        o.stream.push_back(v);
        if (o.stream.size() < o.want) return;
        o.want = 0;
        if ((ctx >> 16 & 0x7fu) == R::kHwBitmap) bitmap(ctx, o);
        else patch(ctx, o);
        o.seen = 0;
    }

    // --- the canvas ---
    uint32_t cpp() const {
        const uint32_t c = r(R::kPdacPixelFormat) >> 8 & 3u;
        return c == 1 ? 1 : c == 2 ? 2 : 4;
    }
    uint32_t pitch() const {
        const uint32_t c = r(R::kPdacPixelFormat) >> 4 & 15u;
        return (c == 1 ? 640u : c == 2 ? 800u : 1024u) * cpp();
    }
    bool visible(uint32_t ctx, int32_t x, int32_t y) const {
        const uint32_t max = r(R::kGrCanvasMax);
        if (x < 0 || y < 0 || x >= static_cast<int32_t>(max & 0xffffu) || y >= static_cast<int32_t>(max >> 16)) return false;
        if (!(ctx & R::kOpUserClip)) return true;
        return x >= static_cast<int32_t>(r(R::kGrUclipXmin)) && x < static_cast<int32_t>(r(R::kGrUclipXmax)) && y >= static_cast<int32_t>(r(R::kGrUclipYmin)) &&
               y < static_cast<int32_t>(r(R::kGrUclipYmax));
    }
    // The colour of the context's format as a pixel of the canvas
    uint32_t to_canvas(uint32_t ctx, uint32_t c) {
        const uint32_t fmt = ctx >> 9 & 15u, n = cpp();
        if (fmt == R::kFmtY8) return n == 1 ? c & 0xffu : (fail("Y8 colours on a canvas of %u bytes", n), 0u);
        if (n == 1) return fail("colour format %u on the 8 bpp canvas", fmt), 0u;
        if (fmt == R::kFmtX1R5G5B5) {
            if (n == 2) return c & 0x7fffu;
            auto e = [&](uint32_t sh) { const uint32_t f = c >> sh & 31u; return f << 3 | f >> 2; };
            return (e(10) << 16 | e(5) << 8 | e(0)) << 8;
        }
        return n == 4 ? (c & 0xffffffu) << 8 : ((c >> 19 & 31u) << 10 | (c >> 11 & 31u) << 5 | (c >> 3 & 31u));
    }
    // A pixel through the operation: ROP3 with the destination at input 0, beta blend, plane mask
    void put(uint32_t ctx, int32_t x, int32_t y, uint32_t px, double beta = -1) {
        if (!visible(ctx, x, y)) return;
        const uint32_t n = cpp(), at = static_cast<uint32_t>(y) * pitch() + static_cast<uint32_t>(x) * n;
        if (at + n > inst_lo()) return fail("drawing into instance memory at %x", at);
        uint32_t old = 0;
        memcpy(&old, &vram[at], n);
        uint32_t out = px;
        const uint32_t op = ctx & 0x1fu;
        if (op == R::kOpRopSrcDst) {
            const uint32_t rop = r(R::kGrRop3) & 0xffu;
            out = 0;
            for (uint32_t b = 0; b < 32; ++b) {
                const uint32_t sb = px >> b & 1u, db = old >> b & 1u;
                out |= (rop >> (sb << 2 | sb << 1 | db) & 1u) << b;
            }
        } else if (op == R::kOpBeta) {
            if (beta < 0) beta = std::min(static_cast<double>(r(R::kGrBeta) & 0x7fffffffu) / 2147483647.0, 1.0);
            const uint32_t shifts[3] = {n == 2 ? 10u : 24u, n == 2 ? 5u : 16u, n == 2 ? 0u : 8u}, m = n == 2 ? 31u : 255u;
            out = 0;
            for (const uint32_t sh : shifts) {
                const double v = (px >> sh & m) * beta + (old >> sh & m) * (1 - beta);
                out |= static_cast<uint32_t>(std::lround(v)) << sh;
            }
        }
        if (ctx & R::kOpPlaneMask) {
            const uint32_t pm = n == 4 ? r(R::kGrPlaneMask) << 8 : r(R::kGrPlaneMask);
            out = (out & pm) | (old & ~pm);
        }
        if (n == 2) out &= 0x7fffu; // X1R5G5B5 writes leave bit 15 clear [HW]
        memcpy(&vram[at], &out, n);
    }
    static int32_t sx(uint32_t yx) { return static_cast<int16_t>(yx & 0xffffu); }
    static int32_t sy(uint32_t yx) { return static_cast<int16_t>(yx >> 16); }

    void rect(uint32_t ctx, uint32_t p, uint32_t hw, uint32_t color) {
        ++rects;
        const uint32_t px = to_canvas(ctx, color);
        for (uint32_t j = 0; j < hw >> 16; ++j)
            for (uint32_t i = 0; i < (hw & 0xffffu); ++i) put(ctx, sx(p) + static_cast<int32_t>(i), sy(p) + static_cast<int32_t>(j), px);
    }

    void blit(uint32_t ctx, uint32_t from, uint32_t to, uint32_t hw) {
        ++blits;
        const uint32_t w = hw & 0xffffu, h = hw >> 16, n = cpp();
        if ((ctx >> 9 & 15u) != (n == 1 ? R::kFmtY8 : n == 2 ? R::kFmtX1R5G5B5 : R::kFmtX8R8G8B8)) return fail("IMAGE_BLIT in format %u on the canvas", ctx >> 9 & 15u);
        std::vector<uint32_t> px(size_t{w} * h);
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const int32_t x = sx(from) + static_cast<int32_t>(i), y = sy(from) + static_cast<int32_t>(j);
                const uint32_t at = static_cast<uint32_t>(y) * pitch() + static_cast<uint32_t>(x) * n;
                if (x < 0 || y < 0 || at + n > inst_lo()) return fail("IMAGE_BLIT source %x outside of memory", at);
                memcpy(&px[size_t{j} * w + i], &vram[at], n);
            }
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) put(ctx, sx(to) + static_cast<int32_t>(i), sy(to) + static_cast<int32_t>(j), px[size_t{j} * w + i]);
    }

    void bitmap(uint32_t ctx, const Sub& o) {
        ++bitmaps;
        const uint32_t w = o.size & 0xffffu, h = o.size >> 16, wpr = (o.sizein & 0xffffu) / 32;
        const uint32_t c0 = to_canvas(ctx, o.color0), c1 = to_canvas(ctx, o.color1);
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const bool bit = o.stream[j * wpr + i / 32] >> (i % 32) & 1u; // LE_M1_P32: the first pixel in bit 0
                put(ctx, sx(o.point) + static_cast<int32_t>(i), sy(o.point) + static_cast<int32_t>(j), bit ? c1 : c0);
            }
    }

    // A triangle by pixel sample points (sample: 0 for integer centres, 0.5 for window coordinates) with the top-left rule
    template <typename F> static void raster(const double (&p)[3][2], double sample, F&& f) {
        double a[2] = {p[0][0], p[0][1]}, b[2] = {p[1][0], p[1][1]}, c[2] = {p[2][0], p[2][1]};
        double area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
        if (area == 0 || !std::isfinite(area)) return;
        if (area < 0) std::swap(b, c), area = -area;
        const double* v[3] = {a, b, c};
        const int x0 = static_cast<int>(std::floor(std::min({a[0], b[0], c[0]}) - sample)), x1 = static_cast<int>(std::ceil(std::max({a[0], b[0], c[0]}) - sample));
        const int y0 = static_cast<int>(std::floor(std::min({a[1], b[1], c[1]}) - sample)), y1 = static_cast<int>(std::ceil(std::max({a[1], b[1], c[1]}) - sample));
        for (int y = std::max(y0, -1); y <= std::min(y1, 8192); ++y)
            for (int x = std::max(x0, -1); x <= std::min(x1, 8192); ++x) {
                const double px = x + sample, py = y + sample;
                bool inside = true;
                for (int e = 0; e < 3 && inside; ++e) {
                    const double* s = v[e];
                    const double* t = v[(e + 1) % 3];
                    const double dx = t[0] - s[0], dy = t[1] - s[1], w = dx * (py - s[1]) - dy * (px - s[0]);
                    inside = w > 0 || (w == 0 && (dy < 0 || (dy == 0 && dx > 0)));
                }
                if (inside) f(x, y);
            }
    }

    void solid_triangle(uint32_t ctx, const Sub& o) {
        ++triangles;
        const double p[3][2] = {{double(sx(o.v[0])), double(sy(o.v[0]))}, {double(sx(o.v[1])), double(sy(o.v[1]))}, {double(sx(o.v[2])), double(sy(o.v[2]))}};
        const uint32_t px = to_canvas(ctx, o.color);
        raster(p, 0.0, [&](int x, int y) { put(ctx, x, y, px); });
    }

    // Local (u, v) of a patch: bilinear P0 (0,0), P1 (0,1), P2 (1,0), P3 (1,1); quadratic P[m + 3n] at (n/2, m/2), u along a strip
    static void eval(const double (*cp)[2], bool quad, double u, double v, double o[2]) {
        for (int i = 0; i < 2; ++i) {
            if (!quad) {
                o[i] = (1 - v) * ((1 - u) * cp[0][i] + u * cp[2][i]) + v * ((1 - u) * cp[1][i] + u * cp[3][i]);
                continue;
            }
            const double lu[3] = {2 * (u - 0.5) * (u - 1), -4 * u * (u - 1), 2 * u * (u - 0.5)}, lv[3] = {2 * (v - 0.5) * (v - 1), -4 * v * (v - 1), 2 * v * (v - 0.5)};
            double s = 0;
            for (int n = 0; n < 3; ++n)
                for (int m = 0; m < 3; ++m) s += lu[n] * lv[m] * cp[m + 3 * n][i];
            o[i] = s;
        }
    }

    // Texel k = j * W + i forward mapped onto cell (i, j) of the patch, X1R5G5B5 pairs, the first in the low half
    void patch(uint32_t ctx, const Sub& o) {
        ++patches;
        const uint32_t cls = ctx >> 16 & 0x7fu, hlog = o.subdiv & 15u, wlog = o.subdiv >> 4 & 15u, W = 1u << wlog, H = 1u << hlog;
        const bool quad = cls == R::kHwTexQuadratic || cls == R::kHwTexQuadraticBeta, has_beta = cls == R::kHwTexBilinearBeta || cls == R::kHwTexQuadraticBeta;
        if ((ctx >> 9 & 15u) != R::kFmtX1R5G5B5) return fail("texels in format %u not modelled", ctx >> 9 & 15u);
        double cp[9][2], b[9][2] = {};
        for (uint32_t k = 0; k < (quad ? 9u : 4u); ++k) {
            cp[k][0] = sx(o.cp[k]) / 16.0, cp[k][1] = sy(o.cp[k]) / 16.0;
            b[k][0] = (o.beta[k / 2] >> 16 * (k & 1) & 0xffffu) / 32767.0; // S1.15
            if (b[k][0] > 1) fail("negative beta %x", o.beta[k / 2]);
        }
        for (uint32_t j = 0; j < H; ++j)
            for (uint32_t i = 0; i < W; ++i) {
                const uint32_t k = j * W + i, texel = o.stream[k / 2] >> 16 * (k & 1) & 0xffffu;
                ++texels;
                if ((ctx & R::kOpColorKey) && (texel & 0x7fffu) == (r(R::kGrColorKey) & 0x7fffu)) {
                    ++keyed;
                    continue;
                }
                double q[4][2], beta = -1;
                const double u0 = double(i) / W, u1 = double(i + 1) / W, v0 = double(j) / H, v1 = double(j + 1) / H;
                eval(cp, quad, u0, v0, q[0]), eval(cp, quad, u1, v0, q[1]), eval(cp, quad, u1, v1, q[2]), eval(cp, quad, u0, v1, q[3]);
                if (has_beta) {
                    double bv[2];
                    eval(b, quad, (i + 0.5) / W, (j + 0.5) / H, bv);
                    beta = std::clamp(bv[0], 0.0, 1.0);
                }
                const uint32_t px = to_canvas(ctx, texel);
                const double t0[3][2] = {{q[0][0], q[0][1]}, {q[1][0], q[1][1]}, {q[2][0], q[2][1]}};
                const double t1[3][2] = {{q[0][0], q[0][1]}, {q[2][0], q[2][1]}, {q[3][0], q[3][1]}};
                raster(t0, 0.5, [&](int x, int y) { put(ctx, x, y, px, beta); });
                raster(t1, 0.5, [&](int x, int y) { put(ctx, x, y, px, beta); });
            }
    }
};

// A VBIOS with an init table: a RAMDAC read-modify-write, an MMIO one and a PLL
inline std::vector<uint8_t> vbios(bool to_channel = false) {
    std::vector<uint8_t> r(0x8000, 0);
    r[0] = 0x55, r[1] = 0xaa, r[0x31] = 0x00, r[0x32] = 0x1a, r[0xdf] = 0x0c;
    const uint32_t script = 0x400;
    r[0xe4] = script & 0xff, r[0xe5] = script >> 8;
    std::vector<uint8_t> ops = {0x64, 0x0c, 0x00, 0xf0, 0x05};
    const uint32_t addr = to_channel ? R::kUser : R::kPrm1f20, mask = 0xffff0000u, set = 0x00001234u;
    ops.push_back(0x6e);
    for (const uint32_t w : {addr, mask, set})
        for (int k = 0; k < 4; ++k) ops.push_back(static_cast<uint8_t>(w >> 8 * k));
    for (const uint8_t b : {0x70, 0x10, 0x00, 12, 96, 1, 1}) ops.push_back(b);
    ops.push_back(0x00);
    memcpy(&r[script + 0x14], ops.data(), ops.size());
    return r;
}

} // namespace emu
