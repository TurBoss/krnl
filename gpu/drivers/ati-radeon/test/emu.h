// Model of the Radeon R100 and R200 drawing engines for host tests, from the register definitions: command processor,
// 2D fills and blits, triangles from immediate vertices, texture units, combiners, tiled depth, stencil and blending.
// It stands for the documented behaviour, not for a real card: level of detail and precision are ideal.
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
#include <set>
#include <string>
#include <vector>

namespace emu {

// One texture stage, PP_TXCBLEND and PP_TXABLEND. src: zero, current, diffuse, specular, constant, textures 0 to 2
inline Color combine(uint32_t cb, uint32_t ab, const Color* src) {
    auto op = [](uint32_t r, double a, double b, double c) {
        a = r >> 15 & 1 ? 1 - a : a, b = r >> 16 & 1 ? 1 - b : b, c = r >> 17 & 1 ? 1 - c : c;
        switch (r >> 18 & 7) {
        case 0: return a * b + c;
        case 1: return a * b - c;
        case 2: return a * b + c - 0.5;
        case 3: return a * (1 - c) + b * c;
        default: return 0.0;
        }
    };
    auto inv = [](uint32_t r, int slot, double v) { return r >> (15 + slot) & 1 ? 1 - v : v; };
    Color o;
    const double scale = 1 << (cb >> 21 & 3), scale_a = 1 << (ab >> 21 & 3);
    auto rgb = [&](int slot, int k) {
        const uint32_t s = cb >> (5 * slot) & 31;
        return s / 2 > 7 ? 0.0 : src[s / 2].c[s & 1 ? 3 : k];
    };
    const bool dot = (cb >> 18 & 7) == 4;
    double d = 0;
    for (int k = 0; k < 3; ++k) d += (inv(cb, 0, rgb(0, k)) - 0.5) * (inv(cb, 1, rgb(1, k)) - 0.5);
    for (int k = 0; k < 3; ++k) o.c[k] = sat(scale * (dot ? d : op(cb, rgb(0, k), rgb(1, k), rgb(2, k))));
    auto alpha = [&](int slot) {
        const uint32_t s = ab >> (4 * slot) & 15;
        return s > 7 ? 0.0 : src[s].c[3];
    };
    o.c[3] = dot && !(ab & 1u << 12) ? o.c[0] : sat(scale_a * op(ab & ~(1u << 12), alpha(0), alpha(1), alpha(2)));
    return o;
}

// One R200 stage, TXCBLEND, TXCBLEND2, TXABLEND and TXABLEND2, into the register its second words name. The arguments:
// zero, diffuse, specular, the constant and R0 to R5, complemented, biased by -0.5, doubled and negated in that order.
inline bool combine_r200(const uint32_t* w, const Color& diffuse, const Color& spec, const Color& factor, Color* reg, uint32_t& defined,
                         const std::function<void(const char*, uint32_t)>& fail) {
    const uint32_t cb = w[0], cb2 = w[1], ab = w[2], ab2 = w[3];
    auto arg = [&](uint32_t r, int slot, bool alpha, int k) {
        const uint32_t code = r >> (5 * slot) & 31, src = code / 2;
        const Color* c = src == 2 ? &diffuse : src == 3 ? &spec : src == 4 ? &factor : nullptr;
        if (src >= 5 && src <= 10) {
            if (!(defined >> (src - 5) & 1)) fail("a stage reads R%u, which holds nothing", src - 5);
            c = &reg[src - 5];
        } else if (code && !c) {
            fail("combiner argument %u", code);
        }
        double v = !c ? 0.0 : alpha ? c->c[code & 1 ? 2 : 3] : c->c[code & 1 ? 3 : k];
        const uint32_t m = r >> (16 + 4 * slot);
        v = m & 1 ? 1 - v : v, v = m & 2 ? v - 0.5 : v, v = m & 4 ? 2 * v : v;
        return m & 8 ? -v : v;
    };
    auto check = [&](uint32_t r2, bool alpha) {
        if ((r2 >> 12 & 3) != 1 || (r2 >> 16 & 7) == 0 || (r2 >> 16 & 7) > 6 || (r2 & ~(alpha ? 0x173707u : 0x073707u))) fail("TX?BLEND2 %x", r2);
        return (r2 >> 8 & 7) > 3 ? 0.0 : double(1 << (r2 >> 8 & 7));
    };
    const double scale = check(cb2, false), scale_a = check(ab2, true);
    auto op = [&](uint32_t r, bool alpha, int k) {
        const double a = arg(r, 0, alpha, k), b = arg(r, 1, alpha, k), c = arg(r, 2, alpha, k);
        switch (r >> 28) {
        case 0: return a * b + c;
        case 3: return a * (1 - c) + b * c;
        default: return fail("combiner operation %x", r), 0.0;
        }
    };
    Color o;
    double dot = 0;
    if (cb >> 28 == 4) {
        if (cb & 0x0f007c00u) fail("C of a dot product %x", cb);
        for (int k = 0; k < 3; ++k) dot += arg(cb, 0, false, k) * arg(cb, 1, false, k);
    }
    for (int k = 0; k < 3; ++k) o.c[k] = sat(scale * (cb >> 28 == 4 ? dot : op(cb, false, k)));
    o.c[3] = sat(scale_a * (ab2 & 1u << 20 ? dot : op(ab, true, 3)));
    const uint32_t rc = (cb2 >> 16 & 7) - 1, ra = (ab2 >> 16 & 7) - 1;
    for (int k = 0; k < 3; ++k) reg[rc].c[k] = o.c[k];
    reg[ra].c[3] = o.c[3];
    if (rc != ra) return fail("colour and alpha of a stage in different registers, %x", cb2 ^ ab2), false;
    defined |= 1u << rc;
    return true;
}

struct Card {
    enum Chip { kR100, kRv100, kRv200, kR200, kRv250, kRv280, kRs300 } chip = kRv100;
    bool r200() const { return chip >= kR200; }
    std::vector<uint8_t> vram;
    uint32_t base = 0;                         // address of the memory for the engines
    const uint8_t* ring = nullptr;             // system memory at bus address ring_pa
    uint32_t ring_pa = 0, ring_dwords = 0, rptr = 0;
    std::function<void(const std::string&)> error;

    std::vector<uint32_t> reg = std::vector<uint32_t>(0x4000 / 4);
    uint32_t pll[64] = {}; // behind CLOCK_CNTL_INDEX and CLOCK_CNTL_DATA
    uint32_t stipple[32] = {}, stipple_at = 0;
    std::vector<uint32_t> host; // HOST_DATA of a blit that waits for it
    size_t host_need = 0;
    std::vector<uint32_t> immediate; // vertices through SE_PORT_DATA0
    size_t immediate_need = 0;
    // What is in caches of the 3D engine and not in memory yet, whether an engine was waited for, and whether the CPU may
    // read old data
    bool color_dirty = false, depth_dirty = false, waited = true, hdp_stale = false;
    std::set<uint32_t> targets; // addresses drawn to since the caches were written
    uint32_t busy = 0;
    uint64_t triangles = 0, pixels = 0, fills = 0, blits = 0, packets = 0, kicks = 0;

    uint32_t R(uint32_t off) const { return reg[off / 4]; }
    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char t[160];
        snprintf(t, sizeof(t), f, a, b);
        error(t);
    }
    bool clean() const { return !color_dirty && !depth_dirty && !hdp_stale; }

    // --- registers ---
    uint32_t read(uint32_t off) {
        if (off == 0x0e40) return busy ? --busy, 64 | 1u << 31 : (waited = true, 64); // the FIFO is empty; idle after some reads
        if (off == 0x0710) return rptr;
        if (off == 0x000c) return pll[R(0x0008) & 63];
        if (off == 0x325c || off == 0x3254 || off == 0x342c) return 0;
        return R(off & 0x3ffc);
    }
    void write(uint32_t off, uint32_t v) {
        if (off == 0x0714) return reg[off / 4] = v, run();
        poke(off, v);
    }
    void run() {
        ++kicks;
        auto at = [&](uint32_t i) {
            uint32_t v;
            memcpy(&v, ring + (i & (ring_dwords - 1)) * 4, 4);
            return v;
        };
        while (rptr != R(0x0714)) {
            const uint32_t h = at(rptr), n = (h >> 16 & 0x3fff) + 1, left = (R(0x0714) - rptr) & (ring_dwords - 1);
            ++packets;
            if (h >> 30 == 2) {
                rptr = (rptr + 1) & (ring_dwords - 1);
                continue;
            }
            if (n + 1 > left) return fail("packet %x of %u dwords cut off", h, n + 1);
            std::vector<uint32_t> w(n);
            for (uint32_t i = 0; i < n; ++i) w[i] = at(rptr + 1 + i);
            if (h >> 30 == 0) {
                for (uint32_t i = 0; i < n; ++i) poke((h & 0x7fff) * 4 + (h & 0x8000 ? 0 : i * 4), w[i]);
            } else if ((h >> 30) == 3 && (h >> 8 & 255) == 0x29 && !r200()) {
                draw(w[0], w[1], w.data() + 2, n - 2);
            } else if ((h >> 30) == 3 && (h >> 8 & 255) == 0x35 && r200()) {
                draw_r200(w[0], w.data() + 1, n - 1);
            } else {
                return fail("packet %x", h);
            }
            rptr = (rptr + n + 1) & (ring_dwords - 1);
        }
        memcpy(const_cast<uint8_t*>(ring) + ring_dwords * 4, &rptr, 4);
    }
    void poke(uint32_t off, uint32_t v) {
        if (off >= 0x4000 || (off & 3)) return fail("register %x", off);
        static const std::set<uint32_t> k3d = {0x1c14, 0x1c18, 0x1c20, 0x1c24, 0x1c28, 0x1c2c, 0x1c38, 0x1c3c, 0x1c40, 0x1c44, 0x1c48, 0x1c4c, 0x1c50,
                                               0x1cc8, 0x1ccc, 0x1d7c, 0x1d80, 0x1d84, 0x1db0, 0x1db4, 0x2080, 0x2084, 0x2140, 0x26c0, 0x26c4, 0x3254, 0x3258, 0x325c};
        static const std::set<uint32_t> k3d2 = {0x1c14, 0x1c18, 0x1c20, 0x1c24, 0x1c28, 0x1c2c, 0x1c38, 0x1c3c, 0x1c40, 0x1c44, 0x1c48, 0x1c4c,
                                                0x1c50, 0x1cc8, 0x1ccc, 0x1d60, 0x1d7c, 0x1d80, 0x1d84, 0x2080, 0x2084, 0x2088, 0x208c, 0x20b0,
                                                0x2140, 0x2180, 0x26c0, 0x26c4, 0x26f0, 0x2cc4, 0x2cf8, 0x2cfc, 0x2d9c, 0x3218, 0x321c, 0x3220};
        auto in = [off](uint32_t a, uint32_t b) { return off >= a && off <= b; };
        if (r200()) {
            if ((in(0x1c00, 0x27ff) || in(0x2c00, 0x2fff) || in(0x3200, 0x3250)) && !k3d2.count(off) && !in(0x2000, 0x203c) && !in(0x2c00, 0x2cbc) &&
                !in(0x2d00, 0x2d8c) && !in(0x2ee0, 0x2ef4) && !in(0x2f00, 0x2f7c))
                return fail("3D register %x", off);
        } else if (in(0x1c00, 0x27ff) && !k3d.count(off) && !in(0x1c54, 0x1c98) && !in(0x1d04, 0x1d18) && !in(0x1d24, 0x1d2c) &&
                   !in(0x1d40, 0x1d48) && !in(0x1d98, 0x1dac) && !in(0x1dd0, 0x1de0) && !in(0x1e00, 0x1e24) && !in(0x2000, 0x203c)) {
            return fail("3D register %x", off);
        }
        reg[off / 4] = v;
        if (in(0x2000, 0x203c)) return vertex_data(v);
        if (r200() && in(0x2d00, 0x2d8c) && (off - 0x2d00) % 0x18 == 0) cached[(off - 0x2d00) / 0x18] = 0;
        if (r200() && off == 0x2084) {
            immediate.clear(), immediate_need = size_t{v >> 16} * vertex_size_r200();
            return;
        }
        switch (off) {
        case 0x0130: hdp_stale &= !(v & 1u << 27); break;
        case 0x000c: if (R(0x0008) & 0x80) pll[R(0x0008) & 63] = v; break;
        case 0x1438: break;
        case 0x143c: blit_2d(); break;
        case 0x17c0: case 0x17e0: host_data(v, off == 0x17e0); break;
        case 0x1720: waited = (v & 3u << 16) == 3u << 16; break;
        case 0x325c: if ((v & 15) == 15) color_dirty = false; break;
        case 0x3254: if ((v & 5) == 5) depth_dirty = false; break;
        case 0x1c5c: case 0x1c74: case 0x1c8c: if (!r200()) cached[(off - 0x1c5c) / 24] = 0; break;
        case 0x1cc8: stipple_at = v & 31; break;
        case 0x1ccc: stipple[stipple_at++ & 31] = v; break;
        case 0x2084:
            immediate.clear(), immediate_need = size_t{v >> 16} * vertex_size(R(0x2080));
            break;
        default: break;
        }
        if (!color_dirty && !depth_dirty && waited) targets.clear();
    }

    // --- memory ---
    size_t place(int64_t at, uint32_t n) {
        if (at < base || at - base + n > static_cast<int64_t>(vram.size())) return fail("access outside of the memory, %x", static_cast<uint32_t>(at)), 0;
        return static_cast<size_t>(at - base);
    }
    uint32_t load(int64_t at, uint32_t n) {
        uint32_t v = 0;
        memcpy(&v, &vram[place(at, n)], n);
        return v;
    }
    void store(int64_t at, uint32_t v, uint32_t n) { memcpy(&vram[place(at, n)], &v, n), hdp_stale = true, ++pixels; }

    // --- 2D ---
    struct Rect2d {
        int64_t at;
        uint32_t pitch;
    };
    Rect2d rect(uint32_t r) const { return {static_cast<int64_t>(r & 0x3fffff) << 10, (r >> 22) * 64}; }
    void dst_pixel(int x, int y, uint32_t v) {
        const uint32_t n = (R(0x146c) >> 8 & 15) == 4 ? 2 : 4, m = R(0x16cc);
        const Rect2d d = rect(R(0x142c));
        if (x > 8191 || y > 8191) return fail("2D coordinates %u, %u", static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        const int64_t at = d.at + int64_t{y} * d.pitch + int64_t{x} * n;
        store(at, (v & m) | (load(at, n) & ~m), n);
    }
    void blit_2d() {
        const uint32_t gmc = R(0x146c), dt = gmc >> 8 & 15, rop = gmc >> 16 & 255, src = gmc >> 24 & 7, n = dt == 4 ? 2 : 4;
        const int w = static_cast<int>(R(0x143c) & 0xffff), h = static_cast<int>(R(0x143c) >> 16);
        const int x = static_cast<int>(R(0x1438) & 0xffff), y = static_cast<int>(R(0x1438) >> 16);
        if (color_dirty || depth_dirty || !waited) fail("2D operation while the 3D caches are dirty");
        if (!(gmc & 2) || (dt != 4 && dt != 6)) return fail("DP_GUI_MASTER_CNTL %x", gmc);
        if (rop == 0xf0) {
            if ((gmc >> 4 & 15) != 13) return fail("brush of DP_GUI_MASTER_CNTL %x", gmc);
            ++fills;
            for (int j = 0; j < h; ++j)
                for (int i = 0; i < w; ++i) dst_pixel(x + i, y + j, R(0x147c));
        } else if (rop == 0xcc && src == 2) {
            if (!(gmc & 1) || (gmc >> 12 & 3) != 3) return fail("source of DP_GUI_MASTER_CNTL %x", gmc);
            ++blits;
            const Rect2d s = rect(R(0x1428));
            const int sx = static_cast<int>(R(0x1434) & 0xffff), sy = static_cast<int>(R(0x1434) >> 16), dx = R(0x16c0) & 1 ? 1 : -1, dy = R(0x16c0) & 2 ? 1 : -1;
            for (int j = 0; j < h; ++j)
                for (int i = 0; i < w; ++i) dst_pixel(x + i * dx, y + j * dy, load(s.at + int64_t{sy + j * dy} * s.pitch + int64_t{sx + i * dx} * n, n));
        } else if (rop == 0xcc && src == 3) {
            host.clear(), host_need = (static_cast<size_t>(w) * static_cast<size_t>(h) + 31) / 32, ++blits;
            if ((w & 7) || (gmc >> 12 & 3) != 0 || !(R(0x16c4) & 1u << 24)) fail("host blit %x", gmc);
        } else {
            fail("DP_GUI_MASTER_CNTL %x", gmc);
        }
    }
    void host_data(uint32_t v, bool last) {
        if (host.size() >= host_need) return fail("host data without a blit");
        host.push_back(v);
        if ((host.size() == host_need) != last) return fail("host data: last word at %u of %u", static_cast<uint32_t>(host.size()), static_cast<uint32_t>(host_need));
        if (!last) return;
        const int w = static_cast<int>(R(0x143c) & 0xffff), h = static_cast<int>(R(0x143c) >> 16);
        for (int i = 0; i < w * h; ++i)
            dst_pixel(static_cast<int>(R(0x1438) & 0xffff) + i % w, static_cast<int>(R(0x1438) >> 16) + i / w,
                      R(host[static_cast<size_t>(i) / 32] >> ((i & 31) ^ 7) & 1 ? 0x15d8 : 0x15dc));
    }

    // --- 3D ---
    static uint32_t vertex_size(uint32_t fmt) {
        static constexpr struct { uint32_t bit, n; } kPart[] = {{1, 1}, {8, 1}, {0x40, 1}, {0x80, 2}, {0x4000, 1}, {0x100, 2}, {0x200, 1}, {0x400, 2}, {0x800, 1}, {0x80000000, 1}};
        uint32_t n = 2;
        for (const auto& p : kPart) n += fmt & p.bit ? p.n : 0;
        return n;
    }
    void vertex_data(uint32_t v) {
        if (immediate.size() >= immediate_need) return fail("vertex data without a primitive");
        immediate.push_back(v);
        if (immediate.size() != immediate_need) return;
        if (r200()) return draw_r200(R(0x2084), immediate.data(), static_cast<uint32_t>(immediate_need));
        draw(R(0x2080), R(0x2084), immediate.data(), static_cast<uint32_t>(immediate_need));
    }
    struct Vtx {
        double x, y, z, w;
        uint32_t argb, spec;
        double st[3][2], q[3];
        double tc[6][4]; // of the R200: s, t, r, q
    };
    struct Tmu {
        uint32_t filter, format, offset, cblend, ablend, factor, size, pitch, border, faces, face[5], format_x;
        bool rect, cube;
        int w, h; // of the first level
    } tmu[6];
    uint64_t cached[6] = {}; // of the first level as a unit has read it; 0 after its address was written
    uint64_t content(uint32_t u) {
        const Tmu& t = tmu[u];
        const uint32_t fmt = t.format & 31;
        const uint32_t bits = fmt == 6 || fmt == 22 ? 32 : fmt == 12 ? 4 : fmt >= 14 || fmt == 2 ? 8 : 16, n = (t.rect ? (t.pitch + 32) * static_cast<uint32_t>(t.h) : static_cast<uint32_t>(t.w * t.h) * bits / 8) & ~3u;
        uint64_t h = 1469598103934665603ull;
        for (uint32_t i = 0; i < n; i += 4) h = (h ^ load(int64_t{t.offset} + i, 4)) * 1099511628211ull;
        return h | 1;
    }
    void latch(uint32_t u) {
        static constexpr uint32_t kFace[3] = {0x1dd0, 0x1e00, 0x1e14};
        Tmu& t = tmu[u];
        uint32_t* const kTo[6] = {&t.filter, &t.format, &t.offset, &t.cblend, &t.ablend, &t.factor};
        for (uint32_t i = 0; i < 6; ++i) *kTo[i] = R(0x1c54 + u * 24 + i * 4);
        t.size = R(0x1d04 + u * 8), t.pitch = R(0x1d08 + u * 8), t.border = R(0x1d40 + u * 4), t.faces = R(0x1d24 + u * 4);
        for (uint32_t i = 0; i < 5; ++i) t.face[i] = R(kFace[u] + i * 4);
        t.rect = t.format & 1u << 7, t.cube = t.format & 1u << 30;
        t.w = t.rect ? static_cast<int>(t.size & 0x7ff) + 1 : 1 << (t.format >> 8 & 15), t.h = t.rect ? static_cast<int>(t.size >> 16 & 0x7ff) + 1 : 1 << (t.format >> 12 & 15);
        if (!(R(0x1c38) & 16u << u)) return;
        if (!(t.format & 1u << 31)) fail("unit %u without perspective", u);
        if ((t.format >> 24 & 3) != u) fail("unit %u reads other coordinates", u);
        if (t.offset & 31) fail("texture offset %x", t.offset);
        if (t.rect != ((R(0x1c50) >> (8 + u) & 1) != 0)) fail("unit %u: coordinates in texels and the kind of its texture differ", u);
        if (t.rect && (t.filter >> 16 & 15)) fail("levels of a rectangle");
        if (t.cube && ((t.filter >> 16 & 15) || (t.filter >> 5 & 7) || (t.filter >> 1 & 15) > 1)) fail("filter %x of a cube map", t.filter);
        if (t.cube && (t.faces != (t.format >> 8 & 255) * 0x01010101u || (t.format >> 16 & 255) != (t.format >> 8 & 255))) fail("faces %x of a cube map", t.faces);
        const uint64_t now = content(u);
        if (cached[u] && cached[u] != now) fail("unit %u has an older content of the texture in its cache", u);
        cached[u] = now;
        if (targets.count(t.offset)) fail("unit %u samples %x, which was drawn to and is in the cache", u, t.offset);
    }
    void draw(uint32_t fmt, uint32_t vf, const uint32_t* p, uint32_t dwords) {
        const uint32_t size = vertex_size(fmt), n = vf >> 16;
        if ((vf & 0xffff) != (4 | 3 << 4 | 1 << 8) || n % 3 || dwords != n * size) return fail("primitive %x with %u dwords", vf, dwords);
        if (!(R(0x2140) & 1 << 8)) return fail("vertices go through the transform");
        for (uint32_t u = 0; u < 3; ++u) latch(u);
        if (R(0x1c48) < 32 || (R(0x1c48) & 7) || (R(0x1c48) & ~0x1ff8u)) fail("colour pitch %u", R(0x1c48));
        if ((R(0x1c3c) & 0x180) && (R(0x1c28) < 32 || (R(0x1c28) & 7))) fail("depth pitch %u", R(0x1c28));
        std::vector<Vtx> v(n);
        auto f32 = [](uint32_t b) {
            float f;
            memcpy(&f, &b, 4);
            return double{f};
        };
        for (Vtx& o : v) {
            o = {}, o.w = 1, o.argb = 0xffffffff, o.q[0] = o.q[1] = o.q[2] = 1;
            o.x = f32(*p++), o.y = f32(*p++);
            if (fmt & 0x80000000) o.z = f32(*p++);
            if (fmt & 1) o.w = f32(*p++);
            if (fmt & 8) o.argb = *p++;
            if (fmt & 0x40) o.spec = *p++;
            static constexpr uint32_t kSt[3] = {0x80, 0x100, 0x400}, kQ[3] = {0x4000, 0x200, 0x800};
            for (uint32_t u = 0; u < 3; ++u) {
                if (fmt & kSt[u]) o.st[u][0] = f32(*p++), o.st[u][1] = f32(*p++);
                if (fmt & kQ[u]) o.q[u] = f32(*p++);
                if ((R(0x1c38) & 16u << u) && !(fmt & kSt[u])) return fail("unit %u without coordinates", u);
            }
            if (!(R(0x1c50) & 1)) o.x *= o.w, o.y *= o.w; // not divided yet
            if (!(R(0x1c50) & 2)) o.z *= o.w;
            static constexpr double kStep[4] = {16, 8, 4, 2};
            const double step = kStep[R(0x1c4c) >> 30];
            auto round = [&](double c) { return std::floor(c * step + (R(0x1c4c) >> 28 & 3 ? 0.5 : 0)) / step; };
            o.x = round(o.x), o.y = round(o.y);
        }
        waited = false, busy = 40;
        for (uint32_t i = 0; i < n; i += 3) triangle(&v[i]);
    }
    // Where a pixel is tested and interpolated. No document has this: it fits the offset of 1/8 that Mesa adds to x and y.
    static constexpr double kCentre = 0.625;
    void triangle(const Vtx* v) {
        ++triangles;
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double area = edge(v[0], v[1], v[2].x, v[2].y);
        if (area == 0) return;
        for (int i = 0; i < 3; ++i)
            if (std::fabs(v[i].x) > 4200 || std::fabs(v[i].y) > 4200) return fail("vertex outside of the range");
        const uint32_t tl = R(0x1c38) & 2 ? R(0x26c0) : 0, br = R(0x1c38) & 2 ? R(0x1c44) : 0x07ff07ff; // the scissor
        const int x0 = std::max(static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))), static_cast<int>(tl & 0x7ff));
        const int y0 = std::max(static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))), static_cast<int>(tl >> 16 & 0x7ff));
        const int x1 = std::min(static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))), static_cast<int>(br & 0x7ff));
        const int y1 = std::min(static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))), static_cast<int>(br >> 16 & 0x7ff));
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / area;
        };
        // s, t and r or q of a unit over q at a point; a cube map has r in place of q
        auto coord = [&](double x, double y, uint32_t u, double* o) {
            double w[3], d = 0, k[3] = {};
            weights(x, y, w);
            for (int i = 0; i < 3; ++i) {
                const double p = w[i] * v[i].w;
                k[0] += p * v[i].st[u][0], k[1] += p * v[i].st[u][1], k[2] += p * v[i].q[u], d += p;
            }
            for (int i = 0; i < 3; ++i) o[i] = k[i] / (tmu[u].cube ? d : k[2]);
        };
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                double w[3];
                weights(x + kCentre, y + kCentre, w);
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                    const double ex = (b.x - a.x) * (area > 0 ? 1 : -1), ey = (b.y - a.y) * (area > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0))); // left and top edges
                }
                if (!in) continue;
                auto lin = [&](uint32_t Vtx::*m, int shift) {
                    double r = 0;
                    for (int i = 0; i < 3; ++i) r += w[i] * (v[i].*m >> shift & 255) / 255.0;
                    return sat(r);
                };
                Color diffuse, spec;
                for (int k = 0; k < 4; ++k) diffuse.c[k] = lin(&Vtx::argb, k == 3 ? 24 : 16 - 8 * k), spec.c[k] = lin(&Vtx::spec, k == 3 ? 24 : 16 - 8 * k);
                Color src[8] = {{}, diffuse, diffuse, spec, {}, {}, {}, {}};
                for (uint32_t u = 0; u < 3; ++u) {
                    if (!(R(0x1c38) & 16u << u)) continue;
                    double at[3], dx[2][3], dy[2][3];
                    coord(x + kCentre, y + kCentre, u, at);
                    // one level of detail for 2x2 pixels, from their first row and column, as the software pipe has it
                    const int qx = x & ~1, qy = y & ~1;
                    for (int i = 0; i < 2; ++i) coord(qx + i + kCentre, qy + kCentre, u, dx[i]), coord(qx + kCentre, qy + i + kCentre, u, dy[i]);
                    const double sw = tmu[u].rect ? 1 : tmu[u].w, sh = tmu[u].rect ? 1 : tmu[u].h;
                    const double rho = std::max(std::hypot((dx[1][0] - dx[0][0]) * sw, (dx[1][1] - dx[0][1]) * sh), std::hypot((dy[1][0] - dy[0][0]) * sw, (dy[1][1] - dy[0][1]) * sh));
                    src[5 + u] = sample(u, at, rho);
                }
                for (uint32_t u = 0; u < 3; ++u)
                    if (R(0x1c38) & 0x1000u << u) src[4] = unpack(tmu[u].factor), src[1] = combine(tmu[u].cblend, tmu[u].ablend, src);
                shade(x, y, w[0] * v[0].z + w[1] * v[1].z + w[2] * v[2].z, src[1], spec);
            }
    }

    // --- R200 3D ---
    uint32_t vertex_size_r200() const {
        const uint32_t f0 = R(0x2088), f1 = R(0x208c);
        uint32_t n = 2 + (f0 & 1) + (f0 >> 1 & 1) + ((f0 >> 11 & 3) == 1) + ((f0 >> 13 & 3) == 1);
        for (uint32_t u = 0; u < 6; ++u) n += f1 >> (3 * u) & 7;
        return n;
    }
    void latch_r200(uint32_t u) {
        Tmu& t = tmu[u];
        const uint32_t b = 0x2c00 + u * 0x20, o = 0x2d00 + u * 0x18;
        t.filter = R(b), t.format = R(b + 4), t.format_x = R(b + 8), t.size = R(b + 12), t.pitch = R(b + 16), t.border = R(b + 20), t.faces = R(b + 24);
        t.offset = R(o), t.factor = R(0x2ee0 + u * 4);
        for (uint32_t i = 0; i < 5; ++i) t.face[i] = R(o + 4 + i * 4);
        t.rect = t.format & 1u << 7, t.cube = t.format & 1u << 30;
        t.w = t.rect ? static_cast<int>(t.size & 0x7ff) + 1 : 1 << (t.format >> 8 & 15), t.h = t.rect ? static_cast<int>(t.size >> 16 & 0x7ff) + 1 : 1 << (t.format >> 12 & 15);
        if (!(R(0x1c38) & 16u << u) || (t.format & 1u << 27)) return; // off, or on without lookups
        if ((t.format >> 24 & 7) != u) fail("unit %u reads other coordinates", u);
        if (t.offset & 31) fail("texture offset %x", t.offset);
        if (t.rect && !(R(0x20b0) & 1u << 12)) fail("unit %u: a rectangle without coordinates in texels", u);
        if (t.rect && (t.filter >> 16 & 15)) fail("levels of a rectangle");
        if ((t.format_x >> 16 & 7) != (t.cube ? 1u : 3u) || (t.format_x & 0xf000)) fail("TXFORMAT_X %x", t.format_x);
        if (t.cube && ((t.filter >> 5 & 7) || (t.filter >> 1 & 15) >= 8)) fail("filter %x of a cube map", t.filter);
        if (t.cube && (t.faces != (t.format >> 8 & 255) * 0x01010101u || (t.format >> 16 & 255) != (t.format >> 8 & 255))) fail("faces %x of a cube map", t.faces);
        if (t.cube && !(R(0x1c50) & 0x10000u << (2 * u))) fail("unit %u: a cube map without s, t and r", u);
        const uint64_t now = content(u);
        if (cached[u] && cached[u] != now) fail("unit %u has an older content of the texture in its cache", u);
        cached[u] = now;
        if (targets.count(t.offset)) fail("unit %u samples %x, which was drawn to and is in the cache", u, t.offset);
    }
    void draw_r200(uint32_t vf, const uint32_t* p, uint32_t dwords) {
        const uint32_t size = vertex_size_r200(), n = vf >> 16, f0 = R(0x2088), f1 = R(0x208c), vte = R(0x20b0), pp = R(0x1c38);
        if ((vf & 0xffff) != (4 | 3 << 4 | 0x40) || n % 3 || dwords != n * size) return fail("primitive %x with %u dwords", vf, dwords);
        if (R(0x2080) & 1) return fail("vertices go through the transform");
        if (chip == kRs300 ? !(R(0x2140) & 1u << 8) : R(0x2140) != 0) return fail("SE_VAP_CNTL_STATUS %x", R(0x2140));
        if ((vte & 0x73f) != 0x300) return fail("SE_VTE_CNTL %x: vertices not in window coordinates with 1/w", vte);
        if ((f0 & ~0x7803u) || (f0 >> 11 & 3) > 1 || (f0 >> 13 & 3) > 1 || (f1 >> 18)) return fail("vertex format %x %x", f0, f1);
        if (!(R(0x1c50) & 8)) fail("no perspective");
        if (R(0x1d60) || R(0x26f0) || R(0x2cc4)) fail("depth offset, aux scissors or second pass");
        if (R(0x2d9c) != (chip == kR200 ? 6u : 0u)) fail("PP_TAM_DEBUG3 %x", R(0x2d9c));
        if (chip == kR200 && (pp & 0x3f0) == 0x10 && (R(0x2c00) >> 1 & 15) > 1) fail("unit 0 alone with levels hangs the R200");
        for (uint32_t u = 0; u < 6; ++u) latch_r200(u);
        const uint32_t zn = (R(0x1c2c) & 15) == 2 ? 4 : 2;
        if (R(0x1c48) < 32 || (R(0x1c48) & 7) || (R(0x1c48) & ~0x1ff8u)) fail("colour pitch %u", R(0x1c48));
        if ((R(0x1c3c) & 0x180) && (R(0x1c28) < 32 || (R(0x1c28) * zn) % 128 || (R(0x1c28) & ~0x1ff8u))) fail("depth pitch %u", R(0x1c28));
        std::vector<Vtx> v(n);
        auto f32 = [](uint32_t b) {
            float f;
            memcpy(&f, &b, 4);
            return double{f};
        };
        auto argb = [](uint32_t c) { return (c & 0xff00ff00u) | (c >> 16 & 255) | (c & 255) << 16; };
        for (Vtx& o : v) {
            o = {}, o.w = 1, o.argb = 0xffffffff;
            o.x = f32(*p++), o.y = f32(*p++);
            if (f0 & 1) o.z = f32(*p++);
            if (f0 & 2) o.w = f32(*p++);
            if (f0 >> 11 & 1) o.argb = argb(*p++);
            if (f0 >> 13 & 1) o.spec = argb(*p++);
            for (uint32_t u = 0; u < 6; ++u) {
                const uint32_t k = f1 >> (3 * u) & 7;
                o.tc[u][3] = 1;
                for (uint32_t i = 0; i < k; ++i) o.tc[u][i] = f32(*p++);
                const Tmu& t = tmu[u];
                if ((pp & 16u << u) && !(t.format & 1u << 27) && k != (t.cube ? 3u : 2u) && (t.cube || k != 4))
                    return fail("unit %u with %u coordinates", u, k);
            }
            static constexpr double kStep[4] = {16, 8, 4, 2};
            const double step = kStep[R(0x1c4c) >> 30];
            auto round = [&](double c) { return std::floor(c * step + (R(0x1c4c) >> 28 & 3 ? 0.5 : 0)) / step; };
            o.x = round(o.x), o.y = round(o.y);
        }
        waited = false, busy = 40;
        for (uint32_t i = 0; i < n; i += 3) triangle_r200(&v[i]);
    }
    // Pixel centres at a half: Mesa adds no offset on the R200
    static constexpr double kCentreR200 = 0.5;
    void triangle_r200(const Vtx* v) {
        ++triangles;
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double area = edge(v[0], v[1], v[2].x, v[2].y);
        if (area == 0) return;
        for (int i = 0; i < 3; ++i)
            if (std::fabs(v[i].x) > 4200 || std::fabs(v[i].y) > 4200) return fail("vertex outside of the range");
        const uint32_t pp = R(0x1c38), tl = R(0x1c50) & 2 ? R(0x26c0) : 0, br = R(0x1c50) & 2 ? R(0x1c44) : 0x07ff07ff;
        const int x0 = std::max(static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))), static_cast<int>(tl & 0x7ff));
        const int y0 = std::max(static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))), static_cast<int>(tl >> 16 & 0x7ff));
        const int x1 = std::min(static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))), static_cast<int>(br & 0x7ff));
        const int y1 = std::min(static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))), static_cast<int>(br >> 16 & 0x7ff));
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / area;
        };
        // s and t over q, or the direction of a cube map
        auto coord = [&](double x, double y, uint32_t u, double* o) {
            double w[3], d = 0, k[4] = {};
            weights(x + kCentreR200, y + kCentreR200, w);
            for (int i = 0; i < 3; ++i) {
                const double p = w[i] * v[i].w;
                for (int j = 0; j < 4; ++j) k[j] += p * v[i].tc[u][j];
                d += p;
            }
            for (int i = 0; i < 3; ++i) o[i] = k[i] / (tmu[u].cube ? d : k[3]);
        };
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                double w[3];
                weights(x + kCentreR200, y + kCentreR200, w);
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                    const double ex = (b.x - a.x) * (area > 0 ? 1 : -1), ey = (b.y - a.y) * (area > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0)));
                }
                if (!in) continue;
                auto lin = [&](uint32_t Vtx::*m, int shift) {
                    double r = 0;
                    for (int i = 0; i < 3; ++i) r += w[i] * (v[i].*m >> shift & 255) / 255.0;
                    return sat(r);
                };
                Color diffuse, spec, rr[6]; // R0 to R5
                for (int k = 0; k < 4; ++k) diffuse.c[k] = lin(&Vtx::argb, k == 3 ? 24 : 16 - 8 * k), spec.c[k] = lin(&Vtx::spec, k == 3 ? 24 : 16 - 8 * k);
                uint32_t defined = 0;
                for (uint32_t u = 0; u < 6; ++u) {
                    const Tmu& t = tmu[u];
                    if (!(pp & 16u << u) || (t.format & 1u << 27)) continue;
                    double at[3], q[3][3];
                    coord(x, y, u, at);
                    const int qx = x & ~1, qy = y & ~1;
                    coord(qx, qy, u, q[0]), coord(qx + 1, qy, u, q[1]), coord(qx, qy + 1, u, q[2]);
                    double rho;
                    if (t.cube) { // differences of the quad's directions on the face of this pixel (as the software pipe)
                        double ds[2], dt[2];
                        for (int i = 0; i < 2; ++i) {
                            const double dd[3] = {q[i + 1][0] - q[0][0], q[i + 1][1] - q[0][1], q[i + 1][2] - q[0][2]};
                            cube_d(at, dd, ds[i], dt[i]);
                        }
                        rho = std::max(std::hypot(ds[0] * t.w, dt[0] * t.w), std::hypot(ds[1] * t.w, dt[1] * t.w));
                    } else {
                        const double sw = t.rect ? 1 : t.w, sh = t.rect ? 1 : t.h;
                        rho = std::max(std::hypot((q[1][0] - q[0][0]) * sw, (q[1][1] - q[0][1]) * sh), std::hypot((q[2][0] - q[0][0]) * sw, (q[2][1] - q[0][1]) * sh));
                    }
                    rr[u] = sample(u, at, rho), defined |= 1u << u;
                }
                for (uint32_t k = 0; k < 6; ++k) {
                    if (!(pp & 0x1000u << k)) continue;
                    if (!combine_r200(&reg[(0x2f00 + k * 16) / 4], diffuse, spec, unpack(R(0x2ee0 + (R(0x2f04 + k * 16) & 7) * 4)), rr, defined,
                                      [this](const char* f, uint32_t a) { fail(f, a); }))
                        return;
                }
                if (!(defined & 1)) return fail("no colour in R0");
                shade(x, y, w[0] * v[0].z + w[1] * v[1].z + w[2] * v[2].z, rr[0], spec);
            }
    }
    // The face of direction d, its axes and major axis (OpenGL table 3.21); s and t of the face in 0 to 1
    static int cube_face(const double* d, double& sc, double& tc, double& ma) {
        const double a[3] = {std::fabs(d[0]), std::fabs(d[1]), std::fabs(d[2])};
        const int axis = a[0] >= a[1] && a[0] >= a[2] ? 0 : a[1] >= a[2] ? 1 : 2, face = axis * 2 + (d[axis] < 0);
        cube_axes(d, face, sc, tc, ma);
        return face;
    }
    static void cube_axes(const double* d, int face, double& sc, double& tc, double& ma) {
        switch (face) {
        case 0: sc = -d[2], tc = -d[1], ma = d[0]; break;
        case 1: sc = d[2], tc = -d[1], ma = -d[0]; break;
        case 2: sc = d[0], tc = d[2], ma = d[1]; break;
        case 3: sc = d[0], tc = -d[2], ma = -d[1]; break;
        case 4: sc = d[0], tc = -d[1], ma = d[2]; break;
        default: sc = -d[0], tc = -d[1], ma = -d[2]; break;
        }
    }
    static void cube_d(const double* d, const double* dd, double& ds, double& dt) {
        double sc, tc, ma, dsc, dtc, dma;
        const int face = cube_face(d, sc, tc, ma);
        cube_axes(dd, face, dsc, dtc, dma);
        const double inv = ma > 0 ? 0.5 / (ma * ma) : 0;
        ds = (dsc * ma - sc * dma) * inv, dt = (dtc * ma - tc * dma) * inv;
    }

    Color texel(uint32_t u, int64_t at, uint32_t level, int x, int y) {
        const Tmu& t = tmu[u];
        const uint32_t fmt = t.format & 31;
        const int w = std::max(t.w >> level, 1), h = std::max(t.h >> level, 1);
        // wrap, mirror, edge, mirror once, border and the last two for GL_CLAMP, whose coordinate has been limited
        auto wrap = [](int v, int n, uint32_t mode) {
            const auto f = [n](int i) { return i < 0 ? -1 - i : i; };
            switch (mode) {
            case 0: return v & (n - 1);
            case 1: v &= 2 * n - 1; return v < n ? v : 2 * n - 1 - v;
            case 2: return std::clamp(v, 0, n - 1);
            case 3: return std::min(f(v), n - 1);
            default: return v;
            }
        };
        x = wrap(x, w, t.filter >> 23 & 7), y = wrap(y, h, t.filter >> 27 & 7);
        if (x < 0 || y < 0 || x >= w || y >= h) return unpack(t.border);
        const bool block = fmt >= 12 && fmt <= 15;
        const uint32_t n = fmt == 6 || fmt == 22 ? 4 : fmt == 12 ? 8 : block ? 16 : fmt == 2 ? 1 : 2;
        auto pitch = [&](uint32_t l) {
            const uint32_t lw = static_cast<uint32_t>(std::max(t.w >> l, 1));
            return t.rect ? t.pitch + 32 : ((block ? (lw + 3) / 4 : lw) * n + 31) & ~31u;
        };
        for (uint32_t l = 0; l < level; ++l) at += pitch(l) * static_cast<uint32_t>(block ? (std::max(t.h >> l, 1) + 3) / 4 : std::max(t.h >> l, 1));
        double alpha = 1;
        Color c;
        if (block) {
            c = dxt_texel(&vram[place(at + int64_t{y / 4} * pitch(level) + int64_t{x / 4} * n, n)], fmt == 12 ? 1 : fmt == 14 ? 3 : 5, (y & 3) * 4 + (x & 3)), alpha = c.c[3];
        } else {
            const uint32_t v = load(at + int64_t{y} * pitch(level) + int64_t{x} * n, n);
            auto f = [v](int shift, int bits) { return (v >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
            switch (fmt) {
            case 6: c = unpack(v); break;
            case 22: c = {{f(0, 8), f(8, 8), f(16, 8), f(24, 8)}}; break;
            case 5: c = {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}}; break;
            case 4: c = {{f(11, 5), f(5, 6), f(0, 5), 1}}; break;
            case 3: c = {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}}; break;
            case 2: c = {{f(5, 3), f(2, 3), f(0, 2), 1}}; break;
            default: return fail("texture format %u", fmt), unpack(0);
            }
            alpha = c.c[3];
        }
        c.c[3] = t.format & 64 ? alpha : 1;
        return c;
    }
    Color plane(uint32_t u, int64_t at, uint32_t level, double s, double v, bool lin) {
        const Tmu& t = tmu[u];
        const int w = std::max(t.w >> level, 1), h = std::max(t.h >> level, 1);
        const uint32_t ms = t.filter >> 23 & 7, mt = t.filter >> 27 & 7;
        const bool ogl = !(t.filter >> 31); // the coordinate ends at the edge, half of the border is seen
        auto limit = [&](double c, uint32_t m) {
            if (m >= 4 && m != 6) fail("wrap mode %u", m);
            return m == 6 && ogl ? sat(c) : c;
        };
        const double x = limit(t.rect ? s / w : s, ms) * w, y = limit(t.rect ? v / h : v, mt) * h;
        if (!lin) {
            auto nearest = [&](double c, uint32_t m, int n) { return static_cast<int>(std::floor(c)) - (m == 6 && ogl && c == n ? 1 : 0); };
            return texel(u, at, level, nearest(x, ms, w), nearest(y, mt, h));
        }
        const int x0 = static_cast<int>(std::floor(x - 0.5)), y0 = static_cast<int>(std::floor(y - 0.5));
        const double fx = x - 0.5 - x0, fy = y - 0.5 - y0;
        Color r{};
        for (int i = 0; i < 4; ++i) {
            const Color c = texel(u, at, level, x0 + (i & 1), y0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r.c[k] += c.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        return r;
    }
    Color sample(uint32_t u, const double* c, double rho) {
        const Tmu& t = tmu[u];
        const uint32_t min = t.filter >> 1 & 15, last = t.filter >> 16 & 15;
        const bool mag = t.filter & 1;
        int64_t at = t.offset;
        double s = c[0], v = c[1];
        if (t.cube && r200()) { // the first face at TXOFFSET, the others at CUBIC_OFFSET_F1 to F5, each with its levels
            double sc, tc, ma;
            const int face = cube_face(c, sc, tc, ma);
            at = face ? t.face[face - 1] : t.offset, s = (sc / ma + 1) / 2, v = (tc / ma + 1) / 2;
        } else if (t.cube) { // the faces in the order +x, -x, +y, -y, +z, -z, the last one at TXOFFSET
            if (!(R(0x1c14) & 1u << 24)) fail("left-handed cube maps");
            const double a[3] = {std::fabs(c[0]), std::fabs(c[1]), std::fabs(c[2])};
            const int axis = a[0] >= a[1] && a[0] >= a[2] ? 0 : a[1] >= a[2] ? 1 : 2;
            const bool neg = c[axis] < 0;
            const double s = axis == 0 ? (neg ? c[2] : -c[2]) : axis == 1 ? c[0] : neg ? -c[0] : c[0], v = axis == 1 ? (neg ? -c[2] : c[2]) : -c[1];
            const int face = axis * 2 + neg;
            if (mag != (min & 1)) fail("cube map filters differ, which the model has no level of detail for");
            return plane(u, face == 5 ? t.offset : t.face[face], 0, (s / a[axis] + 1) / 2, (v / a[axis] + 1) / 2, mag);
        }
        if (min >= 8) return fail("anisotropic filter %x is not modelled", min), unpack(0);
        const auto raw = static_cast<int8_t>(t.filter >> 8 & 255);
        const double bias = r200() ? (static_cast<int32_t>(t.format_x) >> 19) / 256.0 : raw / (raw < 0 ? 127.5 : 31.875);
        if (r200() && (t.filter & 0x7f00u)) fail("TXFILTER %x", t.filter);
        // minification above 0 with every filter, as GL 4.6 and Direct3D; no document gives the R100/R200 switch point
        const double lod = std::log2(std::max(rho, 1e-9)) + bias;
        if (lod <= 0.0) return plane(u, at, 0, s, v, mag);
        if (min < 2) return plane(u, at, 0, s, v, min & 1);
        const double l = std::min(lod, double(last));
        if (!(min & 4)) return plane(u, at, static_cast<uint32_t>(std::min(std::ceil(l + 0.5) - 1, double(last))), s, v, min & 1);
        const auto a = static_cast<uint32_t>(std::floor(l)), b = std::min(a + 1, last);
        const Color p = plane(u, at, a, s, v, min & 1), q = plane(u, at, b, s, v, min & 1);
        Color r;
        for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (l - a);
        return r;
    }

    static bool compare(uint32_t mode, double a, double b) {
        switch (mode & 7) {
        case 0: return false;
        case 1: return a < b;
        case 2: return a <= b;
        case 3: return a == b;
        case 4: return a >= b;
        case 5: return a > b;
        case 6: return a != b;
        default: return true;
        }
    }
    // Depth buffers are always tiled but on the RV100; the bits of the address from those of x and y
    int64_t depth_at(uint32_t x, uint32_t y, uint32_t n) const {
        const uint32_t pitch = R(0x1c28) * n;
        if (chip == kRv100) return R(0x1c24) + int64_t{y} * pitch + x * n;
        auto b = [](uint32_t v, int i) { return v >> i & 1; };
        if (r200()) { // 2 KiB tiles of 16 rows, in pairs whose halves swap in odd rows of tiles for an even number of them
            const uint32_t tiles = pitch / 128, t = y / 16 * tiles + x / (n == 4 ? 32 : 64), half = tiles & 1 ? t & 1 : (t & 1) ^ b(y, 4);
            uint32_t a = (t / 2) << 12 | half << 11 | (y >> 2 & 3) << 9;
            if (n == 4) a |= b(x, 2) << 8 | (x >> 3 & 3) << 6 | b(y, 1) << 5 | b(x, 1) << 4 | b(y, 0) << 3 | b(x, 0) << 2;
            else a |= b(x, 3) << 8 | (x >> 4 & 3) << 6 | b(x, 2) << 5 | b(y, 1) << 4 | b(x, 1) << 3 | b(y, 0) << 2 | b(x, 0) << 1;
            return int64_t{R(0x1c24)} + a;
        }
        const uint32_t tile = y / 16 * (pitch / 64) + x / (n == 4 ? 16 : 32);
        uint32_t a = (tile & 3) << 8 | (tile / 4) << 12 | b(y, 3) << 10;
        if (n == 4) a |= (x & 7) << 2 | (y & 3) << 5 | (b(x, 4) ^ b(y, 2)) << 7 | (b(x, 3) ^ b(y, 4)) << 11;
        else a |= (x & 7) << 1 | (y & 7) << 4 | b(x, 3) << 7 | (b(x, 4) ^ b(y, 4)) << 11;
        return int64_t{R(0x1c24)} + a;
    }
    uint32_t stencil_op(uint32_t op, uint32_t s, uint32_t ref) const {
        if (chip == kR100 && (op == 4 || op == 6)) op = 7; // as Mesa says of the first chip
        else if (chip == kR100 && op == 7) op = 5;
        switch (op) {
        case 1: return 0;
        case 2: return ref;
        case 3: return std::min(s + 1, 255u);
        case 4: return s ? s - 1 : 0;
        case 5: return ~s & 255;
        case 6: return (s + 1) & 255;
        case 7: return (s - 1) & 255;
        default: return s;
        }
    }
    void shade(int x, int y, double z01, Color c, const Color& spec) {
        const uint32_t pp = R(0x1c38), rb = R(0x1c3c), zs = R(0x1c2c), misc = R(0x1c14);
        if (r200() ? R(0x1c50) & 1 : pp & 1) {
            if (!(R(0x26c4) & 1u << 16) || (R(0x26c4) & 0x1f1f)) fail("stipple order %x", R(0x26c4));
            if (!(stipple[y & 31] >> (31 - (x & 31)) & 1)) return;
        }
        if (pp & 1u << 21)
            for (int k = 0; k < 3; ++k) c.c[k] = sat(c.c[k] + spec.c[k]);
        if (pp & 1u << 22) {
            const Color fog = unpack(R(0x1c18));
            if (R(0x1c18) >> 24 != (r200() ? 6u : 0u)) fail("source of the fog %x", R(0x1c18));
            for (int k = 0; k < 3; ++k) c.c[k] = fog.c[k] + (c.c[k] - fog.c[k]) * spec.c[3];
        }
        if ((pp & 1u << 23) && !compare(misc >> 8, std::floor(c.c[3] * 255 + 0.5), misc & 255)) return;

        if (rb & 0x180) {
            const bool z24 = (zs & 15) == 2, ztest = rb & 0x100, stencil = rb & 0x80;
            if (!z24 && (zs & 15)) fail("depth format %x", zs);
            if (stencil && !z24) fail("stencil without a stencil buffer");
            const uint32_t zn = z24 ? 4 : 2, max = z24 ? 0xffffff : 0xffff;
            const int64_t at = depth_at(static_cast<uint32_t>(x), static_cast<uint32_t>(y), zn);
            const uint32_t old = load(at, zn), old_z = old & max, old_s = z24 ? old >> 24 : 0, sr = R(0x1d7c);
            const auto nz = static_cast<uint32_t>(std::floor(sat(z01) * max + 0.5));
            const uint32_t ref = sr & 255, mask = sr >> 16 & 255, wm = sr >> 24;
            const bool sp = !stencil || compare(zs >> 12, ref & mask, old_s & mask), zp = !ztest || compare(zs >> 4, nz, old_z);
            uint32_t s = old_s;
            if (stencil) s = stencil_op((!sp ? zs >> 16 : zp ? zs >> 20 : zs >> 24) & 7, old_s, ref), s = (s & wm) | (old_s & ~wm);
            const uint32_t nv = sp && zp && ztest && (zs & 1u << 30) ? nz : old_z;
            store(at, z24 ? nv | s << 24 : nv, zn), depth_dirty = true, targets.insert(R(0x1c24));
            if (!sp || !zp) return;
        }

        const uint32_t cf = rb >> 10 & 15, n = cf == 6 ? 4 : 2, planes = rb & 2 ? R(0x1d84) : ~0u;
        if (cf != 6 && cf != 4 && (!r200() || (cf != 3 && cf != 15))) return fail("colour format %u", cf);
        if (!planes) return;
        const int64_t at = R(0x1c40) + (int64_t{y} * R(0x1c48) + x) * n;
        const uint32_t dv = load(at, n);
        auto f = [dv](int shift, int bits) { return (dv >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        const Color d = n == 4 ? unpack(dv) : cf == 3 ? Color{{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}} : cf == 15 ? Color{{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}}
                                                                    : Color{{(dv >> 11) / 31.0, (dv >> 5 & 63) / 63.0, (dv & 31) / 31.0, 1}};
        if (r200() && (rb & 1)) {
            if (!(rb & 1u << 16) || R(0x1c20) != (33u << 16 | 32u << 24)) return fail("blending without separate alpha, %x", R(0x1c20));
            const Color s = c, k = unpack(R(0x3218));
            for (int ch = 0; ch < 4; ++ch) {
                const uint32_t bc = R(ch == 3 ? 0x321c : 0x3220), sf = (bc >> 16 & 63), df = (bc >> 24 & 63), fcn = bc >> 12 & 7;
                if (bc & 0xc0c00fffu) fail("RB3D_?BLENDCNTL %x", bc);
                const double sa = s.c[3], da = d.c[3];
                auto fa = [&](uint32_t i, bool to) {
                    if (i == 42 && !to) return ch == 3 ? 1 : std::min(sa, 1 - da);
                    if (i >= 43 && i <= 46) return i == 43 ? k.c[ch] : i == 44 ? 1 - k.c[ch] : i == 45 ? k.c[3] : 1 - k.c[3];
                    if (i < 32 || i > 41) return fail("blend factor %u", i), 0.0;
                    const double kF[10] = {0, 1, s.c[ch], 1 - s.c[ch], d.c[ch], 1 - d.c[ch], sa, 1 - sa, da, 1 - da};
                    return kF[i - 32];
                };
                const double a = s.c[ch] * fa(sf, false), b = d.c[ch] * fa(df, true);
                switch (fcn) {
                case 0: c.c[ch] = sat(a + b); break;
                case 2: c.c[ch] = sat(a - b); break;
                case 6: c.c[ch] = sat(b - a); break;
                case 4: c.c[ch] = std::min(s.c[ch], d.c[ch]); break;
                case 5: c.c[ch] = std::max(s.c[ch], d.c[ch]); break;
                default: return fail("blend function %u", fcn);
                }
            }
        } else if (rb & 1) {
            const uint32_t bc = R(0x1c20), sf = (bc >> 16 & 63) - 32, df = (bc >> 24 & 63) - 32, fcn = bc >> 12 & 3;
            if (sf > 10 || df > 9 || (fcn & 1)) return fail("RB3D_BLENDCNTL %x", bc);
            const Color s = c;
            for (int k = 0; k < 4; ++k) {
                const double sa = s.c[3], da = d.c[3];
                auto f = [&](uint32_t i) {
                    const double kF[11] = {0, 1, s.c[k], 1 - s.c[k], d.c[k], 1 - d.c[k], sa, 1 - sa, da, 1 - da, k == 3 ? 1 : std::min(sa, 1 - da)};
                    return kF[i];
                };
                c.c[k] = sat(s.c[k] * f(sf) + d.c[k] * f(df) * (fcn ? -1 : 1));
            }
        }
        const double half = n == 4 || (rb & 8) ? 0.5 : 0;
        auto q = [half](double v, int m) { return static_cast<uint32_t>(v * m + half); };
        uint32_t v = n == 4 ? q(c.c[3], 255) << 24 | q(c.c[0], 255) << 16 | q(c.c[1], 255) << 8 | q(c.c[2], 255) : q(c.c[0], 31) << 11 | q(c.c[1], 63) << 5 | q(c.c[2], 31);
        if (cf == 3) v = q(c.c[3], 1) << 15 | q(c.c[0], 31) << 10 | q(c.c[1], 31) << 5 | q(c.c[2], 31);
        if (cf == 15) v = q(c.c[3], 15) << 12 | q(c.c[0], 15) << 8 | q(c.c[1], 15) << 4 | q(c.c[2], 15);
        if (rb & 64) {
            const uint32_t rop = R(0x1d80) >> 8 & 15;
            v = (rop & 1 ? ~v & ~dv : 0) | (rop & 2 ? ~v & dv : 0) | (rop & 4 ? v & ~dv : 0) | (rop & 8 ? v & dv : 0);
        }
        store(at, (v & planes) | (dv & ~planes), n), color_dirty = true, targets.insert(R(0x1c40));
    }
};

} // namespace emu
