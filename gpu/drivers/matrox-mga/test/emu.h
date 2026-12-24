// Model of the Matrox drawing engine for host tests, from the register definitions: primary and secondary DMA, solid
// fills, blits, ILOAD, trapezoids, WARP triangles, texture units, combiners, depth, stencil and blending. It stands for
// the documented behaviour, not for a real card: sample positions, level of detail and precision are ideal.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "drivers/common/test/ddc_eeprom.h"

namespace emu {

struct Color {
    double c[4]; // r, g, b, a
};
inline double sat(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
inline Color unpack(uint32_t argb) {
    return {{(argb >> 16 & 255) / 255.0, (argb >> 8 & 255) / 255.0, (argb & 255) / 255.0, (argb >> 24) / 255.0}};
}

// One stage of TDUALSTAGE0/1
inline Color combine(uint32_t td, const Color& tex, const Color& diffuse, const Color& fcol, const Color& prev_tex, const Color& prev) {
    auto inv = [](double v, bool i) { return i ? 1 - v : v; };
    const Color* kArg2[4] = {&diffuse, &diffuse, &fcol, &prev}; // 1: specular, not used
    const Color& a2 = *kArg2[td & 3];
    const double kScale[8] = {diffuse.c[3], fcol.c[3], tex.c[3], prev_tex.c[3], prev.c[3], 0, 0, 0};
    const double al = kScale[td >> 2 & 7], al1 = inv(al, td & 0x200), al2 = inv(al, td & 0x400);
    Color r;
    for (int i = 0; i < 3; ++i) {
        const double x = inv(tex.c[td & 0x20 ? 3 : i], td & 0x40), y = inv(a2.c[td & 0x80 ? 3 : i], td & 0x100);
        const double m1 = td & 0x800 ? al1 : x, m2 = td & 0x1000 ? al2 : y;
        const double mul = td & 0x100000 ? al1 * y + al2 * x : m1 * m2;
        double v;
        switch (td >> 21 & 3) {
        case 0: v = x; break;
        case 1: v = y; break;
        case 3: v = mul * (td & 0x8000 ? 2 : td & 0x10000 ? 4 : 1); break;
        default:
            if (td & 0x100000) {
                v = mul;
            } else {
                const double p = td & 0x2000 ? mul : x, q = td & 0x4000 ? mul : y;
                v = td & 0x20000 ? p + q : p - q;
            }
            if (td & 0x80000) v -= 0.5;
            if (td & 0x40000) v *= 2;
        }
        r.c[i] = sat(v);
    }
    const double kAlpha2[4] = {diffuse.c[3], fcol.c[3], prev_tex.c[3], prev.c[3]};
    const double x = inv(tex.c[3], td & 0x800000), y = inv(kAlpha2[td >> 24 & 3], td & 0x4000000);
    double v;
    switch (td >> 30) {
    case 0: v = x; break;
    case 1: v = y; break;
    case 3: v = x * y * (td & 0x10000000 ? 2 : td & 0x20000000 ? 4 : 1); break;
    default:
        v = td & 0x8000000 ? x + y : x - y;
        if (td & 0x10000000) v -= 0.5;
        if (td & 0x20000000) v *= 2;
    }
    r.c[3] = sat(v);
    return r;
}

struct Card {
    enum Chip { kStorm, kG200, kG400 } chip = kG400;
    std::vector<uint32_t> lin_pitches; // Storm: PITCH values the engine linearizes, empty: all
    bool has_tmu = true;
    bool g100 = false; // the Storm engine without a plane mask, MACCESS bit 14 of the X driver
    std::vector<uint8_t> vram;
    uint8_t* dma = nullptr; // system memory at bus address dma_pa
    uint32_t dma_pa = 0, dma_bytes = 0;
    std::function<void(const std::string&)> error;

    uint32_t reg[0x4000 / 4] = {};
    struct Tmu { // latched by TEXCTL2's map1
        uint32_t ctl, ctl2, filter, border, org[5], width, height;
    } tmu[2] = {};
    uint32_t prim = 0, prim_end = 0, il_left = 0, il_x = 0, il_y = 0;
    int il_row = 0;
    bool pending = false; // primary DMA runs as late as it may
    uint64_t triangles = 0, pixels = 0, fills = 0, blits = 0, loads = 0, kicks = 0, switches = 0;
    uint32_t pipe = ~0u;

    uint32_t R(uint32_t off) const { return reg[off / 4]; }
    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char t[160];
        snprintf(t, sizeof(t), f, a, b);
        error(t);
    }

    // --- registers ---
    uint32_t read(uint32_t off) {
        switch (off) {
        case 0x1e10: return 0x200 | 64;
        case 0x1e14: run(); return 1u << 17; // idle, primary DMA ended
        case 0x1e58: run(); return prim_end;
        case 0x2c4c: run(); return chip == kG400 ? R(off) : 0;
        case 0x1e70: return 3;
        default: return R(off & 0x3ffc);
        }
    }
    void write(uint32_t off, uint32_t v) {
        if (off != 0x1e58 && off != 0x1e5c && off != 0x1e18 && off != 0x1e1c) run();
        if (off == 0x1e58) {
            if (pending) fail("PRIMADDRESS written while the DMA runs");
            prim = v & ~3u;
        } else if (off == 0x1e5c) {
            prim_end = v & ~3u, pending = true, ++kicks;
        } else if (!off) {
            iload(v);
        } else {
            poke(off, v);
        }
    }
    void run() {
        if (!pending) return;
        pending = false;
        if (prim < dma_pa || prim_end > dma_pa + dma_bytes || (prim_end - prim) % 20) return fail("primary DMA %x to %x", prim, prim_end);
        const uint32_t end = prim_end;
        for (uint32_t at = prim; at < end; at += 20) {
            uint32_t w[5];
            memcpy(w, dma + (at - dma_pa), 20);
            for (int i = 0; i < 4; ++i) {
                const uint32_t r = w[0] >> (8 * i) & 255;
                poke(r & 0x80 ? 0x2c00 + (r & 0x7f) * 4 : 0x1c00 + r * 4, w[1 + i]);
            }
        }
        prim = end;
    }
    void poke(uint32_t off, uint32_t v) {
        const bool exec = off >= 0x1d00 && off < 0x1dc0;
        if (exec) off -= 0x100;
        if (off >= 0x4000) return fail("register %x", off);
        if (chip == kStorm && ((off >= 0x2c40 && off < 0x2c48) || (off >= 0x1dc0 && off < 0x1e00) || off == 0x2cb4 || off == 0x2cb8)) return;
        if (!has_tmu && ((off >= 0x2c00 && off < 0x2c40) || off == 0x2c58 || off == 0x2c5c || (off >= 0x2ca4 && off < 0x2cb4)))
            return fail("texture register %x without a texture unit", off);
        if (off == 0x1c88 && ylin()) return fail("YDSTLEN with a linear y");
        if (off == 0x1c1c && g100 && v != ~0u) return fail("plane mask %x on the G100", v);
        if (off == 0x1c04 && !g100 && (v & 1u << 14)) return fail("reserved MACCESS bit 14 in %x", v);
        if (off == 0x1c04 && g100 && !(v & 1u << 14)) return fail("MACCESS %x without the X driver's bit 14 on the G100", v);
        reg[off / 4] = v;
        Tmu& t = tmu[R(0x2c3c) >> 31];
        switch (off) {
        case 0x2c3c: tmu[v >> 31].ctl2 = v; break;
        case 0x2c30: t.ctl = v; break;
        case 0x2c58: t.filter = v; break;
        case 0x2c5c: t.border = v; break;
        case 0x2c24: t.org[0] = v; break;
        case 0x2ca4: case 0x2ca8: case 0x2cac: case 0x2cb0: t.org[1 + (off - 0x2ca4) / 4] = v; break;
        case 0x2c28: t.width = v; break;
        case 0x2c2c: t.height = v; break;
        case 0x1c84: reg[0x1ca8 / 4] = static_cast<uint32_t>(static_cast<int16_t>(v)), reg[0x1cac / 4] = static_cast<uint32_t>(static_cast<int16_t>(v >> 16)); break;
        case 0x1c88: reg[0x1c90 / 4] = static_cast<uint32_t>(static_cast<int16_t>(v >> 16)), reg[0x1c5c / 4] = v & 0xffff; break;
        case 0x1c90: trap_start(); break;
        case 0x1dc0: case 0x1dd8: start_warp(v); break;
        case 0x2c44: vertices(); break;
        default: break;
        }
        if (exec) execute();
    }

    // --- destinations ---
    uint32_t cpp() const { // MACCESS pwidth: PW8, PW16, PW32, PW24
        static constexpr uint32_t kBytes[] = {1, 2, 4, 3};
        return kBytes[R(0x1c04) & 3];
    }
    int64_t origin() const { return chip == kStorm ? int64_t{R(0x1c94)} * cpp() : R(0x2cb8) & ~3u; }
    bool ylin() const { return chip == kStorm && (R(0x1c8c) & 0x8000); }
    int64_t pitch() const { return R(0x1c8c) & (chip == kStorm ? 0xfff : 0x1fff); }
    // Storm PITCH: multiples of 32 up to 2048, linearized by the engine only for its list, else ylin
    void check_pitch() {
        if (chip != kStorm) return;
        const uint32_t p = static_cast<uint32_t>(pitch());
        if (!p || p % 32 || p > 2048 || (R(0x1c8c) & ~0x8fffu)) return fail("PITCH %x", R(0x1c8c));
        if (!ylin() && !lin_pitches.empty() && std::find(lin_pitches.begin(), lin_pitches.end(), p) == lin_pitches.end())
            fail("pitch %u the engine does not linearize", p);
    }
    // Row of YDST: in linear format (y * pitch) >> 5 with sellin the three low bits of y
    int ydst() {
        const uint32_t r = R(0x1c90);
        if (!ylin()) return static_cast<int32_t>(r);
        const int64_t lin = static_cast<int64_t>(static_cast<int32_t>(r << 9) >> 9) * 32;
        if (lin % pitch()) return fail("linear YDST %x off the rows of pitch %u", r, static_cast<uint32_t>(pitch())), 0;
        const int y = static_cast<int>(lin / pitch());
        if ((r >> 29) != static_cast<uint32_t>(y & 7)) fail("sellin %u of row %u", r >> 29, static_cast<uint32_t>(y));
        if (r & 0x1f800000u) fail("reserved bits of YDST %x", r);
        return y;
    }
    void set_ydst(int y) {
        reg[0x1c90 / 4] = !ylin() ? static_cast<uint32_t>(y)
                                  : (static_cast<uint32_t>(y * pitch() >> 5) & 0x7fffffu) | (static_cast<uint32_t>(y) & 7u) << 29;
    }
    bool clipped(int x, int y) const {
        const int64_t row = int64_t{y} * pitch() + (chip == kStorm ? R(0x1c94) : 0);
        return x < static_cast<int>(R(0x1c80) & 0xfff) || x > static_cast<int>(R(0x1c80) >> 16 & 0xfff) || row < R(0x1c98) || row > R(0x1c9c);
    }
    // system: at is a bus address
    uint8_t* system(int64_t at, uint32_t n) {
        if (at < dma_pa || at + n > int64_t{dma_pa} + dma_bytes) return fail("copy outside of the system memory"), nullptr;
        return dma + (at - dma_pa);
    }
    uint32_t load(int64_t at, uint32_t n, bool sys = false) {
        uint32_t v = 0;
        if (sys) {
            if (const uint8_t* p = system(at, n)) memcpy(&v, p, n);
            return v;
        }
        if (at < 0 || at + n > static_cast<int64_t>(vram.size())) return fail("access outside of the memory"), 0;
        memcpy(&v, &vram[static_cast<size_t>(at)], n);
        return v;
    }
    void store(int64_t at, uint32_t v, uint32_t n, bool sys = false) {
        if (sys) {
            if (uint8_t* p = system(at, n)) memcpy(p, &v, n);
            return;
        }
        if (at < 0 || at + n > static_cast<int64_t>(vram.size())) return fail("access outside of the memory");
        memcpy(&vram[static_cast<size_t>(at)], &v, n);
    }
    void put(int x, int y, uint32_t v) { // raster operation and plane mask
        if (clipped(x, y)) return;
        const uint32_t n = cpp();
        const int64_t at = origin() + (int64_t{y} * pitch() + x) * n;
        const bool sys = chip != kStorm && (R(0x2cb8) & 1);
        const uint32_t d = load(at, n, sys), bop = R(0x1c00) >> 16 & 15, m = R(0x1c1c);
        uint32_t r = 0;
        if (bop & 1) r |= ~v & ~d;
        if (bop & 2) r |= ~v & d;
        if (bop & 4) r |= v & ~d;
        if (bop & 8) r |= v & d;
        store(at, (r & m) | (d & ~m), n, sys);
        ++pixels;
    }

    void execute() {
        const uint32_t dwg = R(0x1c00), op = dwg & 15;
        if (!(R(0x1c5c) & 0xffff)) return;
        if (dwg == 0x0f0c3076) return put(0, 0, 0xdeadbeef); // MGA_DWGCTL_FLUSH, with any texture
        check_pitch();
        // Storm: depth and Gouraud trapezoids take bop 1100 only (2164W manual 4.5.5.4)
        if (chip == kStorm && (op == 4 || op == 6) && ((dwg & 0x70) == 0x30 || (dwg & 0x70) == 0x70) && (dwg >> 16 & 15) != 0xc)
            return fail("bop %x of a ZI/I trapezoid on the Storm", dwg >> 16 & 15);
        if (op == 4 || op == 6 || op == 7) return trapezoid();
        const int x0 = static_cast<int16_t>(R(0x1c84)), x1 = static_cast<int16_t>(R(0x1c84) >> 16), y = ydst();
        const int lines = static_cast<int>(R(0x1c5c) & 0xffff), w = x1 - x0 + 1;
        if (op == 9) {
            il_left = static_cast<uint32_t>(w * lines), il_x = 0, il_y = 0, il_row = y, ++loads;
            if (R(0x1c60) != il_left - 1) fail("ILOAD of %u words, %u pixels", R(0x1c60) + 1, il_left);
            return;
        }
        if (op != 8) return fail("opcode of DWGCTL %x", dwg);
        ++blits;
        const uint32_t sgn = dwg & 0x2000 ? 0 : R(0x1c58);
        const bool left = sgn & 1, up = sgn & 4;
        const bool sys = chip != kStorm && (R(0x2cb4) & 1);
        const int64_t src = chip == kStorm ? 0 : R(0x2cb4) & ~3u;
        if (chip != kStorm && ((R(0x2cb4) | R(0x2cb8)) & 30)) fail("blit origin off by %u", (R(0x2cb4) | R(0x2cb8)) & 30);
        if (sys && (R(0x2cb4) & 63) != 1) fail("system memory source at %x, the G450 ignores bit 5", R(0x2cb4));
        if (chip != kStorm && (R(0x2cb8) & 1) && (R(0x2cb8) & 63) != 1) fail("system memory destination at %x", R(0x2cb8));
        int64_t at = static_cast<int32_t>(R(0x1c6c));
        for (int l = 0; l < lines; ++l, at += static_cast<int32_t>(R(0x1c74)))
            for (int i = 0; i < w; ++i) put(left ? x1 - i : x0 + i, up ? y - l : y + l, load(src + (left ? at - i : at + i) * cpp(), cpp(), sys));
    }
    void iload(uint32_t v) {
        if (!il_left) return fail("ILOAD data without a blit");
        const int x0 = static_cast<int16_t>(R(0x1c84)), w = static_cast<int16_t>(R(0x1c84) >> 16) - x0 + 1;
        const bool mono = (R(0x1c00) >> 25 & 15) == 4; // BMONOWF: a bit per pixel, each byte from its highest
        for (uint32_t i = 0; i < (mono ? 32 : 1) && il_left; ++i, --il_left) {
            put(x0 + static_cast<int>(il_x), il_row + static_cast<int>(il_y), !mono ? v : R(v >> (i ^ 7) & 1 ? 0x1c24 : 0x1c20));
            if (++il_x == static_cast<uint32_t>(w)) il_x = 0, ++il_y;
        }
    }

    // --- pixels ---
    struct Fragment {
        double z; // 0 to 1
        Color diffuse, spec;
        double fog, s[2], t[2], rho[2];
    };
    Color texel(const Tmu& t, uint32_t level, int x, int y) {
        const uint32_t fmt = t.ctl & 7, lw = log_of(t.width), lh = log_of(t.height);
        const int w = std::max(1 << lw >> level, 1), h = std::max(1 << lh >> level, 1);
        auto wrap = [&](int v, int n, bool clamp) { return clamp ? std::clamp(v, t.ctl2 & 0x20 ? -1 : 0, t.ctl2 & 0x20 ? n : n - 1) : v & (n - 1); };
        x = wrap(x, w, t.ctl & 1u << 28), y = wrap(y, h, t.ctl & 1u << 27);
        if (x < 0 || y < 0 || x >= w || y >= h) return unpack(t.border);
        const uint32_t n = fmt == 6 ? 4 : 2;
        int64_t at;
        if (chip == kG400 && (t.org[0] & 4)) { // the card finds the levels from the size of the first, each on 32 bytes
            at = t.org[0] & ~31u;
            for (uint32_t l = 0; l < level; ++l) {
                const uint32_t size = (std::max(1u << lw >> l, 1u) * std::max(1u << lh >> l, 1u) * n + 31) & ~31u;
                if (!l && size != t.org[1]) fail("first texture level of %u bytes, TEXORG1 %u", size, t.org[1]);
                if (size <= 32) fail("texture level after one of %u bytes", size);
                at += size;
            }
        } else {
            at = t.org[level] & ~31u;
        }
        const uint32_t v = load(at + (int64_t{y} * w + x) * n, n);
        auto f = [v](int shift, int bits) { return (v >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        switch (fmt) {
        case 6: return unpack(v);
        case 4: return {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        case 3: return {{f(11, 5), f(5, 6), f(0, 5), t.ctl & 0x400000 ? 1.0 : 0.0}};
        case 2: return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        default: return fail("texture format %u", fmt), unpack(0);
        }
    }
    static uint32_t log_of(uint32_t reg) { return 31 - static_cast<uint32_t>(__builtin_clz((reg >> 18 & 0x7ff) + 1)); }
    Color bilinear(const Tmu& t, uint32_t level, double s, double v, bool lin) {
        // the border is that of GL_CLAMP, the only mode Mesa enables it for: the coordinate ends at the edge
        const bool border = t.ctl2 & 0x20;
        if (border && (t.ctl & 1u << 28)) s = sat(s);
        if (border && (t.ctl & 1u << 27)) v = sat(v);
        const double x = s * std::max(1u << log_of(t.width) >> level, 1u), y = v * std::max(1u << log_of(t.height) >> level, 1u);
        if (!lin) return texel(t, level, static_cast<int>(std::floor(x)) - (border && s == 1), static_cast<int>(std::floor(y)) - (border && v == 1));
        const int x0 = static_cast<int>(std::floor(x - 0.5)), y0 = static_cast<int>(std::floor(y - 0.5));
        const double fx = x - 0.5 - x0, fy = y - 0.5 - y0;
        Color r{};
        for (int i = 0; i < 4; ++i) {
            const Color c = texel(t, level, x0 + (i & 1), y0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r.c[k] += c.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        return r;
    }
    Color sample(const Tmu& t, double s, double v, double rho) {
        if ((t.ctl & 0x02000100) != 0x02000100 || (t.ctl >> 9 & 0x7ff) != (((t.width >> 18) + 1) & 0x7ff)) fail("TEXCTL %x for width %x", t.ctl, t.width);
        for (uint32_t r : {t.width, t.height})
            if ((r >> 9 & 63) != ((2 - log_of(r)) & 63) || (r & 63) != ((log_of(r) + tw_add) & 63)) fail("TEXWIDTH or TEXHEIGHT %x", r);
        const uint32_t min = t.filter & 15, levels = (t.filter >> 29 | (t.filter >> 18 & 1) << 3) + 1;
        const double lod = std::log2(std::max(rho, 1e-9)), thres = (t.filter >> 21 & 0xff) == 0x20 ? 0.5 : 0.0;
        const bool mag = t.filter >> 4 & 15;
        if (lod <= thres) return bilinear(t, 0, s, v, mag);
        if (min == 0 || min == 2) return bilinear(t, 0, s, v, min == 2);
        const double top = levels - 1.0, l = std::min(lod, top);
        if (min == 8 || min == 10) return bilinear(t, static_cast<uint32_t>(std::min(std::ceil(l + 0.5) - 1, top)), s, v, min == 10);
        if (min != 9 && min != 12) return fail("minification filter %x", min), unpack(0);
        const auto a = static_cast<uint32_t>(std::floor(l)), b = std::min(a + 1, levels - 1);
        const Color p = bilinear(t, a, s, v, min == 12), q = bilinear(t, b, s, v, min == 12);
        Color r;
        for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (l - a);
        return r;
    }
    static bool compare(uint32_t mode, double a, double b) {
        switch (mode) {
        case 2: return a == b;
        case 3: return a != b;
        case 4: return a < b;
        case 5: return a <= b;
        case 6: return a > b;
        case 7: return a >= b;
        default: return true;
        }
    }
    uint32_t tw_add = 0;

    void shade(int x, int y, const Fragment& f) {
        if (clipped(x, y)) return;
        static constexpr uint16_t kPattern[16] = {0xffff, 0xa5a5, 0x5a5a, 0xa0a0, 0x5050, 0x0a0a, 0x0505, 0x8020,
                                                  0x0401, 0x1040, 0x0208, 0x0802, 0x4010, 0x0104, 0x2080, 0x0000};
        const uint32_t dwg = R(0x1c00), ac = R(0x2c7c), maccess = R(0x1c04);
        if (!(kPattern[dwg >> 20 & 15] >> ((y & 3) * 4 + (x & 3)) & 1)) return;

        Color c = f.diffuse;
        const uint32_t asel = ac >> 24 & 3;
        if ((dwg & 15) == 6) {
            const bool dual = chip == kG400 && (tmu[0].ctl2 & 0x80);
            const Color t0 = sample(tmu[0], f.s[0], f.t[0], f.rho[0]), t1 = dual ? sample(tmu[1], f.s[1], f.t[1], f.rho[1]) : t0;
            if (chip == kG400) {
                const uint32_t td0 = R(0x2cf8), td1 = R(0x2cfc);
                const Color fcol = unpack(R(0x1c24));
                c = combine(td0, t0, f.diffuse, fcol, t0, f.diffuse);
                if (dual) c = combine(td1, t1, f.diffuse, fcol, t0, c);
            } else {
                const uint32_t mod = tmu[0].ctl >> 29 & 1, c2 = tmu[0].ctl2 & 7;
                Color r = t0;
                for (int k = 0; k < 3; ++k) {
                    if (c2 == 1) r.c[k] = f.diffuse.c[k] + (t0.c[k] - f.diffuse.c[k]) * t0.c[3];
                    else if (c2 & 2) r.c[k] = f.diffuse.c[k];
                    else if (mod) r.c[k] = t0.c[k] * f.diffuse.c[k];
                }
                r.c[3] = asel == 0 ? t0.c[3] : asel == 1 ? f.diffuse.c[3] : t0.c[3] * f.diffuse.c[3];
                c = r;
            }
            if (chip == kG400 && asel == 1) c.c[3] = f.diffuse.c[3];
            if (tmu[0].ctl2 & 0x40)
                for (int k = 0; k < 3; ++k) c.c[k] = sat(c.c[k] + f.spec.c[k]);
        }
        if (maccess & 1u << 26) {
            const Color fog = unpack(R(0x1cf4));
            for (int k = 0; k < 3; ++k) c.c[k] = fog.c[k] + (c.c[k] - fog.c[k]) * f.fog;
        }
        if ((ac & 0x1000) && !compare(ac >> 13 & 7, std::floor(c.c[3] * 255 + 0.5), ac >> 16 & 255)) return;

        const uint32_t sctl = chip == kG400 ? R(0x2ccc) : 0, st = R(0x2cc8), zmode = dwg >> 8 & 7;
        const bool z24 = (maccess >> 3 & 3) == 3, stencil = sctl != 0;
        const bool atype_z = (dwg & 0x70) == 0x30;
        if (zmode || atype_z || stencil) {
            const uint32_t zn = z24 ? 4 : 2, max = z24 ? 0xffffff : 0xffff;
            // Storm: ZORG counts from YDSTORG in depth units, in 24 address bits (2164W manual ZORG)
            if (chip == kStorm && (R(0x1c0c) & 511)) fail("ZORG %x not a multiple of 512", R(0x1c0c));
            const int64_t at = chip == kStorm ? (R(0x1c0c) + (R(0x1c94) + int64_t{y} * pitch() + x) * zn) & 0xffffff
                                              : R(0x1c0c) + (int64_t{y} * pitch() + x) * zn;
            const uint32_t old = load(at, zn), old_z = z24 ? old >> 8 : old, old_s = z24 ? old & 255 : 0; // stencil in the low byte
            const uint32_t nz = static_cast<uint32_t>(std::min(std::floor(f.z * (max + 1.0) + 0.5), double(max)));
            if (stencil && !z24) fail("stencil without a stencil buffer");
            const uint32_t mask = st >> 8 & 255, wm = st >> 16 & 255, ref = st & 255;
            const bool sp = !stencil || ((sctl & 7) != 1 && compare(sctl & 7, ref & mask, old_s & mask)), zp = compare(zmode, nz, old_z);
            const uint32_t op = !stencil ? 0 : !sp ? sctl >> 3 & 7 : !zp ? sctl >> 6 & 7 : sctl >> 9 & 7;
            uint32_t s = old_s;
            switch (op) {
            case 1: s = 0; break;
            case 2: s = ref; break;
            case 3: s = std::min(old_s + 1, 255u); break;
            case 4: s = old_s ? old_s - 1 : 0; break;
            case 5: s = ~old_s & 255; break;
            case 6: s = (old_s + 1) & 255; break;
            case 7: s = (old_s - 1) & 255; break;
            default: break;
            }
            s = (s & wm) | (old_s & ~wm);
            const uint32_t z = sp && zp && atype_z ? nz : old_z;
            store(at, z24 ? z << 8 | s : z, zn);
            if (!sp || !zp) return;
        }

        const uint32_t n = cpp(), sf = ac & 15, df = ac >> 4 & 15;
        const uint32_t dv = load(origin() + (int64_t{y} * pitch() + x) * n, n);
        const Color d = n == 4 ? unpack(dv) : Color{{(dv >> 11) / 31.0, (dv >> 5 & 63) / 63.0, (dv & 31) / 31.0, 1}};
        Color o;
        for (int k = 0; k < 4; ++k) {
            const double sa = c.c[3], da = d.c[3];
            const double kS[9] = {0, 1, d.c[k], 1 - d.c[k], sa, 1 - sa, da, 1 - da, k == 3 ? 1 : std::min(sa, 1 - da)};
            const double kD[8] = {0, 1, c.c[k], 1 - c.c[k], sa, 1 - sa, da, 1 - da};
            if (sf > 8 || df > 7) return fail("blend factors of ALPHACTRL %x", ac);
            o.c[k] = sat(c.c[k] * kS[sf] + d.c[k] * kD[df]);
        }
        auto u = [](double v, int m) { return static_cast<uint32_t>(v * m + 0.5); };
        put(x, y, n == 4 ? u(o.c[3], 255) << 24 | u(o.c[0], 255) << 16 | u(o.c[1], 255) << 8 | u(o.c[2], 255)
                         : u(o.c[0], 31) << 11 | u(o.c[1], 63) << 5 | u(o.c[2], 31));
    }

    // --- trapezoids ---
    int tx = 0, ty = 0;
    bool fresh = true;
    void trap_start() { fresh = true; }
    void trapezoid() {
        const uint32_t dwg = R(0x1c00), lines = R(0x1c5c) & 0xffff;
        int y = ydst(), xl = static_cast<int32_t>(R(0x1ca8)), xr = static_cast<int32_t>(R(0x1cac));
        if ((dwg & 15) == 6 && !has_tmu) fail("textured trapezoid without a texture unit");
        if (dwg & 0x800) ++fills;
        if (fresh) tx = xl, ty = y, fresh = false;
        const bool still = dwg & 0x1000; // ARZERO
        const uint32_t sgn = dwg & 0x2000 ? 0 : R(0x1c58);
        int32_t ar0 = static_cast<int32_t>(R(0x1c60)), ar1 = static_cast<int32_t>(R(0x1c64)), ar2 = static_cast<int32_t>(R(0x1c68));
        int32_t ar4 = static_cast<int32_t>(R(0x1c70)), ar5 = static_cast<int32_t>(R(0x1c74)), ar6 = static_cast<int32_t>(R(0x1c78));
        auto s15 = [&](uint32_t r) { return static_cast<int32_t>(R(r)) / 32768.0; };
        auto at = [&](uint32_t start, uint32_t dx, uint32_t dy, int x, int ay) {
            return s15(start) + s15(dx) * (x - tx) + s15(dy) * (ay - ty);
        };
        for (uint32_t l = 0; l < lines; ++l, ++y) {
            for (int x = xl; x < xr; ++x) {
                if (dwg & 0x800) {
                    put(x, y, R(0x1c24));
                    continue;
                }
                if (clipped(x, y)) continue;
                Fragment f{};
                f.z = sat(at(0x1cc0, 0x1cc8, 0x1ccc, x, y) / 65536);
                static constexpr uint32_t kReg[3][3] = {{0x1cd0, 0x1cd8, 0x1cdc}, {0x1ce0, 0x1ce8, 0x1cec}, {0x1cf0, 0x1cf8, 0x1cfc}};
                for (int k = 0; k < 3; ++k) f.diffuse.c[k] = sat(at(kReg[k][0], kReg[k][1], kReg[k][2], x, y) / 255);
                f.diffuse.c[3] = sat(at(0x2c70, 0x2c74, 0x2c78, x, y) / 255);
                f.fog = 1;
                if ((dwg & 15) == 6) {
                    const double q = at(0x2c20, 0x2c10, 0x2c14, x, y);
                    f.s[0] = at(0x2c18, 0x2c00, 0x2c04, x, y) / q, f.t[0] = at(0x2c1c, 0x2c08, 0x2c0c, x, y) / q;
                    f.rho[0] = 1e-9; // not modelled here: the first level
                }
                shade(x, y, f);
            }
            if (still) continue;
            auto step = [](int32_t& err, int32_t d, int32_t add, int& x, bool neg) {
                while (err < 0 && d > 0) x += neg ? -1 : 1, err += d;
                err += add;
            };
            step(ar1, ar0, ar2, xl, sgn & 2), step(ar4, ar6, ar5, xr, sgn & 0x20);
        }
        ++triangles;
        set_ydst(y), reg[0x1ca8 / 4] = static_cast<uint32_t>(xl), reg[0x1cac / 4] = static_cast<uint32_t>(xr);
        reg[0x1c64 / 4] = static_cast<uint32_t>(ar1), reg[0x1c70 / 4] = static_cast<uint32_t>(ar4);
    }

    // --- WARP ---
    void start_warp(uint32_t v) {
        if (!(v & 3)) return pipe = ~0u, void();
        const uint32_t pa = v & ~3u;
        if ((v & 3) != 3 || (pa & 255) || pa < dma_pa || pa >= dma_pa + dma_bytes) return fail("microcode address %x", v);
        pipe = dma[pa - dma_pa], ++switches; // the test's microcode is its number
    }
    void vertices() {
        const uint32_t from = R(0x2c40), end = R(0x2c44), size = (R(0x1dcc) & 63) + 1, at = from & ~3u;
        const bool dual = pipe >= 8;
        if (pipe == ~0u || (from & 3) != 3 || size != (dual ? 10 : 8)) return fail("vertices with pipe %u, size %u", pipe, size);
        if (at < dma_pa || end > dma_pa + dma_bytes || (end - at) % (size * 12)) return fail("vertices %x to %x", at, end);
        if (dual != (chip == kG400 && (tmu[0].ctl2 & 0x80) && (R(0x1c00) & 15) == 6) && dual) return fail("two units without DUALTEX");
        for (uint32_t p = at; p < end; p += size * 12) {
            uint32_t v[3][10] = {};
            for (uint32_t i = 0; i < 3; ++i) memcpy(v[i], dma + (p - dma_pa) + i * size * 4, size * 4);
            triangle(v, dual);
        }
    }
    void triangle(const uint32_t (&v)[3][10], bool dual) {
        ++triangles;
        double p[3][4];
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 4; ++k) {
                float f;
                memcpy(&f, &v[i][k], 4);
                p[i][k] = f;
            }
        auto edge = [](const double* a, const double* b, double x, double y) { return (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]); };
        const double area = edge(p[0], p[1], p[2][0], p[2][1]);
        if (area == 0) return;
        for (int i = 0; i < 3; ++i)
            if (std::fabs(p[i][0]) > 4200 || std::fabs(p[i][1]) > 4200) return fail("vertex outside of the range");
        const int x0 = std::max(static_cast<int>(std::floor(std::min({p[0][0], p[1][0], p[2][0]}))), 0), y0 = std::max(static_cast<int>(std::floor(std::min({p[0][1], p[1][1], p[2][1]}))) - 1, 0);
        const int x1 = std::min(static_cast<int>(std::ceil(std::max({p[0][0], p[1][0], p[2][0]}))), 4095), y1 = std::min(static_cast<int>(std::ceil(std::max({p[0][1], p[1][1], p[2][1]}))), 4095);
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(p[(i + 1) % 3], p[(i + 2) % 3], x, y) / area;
        };
        auto f32 = [&](int i, int k) {
            float f;
            memcpy(&f, &v[i][k], 4);
            return double{f};
        };
        auto coord = [&](const double* w, int k) {
            double n = 0, d = 0;
            for (int i = 0; i < 3; ++i) n += w[i] * p[i][3] * f32(i, k), d += w[i] * p[i][3];
            return n / d;
        };
        const bool fog_pipe = pipe & 1, spec_pipe = pipe & 4;
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                if (clipped(x, y)) continue;
                const double sy = y + 0.125; // where the driver places the rows for this chip
                double w[3];
                weights(x, sy, w);
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const double *a = p[(i + 1) % 3], *b = p[(i + 2) % 3];
                    const double ex = (b[0] - a[0]) * (area > 0 ? 1 : -1), ey = (b[1] - a[1]) * (area > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0))); // left and top edges
                }
                if (!in) continue;
                Fragment f{};
                auto lin = [&](int k, int shift) {
                    double r = 0;
                    for (int i = 0; i < 3; ++i) r += w[i] * (v[i][k] >> shift & 255) / 255.0;
                    return sat(r);
                };
                for (int i = 0; i < 3; ++i) f.z += w[i] * p[i][2];
                f.z = sat(f.z);
                for (int k = 0; k < 4; ++k) f.diffuse.c[k] = lin(4, k == 3 ? 24 : 16 - 8 * k);
                for (int k = 0; k < 3; ++k) f.spec.c[k] = spec_pipe ? lin(5, 16 - 8 * k) : 0;
                f.fog = fog_pipe ? lin(5, 24) : 1;
                for (int u = 0; u < (dual ? 2 : 1); ++u) {
                    if ((R(0x1c00) & 15) != 6) break;
                    f.s[u] = coord(w, 6 + 2 * u), f.t[u] = coord(w, 7 + 2 * u);
                    // one level of detail for 2x2 pixels, from their first row and column, as the software pipe has it
                    double wx[2][3], wy[2][3];
                    const int qx = x & ~1, qy = y & ~1;
                    for (int i = 0; i < 2; ++i) weights(qx + i, qy + 0.125, wx[i]), weights(qx, qy + i + 0.125, wy[i]);
                    const double sw = std::exp2(log_of(tmu[u].width)), sh = std::exp2(log_of(tmu[u].height));
                    const double dx = std::hypot((coord(wx[1], 6 + 2 * u) - coord(wx[0], 6 + 2 * u)) * sw, (coord(wx[1], 7 + 2 * u) - coord(wx[0], 7 + 2 * u)) * sh);
                    const double dy = std::hypot((coord(wy[1], 6 + 2 * u) - coord(wy[0], 6 + 2 * u)) * sw, (coord(wy[1], 7 + 2 * u) - coord(wy[0], 7 + 2 * u)) * sh);
                    f.rho[u] = std::max(dx, dy);
                }
                shade(x, y, f);
            }
    }
};

// What the pixel PLL of a G200 family chip makes of M, N and P: the output and VCO in Hz, false for values the chip does
// not take. The G200 from its manual (4.7.8), the server chips from the searches of Linux mgag200, the only source.
struct PllOut {
    bool ok = false;
    double hz = 0, vco = 0, vco_min = 0, vco_max = 0;
};
inline PllOut pll_decode(fb::mga::MgaPll pll, uint8_t mr, uint8_t nr, uint8_t pr, uint32_t ref_khz) {
    using fb::mga::MgaPll;
    PllOut o;
    auto set = [&o](double ref, double mul, double div, double post, double lo, double hi, bool valid) {
        o.ok = valid && div > 0 && post > 0, o.vco = ref * mul / div, o.hz = o.vco / post, o.vco_min = lo, o.vco_max = hi;
    };
    switch (pll) {
    case MgaPll::kG200: {
        const uint32_t p = pr & 7, s = pr >> 3 & 3, vco = static_cast<uint32_t>(uint64_t{ref_khz} * (nr + 1u) / (mr + 1u));
        const uint32_t band = vco < 100000 ? 0 : vco < 140000 ? 1 : vco < 180000 ? 2 : 3;
        set(ref_khz * 1e3, nr + 1, mr + 1, p + 1, 50e6, 250e6, mr >= 1 && mr <= 6 && nr >= 7 && nr <= 127 && (p == 0 || p == 1 || p == 3 || p == 7) && s == band && !(pr & 0xe0));
        break;
    }
    case MgaPll::kSe00: set(25e6, nr + 1 + ((mr & 0x80) << 1), (mr & 0x1f) + 1, (pr & 7) + 1, 160e6, 320e6, !(mr & 0x60) && !(pr & 0xf8)); break;
    case MgaPll::kSe04: set(25e6, nr + 1, (mr & 0x1f) + 1, ((pr & 15) + 1) * 2.0, 800e6, 1600e6, (mr & 0xe0) == 0x80); break; // a divider by 2 after P
    case MgaPll::kWb: {
        const uint32_t n = (nr | (mr & 0x80) << 1 | (pr & 0xc0) << 3) + 1;
        set(48e6, n, (mr & 0x7f) + 1, (pr & 0x3f) + 1, 150e6, 550e6, !(mr & 0x70) && !(pr & 0x38));
        break;
    }
    case MgaPll::kEw3: {
        const uint32_t n = nr | (mr & 0x80) << 1 | (pr & 0xc0) << 3, p1 = pr & 7, p2 = pr >> 3 & 7;
        set(25e6, n, mr & 0x7f, p1 * p2, 400e6, 800e6, p1 && p2);
        break;
    }
    case MgaPll::kEv: set(50e6, nr + 1, (mr & 0x7f) + 1, (pr & 0x3f) + 1, 150e6, 550e6, !(mr & 0x70) && !(pr & 0x30)); break;
    case MgaPll::kEh: set(33333e3, nr + 1 + ((mr & 0x80) << 1), (mr & 0x1f) + 1, (pr & 0x1f) + 1, 400e6, 800e6, !(mr & 0x60) && !(pr & 0xf0)); break;
    case MgaPll::kEh3: set(25e6, nr, 1, mr, 1500e6, 3000e6, !pr); break; // VCO reference * N, divided by M
    case MgaPll::kEh5: {
        const uint32_t a = (nr & 15) + 1, b = (nr >> 4) + 1;
        set(25e6, mr | (pr & 1) << 8, 1, 4.0 * a * b, 2500e6, 10000e6, b <= a && a <= 8 && !(pr & 0xfe));
        break;
    }
    case MgaPll::kEr: {
        const uint32_t r = pr & 7, o5 = mr >> 3;
        set(48e6, nr + 1, r + 1, (1u << (mr & 3)) * (o5 + 1), 1056e6, 1488e6, (pr >> 3) == r && !(mr & 4) && o5 >= 5);
        break;
    }
    }
    return o;
}

// The display of the G200 server chips and of the G200 for the server driver: VGA and extension registers, the DAC
// with its PLL and palette, the BMC that reads the screen, the DDC monitor and video memory that repeats past its size.
// It reports changes of the display while the sequencer runs or the BMC scans, and keeps the last PLL setting.
struct Display {
    Card card; // the drawing engine, card.vram is the memory
    fb::mga::MgaPll pll = fb::mga::MgaPll::kSe00;
    bool sync_bmc = false, aliasing = true;
    uint8_t ddc_sda = 1, ddc_scl = 2;
    uint32_t rev = 0, bar_bytes = 0;
    uint8_t seq[8] = {}, gfx[16] = {}, crtc[64] = {}, ecrt[64] = {}, dac[256] = {}, misc = 0, palmask = 0;
    uint8_t seq_i = 0, gfx_i = 0, crtc_i = 0, ecrt_i = 0, dac_i = 0, bytes[0x4000] = {};
    uint8_t pal[768] = {};
    uint32_t pal_at = 0, status_reads = 0, vcount = 0, memctl = 0, tagfifo_pulses = 0;
    DdcSlave ddc;
    // BMC: scans until remfreqmsk, then finishes its line (remhsyncsts 0) and frame (remvsyncsts 1)
    enum { kScanning, kAsked, kLineDone, kStopped } bmc = kScanning;
    uint32_t bmc_reads = 0, bmc_restarts = 0, spare_touched = 0;
    uint32_t pll_writes = 0, pll_writes_running = 0, display_writes_scanning = 0;
    uint8_t pll_regs[3] = {}; // m, n, p as written last
    std::vector<std::string> events;
    std::function<void(const std::string&)> error;
    // TI TVP3026 of the Millennium boards: indexed registers, pixel, memory and loop PLLs (N, M, P, status) behind one
    // address register, cursor RAM, colours and position
    bool tvp = false;
    uint8_t tvp_reg[64] = {}, tvp_pll[3][3] = {}, tvp_pll_addr = 0, cur_ram[1024] = {}, cur_col[4][3] = {}, cur_pos[4] = {};
    uint32_t cur_col_at = 0, cur_ram_at = 0, cur_ram_outside_blank = 0, insts1_reads = 0, tvp_pll_running = 0;
    bool in_blank = false;

    void fail(const std::string& s) { error(s); }
    // The TVP3026 PLL output in Hz: VCO = 8 * 14.31818 MHz * (65 - M) / (65 - N), 110 to 220 MHz, divided by 2^P
    struct TvpClock {
        bool ok;
        double vco, hz;
    };
    TvpClock tvp_clock(int pll) const {
        const uint32_t n = tvp_pll[pll][0] & 0x3fu, m = tvp_pll[pll][1] & 0x3fu, p = tvp_pll[pll][2] & 3u;
        if (n < 40 || n > 62 || m < 1 || m > 62) return {false, 0, 0}; // 65 - N from 3 to 25, 65 - M to 64
        const double vco = 8 * 14.31818e6 * (65 - m) / (65 - n);
        return {vco >= 110e6 && vco <= 220e6, vco, vco / (1u << p)};
    }
    uint8_t tvp_read(uint8_t i) {
        const int pll = i == 0x2d ? 0 : i == 0x2e ? 1 : i == 0x2f ? 2 : -1;
        if (pll >= 0) {
            const uint32_t at = tvp_pll_addr >> (2 * pll) & 3u;
            if (at == 3) return pll == 2 || tvp_clock(pll).ok ? 0x40 : 0x00; // locked
            return tvp_pll[pll][at];
        }
        if (i == 0x2b) { // GENIO: an output at 1 in 0x2a pulls its line low; the monitor holds SDA
            uint8_t v = static_cast<uint8_t>(tvp_reg[0x2b] & ~(ddc_sda | ddc_scl));
            if (!(tvp_reg[0x2a] & ddc_sda) && ddc.line_sda()) v |= ddc_sda;
            if (!(tvp_reg[0x2a] & ddc_scl)) v |= ddc_scl;
            return v;
        }
        if (i == 0x01) return 0x21; // revision B or later
        if (i == 0x3f) return 0x26;
        return i < 64 ? tvp_reg[i] : 0;
    }
    void tvp_write(uint8_t i, uint8_t v) {
        if (i >= 64) return fail("TVP3026 index beyond 0x3f");
        const int pll = i == 0x2d ? 0 : i == 0x2e ? 1 : i == 0x2f ? 2 : -1;
        if (pll >= 0) { // writes step the index of their PLL to the status, which stays
            const uint32_t at = tvp_pll_addr >> (2 * pll) & 3u;
            if (at == 3) return fail("TVP3026 PLL status written");
            if (pll == 0 && sequencer_runs()) ++tvp_pll_running, fail("TVP3026 pixel PLL written while the sequencer runs");
            if (pll == 0) changed("pixel PLL");
            tvp_pll[pll][at] = v;
            tvp_pll_addr = static_cast<uint8_t>((tvp_pll_addr & ~(3u << (2 * pll))) | (at + 1) << (2 * pll));
            return;
        }
        if (i == 0x2c) return void(tvp_pll_addr = v);
        tvp_reg[i] = v;
        if (i == 0x06) cur_ram_at = (cur_ram_at & 0xffu) | (v >> 2 & 3u) << 8;
        if (i == 0x2a || i == 0x2b) ddc.update(!(tvp_reg[0x2a] & ddc_scl), !(tvp_reg[0x2a] & ddc_sda));
    }
    bool tvp_w8(uint32_t off, uint8_t v) {
        switch (off) {
        case 0x3c00: dac_i = v, pal_at = v * 3u, cur_ram_at = (cur_ram_at & 0x300u) | v; return true;
        case 0x3c04: cur_col_at = (v & 3u) * 3u; return true;
        case 0x3c05: cur_col[cur_col_at / 3 % 4][cur_col_at % 3] = v, ++cur_col_at; return true;
        case 0x3c0a: tvp_write(dac_i, v); return true;
        case 0x3c0b: // A9:A8 of the address carry into XCURCTRL
            if (!in_blank) ++cur_ram_outside_blank;
            cur_ram[cur_ram_at & 1023u] = v, cur_ram_at = (cur_ram_at + 1) & 1023u;
            tvp_reg[0x06] = static_cast<uint8_t>((tvp_reg[0x06] & 0xf3u) | (cur_ram_at >> 8) << 2);
            return true;
        case 0x3c0c: case 0x3c0d: case 0x3c0e: case 0x3c0f: cur_pos[off - 0x3c0c] = v; return true;
        default: return false;
        }
    }
    int32_t cursor_x() const { return (cur_pos[0] | (cur_pos[1] & 15) << 8) - 64; }
    int32_t cursor_y() const { return (cur_pos[2] | (cur_pos[3] & 15) << 8) - 64; }
    bool sequencer_runs() const { return seq[0] & 2; }
    bool pll_drives_display() const { // the G200 and G200SE have three sets, clksel 3 takes set C
        using fb::mga::MgaPll;
        return (pll != MgaPll::kG200 && pll != MgaPll::kSe00 && pll != MgaPll::kSe04) || (misc & 0x0c) == 0x0c;
    }
    bool bmc_reads_screen() const { return sync_bmc && bmc != kStopped; }
    void changed(const char* what) { // a register that shapes the picture
        if (bmc_reads_screen()) ++display_writes_scanning, fail(std::string(what) + " written while the BMC scans");
    }
    uint32_t pll_index(int i) const { // m, n, p
        using fb::mga::MgaPll;
        static constexpr uint8_t kG200[] = {0x4c, 0x4d, 0x4e}, kNmP[] = {0xb7, 0xb6, 0xb8}, kMnP[] = {0xb6, 0xb7, 0xb8};
        if (pll == MgaPll::kG200 || pll == MgaPll::kSe00 || pll == MgaPll::kSe04) return kG200[i];
        return pll == MgaPll::kWb || pll == MgaPll::kEw3 || pll == MgaPll::kEr ? kNmP[i] : kMnP[i];
    }
    bool bmc_answers = true;
    uint8_t spare() {
        ++bmc_reads;
        if (!bmc_answers) return static_cast<uint8_t>((dac[0] & 0x80) | 1);
        if (bmc == kAsked && bmc_reads > 3) bmc = kLineDone, bmc_reads = 0;
        else if (bmc == kLineDone && bmc_reads > 5) bmc = kStopped;
        const uint8_t hsync = bmc == kScanning || bmc == kAsked ? 1 : 0, vsync = bmc == kStopped ? 2 : 0;
        return static_cast<uint8_t>((dac[0] & 0x80) | vsync | hsync);
    }
    uint8_t dac_read(uint8_t i) {
        if (i == 0x00) return spare();
        if (i == 0x2b) { // GPIO lines: an output at 1 in XGENIOCTRL pulls its line low; the monitor holds SDA
            uint8_t v = static_cast<uint8_t>(dac[0x2b] & ~(ddc_sda | ddc_scl));
            if (!(dac[0x2a] & ddc_sda) && ddc.line_sda()) v |= ddc_sda;
            if (!(dac[0x2a] & ddc_scl)) v |= ddc_scl;
            return v;
        }
        if (i == 0x4f) return 0x40; // the G200 PLL locked
        return dac[i];
    }
    void dac_write(uint8_t i, uint8_t v) {
        if (i == 0x00 || i == 0x31) {
            if (!sync_bmc) ++spare_touched, fail("BMC registers of a chip without the handshake");
            if (i == 0x00) {
                if ((v & 0x80) && !(dac[0] & 0x80)) bmc = kAsked, bmc_reads = 0, events.push_back("bmc stop");
                if (!(v & 0x80) && (dac[0] & 0x80)) events.push_back("bmc start"), bmc = kScanning;
            } else if ((dac[0x31] & 0x08) && !(v & 0x08)) {
                ++bmc_restarts, events.push_back("bmc rstlvl2");
            }
        }
        for (int k = 0; k < 3; ++k)
            if (i == pll_index(k)) {
                ++pll_writes;
                if (sequencer_runs() && pll_drives_display()) ++pll_writes_running, fail("pixel PLL written while the sequencer runs");
                changed("pixel PLL");
                pll_regs[k] = v;
            }
        dac[i] = v;
        if (i == 0x2a || i == 0x2b) ddc.update(!(dac[0x2a] & ddc_scl), !(dac[0x2a] & ddc_sda));
    }
    uint8_t r8(uint32_t off) {
        switch (off) {
        case 0x1fc5: return seq[seq_i & 7];
        case 0x1fcf: return gfx[gfx_i & 15];
        case 0x1fd5: return crtc[crtc_i & 63];
        case 0x1fdf: return ecrt[ecrt_i & 63];
        case 0x1fcc: return misc;
        case 0x3c0a: return tvp ? tvp_read(dac_i) : dac_read(dac_i);
        case 0x1fda: return in_blank = ++insts1_reads >> 1 & 1, static_cast<uint8_t>(in_blank); // display enable: blanking every other pair
        case 0x1e16: return 0; // the drawing engine idle
        case 0x1e20: return static_cast<uint8_t>(sequencer_runs() ? vcount += 2 : vcount);
        default: return bytes[off & 0x3fff];
        }
    }
    void w8(uint32_t off, uint8_t v) {
        if (tvp && tvp_w8(off, v)) return;
        switch (off) {
        case 0x1fc4: seq_i = v; break;
        case 0x1fc5:
            if ((seq_i & 7) == 0 && (v & 2) && !(seq[0] & 2)) events.push_back("sequencer on");
            if ((seq_i & 7) == 0 && (seq[0] & 2) && !(v & 2)) events.push_back("sequencer off");
            seq[seq_i & 7] = v;
            break;
        case 0x1fce: gfx_i = v; break;
        case 0x1fcf: gfx[gfx_i & 15] = v; break;
        case 0x1fd4: crtc_i = v; break;
        case 0x1fd5:
            if ((crtc_i & 63) <= 0x18 && (crtc_i & 63) != 0x0c && (crtc_i & 63) != 0x0d && crtc[crtc_i & 63] != v) changed("CRTC timing");
            crtc[crtc_i & 63] = v;
            break;
        case 0x1fde: ecrt_i = v; break;
        case 0x1fdf:
            if (((ecrt_i & 63) == 1 || (ecrt_i & 63) == 2) && (ecrt[ecrt_i & 63] ^ v) & ~0x30) changed("CRTCEXT timing");
            ecrt[ecrt_i & 63] = v;
            break;
        case 0x1fc2:
            if ((misc ^ v) & 0xcc) changed("MISC clock and syncs");
            misc = v;
            break;
        case 0x3c00: dac_i = v, pal_at = v * 3u; break;
        case 0x3c01: pal[pal_at++ % 768] = v; break;
        case 0x3c02: palmask = v; break;
        case 0x3c0a: dac_write(dac_i, v); break;
        case 0x3c0c: case 0x3c0d: case 0x3c0e: case 0x3c0f: cur_pos[off - 0x3c0c] = v; break;
        default: bytes[off & 0x3fff] = v; break;
        }
    }
    // Cursor of the MGA-1064 DAC at x, y of its 64x64 map (G200 manual XCURADDH, XCURCTRL): planes 0 and 1 in two
    // 64-bit slices per line, pixel 0 in bit 63. -1 transparent, -2 complement, else the colour of XCURCOL0-2.
    int g_cursor(int x, int y) const {
        const uint32_t base = uint32_t{dac[0x04]} << 10 | (dac[0x05] & 0x3fu) << 18, line = base + static_cast<uint32_t>(y) * 16;
        if (line + 16 > card.vram.size()) return -3;
        auto bit = [&](uint32_t slice) { return card.vram[line + slice * 8 + (63 - x) / 8] >> ((63 - x) & 7) & 1; };
        const int code = bit(1) << 1 | bit(0);
        switch (dac[0x06] & 7) {
        case 1: return code ? code - 1 : -1;                       // three-colour
        case 2: return code == 2 ? -1 : code == 3 ? -2 : code;      // XGA
        case 3: return code < 2 ? -1 : code - 2;                    // X-Windows
        default: return -1;
        }
    }
    uint32_t g_cursor_col(int c) const { return uint32_t{dac[0x08 + 4 * c]} << 16 | uint32_t{dac[0x09 + 4 * c]} << 8 | dac[0x0a + 4 * c]; }
    uint32_t r32(uint32_t off) {
        if (off == 0x1e14) return card.read(off) | ((++status_reads >> 2 & 1) << 3); // vsyncsts toggles
        if (off == 0x1e24) return rev;
        if (off == 0x2e08) return memctl;
        return card.read(off);
    }
    void w32(uint32_t off, uint32_t v) {
        if (off == 0x2e08) {
            if ((memctl & 0x00200000u) && !(v & 0x00200000u)) ++tagfifo_pulses;
            memctl = v;
            return;
        }
        card.write(off, v);
    }
    // Video memory through the aperture: bar_bytes of it, the memory repeats or reads as 0xffff past its size
    uint16_t vr16(size_t off) const {
        if (off >= bar_bytes) return 0xffff;
        if (off + 2 > card.vram.size() && !aliasing) return 0xffff;
        uint16_t v;
        memcpy(&v, &card.vram[off % card.vram.size()], 2);
        return v;
    }
    void vw16(size_t off, uint16_t v) {
        if (off >= bar_bytes || (off + 2 > card.vram.size() && !aliasing)) return;
        memcpy(&card.vram[off % card.vram.size()], &v, 2);
    }
    uint32_t vr32(size_t off) const { return vr16(off) | uint32_t{vr16(off + 2)} << 16; }
    void vw32(size_t off, uint32_t v) { vw16(off, static_cast<uint16_t>(v)), vw16(off + 2, static_cast<uint16_t>(v >> 16)); }
    PllOut clock(uint32_t ref_khz = 27050) const { return pll_decode(pll, pll_regs[0], pll_regs[1], pll_regs[2], ref_khz); }
};

} // namespace emu
