// Model of the S3 ViRGE drawing engine for host tests: status and command FIFO, the BitBLT register set (fills,
// copies, colour expansion through the image transfer port, ROP3, clipping) and the triangle set (Gouraud, lit and
// unlit textures in both modes, Z16, fog, alpha blending). From the databook (DB019-B section 19) and, where it says
// nothing, from what the DRI driver of mesa-remeber measured; arithmetic in doubles, no dithering.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/model.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace emu {

struct Card {
    bool gx2 = false; // FIFO bits and WaitCmd of the GX2 series
    std::vector<uint8_t> vram;
    std::function<void(const std::string&)> error;
    std::vector<uint32_t> mmio = std::vector<uint32_t>(0x10000 / 4);
    uint64_t triangles = 0, fills = 0, copies = 0, monos = 0, words = 0, garbage_rows = 0;
    bool after_3d = false; // the next BitBLT writes a scanline of the last triangle (kernel driver s3v_flush_3d)

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char t[200];
        snprintf(t, sizeof(t), f, a, b);
        error(t);
    }
    uint32_t& reg(uint32_t off) { return mmio[off / 4]; }

    // --- MMIO ---
    uint32_t read(uint32_t off) {
        if (off == 0x8504) return gx2 ? 0x7000u : 0x3000u; // idle, FIFO empty
        if (off == 0x850c) return (reg(off) & ~0x7c0u) | 16u << 6;
        if (off < 0x10000) return reg(off);
        fail("read of 0x%x", off);
        return 0;
    }
    void write(uint32_t off, uint32_t v) {
        ++words;
        if (off < 0x8000) return image(v);
        if (off >= 0x10000) return fail("write to 0x%x", off);
        reg(off) = v;
        if (off == 0xa50c) blt_start();
        if (off == 0xb57c) triangle();
    }

    // --- memory ---
    bool in(uint64_t a, uint32_t n) {
        if (a + n <= vram.size() && a + n <= (4u << 20)) return true;
        fail("access at 0x%x past the engine's memory", static_cast<uint32_t>(a));
        return false;
    }
    uint32_t get(uint64_t a, uint32_t n) {
        uint32_t v = 0;
        if (in(a, n)) memcpy(&v, &vram[a], n);
        return v;
    }
    void put(uint64_t a, uint32_t n, uint32_t v) {
        if (in(a, n)) memcpy(&vram[a], &v, n);
    }
    static uint32_t cpp_of(uint32_t cmd, Card& c) {
        const uint32_t f = cmd >> 2 & 7;
        if (f > 2) c.fail("destination format %u", f);
        return f + 1;
    }

    // --- BitBLT ---
    uint32_t blt[13] = {};
    uint32_t pending = 0; // image port dwords the command waits for
    std::vector<uint32_t> data;

    void blt_start() {
        for (uint32_t i = 0; i < 13; ++i) blt[i] = reg(0xa4d4 + 4 * i);
        const uint32_t cmd = blt[11];
        if (pending) fail("command while %u image dwords are missing", pending);
        if (!(cmd & 1)) return fail("BitBLT without autoexecute, command 0x%x", cmd);
        if (cmd & 0x80000000u) return fail("3D bit in a 2D command 0x%x", cmd);
        if ((cmd >> 27 & 15) != 0) return fail("2D command %u", cmd >> 27 & 15);
        if (!(cmd & 0x20)) return fail("command 0x%x does not draw", cmd);
        if ((blt[0] | blt[1]) & 7) return fail("base 0x%x not in quadwords", blt[0] | blt[1]);
        if ((blt[4] & 0x70007u) || (blt[4] >> 16 & 0xfff) > 4088 || (blt[4] & 0xfff) > 4088) return fail("stride 0x%x", blt[4]);
        if (cmd & 0x80) {
            if (!(cmd & 0x40) || (cmd & 0xc00) != 0x800) return fail("image transfer other than monochrome dwords, 0x%x", cmd);
            const uint32_t w = (blt[12] >> 16 & 0x7ff) + 1, h = blt[12] & 0x7ff;
            pending = h * ((w + 31) / 32), data.clear();
            if (!pending) fail("empty image transfer");
            return;
        }
        execute();
    }
    void image(uint32_t v) {
        if (!pending) return fail("image port dword 0x%x without a command", v);
        data.push_back(v);
        if (!--pending) execute();
    }
    static uint32_t rop3(uint32_t rop, uint32_t p, uint32_t s, uint32_t d) {
        uint32_t r = 0;
        for (uint32_t k = 0; k < 8; ++k)
            if (rop >> k & 1) r |= (k & 4 ? p : ~p) & (k & 2 ? s : ~s) & (k & 1 ? d : ~d);
        return r;
    }
    void execute() {
        const uint32_t cmd = blt[11], cpp = cpp_of(cmd, *this), rop = cmd >> 17 & 0xff;
        const uint32_t w = (blt[12] >> 16 & 0x7ff) + 1, h = blt[12] & 0x7ff, dpitch = blt[4] >> 16 & 0xff8, spitch = blt[4] & 0xff8;
        const uint32_t sx = reg(0xa508) >> 16 & 0x7ff, sy = reg(0xa508) & 0x7ff, dx = reg(0xa50c) >> 16 & 0x7ff, dy = reg(0xa50c) & 0x7ff;
        const bool xp = cmd & 0x02000000u, yp = cmd & 0x04000000u, clip = cmd & 2, mono = cmd & 0x80, pat = cmd & 0x100;
        const uint32_t mask = cpp == 4 ? ~0u : (1u << (8 * cpp)) - 1;
        const bool uses_src = ((rop >> 2 ^ rop) & 0x33) != 0;
        if (!h) return fail("BitBLT of no rows");
        if (after_3d) { // pixels of the last triangle in the first row
            after_3d = false, ++garbage_rows;
            for (uint32_t i = 0; i < w; ++i) {
                const uint32_t x = xp ? dx + i : dx - i;
                put(blt[1] + uint64_t{dy} * dpitch + uint64_t{x} * cpp, cpp, 0x5a5a5a5au & mask);
            }
        }
        if (pat) ++fills;
        else if (mono) ++monos;
        else ++copies;
        if (!xp && mono) return fail("colour expansion right to left");
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const uint32_t x = xp ? dx + i : dx - i, y = yp ? dy + j : dy - j;
                if (x > 2047 || y > 2047) return fail("BitBLT at %u,%u outside the coordinates", x, y);
                if (clip && (x < (blt[2] >> 16 & 0x7ff) || x > (blt[2] & 0x7ff) || y < (blt[3] >> 16 & 0x7ff) || y > (blt[3] & 0x7ff))) continue;
                uint32_t p = 0, s = 0;
                if (pat) p = ((y & 7) < 4 ? blt[5] : blt[6]) >> (8 * (y & 3) + (7 - (x & 7))) & 1 ? blt[8] : blt[7];
                if (mono) {
                    const uint32_t row = (w + 31) / 32, word = data[j * row + i / 32];
                    s = word >> (8 * (i / 8 % 4) + 7 - i % 8) & 1 ? blt[10] : blt[9];
                } else if (uses_src) {
                    const uint32_t ssx = xp ? sx + i : sx - i, ssy = yp ? sy + j : sy - j;
                    s = get(blt[0] + uint64_t{ssy} * spitch + uint64_t{ssx} * cpp, cpp);
                }
                const uint64_t at = blt[1] + uint64_t{y} * dpitch + uint64_t{x} * cpp;
                put(at, cpp, rop3(rop, p, s, get(at, cpp)) & mask);
            }
    }

    // --- triangles ---
    struct Texel {
        double c[4]; // r g b a, 0..255
    };
    Texel texel(uint32_t fmt, uint32_t v) {
        auto f = [&](uint32_t x, uint32_t bits) { return (x & ((1u << bits) - 1)) * 255.0 / ((1u << bits) - 1); };
        if (fmt == 0) return {{f(v >> 16, 8), f(v >> 8, 8), f(v, 8), f(v >> 24, 8)}};
        if (fmt == 1) return {{f(v >> 8, 4), f(v >> 4, 4), f(v, 4), f(v >> 12, 4)}};
        return {{f(v >> 10, 5), f(v >> 5, 5), f(v, 5), v >> 15 & 1 ? 255.0 : 0.0}};
    }
    // A tap of the square: wrapped, or in the window 8 to 9 sizes, the border colour beyond
    Texel tap(const uint32_t* st, int64_t i, int64_t j, uint32_t s) {
        const uint32_t cmd = st[11], fmt = cmd >> 5 & 7, bytes = fmt == 0 ? 4 : 2, size = 1u << s;
        if (cmd & (1u << 26)) i &= size - 1, j &= size - 1;
        else {
            i -= 8 * int64_t{size}, j -= 8 * int64_t{size};
            if (i < 0 || j < 0 || i >= size || j >= size) {
                Texel b = texel(fmt, st[7]);
                if (fmt == 0) b.c[3] = 255; // bits 31-24 are reserved
                return b;
            }
        }
        const uint32_t stride = st[4] & 0xfff;
        if (stride != bytes << s) fail("texture stride %u for a square of %u", stride, size);
        return texel(fmt, get((st[6] & 0x3ffff8) + uint64_t(j) * stride + uint64_t(i) * bytes, bytes));
    }
    Texel sample(const uint32_t* st, double tu, double tv, uint32_t s) {
        const uint32_t filt = st[11] >> 12 & 7;
        if (filt == 4) return tap(st, static_cast<int64_t>(std::floor(tu)), static_cast<int64_t>(std::floor(tv)), s);
        if (filt != 6) fail("texture filter %u", filt);
        const double u = tu - 0.5, v = tv - 0.5, fu = u - std::floor(u), fv = v - std::floor(v);
        const auto i = static_cast<int64_t>(std::floor(u)), j = static_cast<int64_t>(std::floor(v));
        const Texel a = tap(st, i, j, s), b = tap(st, i + 1, j, s), c = tap(st, i, j + 1, s), d = tap(st, i + 1, j + 1, s);
        Texel o;
        for (int k = 0; k < 4; ++k) o.c[k] = (a.c[k] * (1 - fu) + b.c[k] * fu) * (1 - fv) + (c.c[k] * (1 - fu) + d.c[k] * fu) * fv;
        return o;
    }

    static int32_t s32(uint32_t v) { return static_cast<int32_t>(v); }
    static int32_t s16(uint32_t v) { return static_cast<int16_t>(v & 0xffff); }

    void triangle() {
        uint32_t st[12], v[31];
        for (uint32_t i = 0; i < 12; ++i) st[i] = reg(0xb4d4 + 4 * i);
        for (uint32_t i = 0; i < 31; ++i) v[i] = reg(0xb504 + 4 * i);
        const uint32_t cmd = st[11], op = cmd >> 27 & 15;
        if (!(cmd & 0x80000000u) || !(cmd & 1)) return fail("triangle command 0x%x without 3D or autoexecute", cmd);
        if (op != 0 && op != 1 && op != 2 && op != 5 && op != 6) return fail("3D command %u", op);
        const bool tex = op != 0, persp = op >= 5, lit = op == 1 || op == 5;
        const uint32_t cpp = cpp_of(cmd, *this);
        if (cpp == 1) return fail("3D into 8 bits per pixel");
        const uint32_t s = cmd >> 8 & 15, abc = cmd >> 18 & 3, zmode = cmd >> 24 & 3, zcmp = cmd >> 20 & 7, tb = cmd >> 15 & 3;
        if (tex && s > 9) return fail("texture size 2^%u", s);
        if (zmode == 1 || zmode == 2) return fail("MUX buffering %u", zmode);
        if ((cmd & (1u << 17)) && (!tex || abc == 3)) return fail("fog without a texture or with source alpha blending 0x%x", cmd);
        if (tb == 3) return fail("texture blending mode 3");
        if ((st[0] | st[1]) & 7) return fail("base 0x%x not in quadwords", st[0] | st[1]);
        const uint32_t dpitch = st[4] >> 16 & 0xfff, zpitch = st[5] & 0xfff;
        if ((dpitch | zpitch) & 7) return fail("stride %u or Z stride %u not in quadwords", dpitch, zpitch);
        ++triangles, after_3d = true;

        const int32_t y0 = s32(v[29]);
        const uint32_t dy01 = v[30] >> 16 & 0x7ff, dy12 = v[30] & 0x7ff;
        const bool lr = v[30] >> 31;
        const double k20 = 1048576.0;
        for (uint32_t r = 0; r < dy01 + dy12; ++r) {
            const int64_t py = int64_t{y0} - r;
            const double x02 = (double(s32(v[28])) + double(r) * s32(v[27])) / k20;
            const double xo = r < dy01 ? (double(s32(v[26])) + double(r) * s32(v[25])) / k20 : (double(s32(v[24])) + double(r - dy01) * s32(v[23])) / k20;
            const double xl = lr ? x02 : xo, xr = lr ? xo : x02;
            if (py < 0 || py > 2047) {
                if (std::ceil(xl) < std::ceil(xr)) fail("row %d outside the coordinates", static_cast<uint32_t>(py));
                continue;
            }
            if (py < (st[3] >> 16 & 0x7ff) || py > (st[3] & 0x7ff)) continue;
            for (int64_t p = static_cast<int64_t>(std::ceil(xl)); p < static_cast<int64_t>(std::ceil(xr)); ++p) {
                if (p < 0 || p > 2047) {
                    fail("pixel %d outside the coordinates", static_cast<uint32_t>(p));
                    break;
                }
                if (p < (st[2] >> 16 & 0x7ff) || p > (st[2] & 0x7ff)) continue;
                const double dist = lr ? p - x02 : x02 - p; // from the 02 edge in the scan direction
                pixel(st, v, r, dist, static_cast<uint32_t>(p), static_cast<uint32_t>(py), tex, persp, lit, s, abc, zmode, zcmp, tb, cpp, dpitch, zpitch);
            }
        }
    }

    void pixel(const uint32_t* st, const uint32_t* v, uint32_t r, double dist, uint32_t x, uint32_t y, bool tex, bool persp, bool lit, uint32_t s,
               uint32_t abc, uint32_t zmode, uint32_t zcmp, uint32_t tb, uint32_t cpp, uint32_t dpitch, uint32_t zpitch) {
        auto lin = [&](uint32_t start, uint32_t dy, uint32_t dx) { return double(s32(start)) + double(r) * s32(dy) + dist * s32(dx); };
        // Z: S16.15 against the 16-bit buffer
        const uint64_t zat = (st[0] & 0x3ffff8) + uint64_t{y} * zpitch + uint64_t{x} * 2;
        uint32_t zs = 0;
        if (zmode == 0) {
            const double z = lin(v[22], v[21], v[20]) / 32768.0;
            zs = static_cast<uint32_t>(std::clamp(z, 0.0, 65535.0));
            const uint32_t zb = get(zat, 2);
            const bool pass = zcmp == 7 || (zcmp == 1 && zs > zb) || (zcmp == 2 && zs == zb) || (zcmp == 3 && zs >= zb) || (zcmp == 4 && zs < zb) ||
                              (zcmp == 5 && zs != zb) || (zcmp == 6 && zs <= zb);
            if (zcmp == 0) fail("Z compare never");
            if (!pass) return;
        }
        // colours: 15-bit starts and 16-bit deltas in 8.7, A R G B
        auto chan = [&](int k) { // 0 A, 1 R, 2 G, 3 B
            const uint32_t sw = k < 2 ? v[19] : v[18], dyw = k < 2 ? v[17] : v[16], dxw = k < 2 ? v[15] : v[14];
            const bool hi = !(k & 1);
            const double c = double(hi ? sw >> 16 & 0x7fff : sw & 0x7fff) + double(r) * (hi ? s16(dyw >> 16) : s16(dyw)) + dist * (hi ? s16(dxw >> 16) : s16(dxw));
            return std::clamp(c / 128.0, 0.0, 255.0);
        };
        double col[4] = {chan(1), chan(2), chan(3), chan(0)}; // r g b a
        double alpha = col[3];
        if (tex) {
            double tu, tv;
            if (persp) {
                const double w = lin(v[4], v[3], v[2]);
                if (w <= 0) return fail("W not above 0 at %u,%u", x, y);
                const double f = 128.0 * std::ldexp(1.0, int(std::min(s, 3u)) - 3);
                tu = f * lin(v[13], v[10], v[7]) / w + double(v[1]) / std::ldexp(1.0, 16 - int(s));
                tv = f * lin(v[12], v[9], v[6]) / w + double(v[0]) / std::ldexp(1.0, 16 - int(s));
            } else {
                tu = lin(v[13], v[10], v[7]) / std::ldexp(1.0, 27 - int(s)), tv = lin(v[12], v[9], v[6]) / std::ldexp(1.0, 27 - int(s));
            }
            const Texel t = sample(st, tu, tv, s);
            if (!lit) {
                for (int k = 0; k < 3; ++k) col[k] = t.c[k];
                if (abc == 2) alpha = t.c[3];
            } else if (tb == 1) {
                for (int k = 0; k < 3; ++k) col[k] = col[k] * t.c[k] / 255;
                if (abc == 2) alpha = col[3] * t.c[3] / 255;
            } else if (tb == 0) { // complex reflection: the texel added to the lit colour (assumed)
                for (int k = 0; k < 3; ++k) col[k] = std::min(255.0, col[k] + t.c[k]);
                if (abc == 2) alpha = col[3] * t.c[3] / 255;
            } else {
                return fail("decal texture blending");
            }
            if (st[11] & (1u << 17)) { // fog by the source alpha
                const double f = col[3] / 255, fog[3] = {double(st[8] >> 16 & 255), double(st[8] >> 8 & 255), double(st[8] & 255)};
                for (int k = 0; k < 3; ++k) col[k] = col[k] * f + fog[k] * (1 - f);
            }
        }
        const uint64_t at = (st[1] & 0x3ffff8) + uint64_t{y} * dpitch + uint64_t{x} * cpp;
        const uint32_t old = get(at, cpp);
        if (abc >= 2) {
            const double a = alpha / 255;
            double d[3];
            if (cpp == 2) d[0] = (old >> 10 & 31) * 255.0 / 31, d[1] = (old >> 5 & 31) * 255.0 / 31, d[2] = (old & 31) * 255.0 / 31;
            else d[0] = old >> 16 & 255, d[1] = old >> 8 & 255, d[2] = old & 255;
            for (int k = 0; k < 3; ++k) col[k] = col[k] * a + d[k] * (1 - a);
        }
        auto q = [&](int k, double max) { return static_cast<uint32_t>(std::clamp(col[k], 0.0, 255.0) * max / 255 + 0.5); };
        const uint32_t px = cpp == 2 ? (old & 0x8000u) | q(0, 31) << 10 | q(1, 31) << 5 | q(2, 31) : q(0, 255) << 16 | q(1, 255) << 8 | q(2, 255);
        put(at, cpp, px);
        if (zmode == 0 && (st[11] & (1u << 23))) put(zat, 2, zs);
    }
};

} // namespace emu
