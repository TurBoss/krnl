// Model of the S3 Savage drawing engines for host tests: the BCI command FIFO, 2D rectangles (fills, copies, colour
// expansion) on linear and tiled bitmaps, triangles from DRAW_PRIM, texture stages, fog, alpha test, stencil, depth and
// blending. From the Savage4 reference (RE046-B) and, where it says nothing, from what the X and DRI1 drivers do; the
// texture tiles are modelled by running the upload loops of the Mesa driver. Level of detail and precision are ideal.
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
    enum Kind { kS3d, kS4, kPro } kind = kS4; // register set and texture tiles: Savage3D/MX, Savage4, ProSavage and later
    std::vector<uint8_t> vram;
    std::function<void(const std::string&)> error;
    uint32_t reg[256] = {}; // BCI registers
    uint32_t tag = 0;
    uint64_t triangles = 0, fills = 0, copies = 0, monos = 0, words = 0, draws = 0;

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char t[200];
        snprintf(t, sizeof(t), f, a, b);
        error(t);
    }
    bool s3d() const { return kind == kS3d; }

    // --- MMIO ---
    uint32_t read(uint32_t off) {
        if (off == 0x48c00) return s3d() ? 0x00080000u : 0;                 // idle, FIFO empty
        if (off == 0x48c60) return s3d() ? 0 : 0x00e00000u;
        if (off == 0x48c04) return tag;
        if (off == 0x48c08) return ++retrace << 11;
        if (off < mmio.size() * 4) return mmio[off / 4];
        return 0;
    }
    void write(uint32_t off, uint32_t v) {
        if (off >= 0x10000 && off < 0x20000) return bci(v);
        if (off < mmio.size() * 4) mmio[off / 4] = v;
    }
    std::vector<uint32_t> mmio = std::vector<uint32_t>(0x80000 / 4);
    uint32_t retrace = 0;

    // --- BCI ---
    enum Phase { kHeader, kRegs, kRect, kRectRepeat, kMonoData, kVerts } phase = kHeader;
    std::vector<uint32_t> args;
    uint32_t cmd = 0, need = 0, set_at = 0;
    uint32_t nops_after_wait2d = 0;
    bool busy2d = false, busy3d = false, wait2d_seen = false;

    void bci(uint32_t v) {
        ++words;
        switch (phase) {
        case kRegs:
            set(set_at++, v);
            if (!--need) phase = kHeader;
            return;
        case kRect:
            args.push_back(v);
            if (args.size() == need) rect_params();
            return;
        case kMonoData:
            args.push_back(v);
            if (args.size() == need) mono_row(), phase = kRectRepeat, args.clear();
            return;
        case kVerts:
            args.push_back(v);
            if (args.size() == need) draw(), phase = kHeader;
            return;
        case kRectRepeat:
            if (!(v >> 28)) { // coordinates continue the rectangle command
                args.push_back(v);
                if (args.size() == repeat_words()) rect_run();
                return;
            }
            phase = kHeader, args.clear();
            break;
        case kHeader: break;
        }
        header(v);
    }
    void header(uint32_t v) {
        args.clear();
        if ((v & 0xff000000u) == 0x96000000u) {
            set_at = v & 0xffff, need = v >> 16 & 0xff, phase = need ? kRegs : kHeader;
        } else if ((v & 0xf0000000u) == 0xc0000000u) {
            if (v & 0x20000) busy2d = false, wait2d_seen = true, nops_after_wait2d = 0;
            if (v & 0x10000) busy3d = false;
            if (!(v & 0x30000)) ++nops_after_wait2d;
        } else if ((v & 0xff000000u) == 0x98000000u) {
            if (busy2d || busy3d) fail("event tag %x without a wait for the engines", v);
            tag = v & 0xffff;
        } else if ((v & 0xf8000000u) == 0x48000000u) {
            cmd = v, need = rect_fixed(), phase = need ? kRect : kRectRepeat;
            if (!need) rect_params();
        } else if ((v & 0xf8000000u) == 0x80000000u) {
            const uint32_t n = v >> 16 & 0xff, prim = v >> 25 & 3;
            if (prim != 0 || n % 3) return fail("DRAW_PRIM %x", v);
            if (s3d() && (v & 0xff)) return fail("skip flags %x on a Savage3D", v);
            cmd = v, need = n * vertex_words(v & 0xff), phase = need ? kVerts : kHeader;
        } else if (v != 0x40000000u) {
            fail("BCI word %x", v);
        }
    }
    void set(uint32_t r, uint32_t v) {
        if (r >= 256) return fail("register %x", r);
        const bool global = s3d() ? r >= 0x30 : r >= 0x28;
        if (r >= 0x18 && r <= 0x39 && global && busy3d) fail("global 3D register %x changes while the 3D engine runs", r);
        reg[r] = v;
    }

    // --- memory ---
    uint32_t load(int64_t at, uint32_t n) {
        if (at < 0 || at + n > static_cast<int64_t>(vram.size())) return fail("read at %x", static_cast<uint32_t>(at)), 0;
        uint32_t v = 0;
        memcpy(&v, &vram[static_cast<size_t>(at)], n);
        return v;
    }
    void store(int64_t at, uint32_t v, uint32_t n) {
        if (at < 0 || at + n > static_cast<int64_t>(vram.size())) return fail("write at %x", static_cast<uint32_t>(at));
        memcpy(&vram[static_cast<size_t>(at)], &v, n);
    }
    // Destination tiles: 2 KiB of 128 bytes by 16 rows
    static int64_t tile_at(uint32_t x, uint32_t y, uint32_t pitch, uint32_t cpp) {
        const uint32_t bx = x * cpp;
        return int64_t{y / 16} * pitch * 16 + int64_t{bx / 128} * 2048 + (y % 16) * 128 + bx % 128;
    }

    // --- 2D ---
    struct Bitmap {
        uint32_t addr, pitch, cpp;
        bool tiled;
        int64_t at(uint32_t x, uint32_t y) const { return tiled ? addr + tile_at(x, y, pitch, cpp) : addr + int64_t{y} * pitch + x * cpp; }
    };
    bool bitmap(uint32_t lo, uint32_t hi, Bitmap& b) {
        const uint32_t bpp = hi >> 16 & 0xff, tile = hi >> 24 & 7;
        if (bpp != 8 && bpp != 16 && bpp != 32) return fail("bitmap descriptor %x", hi), false;
        b.cpp = bpp / 8, b.pitch = (hi & 0xffff) * b.cpp, b.addr = lo, b.tiled = tile != 0;
        if (!(hi >> 28 & 1)) fail("block writes on in descriptor %x", hi);
        if (b.tiled) {
            const uint32_t want = kind == kPro ? 1 : bpp == 16 ? 2 : bpp == 32 ? 3 : 9;
            if (tile != want) return fail("tile format %x of descriptor %x", tile, hi), false;
            if (lo % 2048 || b.pitch % 128) return fail("tiled bitmap at %x, descriptor %x", lo, hi), false;
        } else if (lo % 16 || b.pitch % 32) {
            return fail("linear bitmap at %x, descriptor %x", lo, hi), false;
        }
        return true;
    }
    uint32_t rect_fixed() const {
        uint32_t n = 0;
        if ((cmd & 0xc00) == 0xc00) n += 2;
        if (cmd & 0x4000) ++n;
        if (cmd & 0x8000) ++n;
        if ((cmd & 0x60) == 0x60 && !(cmd & 0x200)) ++n;
        return n;
    }
    uint32_t repeat_words() const { return (cmd & 0x100) ? 3 : 2; }
    Bitmap dst{}, src{};
    uint32_t clip_l = 0, clip_r = 0xfff, fg = 0, bg = 0;
    void rect_params() {
        size_t i = 0;
        if ((cmd >> 16 & 0xff) != 0xcc) fail("raster operation of %x", cmd);
        if ((cmd & 0xc00) == 0xc00) bitmap(args[0], args[1], dst), i = 2;
        else if ((cmd & 0xc00) == 0x800) bitmap(reg[0xe2], reg[0xe3], dst);
        else fail("rectangle %x without a destination descriptor", cmd);
        if (cmd & 0x4000) clip_l = args[i] & 0xfff, clip_r = args[i] >> 16 & 0xfff, ++i;
        else clip_l = 0, clip_r = 0xfff;
        if (cmd & 0x8000) fg = args[i++];
        if ((cmd & 0x60) == 0x60 && !(cmd & 0x200)) bg = args[i++];
        if (cmd & 0x100) bitmap(reg[0xe4], reg[0xe5], src);
        if (busy3d) fail("2D rectangle while the 3D engine runs");
        args.clear(), phase = kRectRepeat;
    }
    void pixel(uint32_t x, uint32_t y, uint32_t v) {
        const uint32_t mask = reg[0xd7], m = dst.cpp == 4 ? mask : dst.cpp == 2 ? mask & 0xffff : mask & 0xff;
        const int64_t a = dst.at(x, y);
        store(a, (v & m) | (load(a, dst.cpp) & ~m), dst.cpp);
    }
    void rect_run() {
        const uint32_t xy = args[0], x = xy & 0xfff, y = xy >> 16 & 0xfff;
        const int dx = cmd & 0x01000000 ? 1 : -1, dy = cmd & 0x02000000 ? 1 : -1;
        busy2d = true;
        if (cmd & 0x100) { // copy from the source descriptor
            const uint32_t d = args[1], wh = args[2], w = wh & 0xfff, h = wh >> 16 & 0xfff, tx = d & 0xfff, ty = d >> 16 & 0xfff;
            ++copies;
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) {
                    const int64_t sx = int64_t{x} + dx * int64_t{i}, sy = int64_t{y} + dy * int64_t{j}, ox = int64_t{tx} + dx * int64_t{i}, oy = int64_t{ty} + dy * int64_t{j};
                    if (sx < 0 || sy < 0 || ox < 0 || oy < 0) return fail("copy outside of the bitmap");
                    pixel(static_cast<uint32_t>(ox), static_cast<uint32_t>(oy), load(src.at(static_cast<uint32_t>(sx), static_cast<uint32_t>(sy)), src.cpp));
                }
            args.clear();
            return;
        }
        const uint32_t wh = args[1], w = wh & 0xfff, h = wh >> 16 & 0xfff;
        if ((cmd & 0x60) == 0x60) {
            if (h != 1) fail("colour expansion of %u rows", h);
            mono_x = x, mono_y = y, mono_w = w, need = (w + 31) / 32, args.clear(), phase = need ? kMonoData : kRectRepeat, ++monos;
            return;
        }
        if (cmd & 0xff) fail("source of rectangle %x", cmd);
        ++fills;
        if (dx < 0 || dy < 0) fail("fill from the far end");
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) pixel(x + i, y + j, fg);
        args.clear();
    }
    uint32_t mono_x = 0, mono_y = 0, mono_w = 0;
    void mono_row() {
        for (uint32_t i = 0; i < mono_w; ++i) {
            const uint32_t word = args[i / 32], byte = i % 32 / 8, on = word >> (8 * byte + 7 - i % 8) & 1;
            const uint32_t x = mono_x + i;
            if (x < clip_l || x > clip_r) continue;
            if (on) pixel(x, mono_y, fg);
            else if (!(cmd & 0x200)) pixel(x, mono_y, bg);
        }
    }

    // --- 3D ---
    static float f32(uint32_t b) {
        float f;
        memcpy(&f, &b, 4);
        return f;
    }
    uint32_t vertex_words(uint32_t skip) const {
        if (s3d()) return 8;
        uint32_t n = 2;
        for (uint32_t i = 0; i < 8; ++i) n += !(skip >> i & 1);
        return n;
    }
    struct Vtx {
        double x, y, z, w, s[2], t[2];
        uint32_t c0, c1;
    };
    // registers of either family by name
    uint32_t R(uint32_t s4, uint32_t s3) const { return reg[s3d() ? s3 : s4]; }

    void draw() {
        const uint32_t skip = s3d() ? 0 : cmd & 0xff, n = cmd >> 16 & 0xff;
        if (busy2d) fail("triangles while the 2D engine runs");
        if (wait2d_seen && nops_after_wait2d < 64) fail("triangles %u waits after the 2D engine", nops_after_wait2d);
        wait2d_seen = false, busy3d = true, ++draws;
        std::vector<Vtx> v(n);
        const uint32_t* p = args.data();
        for (Vtx& o : v) {
            o = {}, o.w = 1;
            o.x = f32(*p++), o.y = f32(*p++);
            if (!(skip & 1)) o.z = f32(*p++);
            if (!(skip & 2)) o.w = f32(*p++);
            if (!(skip & 4)) o.c0 = *p++;
            if (!(skip & 8)) o.c1 = *p++;
            for (int u = 0; u < (s3d() ? 1 : 2); ++u) {
                if (!(skip & (0x10u << 2 * u))) o.s[u] = f32(*p++);
                if (!(skip & (0x20u << 2 * u))) o.t[u] = f32(*p++);
            }
        }
        latch(skip);
        for (uint32_t i = 0; i + 3 <= n; i += 3) triangle(&v[i]);
    }

    // State of a draw from the registers
    struct Unit {
        bool on = false;
        uint32_t ctl = 0, addr = 0, lw = 0, lh = 0, fmt = 0, tbc = 0;
    } unit[2];
    uint32_t dest_off = 0, dest_pitch = 0, dest_cpp = 4, z_off = 0, z_pitch = 0, z_cpp = 2;
    int sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
    void latch(uint32_t skip) {
        const uint32_t dc = R(0x34, 0x34), zo = R(0x33, 0x33);
        dest_off = (dc >> 8 & 0x3fff) * 2048, dest_pitch = (dc & 0x7f) * 128, dest_cpp = dc >> 31 ? 4 : 2;
        if (!(dc & 0x80)) fail("DestCtrl %x without bit 7", dc);
        z_off = (zo & 0x3fff) * 2048, z_pitch = (zo >> 25 & 0x3f) * 128, z_cpp = zo >> 31 ? 4 : 2;
        if (s3d()) {
            const uint32_t a = reg[0x35], b = reg[0x36];
            sx0 = a & 0x7ff, sy0 = a >> 16 & 0x7ff, sx1 = b & 0x7ff, sy1 = b >> 16 & 0x7ff;
            const uint32_t tc = reg[0x1c], td = reg[0x1b];
            unit[0] = {(tc >> 16 & 1) != 0, tc, reg[0x1a], td & 15, td >> 8 & 15, td >> 16 & 7, 0};
            unit[1] = {};
            if (z_cpp == 4) fail("32-bit depth on a Savage3D");
        } else {
            const uint32_t a = reg[0x35], b = reg[0x36], td = reg[0x27];
            sx0 = a & 0x7ff, sy0 = a >> 12 & 0xfff, sx1 = b & 0x7ff, sy1 = b >> 12 & 0xfff;
            for (uint32_t u = 0; u < 2; ++u) unit[u] = {(td >> (25 + u) & 1) != 0, reg[0x20 + u], reg[0x22 + u], td >> (12 * u) & 15, td >> (12 * u + 4) & 15, td >> (12 * u + 8) & 15, reg[0x24 + u]};
            if (unit[1].on && !(td >> 24 & 1)) fail("second texture without texBLoopEn");
            if (unit[1].on && !unit[0].on) fail("second texture without the first");
            if ((b >> 26 & 3) != 1) fail("cull mode of DrawCtrl1 %x", b);
            if (b & 1u << 24) fail("dither");
            if (b & 1u << 25 || b & 1u << 11) fail("DrawCtrl1 %x", b);
        }
        for (uint32_t u = 0; u < 2; ++u) {
            if (!unit[u].on) continue;
            if ((unit[u].addr & 3) != 2) fail("texture address %x of unit %u", unit[u].addr, u);
            if (!s3d() && (skip & (0x30u << 2 * u))) fail("unit %u without coordinates", u);
            if (skip & 2) fail("textures without w");
        }
        const bool fog = R(0x30, 0x30) >> 28 & 1;
        if (fog && !(R(0x30, 0x30) >> 29 & 1)) fail("fog table");
        if ((fog || spec_on()) && (skip & 8)) fail("fog or specular colour without C1");
        if (skip & 4) fail("no diffuse colour");
    }
    bool spec_on() const { return s3d() ? reg[0x31] >> 6 & 1 : reg[0x1e] >> 29 & 1; }

    void triangle(const Vtx* v) {
        ++triangles;
        Vtx t[3];
        for (int i = 0; i < 3; ++i) t[i] = v[i]; // the engine samples 1/8 below the pixel row (Mesa: -0.375)
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double area = edge(t[0], t[1], t[2].x, t[2].y);
        if (area == 0) return;
        for (int i = 0; i < 3; ++i)
            if (std::fabs(t[i].x) > 32000 || std::fabs(t[i].y) > 32000) return fail("vertex outside of the range");
        const int x0 = std::max(static_cast<int>(std::floor(std::min({t[0].x, t[1].x, t[2].x}))), sx0);
        const int y0 = std::max(static_cast<int>(std::floor(std::min({t[0].y, t[1].y, t[2].y}))), sy0);
        const int x1 = std::min(static_cast<int>(std::ceil(std::max({t[0].x, t[1].x, t[2].x}))), sx1);
        const int y1 = std::min(static_cast<int>(std::ceil(std::max({t[0].y, t[1].y, t[2].y}))), sy1);
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(t[(i + 1) % 3], t[(i + 2) % 3], x, y) / area;
        };
        auto coord = [&](double x, double y, uint32_t u, double* o) {
            double w[3], d = 0, k[2] = {};
            weights(x, y, w);
            for (int i = 0; i < 3; ++i) {
                const double p = w[i] * t[i].w;
                k[0] += p * t[i].s[u], k[1] += p * t[i].t[u], d += p;
            }
            o[0] = k[0] / d, o[1] = k[1] / d;
        };
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                double w[3];
                weights(x, y + 0.125, w);
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const Vtx &a = t[(i + 1) % 3], &b = t[(i + 2) % 3];
                    const double ex = (b.x - a.x) * (area > 0 ? 1 : -1), ey = (b.y - a.y) * (area > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0)));
                }
                if (!in) continue;
                auto lin = [&](uint32_t Vtx::*m, int shift) {
                    double r = 0;
                    for (int i = 0; i < 3; ++i) r += w[i] * (t[i].*m >> shift & 255) / 255.0;
                    return sat(r);
                };
                Color diffuse, spec;
                for (int k = 0; k < 4; ++k) diffuse.c[k] = lin(&Vtx::c0, k == 3 ? 24 : 16 - 8 * k), spec.c[k] = lin(&Vtx::c1, k == 3 ? 24 : 16 - 8 * k);
                Color tex[2] = {};
                for (uint32_t u = 0; u < 2; ++u) {
                    if (!unit[u].on) continue;
                    double at[2], dx[2][2], dy[2][2];
                    coord(x, y + 0.125, u, at);
                    const int qx = x & ~1, qy = y & ~1;
                    for (int i = 0; i < 2; ++i) coord(qx + i, qy + 0.125, u, dx[i]), coord(qx, qy + i + 0.125, u, dy[i]);
                    const double sw = 1 << unit[u].lw, sh = 1 << unit[u].lh;
                    const double rho = std::max(std::hypot((dx[1][0] - dx[0][0]) * sw, (dx[1][1] - dx[0][1]) * sh), std::hypot((dy[1][0] - dy[0][0]) * sw, (dy[1][1] - dy[0][1]) * sh));
                    tex[u] = sample(u, at, rho);
                }
                shade(x, y, w[0] * t[0].z + w[1] * t[1].z + w[2] * t[2].z, stages(diffuse, spec, tex), spec);
            }
    }

    // --- texture stages ---
    Color stages(const Color& diffuse, const Color& spec, const Color* tex) {
        if (s3d()) {
            if (!unit[0].on) return diffuse;
            const Color& t = tex[0];
            Color o = diffuse;
            switch (reg[0x31] >> 26 & 7) {
            case 0: for (int k = 0; k < 3; ++k) o.c[k] = t.c[k]; break;
            case 1: for (int k = 0; k < 3; ++k) o.c[k] = t.c[k] * diffuse.c[k]; break;
            case 2: for (int k = 0; k < 3; ++k) o.c[k] = t.c[k] * t.c[3] + diffuse.c[k] * (1 - t.c[3]); break;
            case 3: for (int k = 0; k < 4; ++k) o.c[k] = t.c[k] * diffuse.c[k]; break;
            case 4: o = t; break;
            default: fail("texture blend mode %u", reg[0x31] >> 26 & 7);
            }
            return o;
        }
        const Color factor = unpack(reg[0x39]);
        Color cur = diffuse;
        for (uint32_t u = 0; u < 2; ++u) {
            if (u && !unit[1].on) break;
            const uint32_t b = unit[u].tbc, c = unit[u].ctl;
            if (b & (0xe0u | 0x3u << 14 | 0x6u << 24 | 0xf8000000u) || c >> 24) fail("TexBlendCtrl %x, TexCtrl %x: parts the model has not", b, c);
            const Color s1[4] = {tex[u], diffuse, factor, cur}, s2[5] = {cur, diffuse, factor, spec, tex[u]};
            const double kAlpha[4] = {tex[u].c[3], diffuse.c[3], factor.c[3], cur.c[3]};
            const double al = kAlpha[c >> 22 & 3];
            if ((b >> 2 & 7) > 4 || (b >> 18 & 7) > 4) fail("TexBlendCtrl %x", b);
            const Color &a1 = s1[b & 3], &a2 = s2[std::min(b >> 2 & 7, 4u)], &aa1 = s1[b >> 16 & 3], &aa2 = s2[std::min(b >> 18 & 7, 4u)];
            Color o;
            for (int k = 0; k < 3; ++k) {
                const double m1 = b >> 8 & 1 ? 0 : a1.c[k], m2 = (b >> 9 & 3) == 0 ? a2.c[k] : (b >> 9 & 3) == 1 ? al : (b >> 9 & 3) == 2 ? 1 : (fail("CM2 premodulation"), 0);
                const uint32_t cas = b >> 11 & 3;
                double add = cas == 0 ? 0 : cas == 1 ? a2.c[k] : cas == 3 ? al : (fail("CAS 2"), 0);
                if (b >> 13 & 1) add *= 1 - al;
                o.c[k] = sat(m1 * m2 + add);
            }
            const double m1 = b >> 21 & 1 ? 0 : aa1.c[3], m2 = (b >> 22 & 3) == 0 ? aa2.c[3] : (b >> 22 & 3) == 2 ? 1 : (fail("AM2 %u", b >> 22 & 3), 0);
            o.c[3] = sat(m1 * m2 + (b >> 24 & 1 ? aa2.c[3] : 0));
            cur = o;
        }
        return cur;
    }

    // --- textures ---
    struct Tiles {
        uint32_t w, h, w_sub, h_sub, sub_w, sub_h, tiny[2];
    };
    struct Fmt {
        uint32_t bytes;
        bool block;
        int tile;
    };
    Fmt fmt_of(uint32_t tft) {
        switch (tft) {
        case 0: return {8, true, 0};
        case 3: return {4, false, 4};
        case 4: case 5: case 6: return {2, false, 2};
        case 8: case 9: if (!s3d()) return {16, true, 3}; [[fallthrough]];
        default: return fail("texture format %u", tft), Fmt{4, false, 4};
        }
    }
    const Tiles& tiles(int i) const {
        static const Tiles kTS4[5] = {{16, 16, 16, 8, 1, 2, {0x18, 0x10}}, {64, 32, 16, 4, 4, 8, {0x30, 0x20}}, {64, 16, 16, 2, 4, 8, {0x60, 0x40}}, {16, 8, 16, 4, 1, 2, {0x30, 0x20}}, {32, 16, 8, 2, 4, 8, {0xc0, 0x80}}};
        static const Tiles kTPro[5] = {{16, 16, 16, 8, 1, 2, {0x18, 0x10}}, {64, 32, 16, 4, 4, 8, {0x30, 0x20}}, {64, 16, 8, 2, 8, 8, {0x48, 0x08}}, {16, 8, 16, 4, 1, 2, {0x30, 0x20}}, {32, 16, 4, 2, 8, 8, {0x90, 0x10}}};
        return kind == kPro ? kTPro[i] : kTS4[i];
    }
    static uint32_t level_size(const Fmt& f, uint32_t pw, uint32_t ph) { // savageTexImageSize, savageCompressedTexImageSize
        if (f.block) {
            const uint32_t w = (pw + 3) / 4, h = (ph + 3) / 4;
            if (w >= 2 && h >= 2) return w * h * f.bytes;
            if (w <= 1 && h <= 1) return 0;
            return (w >= 2 ? w * 2 : h >= 2 ? 2 * h : 4) * f.bytes;
        }
        if (pw >= 8 && ph >= 8) return pw * ph * f.bytes;
        if (pw <= 4 && ph <= 4) return 0;
        return (pw >= 8 ? pw * 8 : ph >= 8 ? 8 * ph : 64) * f.bytes;
    }
    // Where each texel or block of a level is, by running savageUploadTexLevel with its source offsets
    std::vector<int64_t> place_level(const Fmt& f, uint32_t pw, uint32_t ph) {
        const Tiles& ti = tiles(f.tile);
        const uint32_t w = f.block ? (pw + 3) / 4 : pw, h = f.block ? (ph + 3) / 4 : ph, bpp = f.bytes;
        std::vector<int64_t> at(size_t{w} * h, -1);
        auto copy = [&](int64_t dest, uint32_t src_x, uint32_t src_y, uint32_t n) { // n units of one row
            for (uint32_t i = 0; i < n; ++i)
                if (src_x + i < w && src_y < h && at[size_t{src_y} * w + src_x + i] < 0) at[size_t{src_y} * w + src_x + i] = dest + i * bpp;
        };
        auto upload_tile = [&](uint32_t w_in_sub, uint32_t h_in_sub, uint32_t sx0, uint32_t sy0, int64_t dest) {
            for (uint32_t sy = 0; sy < h_in_sub; ++sy)
                for (uint32_t sx = 0; sx < w_in_sub; ++sx)
                    for (uint32_t y = 0; y < ti.sub_h; ++y, dest += ti.sub_w * bpp) copy(dest, sx0 + sx * ti.sub_w, sy0 + sy * ti.sub_h + y, ti.sub_w);
        };
        auto upload_tiny = [&](int64_t dest) {
            const uint32_t size = std::max(pw, ph), stride = ti.sub_w * bpp;
            if (w > ti.sub_w) {
                for (uint32_t sx = 0; sx < w / ti.sub_w; ++sx) {
                    for (uint32_t y = 0; y < h; ++y, dest += stride) copy(dest, sx * ti.sub_w, y, ti.sub_w);
                    dest += (ti.sub_h - h) * stride;
                }
            } else if (size > 4) {
                const uint32_t skip = ti.sub_w <= 4 ? stride * ti.sub_h : 0;
                for (uint32_t y = 0; y < h; ++y) {
                    copy(dest, 0, y, w), dest += stride;
                    if ((y & (ti.sub_h - 1)) == ti.sub_h - 1) dest += skip;
                }
            } else {
                dest += size <= 2 ? ti.tiny[size - 1] : 0;
                for (uint32_t y = 0; y < h; ++y, dest += stride) copy(dest, 0, y, w);
            }
        };
        if (pw >= 8 && ph >= 8) {
            if (w >= ti.w && h >= ti.h) {
                int64_t dest = 0;
                for (uint32_t y = 0; y < h / ti.h; ++y)
                    for (uint32_t x = 0; x < w / ti.w; ++x, dest += 2048) upload_tile(ti.w_sub, ti.h_sub, x * ti.w, y * ti.h, dest);
            } else if (w >= ti.w) {
                const int64_t stride = bpp == 4 && s3d() ? 2048 : int64_t{ti.w} * bpp * h;
                for (uint32_t x = 0; x < w / ti.w; ++x) upload_tile(ti.w_sub, h / ti.sub_h, x * ti.w, 0, x * stride);
            } else {
                upload_tile(w / ti.sub_w, h / ti.sub_h, 0, 0, 0);
            }
        } else {
            upload_tiny(0); // the first copy is what the hardware samples
        }
        for (const int64_t a : at)
            if (a < 0) fail("a texel of a %ux%u level has no place", pw, ph);
        return at;
    }
    struct LevelCache {
        uint32_t fmt = ~0u, pw = 0, ph = 0, kind = 0;
        std::vector<int64_t> at;
    } cache[16];
    const std::vector<int64_t>& placed(const Fmt& f, uint32_t tft, uint32_t pw, uint32_t ph) {
        LevelCache& c = cache[(pw * 7 + ph * 3 + tft) & 15];
        if (c.fmt != tft || c.pw != pw || c.ph != ph || c.kind != kind) c.fmt = tft, c.pw = pw, c.ph = ph, c.kind = kind, c.at = place_level(f, pw, ph);
        return c.at;
    }
    Color texel(uint32_t u, uint32_t level, int x, int y) {
        const Unit& t = unit[u];
        const Fmt f = fmt_of(t.fmt);
        const uint32_t w = std::max(1u << t.lw >> level, 1u), h = std::max(1u << t.lh >> level, 1u);
        auto wrap = [](int v, int n, uint32_t mode) {
            switch (mode) {
            case 0: return v & (n - 1);
            case 2: v &= 2 * n - 1; return v < n ? v : 2 * n - 1 - v;
            default: return std::clamp(v, 0, n - 1);
            }
        };
        const uint32_t mu = s3d() ? t.ctl >> 14 & 3 : t.ctl >> 16 & 3, mv = s3d() ? mu : t.ctl >> 18 & 3;
        if (mu == 3 || mv == 3) fail("wrap mode of TexCtrl %x", t.ctl);
        x = wrap(x, static_cast<int>(w), mu), y = wrap(y, static_cast<int>(h), mv);
        int64_t base = t.addr & ~7u;
        for (uint32_t l = 0; l < level; ++l) base += level_size(f, std::max(1u << t.lw >> l, 1u), std::max(1u << t.lh >> l, 1u));
        const std::vector<int64_t>& at = placed(f, t.fmt, w, h);
        if (f.block) {
            const uint32_t bw = (w + 3) / 4;
            const int64_t a = base + at[size_t{static_cast<uint32_t>(y) / 4} * bw + static_cast<uint32_t>(x) / 4];
            if (a < 0 || a + 16 > static_cast<int64_t>(vram.size())) return fail("texture at %x", static_cast<uint32_t>(a)), Color{};
            return dxt_texel(&vram[static_cast<size_t>(a)], t.fmt == 0 ? 1 : t.fmt == 8 ? 3 : 5, (y & 3) * 4 + (x & 3));
        }
        const uint32_t v = load(base + at[size_t{static_cast<uint32_t>(y)} * w + static_cast<uint32_t>(x)], f.bytes);
        auto c = [v](int shift, int bits) { return (v >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        switch (t.fmt) {
        case 3: return unpack(v);
        case 4: return {{c(10, 5), c(5, 5), c(0, 5), c(15, 1)}};
        case 5: return {{c(8, 4), c(4, 4), c(0, 4), c(12, 4)}};
        default: return {{c(11, 5), c(5, 6), c(0, 5), 1}};
        }
    }
    Color plane(uint32_t u, uint32_t level, const double* st, bool lin) {
        const Unit& t = unit[u];
        const int w = std::max(1 << t.lw >> level, 1), h = std::max(1 << t.lh >> level, 1);
        const double x = st[0] * w, y = st[1] * h;
        if (!lin) return texel(u, level, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)));
        const int x0 = static_cast<int>(std::floor(x - 0.5)), y0 = static_cast<int>(std::floor(y - 0.5));
        const double fx = x - 0.5 - x0, fy = y - 0.5 - y0;
        Color r{};
        for (int i = 0; i < 4; ++i) {
            const Color c = texel(u, level, x0 + (i & 1), y0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r.c[k] += c.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        return r;
    }
    Color sample(uint32_t u, const double* st, double rho) {
        const Unit& t = unit[u];
        const uint32_t filter = t.ctl & 3;
        if (filter == 2) fail("filter mode 2");
        const bool mip = s3d() ? !(t.ctl >> 2 & 1) : (t.ctl >> 2 & 1);
        const uint32_t last = s3d() ? std::max(t.lw, t.lh) : t.ctl >> 12 & 15;
        if (!mip) return plane(u, 0, st, filter != 0);
        const int32_t bias = static_cast<int32_t>(t.ctl << 20) >> 23; // S4.4 in bits 11-3
        // Savage4: the engine's level of detail is 1/8 ahead of log2, its driver takes that off
        const double lod = std::log2(std::max(rho, 1e-9)) + (bias + (s3d() ? 0 : 2)) / 16.0;
        if (lod <= 0) return plane(u, 0, st, filter != 0);
        if (filter != 3) return plane(u, static_cast<uint32_t>(std::min(std::ceil(lod + 0.5) - 1, double(last))), st, filter != 0);
        const double l = std::min(lod, double(last));
        const auto a = static_cast<uint32_t>(std::floor(l)), b = std::min(a + 1, last);
        const Color p = plane(u, a, st, true), q = plane(u, b, st, true);
        Color r;
        for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (l - a);
        return r;
    }

    // --- per pixel ---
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
    void shade(int x, int y, double z, Color c, const Color& spec) {
        if (x < 0 || y < 0) return;
        const uint32_t fogc = R(0x30, 0x30);
        if (spec_on())
            for (int k = 0; k < 3; ++k) c.c[k] = sat(c.c[k] + spec.c[k]);
        if (fogc >> 28 & 1) {
            const Color fc = unpack(fogc);
            for (int k = 0; k < 3; ++k) c.c[k] = fc.c[k] + (c.c[k] - fc.c[k]) * spec.c[3];
        }
        bool alpha_on, ztest, zupdate, draw, stencil = false, z_after_alpha, flush_z, flush_dst;
        uint32_t afunc, aref, zfunc, src, dst, ds_bit;
        if (s3d()) {
            const uint32_t dc = reg[0x31], zc = reg[0x32];
            alpha_on = dc >> 17 & 1, afunc = dc >> 14 & 7, aref = dc >> 18 & 255, src = dc >> 10 & 7, dst = dc >> 7 & 7, ds_bit = 0;
            ztest = zc >> 5 & 1, zfunc = zc & 7, zupdate = zc >> 4 & 1, draw = zc >> 3 & 1, z_after_alpha = zc >> 16 & 1;
            flush_z = dc >> 30 & 1, flush_dst = dc >> 29 & 1;
        } else {
            const uint32_t lc = reg[0x1e], zc = reg[0x32];
            alpha_on = reg[0x36] >> 31, afunc = reg[0x36] >> 28 & 7, aref = reg[0x35] >> 24, src = lc >> 4 & 7, dst = lc & 7, ds_bit = lc >> 3 & 1;
            ztest = zc >> 5 & 1, zfunc = zc & 7, zupdate = lc >> 27 & 1, draw = lc >> 26 & 1, z_after_alpha = lc >> 25 & 1;
            flush_z = lc >> 31 & 1, flush_dst = lc >> 30 & 1, stencil = reg[0x31] >> 3 & 1;
            if (!(zc >> 31)) fail("Z inverted by the engine");
            if (zc >> 30 & 1 || zc & 0x7f80 || zc >> 24 & 1) fail("ZBufCtrl %x", zc);
        }
        if (ds_bit) fail("destination minus source blending");
        if (alpha_on && !z_after_alpha && ztest && zupdate) fail("Z written before the alpha test");
        if (stencil && alpha_on) fail("stencil with the alpha test, which the manual excludes");
        if (alpha_on && !compare(afunc, std::floor(c.c[3] * 255 + 0.5), aref)) return;
        if (!draw && !ztest) fail("nothing drawn without the Z buffer");
        if (ztest) {
            if (zupdate && !flush_z) fail("depth test without flushing pending Z writes");
            const bool z32 = z_cpp == 4;
            if (stencil && !z32) fail("stencil without 32-bit depth");
            const uint32_t max = z32 ? 0xffffff : 0xffff;
            const int64_t at = z_off + tile_at(static_cast<uint32_t>(x), static_cast<uint32_t>(y), z_pitch, z_cpp);
            const uint32_t old = load(at, z_cpp), oz = old & max, os = z32 ? old >> 24 : 0;
            const auto nz = static_cast<uint32_t>(std::min(std::floor(sat(z) * (max + 1.0) + 0.5), double(max)));
            const uint32_t sc = reg[0x31], ref = reg[0x32] >> 16 & 255, rm = sc >> 4 & 255, wm = sc >> 12 & 255;
            const bool sp = !stencil || compare(sc, ref & rm, os & rm), zp = compare(zfunc, nz, oz);
            uint32_t s = os;
            if (stencil) s = stencil_op((!sp ? sc >> 20 : !zp ? sc >> 23 : sc >> 26) & 7, os, ref), s = (s & wm) | (os & ~wm);
            const uint32_t v = sp && zp && zupdate ? nz : oz;
            store(at, z32 ? v | s << 24 : v, z_cpp);
            if (!sp || !zp) return;
        }
        if (!draw) return;
        const int64_t at = dest_off + tile_at(static_cast<uint32_t>(x), static_cast<uint32_t>(y), dest_pitch, dest_cpp);
        const uint32_t dv = load(at, dest_cpp);
        const bool c32 = dest_cpp == 4;
        const Color d = c32 ? unpack(dv) : Color{{(dv >> 11) / 31.0, (dv >> 5 & 63) / 63.0, (dv & 31) / 31.0, 1}};
        const bool reads = dst || src == 2 || src == 3 || src == 6 || src == 7;
        if (reads && !flush_dst) fail("blending without flushing pending destination writes");
        if (!c32 && (src >= 6 || dst >= 6)) fail("destination alpha of a target without alpha");
        if (src != 1 || dst != 0) {
            const Color s = c;
            for (int k = 0; k < 4; ++k) {
                const double sa = s.c[3], da = d.c[3];
                const double fs[8] = {0, 1, d.c[k], 1 - d.c[k], sa, 1 - sa, da, 1 - da}, fd[8] = {0, 1, s.c[k], 1 - s.c[k], sa, 1 - sa, da, 1 - da};
                c.c[k] = sat(s.c[k] * fs[src] + d.c[k] * fd[dst]);
            }
        }
        auto q = [](double v, int m) { return static_cast<uint32_t>(v * m + 0.5); };
        store(at, c32 ? q(c.c[3], 255) << 24 | q(c.c[0], 255) << 16 | q(c.c[1], 255) << 8 | q(c.c[2], 255) : q(c.c[0], 31) << 11 | q(c.c[1], 63) << 5 | q(c.c[2], 31), dest_cpp);
    }
};

} // namespace emu
