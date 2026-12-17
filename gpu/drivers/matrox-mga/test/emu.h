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
    std::vector<uint8_t> vram;
    uint8_t* dma = nullptr; // system memory at bus address dma_pa
    uint32_t dma_pa = 0, dma_bytes = 0;
    std::function<void(const std::string&)> error;

    uint32_t reg[0x4000 / 4] = {};
    struct Tmu { // latched by TEXCTL2's map1
        uint32_t ctl, ctl2, filter, border, org[5], width, height;
    } tmu[2] = {};
    uint32_t prim = 0, prim_end = 0, il_left = 0, il_x = 0, il_y = 0;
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
    uint32_t cpp() const { return (R(0x1c04) & 3) == 1 ? 2 : 4; }
    int64_t origin() const { return chip == kStorm ? int64_t{R(0x1c94)} * cpp() : R(0x2cb8) & ~3u; }
    bool clipped(int x, int y) const {
        const int64_t row = int64_t{y} * R(0x1c8c) + (chip == kStorm ? R(0x1c94) : 0);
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
        const int64_t at = origin() + (int64_t{y} * R(0x1c8c) + x) * n;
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
        if (op == 4 || op == 6 || op == 7) return trapezoid();
        const int x0 = static_cast<int16_t>(R(0x1c84)), x1 = static_cast<int16_t>(R(0x1c84) >> 16), y = static_cast<int>(R(0x1c90));
        const int lines = static_cast<int>(R(0x1c5c) & 0xffff), w = x1 - x0 + 1;
        if (op == 9) {
            il_left = static_cast<uint32_t>(w * lines), il_x = 0, il_y = 0, ++loads;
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
            put(x0 + static_cast<int>(il_x), static_cast<int>(R(0x1c90)) + static_cast<int>(il_y), !mono ? v : R(v >> (i ^ 7) & 1 ? 0x1c24 : 0x1c20));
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
            const int64_t at = R(0x1c0c) + (int64_t{y} * R(0x1c8c) + x) * zn;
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
        const uint32_t dv = load(origin() + (int64_t{y} * R(0x1c8c) + x) * n, n);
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
        int y = static_cast<int32_t>(R(0x1c90)), xl = static_cast<int32_t>(R(0x1ca8)), xr = static_cast<int32_t>(R(0x1cac));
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
        reg[0x1c90 / 4] = static_cast<uint32_t>(y), reg[0x1ca8 / 4] = static_cast<uint32_t>(xl), reg[0x1cac / 4] = static_cast<uint32_t>(xr);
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

} // namespace emu
