// Model of the SiS 300 and 6326 drawing engines for host tests, from the register definitions of the DRM and Mesa
// drivers and the 6326 datasheet: the command queue, both 2D engines, triangles from the vertex registers, texture
// units, the 300 combiners and the 6326 texture blending, depth, stencil, fog and blending. It stands for the
// documented behaviour, not for a real card: rasterization, level of detail and precision are ideal.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/model.h"
#include "drivers/sis-common/test/ports.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace emu {

// The DRI1 combiner constants (sis_reg.h STAGE0/STAGE1) the model knows: what they compute
enum class Comb { kCf, kCs, kCfCs, kDecal, kBlend, kAf, kAs, kAfAs, kABlend, kUnknown };
inline Comb comb300(uint32_t stage, uint32_t v) {
    static constexpr uint32_t kK[2][9] = {
        {0xa1485000, 0xc1485000, 0xa1705000, 0xc534c001, 0x4530c001, 0x63230000, 0xc3230000, 0x63c30000, 0x46c60001},
        {0xa1485000, 0xe1485000, 0xa1785000, 0xe5394001, 0x45394001, 0xa3230000, 0xe3230000, 0xa3e30000, 0x4aea0001}};
    for (uint32_t i = 0; i < 9; ++i)
        if (kK[stage][i] == v) return static_cast<Comb>(i);
    return Comb::kUnknown;
}

struct Sis {
    enum Gen { k300, k6326 } gen = k300;
    std::vector<uint8_t> vram;
    uint32_t reach = 0; // bytes the engines address
    std::function<void(const std::string&)> error;
    fb::sis::test::Ports ports;
    std::vector<uint32_t> reg = std::vector<uint32_t>(0x10000 / 4);
    static constexpr uint32_t kQueueLen = 64;
    int32_t credit = 0; // writes the driver may send before it reads the queue status again
    uint32_t busy = 0;  // status reads until the engines are idle
    uint32_t written[3] = {}; // vertex registers written since the last triangle, one bit per dword
    bool list_open = false, list_tris = false;
    uint64_t cached[2] = {}; // texture content in the cache of a unit, 0 after a clear
    bool latched = false;    // the texture state is decoded and unchanged since
    uint64_t triangles = 0, fills = 0, blits = 0, pixels = 0, writes = 0;

    uint32_t R(uint32_t off) const { return reg[off / 4]; }
    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char t[200];
        snprintf(t, sizeof(t), f, a, b);
        error(t);
    }
    bool is300() const { return gen == k300; }

    // --- registers ---
    uint32_t read(uint32_t off) {
        const bool idle = !busy;
        if (is300() && off == 0x8240) {
            if (busy) --busy;
            credit = static_cast<int32_t>(kQueueLen) - 20;
            return kQueueLen | (idle ? 0xe0000000u : 0x20000000u);
        }
        if (!is300() && off == 0x89fc) {
            if (busy) --busy;
            credit = static_cast<int32_t>(kQueueLen) - 20;
            return kQueueLen << 16 | (idle ? 2u : 0u);
        }
        if (!is300() && off == 0x82a8) {
            if (busy) --busy;
            return idle ? 0 : 0x40000000u;
        }
        return R(off & 0xfffc);
    }
    void queue_entry() {
        ++writes;
        if (--credit < 0) fail("command queue overrun: more writes than the status allowed");
    }
    void write32(uint32_t off, uint32_t v) {
        queue_entry();
        if (off & 3) return fail("unaligned register write %x", off);
        is300() ? poke300(off, v, 4) : poke6326(off, v, 4);
    }
    void write16(uint32_t off, uint16_t v) {
        queue_entry();
        if (!is300() && off == 0x82aa) {
            reg[0x82a8 / 4] = (reg[0x82a8 / 4] & 0xffff) | uint32_t{v} << 16;
            return blit6326(v);
        }
        fail("16 bit register write %x", off);
    }
    void write8(uint32_t off, uint8_t v) {
        queue_entry();
        if (is300() && off == 0x8b50 && v == 0xff) return end_list();
        if (!is300() && off == 0x8aff && v == 0xff) return end_list();
        fail("byte register write %x", off);
    }
    // The 6326 keeps its primitive set after the end of a list
    void end_list() {
        if (!list_tris) fail("end of a primitive list without vertices locks up the engine");
        list_tris = false, list_open = !is300() && list_open;
    }
    bool sr39_off() const { return !is300() && !(ports.sr[0x39] & 0x04); }

    void poke300(uint32_t off, uint32_t v, uint32_t) {
        auto in = [off](uint32_t a, uint32_t b) { return off >= a && off <= b; };
        if (in(0x8200, 0x823c)) return void(reg[off / 4] = v);
        if (off == 0x8240) return blit300();
        if (in(0x8800, 0x888c)) {
            const uint32_t k = (off - 0x8800) / 0x30, f = (off - 0x8800) % 0x30;
            reg[off / 4] = v, written[k] |= 1u << (f / 4);
            if (k == 2 && f == 0x10) tri300();
            return;
        }
        if (off == 0x89f8) {
            if (v != (2u | 0x1100u | 0x40000u | 0x20000u | 0x04000000u)) return fail("primitive set %x", v);
            reg[off / 4] = v, list_open = true;
            return;
        }
        if (off == 0x8a00 && (v & 0x40)) cached[0] = cached[1] = 0;
        if (in(0x8a00, 0x8b4c) || off == 0x8b60) return void((reg[off / 4] = v, latched = false));
        fail("register %x", off);
    }
    void poke6326(uint32_t off, uint32_t v, uint32_t) {
        auto in = [off](uint32_t a, uint32_t b) { return off >= a && off <= b; };
        if (in(0x8280, 0x8294)) {
            if (busy) fail("2D register %x written while the engine is busy", off);
            return void(reg[off / 4] = v);
        }
        if ((in(0x8800, 0x89f8) || in(0x8a00, 0x8a90)) && sr39_off()) return fail("3D register %x written while SR39 D2 is clear: the block ignores it", off);
        if (in(0x8800, 0x885c)) {
            const uint32_t k = (off - 0x8800) / 0x20, f = (off - 0x8800) % 0x20;
            reg[off / 4] = v, written[k] |= 1u << (f / 4);
            if (k == 2 && f == 0x10) tri6326();
            return;
        }
        if (off == 0x89f8) {
            if ((v & ~0x80u) != (4u << 18 | 1u << 14 | 2u << 12 | 5u << 8 | 2u)) return fail("6326 primitive set %x", v);
            reg[off / 4] = v, list_open = true;
            return;
        }
        if (off == 0x8a38 && (v & 0x10)) cached[0] = 0;
        if (in(0x8a00, 0x8a90)) return void((reg[off / 4] = v, latched = false));
        fail("register %x", off);
    }

    // --- memory ---
    size_t place(int64_t at, uint32_t n) {
        if (at < 0 || at + n > static_cast<int64_t>(reach)) return fail("access outside of what the engines reach, %x", static_cast<uint32_t>(at)), 0;
        return static_cast<size_t>(at);
    }
    uint32_t load(int64_t at, uint32_t n) {
        uint32_t v = 0;
        memcpy(&v, &vram[place(at, n)], n);
        return v;
    }
    void store(int64_t at, uint32_t v, uint32_t n) { memcpy(&vram[place(at, n)], &v, n), ++pixels; }

    // --- 2D ---
    void blit300() {
        const uint32_t cmd = R(0x823c), rop = cmd >> 8 & 0xff, depth = R(0x8204) >> 30;
        const uint32_t n = depth == 3 ? 4 : depth == 2 ? 2 : 1, dpitch = R(0x8214) & 0xffff, spitch = R(0x8204) & 0xffff;
        const int w = static_cast<int>(R(0x8218) & 0xffff), h = static_cast<int>(R(0x8218) >> 16);
        const int dx = static_cast<int>(R(0x820c) >> 16), dy = static_cast<int>(R(0x820c) & 0xffff);
        const uint32_t dst = R(0x8210);
        if ((dst & 15) || (dpitch & 3) || !w || !h || dx + w > 4096 || h > 2048 || dy + h > 4096) return fail("2D rectangle %x, pitch %u", dst, dpitch);
        if (depth == 1) return fail("2D depth %x", R(0x8204));
        busy = 3;
        const int xs = cmd & 0x10000 ? 1 : -1, ys = cmd & 0x20000 ? 1 : -1;
        if (((rop >> 2) & 0x33) == (rop & 0x33) && rop != 0xcc) {
            // fills: an operation of the pattern colour and the destination
            if ((cmd & 0x30000) != 0x30000) fail("fill direction %x", cmd);
            ++fills;
            for (int j = 0; j < h; ++j)
                for (int i = 0; i < w; ++i) {
                    const int64_t at = int64_t{dst} + int64_t{dy + j} * dpitch + int64_t{dx + i} * n;
                    store(at, pattern_rop(rop, R(0x821c), load(at, n)), n);
                }
        } else if (rop == 0xcc) {
            const uint32_t src = R(0x8200);
            const int sx = static_cast<int>(R(0x8208) >> 16), sy = static_cast<int>(R(0x8208) & 0xffff);
            if ((src & 15) || (spitch & 3) || sx + (xs > 0 ? w : 1) > 4096 || sx - (xs < 0 ? w - 1 : 0) < 0 || sy - (ys < 0 ? h - 1 : 0) < 0)
                return fail("2D source %x, pitch %u", src, spitch);
            ++blits;
            for (int j = 0; j < h; ++j)
                for (int i = 0; i < w; ++i)
                    store(int64_t{dst} + int64_t{dy + j * ys} * dpitch + int64_t{dx + i * xs} * n,
                          load(int64_t{src} + int64_t{sy + j * ys} * spitch + int64_t{sx + i * xs} * n, n), n);
        } else {
            fail("2D command %x", cmd);
        }
    }
    static uint32_t pattern_rop(uint32_t rop, uint32_t p, uint32_t d) {
        uint32_t r = 0;
        for (uint32_t i = 0; i < 8; ++i)
            if (rop >> i & 1) r |= (i & 4 ? p : ~p) & (i & 1 ? d : ~d);
        return r;
    }
    // Raster operation of source and destination; the pattern is not part of a fill of the 6326
    static uint32_t rop3(uint32_t rop, uint32_t s, uint32_t d) {
        uint32_t r = 0;
        for (uint32_t i = 0; i < 4; ++i)
            if (rop >> i & 1) r |= (i & 2 ? s : ~s) & (i & 1 ? d : ~d);
        return r;
    }
    uint32_t cpp6326() const { return ports.sr[0x06] & 0x10 ? 3 : ports.sr[0x06] & 0x0c ? 2 : 1; }
    void blit6326(uint16_t cmd) {
        if (busy) return fail("2D command while the engine is busy");
        const uint32_t pitch = R(0x8288), dp = pitch >> 16, sp = pitch & 0xffff, hw = R(0x828c), fg = R(0x8290), bg = R(0x8294);
        const int bytes = static_cast<int>(hw & 0xffff) + 1, h = static_cast<int>(hw >> 16) + 1;
        const uint32_t n = cpp6326();
        if (dp > 4095 || sp > 4095 || bytes > 4096 || h > 4096 || ((cmd & 3) == 0 && bytes % static_cast<int>(n))) return fail("6326 2D size %x pitch %x", hw, pitch);
        busy = 3;
        const int xs = cmd & 0x10 ? 1 : -1, ys = cmd & 0x20 ? 1 : -1;
        const int64_t dst = R(0x8284);
        if ((cmd & 3) == 0) {
            const uint32_t rop = bg >> 24;
            if ((rop >> 4) != (rop & 15) || xs < 0 || ys < 0) return fail("6326 fill %x, colours %x", cmd, bg);
            ++fills;
            for (int j = 0; j < h; ++j)
                for (int i = 0; i < bytes; i += static_cast<int>(n)) {
                    const int64_t at = dst + int64_t{j} * dp + i;
                    store(at, rop3(rop, bg & 0xffffff, load(at, n)), n);
                }
        } else if ((cmd & 3) == 2) {
            if (fg >> 24 != 0xcc) return fail("6326 blit raster operation %x", fg);
            ++blits;
            const int64_t src = R(0x8280);
            for (int j = 0; j < h; ++j)
                for (int i = 0; i < bytes; ++i) store(dst + int64_t{j * ys} * dp + i * xs, load(src + int64_t{j * ys} * sp + i * xs, 1), 1);
        } else {
            fail("6326 2D command %x", cmd);
        }
    }

    // --- 3D ---
    struct Vtx {
        double x, y, z, w;
        uint32_t argb, fs;
        double u[2], v[2];
    };
    static double f32(uint32_t b) {
        float f;
        memcpy(&f, &b, 4);
        return double{f};
    }
    struct Tex {
        uint32_t fmt = 0, levels = 1, wlog2 = 0, hlog2 = 0, border = 0;
        uint32_t wrap[2] = {}; // 0 repeat, 1 mirror, 2 edge, 3 border
        bool mag_linear = false, min_linear = false, mip = false, mip_linear = false;
        double bias = 0;
        uint32_t addr[12] = {}, pitch[12] = {};
    } tex[2];
    uint32_t stages = 0;

    uint32_t texel_bytes(uint32_t fmt) const {
        if (fmt == 0x73) return 4;
        if (fmt == (is300() ? 0x50u : 0x40u)) return 1;
        if (is300() ? (fmt >= 0x61 && fmt <= 0x63) : (fmt >= 0x51 && fmt <= 0x53)) return 2;
        return 0;
    }
    uint64_t content(const Tex& t) {
        uint64_t h = 1469598103934665603ull;
        const uint32_t n = texel_bytes(t.fmt);
        for (uint32_t l = 0; l < t.levels; ++l) {
            const uint32_t w = std::max(1u << t.wlog2 >> l, 1u), hh = std::max(1u << t.hlog2 >> l, 1u);
            for (uint32_t y = 0; y < hh; ++y)
                for (uint32_t x = 0; x < w * n; x += 4) h = (h ^ load(int64_t{t.addr[l]} + int64_t{y} * t.pitch[l] + x, std::min(4u, w * n - x))) * 1099511628211ull;
        }
        return h | 1;
    }
    bool latch300() {
        if (latched) return true;
        const uint32_t te = R(0x8a00);
        stages = te & 0x400 ? te >> 12 & 7 : 0;
        if (stages > 2) return fail("texture units %u", stages), false;
        for (uint32_t s = 0; s < stages; ++s) {
            const uint32_t b = s * 0x60, set = R(0x8a7c + b), mip = R(0x8a80 + b);
            Tex& t = tex[s];
            t = {};
            t.fmt = set >> 24, t.levels = (set >> 8 & 15) + 1, t.wlog2 = set >> 4 & 15, t.hlog2 = set & 15, t.border = R(0x8a8c + b);
            for (uint32_t a = 0; a < 2; ++a) {
                const uint32_t m = set >> (16 + a) & 0x55;
                const uint32_t wrap = m == 1 ? 0 : m == 4 ? 1 : m == 0x10 ? 2 : m == 0x40 ? 3 : 9;
                if (wrap == 9) return fail("wrap bits of unit %u: %x", s, set), false;
                t.wrap[a] = wrap;
            }
            if (!texel_bytes(t.fmt) || t.wlog2 > 10 || t.hlog2 > 10 || t.levels > std::max(t.wlog2, t.hlog2) + 1) return fail("texture set %x", set), false;
            t.mag_linear = mip & 0x20000;
            const uint32_t min = mip & 0x1c000;
            if (min != 0 && min != 0x4000 && min != 0x8000 && min != 0x10000 && min != 0xc000 && min != 0x14000) return fail("texture filter %x", mip), false;
            t.min_linear = min == 0x4000 || min == 0xc000 || min == 0x14000, t.mip = min >= 0x8000, t.mip_linear = min == 0x10000 || min == 0x14000;
            t.bias = static_cast<int32_t>((mip & 0x3ff0) << 18) >> 22, t.bias /= 32;
            if (!(R(0x8a04) & 0x40) && t.bias != 0) fail("level of detail bias without its enable");
            for (uint32_t l = 0; l < 12; ++l) {
                const uint32_t p = R(0x8ac0 + b + l / 2 * 4) >> (l & 1 ? 0 : 16) & 0xffff;
                t.addr[l] = R(0x8a90 + b + l * 4), t.pitch[l] = (p & 0x1ff) << (p >> 9 & 15);
                if (l >= t.levels) continue;
                const uint32_t w = std::max(1u << t.wlog2 >> l, 1u);
                if ((t.addr[l] & 3) || t.pitch[l] < w * texel_bytes(t.fmt) || (p >> 13)) return fail("level %u: address %x", l, t.addr[l]), false;
            }
            if (!(te & 0x200)) fail("texturing without perspective");
            const uint64_t now = content(t);
            if (cached[s] && cached[s] != now) fail("unit %u has an older content of the texture in its cache", s);
            cached[s] = now;
        }
        return latched = true;
    }
    bool latch6326() {
        if (latched) return true;
        const uint32_t te = R(0x8a00), set = R(0x8a38), size = R(0x8a80);
        stages = te & 0x400 ? 1 : 0;
        if (!stages) return latched = true;
        if (!(te & 0x200)) fail("texturing without perspective");
        Tex& t = tex[0];
        t = {};
        t.fmt = set >> 24, t.levels = (set >> 8 & 15) + 1, t.wlog2 = size >> 28, t.hlog2 = size >> 24 & 15, t.border = R(0x8a90);
        for (uint32_t a = 0; a < 2; ++a) {
            const uint32_t m = set >> (16 + a) & 0x15;
            const uint32_t wrap = m == 1 ? 0 : m == 4 ? 1 : m == 0x10 ? (set & 0x800000 ? 3 : 2) : 9;
            if (wrap == 9) return fail("6326 wrap bits %x", set), false;
            t.wrap[a] = wrap;
        }
        if (!texel_bytes(t.fmt) || t.wlog2 > 9 || t.hlog2 > 9 || t.levels > 10 || (set & 7) > 5) return fail("6326 texture set %x", set), false;
        t.mag_linear = set & 8;
        const uint32_t min = set & 7;
        t.min_linear = min == 1 || min == 4 || min == 5, t.mip = min >= 2, t.mip_linear = min == 3 || min == 5;
        for (uint32_t l = 0; l < 10; ++l) {
            const uint32_t p = R(0x8a6c + l / 2 * 4) >> (l & 1 ? 0 : 16) & 0xffff, e = p >> 7;
            t.addr[l] = R(0x8a44 + l * 4), t.pitch[l] = 4u << e;
            if (l >= t.levels) continue;
            const uint32_t w = std::max(1u << t.wlog2 >> l, 1u);
            if ((p & 0x7f) || e > 13 || t.pitch[l] < w * texel_bytes(t.fmt)) return fail("6326 level %u pitch %x", l, p), false;
        }
        const uint64_t now = content(t);
        if (cached[0] && cached[0] != now) fail("the texture cache has an older content of the texture");
        cached[0] = now;
        return latched = true;
    }
    bool take_vertices(Vtx* v, uint32_t stride, bool w_needed, bool fs_needed, uint32_t uv) {
        const uint32_t base = 0x8800;
        const bool old = !is300();
        const uint32_t need = 1u << 1 | 1u << 2 | 1u << 3 | 1u << 4 | (w_needed ? 1u << (old ? 7 : 5) : 0) | (fs_needed ? 1u : 0) |
                              (uv > 0 ? (old ? 3u << 5 : 3u << 6) : 0) | (uv > 1 ? 3u << 8 : 0);
        for (uint32_t k = 0; k < 3; ++k) {
            if ((written[k] & need) != need) return fail("vertex %u lacks registers: %x", k, need & ~written[k]), false;
            const uint32_t a = base + k * stride;
            Vtx& o = v[k];
            o.fs = R(a + 0x00), o.z = f32(R(a + 0x04)), o.x = f32(R(a + 0x08)), o.y = f32(R(a + 0x0c)), o.argb = R(a + 0x10);
            o.w = w_needed ? f32(R(a + (old ? 0x1c : 0x14))) : 1;
            if (!fs_needed) o.fs = 0xff000000u;
            if (old) {
                o.u[0] = f32(R(a + 0x14)), o.v[0] = f32(R(a + 0x18)), o.z /= 65535.0 / 32768.0;
            } else {
                o.u[0] = f32(R(a + 0x18)), o.v[0] = f32(R(a + 0x1c)), o.u[1] = f32(R(a + 0x20)), o.v[1] = f32(R(a + 0x24));
            }
            if (!(std::fabs(o.x) < 1e5 && std::fabs(o.y) < 1e5)) return fail("vertex %u outside of the coordinate range", k), false;
        }
        written[0] = written[1] = written[2] = 0;
        return true;
    }
    void tri300() {
        if (!list_open) return fail("vertices without a primitive set");
        const uint32_t te = R(0x8a00);
        if (!latch300()) return;
        Vtx v[3];
        if (!take_vertices(v, 0x30, stages > 0, te & 0x18, stages)) return;
        list_tris = true, busy = 3;
        raster(v);
    }
    void tri6326() {
        if (!list_open) return fail("vertices without a primitive set");
        const uint32_t te = R(0x8a00);
        if (!(te & 0x800)) return fail("6326 triangle without primitive setup");
        if ((te & 0x40000) && (R(0x8a14) >> 24 & 15) != 0 && (R(0x8a14) >> 24 & 15) != 3 && (R(0x8a14) >> 24 & 15) != 0xc && (R(0x8a14) >> 24 & 15) != 0xf)
            return fail("6326 raster operation reading the destination with alpha writes locks up");
        if (!latch6326()) return;
        Vtx v[3];
        if (!take_vertices(v, 0x20, stages > 0, te & 0x18, stages)) return;
        if (v[0].y > v[1].y || v[1].y > v[2].y) return fail("6326 vertices not ordered top to bottom");
        const double cross = (v[2].x - v[0].x) * (v[1].y - v[0].y) - (v[1].x - v[0].x) * (v[2].y - v[0].y);
        if (cross == 0) return fail("6326 triangle of no area");
        if ((cross > 0) != ((R(0x89f8) & 0x80) != 0)) return fail("6326 span direction against the triangle");
        list_tris = true, busy = 3;
        raster(v);
    }

    // Pixels are sampled at integer coordinates; left and top edges are in
    void raster(const Vtx* v) {
        ++triangles;
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double area = edge(v[0], v[1], v[2].x, v[2].y);
        if (area == 0) return;
        const uint32_t ctb = R(is300() ? 0x8a54 : 0x8a30), clr = R(is300() ? 0x8a58 : 0x8a34);
        const int x0 = std::max(static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))), static_cast<int>(clr >> 13 & 0x1fff));
        const int y0 = std::max(static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))), static_cast<int>(ctb >> 13 & 0x1fff));
        const int x1 = std::min(static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))), static_cast<int>(clr & 0x1fff));
        const int y1 = std::min(static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))), static_cast<int>(ctb & 0x1fff));
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / area;
        };
        auto coord = [&](double x, double y, uint32_t s, double* o) {
            double w[3], d = 0, k[2] = {};
            weights(x, y, w);
            for (int i = 0; i < 3; ++i) {
                const double p = w[i] * v[i].w;
                k[0] += p * v[i].u[s], k[1] += p * v[i].v[s], d += p;
            }
            o[0] = k[0] / d, o[1] = k[1] / d;
        };
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                double w[3];
                weights(x, y, w);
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
                Color diffuse, fs;
                for (int k = 0; k < 4; ++k) diffuse.c[k] = lin(&Vtx::argb, k == 3 ? 24 : 16 - 8 * k), fs.c[k] = lin(&Vtx::fs, k == 3 ? 24 : 16 - 8 * k);
                Color t[2];
                for (uint32_t s = 0; s < stages; ++s) {
                    double at[2], dx[2][2], dy[2][2];
                    coord(x, y, s, at);
                    const int qx = x & ~1, qy = y & ~1;
                    for (int i = 0; i < 2; ++i) coord(qx + i, qy, s, dx[i]), coord(qx, qy + i, s, dy[i]);
                    const double sw = 1 << tex[s].wlog2, sh = 1 << tex[s].hlog2;
                    const double rho = std::max(std::hypot((dx[1][0] - dx[0][0]) * sw, (dx[1][1] - dx[0][1]) * sh), std::hypot((dy[1][0] - dy[0][0]) * sw, (dy[1][1] - dy[0][1]) * sh));
                    t[s] = sample(tex[s], at, rho);
                }
                Color c = stages ? (is300() ? combine300(diffuse, t) : blend6326(diffuse, t[0])) : diffuse;
                shade(x, y, w[0] * v[0].z + w[1] * v[1].z + w[2] * v[2].z, c, fs);
            }
    }

    Color combine300(const Color& diffuse, const Color* t) {
        Color cf = diffuse;
        const Color cc = unpack(R(0x8b3c));
        for (uint32_t s = 0; s < stages; ++s) {
            const Comb cm = comb300(s, R(0x8b40 + 4 * s)), am = comb300(s, R(0x8b48 + 4 * s));
            const Color& cs = t[s];
            Color o;
            for (int k = 0; k < 3; ++k) switch (cm) {
                case Comb::kCf: o.c[k] = cf.c[k]; break;
                case Comb::kCs: o.c[k] = cs.c[k]; break;
                case Comb::kCfCs: o.c[k] = cf.c[k] * cs.c[k]; break;
                case Comb::kDecal: o.c[k] = cf.c[k] * (1 - cs.c[3]) + cs.c[k] * cs.c[3]; break;
                case Comb::kBlend: o.c[k] = cf.c[k] * (1 - cs.c[k]) + cc.c[k] * cs.c[k]; break;
                default: fail("colour combiner %x of stage %u", R(0x8b40 + 4 * s), s); return cf;
                }
            switch (am) {
            case Comb::kAf: o.c[3] = cf.c[3]; break;
            case Comb::kAs: o.c[3] = cs.c[3]; break;
            case Comb::kAfAs: o.c[3] = cf.c[3] * cs.c[3]; break;
            case Comb::kABlend: o.c[3] = cf.c[3] * (1 - cs.c[3]) + cc.c[3] * cs.c[3]; break;
            default: fail("alpha combiner %x of stage %u", R(0x8b48 + 4 * s), s); return cf;
            }
            cf = o;
        }
        return cf;
    }
    // Texture Setting Register 2 of the datasheet: textures without alpha give the pixel alpha
    Color blend6326(const Color& pix, const Color& t) {
        const uint32_t b = R(0x8a3c), cm = b >> 26 & 63, am = b >> 24 & 3;
        const bool rgb = tex[0].fmt == 0x51 || tex[0].fmt == 0x40;
        Color o;
        for (int k = 0; k < 3; ++k) switch (cm) {
            case 0: o.c[k] = t.c[k]; break;
            case 1: o.c[k] = pix.c[k]; break;
            case 2: case 3: o.c[k] = pix.c[k] * t.c[k]; break;
            case 4: o.c[k] = rgb ? t.c[k] : pix.c[k] * (1 - t.c[3]) + t.c[k] * t.c[3]; break;
            default: fail("6326 texture blend %x", b); return pix;
            }
        switch (am) {
        case 0: o.c[3] = rgb ? pix.c[3] : t.c[3]; break;
        case 1: o.c[3] = pix.c[3]; break;
        case 2: o.c[3] = rgb ? pix.c[3] : pix.c[3] * t.c[3]; break;
        default: fail("6326 texture alpha blend %x", b); return pix;
        }
        return o;
    }

    Color texel(const Tex& t, uint32_t level, int x, int y) {
        const int w = std::max(1 << t.wlog2 >> level, 1), h = std::max(1 << t.hlog2 >> level, 1);
        auto wrap = [](int v, int n, uint32_t mode) {
            switch (mode) {
            case 0: return v & (n - 1);
            case 1: v &= 2 * n - 1; return v < n ? v : 2 * n - 1 - v;
            case 2: return std::clamp(v, 0, n - 1);
            default: return v;
            }
        };
        x = wrap(x, w, t.wrap[0]), y = wrap(y, h, t.wrap[1]);
        if (x < 0 || y < 0 || x >= w || y >= h) return unpack(t.border);
        const uint32_t n = texel_bytes(t.fmt), v = load(int64_t{t.addr[level]} + int64_t{y} * t.pitch[level] + int64_t{x} * n, n);
        auto f = [v](int shift, int bits) { return (v >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        if (t.fmt == (is300() ? 0x50u : 0x40u)) return {{f(5, 3), f(2, 3), f(0, 2), 1}};
        switch (t.fmt & 0x0f) {
        case 3: return n == 4 ? unpack(v) : Color{{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        case 1: return {{f(11, 5), f(5, 6), f(0, 5), 1}}; // alpha of 565 assumed one on the 300 (unverified)
        case 2: return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        default: return fail("texel format %x", t.fmt), unpack(0);
        }
    }
    Color plane(const Tex& t, uint32_t level, double s, double v, bool lin) {
        const int w = std::max(1 << t.wlog2 >> level, 1), h = std::max(1 << t.hlog2 >> level, 1);
        const double x = s * w, y = v * h;
        if (!lin) return texel(t, level, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)));
        const int x0 = static_cast<int>(std::floor(x - 0.5)), y0 = static_cast<int>(std::floor(y - 0.5));
        const double fx = x - 0.5 - x0, fy = y - 0.5 - y0;
        Color r{};
        for (int i = 0; i < 4; ++i) {
            const Color c = texel(t, level, x0 + (i & 1), y0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r.c[k] += c.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        return r;
    }
    Color sample(const Tex& t, const double* c, double rho) {
        const uint32_t last = t.levels - 1;
        // Magnification up to a level of detail of 0 for all filters: the hardware's threshold is not documented
        const double lod = std::log2(std::max(rho, 1e-9)) + t.bias;
        if (lod <= 0) return plane(t, 0, c[0], c[1], t.mag_linear);
        if (!t.mip) return plane(t, 0, c[0], c[1], t.min_linear);
        const double l = std::min(lod, double(last));
        if (!t.mip_linear) return plane(t, static_cast<uint32_t>(std::min(std::ceil(l + 0.5) - 1, double(last))), c[0], c[1], t.min_linear);
        const auto a = static_cast<uint32_t>(std::floor(l)), b = std::min(a + 1, last);
        const Color p = plane(t, a, c[0], c[1], t.min_linear), q = plane(t, b, c[0], c[1], t.min_linear);
        Color r;
        for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (l - a);
        return r;
    }

    static bool compare(uint32_t mode, double a, double b) {
        switch (mode & 7) {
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
    static uint32_t stencil_op(uint32_t op, uint32_t s, uint32_t ref) {
        switch (op & 7) {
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
    void shade(int x, int y, double z01, Color c, const Color& fs) {
        const bool old = !is300();
        const uint32_t te = R(0x8a00);
        if (te & 0x10)
            for (int k = 0; k < 3; ++k) c.c[k] = sat(c.c[k] + fs.c[k]);
        if (te & 0x08) {
            const uint32_t fog = R(old ? 0x8a20 : 0x8a30);
            if ((fog & 0xff000000u) != (old ? 0x01000000u : 0x04000000u)) return fail("fog mode %x is not modelled", fog);
            const Color fc = unpack(fog);
            for (int k = 0; k < 3; ++k) c.c[k] = fc.c[k] + (c.c[k] - fc.c[k]) * fs.c[3];
        }
        if (te & 0x20000) {
            const uint32_t as = R(old ? 0x8a0c : 0x8a18);
            if (!compare(as >> 24, std::floor(c.c[3] * 255 + 0.5), as >> 16 & 255)) return;
        }
        // depth and stencil
        if (old) {
            if (te & 0x300000) {
                const uint32_t zs = R(0x8a04), pitch = zs & 0x3fff;
                if ((zs & 0xf00000) != 0x100000) return fail("6326 depth format %x", zs);
                const int64_t at = int64_t{R(0x8a08)} + int64_t{y} * pitch + int64_t{x} * 2;
                const uint32_t old_z = load(at, 2), nz = static_cast<uint32_t>(std::floor(sat(z01) * 65535 + 0.5));
                const bool zp = !(te & 0x100000) || compare(zs >> 16, nz, old_z);
                if (!zp) return;
                if (te & 0x200000) store(at, nz, 2);
            }
        } else if (te & 0xf80000) {
            const uint32_t zs = R(0x8a08), fmt = zs & 0xf00000, pitch = (zs & 0xfff) * 4;
            if (fmt != 0 && fmt != 0xf00000) return fail("depth format %x", zs);
            const bool z24 = fmt == 0xf00000, ztest = te & 0x80000, stencil = te & 0x400000;
            if ((te & 0x200000) && !z24) return fail("stencil buffer without S8Z24");
            const uint32_t zn = z24 ? 4 : 2, max = z24 ? 0xffffff : 0xffff;
            const int64_t at = int64_t{R(0x8a14)} * 4 + int64_t{y} * pitch + int64_t{x} * zn;
            const uint32_t prev = load(at, zn), old_z = prev & max, old_s = z24 ? prev >> 24 : 0;
            const uint32_t s1 = R(0x8a44), s2 = R(0x8a48);
            if (stencil && (s1 & 0xf0000000u) != 0x30000000u) fail("stencil format %x", s1);
            const uint32_t ref = s1 >> 8 & 255, mask = s1 & 255, wm = s2 >> 24;
            const auto nz = static_cast<uint32_t>(std::floor(sat(z01) * max + 0.5));
            const bool sp = !stencil || compare(s1 >> 24, ref & mask, old_s & mask), zp = !ztest || compare(zs >> 16, nz, old_z);
            uint32_t s = old_s;
            if (stencil && (te & 0x800000)) s = stencil_op(!sp ? s2 >> 20 : zp ? s2 >> 12 : s2 >> 16, old_s, ref), s = (s & wm) | (old_s & ~wm);
            uint32_t nv = (sp && zp && (te & 0x100000) ? nz : old_z) | (z24 ? s << 24 : 0);
            if (R(0x8a04) & 0x1000) nv = (nv & R(0x8a10)) | (prev & ~R(0x8a10));
            if (te & 0x900000) store(at, z24 ? nv : nv & 0xffff, zn);
            if (!sp || !zp) return;
        }
        // colour
        const uint32_t ds = R(old ? 0x8a14 : 0x8a20), fmt = ds >> 16 & 0xff, rop = ds >> 24 & 15;
        const uint32_t pitch = old ? ds & 0x3fff : (ds & 0xfff) * 4, n = fmt == 0x33 ? 4 : 2;
        if (fmt != 0x33 && fmt != 0x11) return fail("colour format %x", ds);
        const uint32_t planes = !old && (R(0x8a04) & 0x8000) ? R(0x8a24) : ~0u;
        const int64_t at = (old ? int64_t{R(0x8a18)} : int64_t{R(0x8a28)} * 2) + int64_t{y} * pitch + int64_t{x} * n;
        const uint32_t dv = load(at, n);
        const Color d = n == 4 ? unpack(dv) : Color{{(dv >> 11) / 31.0, (dv >> 5 & 63) / 63.0, (dv & 31) / 31.0, 1}};
        if (te & (old ? 0x4 : 0x2)) {
            const uint32_t bm = R(old ? 0x8a28 : 0x8a50), sf = old ? bm >> 24 & 15 : bm & 15, df = old ? bm >> 28 : bm >> 4 & 15;
            if (sf > 10 || df > 10 || (old && (sf == 2 || sf == 3 || df > 7))) return fail("blend factors %x", bm);
            const Color s = c;
            for (int k = 0; k < 4; ++k) {
                const double sa = s.c[3], da = d.c[3];
                auto f = [&](uint32_t i) {
                    const double kF[11] = {0, 1, s.c[k], 1 - s.c[k], sa, 1 - sa, da, 1 - da, d.c[k], 1 - d.c[k], k == 3 ? 1 : std::min(sa, 1 - da)};
                    return kF[i];
                };
                c.c[k] = sat(s.c[k] * f(sf) + d.c[k] * f(df));
            }
        }
        auto q = [](double v, int m) { return static_cast<uint32_t>(v * m + 0.5); };
        uint32_t v = n == 4 ? q(c.c[3], 255) << 24 | q(c.c[0], 255) << 16 | q(c.c[1], 255) << 8 | q(c.c[2], 255) : q(c.c[0], 31) << 11 | q(c.c[1], 63) << 5 | q(c.c[2], 31);
        v = (rop & 1 ? ~v & ~dv : 0) | (rop & 2 ? ~v & dv : 0) | (rop & 4 ? v & ~dv : 0) | (rop & 8 ? v & dv : 0);
        store(at, (v & planes) | (dv & ~planes), n);
    }
};

} // namespace emu
