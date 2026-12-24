// Host-test model of the NV04 2D objects as nv04_chan.h drives them, for the nv-riva and nv-curie models: surfaces,
// raster operation, pattern, user clip, image blit and GDI rectangles
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/nv04_chan.h"
#include <cstdio>
#include <string>
#include <vector>

namespace emu {


// The card model C derives from it and supplies load(at, n), store(at, v, n), fail(fmt, a, b), rop_and(dw0) (the object
// context word: operation ROP_AND, rendering allowed) and clip_on(dw0) (the user clip enabled)
template <class C> struct Nv04_2d {
    uint32_t s2_fmt = 0, s2_pitch = 0, s2_src = 0, s2_dst = 0, rop = 0, pat_cfmt = 0, pat_mfmt = 0, pat_shape = 0, pat_sel = 0;
    uint32_t pat_c[2] = {}, pat_bits[2] = {}, gdi_cfmt = 0, gdi_c1 = 0, gdi_pt = 0, blit_in = 0, blit_out = 0;
    uint32_t uclip[4] = {0, 0, 0x7fff, 0x7fff}; // x and y minimum, x and y end
    uint64_t fills = 0, blits = 0;

    C& card() { return static_cast<C&>(*this); }
    uint32_t load(uint32_t at, uint32_t n) { return card().load(at, n); }
    void store(uint32_t at, uint32_t v, uint32_t n) { card().store(at, v, n); }
    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) { card().fail(f, a, b); }
    static bool is_2d(uint32_t c) {
        switch (c) {
        case fb::nv04::kClsSurf2d04: case fb::nv04::kClsSurf2d10: case fb::nv04::kClsRop: case fb::nv04::kClsPattern: case fb::nv04::kClsClip:
        case fb::nv04::kClsBlit04: case fb::nv04::kClsBlit10: case fb::nv04::kClsGdi: return true;
        default: return false;
        }
    }
    // A method of the 2D class c on the object with context word dw0
    void method_2d(uint32_t c, uint32_t dw0, uint32_t m, uint32_t v) {
        switch (c) {
        case fb::nv04::kClsSurf2d04: case fb::nv04::kClsSurf2d10:
            if (m == fb::nv04::kS2Format) s2_fmt = v;
            else if (m == fb::nv04::kS2Pitch) s2_pitch = v;
            else if (m == fb::nv04::kS2OffSrc) s2_src = v;
            else if (m == fb::nv04::kS2OffDst) s2_dst = v;
            else return fail("surface method %x", m);
            if ((m == fb::nv04::kS2OffSrc || m == fb::nv04::kS2OffDst) && (v & 63)) fail("2D surface offset %x", v);
            return;
        case fb::nv04::kClsRop:
            if (m != fb::nv04::kRopRop) return fail("ROP method %x", m);
            rop = v & 0xff;
            return;
        case fb::nv04::kClsPattern:
            if (m == fb::nv04::kPatColorFmt) pat_cfmt = v;
            else if (m == fb::nv04::kPatMonoFmt) pat_mfmt = v;
            else if (m == fb::nv04::kPatShape) pat_shape = v;
            else if (m == fb::nv04::kPatSelect) pat_sel = v;
            else if (m == fb::nv04::kPatColor0 || m == fb::nv04::kPatColor0 + 4) pat_c[(m - fb::nv04::kPatColor0) / 4] = v;
            else if (m == fb::nv04::kPatColor0 + 8 || m == fb::nv04::kPatColor0 + 12) pat_bits[(m - fb::nv04::kPatColor0 - 8) / 4] = v;
            else fail("pattern method %x", m);
            return;
        case fb::nv04::kClsClip:
            if (m == fb::nv04::kClipPoint) uclip[0] = v & 0xffff, uclip[1] = v >> 16;
            else if (m == fb::nv04::kClipSize) uclip[2] = uclip[0] + (v & 0xffff), uclip[3] = uclip[1] + (v >> 16);
            else fail("clip method %x", m);
            return;
        case fb::nv04::kClsBlit04: case fb::nv04::kClsBlit10:
            if (m == fb::nv04::kBlitPointIn) blit_in = v;
            else if (m == fb::nv04::kBlitPointOut) blit_out = v;
            else if (m == fb::nv04::kBlitSize) blit(dw0, v);
            else fail("blit method %x", m);
            return;
        case fb::nv04::kClsGdi:
            if (m == fb::nv04::kGdiColorFmt) gdi_cfmt = v;
            else if (m == fb::nv04::kGdiMonoFmt) {}
            else if (m == fb::nv04::kGdiColor1) gdi_c1 = v;
            else if (m >= fb::nv04::kGdiRect && m < fb::nv04::kGdiRect + 0x100 && !(m & 4)) gdi_pt = v;
            else if (m >= fb::nv04::kGdiRect && m < fb::nv04::kGdiRect + 0x100) rect(dw0, gdi_pt, v);
            else fail("GDI method %x", m);
            return;
        default: fail("2D class %x", c);
        }
    }

    uint32_t s2_cpp() {
        switch (s2_fmt) {
        case fb::nv04::kS2Y8: return 1;
        case fb::nv04::kS2R5G6B5: return 2;
        case fb::nv04::kS2Y32: return 4;
        default: return fail("2D surface format %x", s2_fmt), 0;
        }
    }
    static uint32_t rop3(uint32_t r, uint32_t p, uint32_t s, uint32_t d) {
        uint32_t o = 0;
        for (uint32_t b = 0; b < 32; ++b)
            o |= (r >> ((p >> b & 1) << 2 | (s >> b & 1) << 1 | (d >> b & 1)) & 1) << b;
        return o;
    }
    // Checks of the object: ROP_AND with pattern and raster operation, rendering allowed
    bool object_2d(uint32_t dw0, uint32_t cpp, uint32_t cfmt, const char* what) {
        if (!card().rop_and(dw0)) return fail((std::string(what) + ": object context %x").c_str(), dw0), false;
        if (pat_sel != 1 || pat_mfmt != 2 || pat_shape != 0) return fail((std::string(what) + ": pattern %x %x").c_str(), pat_sel, pat_mfmt), false;
        const uint32_t want = cpp == 2 ? fb::nv04::kColorA16R5G6B5 : fb::nv04::kColorA8R8G8B8;
        if (pat_cfmt != want || (cfmt && cfmt != want)) return fail((std::string(what) + ": colour formats %x, %x").c_str(), pat_cfmt, cfmt), false;
        if (!(s2_pitch & 0xffff) || !(s2_pitch >> 16) || (s2_pitch & 0x3f003f)) return fail("2D pitch %x", s2_pitch), false;
        return true;
    }
    bool clipped(uint32_t dw0, uint32_t x, uint32_t y) {
        return card().clip_on(dw0) && (x < uclip[0] || y < uclip[1] || x >= uclip[2] || y >= uclip[3]);
    }
    uint32_t pattern(uint32_t x, uint32_t y, uint32_t mask) {
        const uint32_t i = (y & 7) * 8 + (x & 7);
        return pat_c[pat_bits[i >> 5] >> (i & 31) & 1] & mask;
    }
    void rect(uint32_t dw0, uint32_t pt, uint32_t size) {
        const uint32_t cpp = s2_cpp(), x0 = pt >> 16, y0 = pt & 0xffff, w = size >> 16, h = size & 0xffff;
        if (!cpp || !object_2d(dw0, cpp, gdi_cfmt, "rectangle")) return;
        ++fills;
        const uint32_t mask = cpp == 4 ? ~0u : (1u << 8 * cpp) - 1, pitch = s2_pitch >> 16;
        for (uint32_t y = y0; y < y0 + h; ++y)
            for (uint32_t x = x0; x < x0 + w; ++x) {
                if (clipped(dw0, x, y)) continue;
                const uint32_t at = s2_dst + y * pitch + x * cpp;
                store(at, rop3(rop, pattern(x, y, mask), gdi_c1 & mask, load(at, cpp)) & mask, cpp);
            }
    }
    // Overlapping copies come out as from a copy of the source
    void blit(uint32_t dw0, uint32_t size) {
        const uint32_t cpp = s2_cpp(), w = size & 0xffff, h = size >> 16;
        if (!cpp || !object_2d(dw0, cpp, 0, "blit")) return;
        ++blits;
        const uint32_t sx = blit_in & 0xffff, sy = blit_in >> 16, dx = blit_out & 0xffff, dy = blit_out >> 16;
        const uint32_t mask = cpp == 4 ? ~0u : (1u << 8 * cpp) - 1, sp = s2_pitch & 0xffff, dp = s2_pitch >> 16;
        std::vector<uint32_t> src(size_t{w} * h);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) src[size_t{y} * w + x] = load(s2_src + (sy + y) * sp + (sx + x) * cpp, cpp);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                if (clipped(dw0, dx + x, dy + y)) continue;
                const uint32_t at = s2_dst + (dy + y) * dp + (dx + x) * cpp;
                store(at, rop3(rop, pattern(dx + x, dy + y, mask), src[size_t{y} * w + x], load(at, cpp)) & mask, cpp);
            }
    }
};

} // namespace emu
