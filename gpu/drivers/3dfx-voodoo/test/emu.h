// Model of the 3dfx Voodoo Banshee, Voodoo3 and VSA-100 drawing engines for host tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// From the specifications: command FIFO 0 in video memory, packets 0 to 3, the 2D fill and copy, the triangle setup with
// 12.4 vertices, two texture units with their combine units and texel cache, the FBI colour path, fog table, alpha test,
// depth, stencil and blending, colour, aux, 2D and desktop surfaces in tiled space. It stands for the documented
// behaviour: interpolation and the level of detail are ideal.

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
#include "drivers/common/test/model.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace emu {

struct Card {
    enum Chip { kBanshee, kVoodoo3, kVsa100, kSst1, kCvg } chip = kBanshee;
    uint32_t tmus = 1;
    std::vector<uint8_t> vram;
    std::function<void(const std::string&)> error;

    uint32_t fifo[16] = {}; // command FIFO 0 registers from 0x80020
    uint32_t fifo_thresh = 0, misc0 = 0, misc1 = 0, serial = 0;
    DdcSlave ddc; // the monitor on vidSerialParallelPort
    bool fifo_on = false;
    uint32_t rdptr = 0;
    uint32_t r2d[32] = {};     // 2D registers from 0x000, by dword
    uint32_t r3d[3][256] = {}; // FBI, TMU0, TMU1
    bool toggled[2] = {};           // texBaseAddr changed since the last nopCMD: the next one flushes the texel cache
    std::map<uint32_t, uint8_t> cache[2]; // bytes in the texel cache of each TMU
    uint64_t triangles = 0, pixels = 0, fills = 0, blits = 0, fastfills = 0, bumps = 0, flushes = 0, tiled_px = 0;
    uint32_t vid_cfg = 0, vid_start = 0, vid_stride = 0; // vidProcCfg, vidDesktopStartAddr, vidDesktopOverlayStride

    virtual ~Card() = default;

    // combineMode of the VSA-100 as a Glide program may leave it: the extended combine on
    void reset() {
        for (auto& r : r3d) r[0x82] = 1u << 31;
    }
    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char t[200];
        snprintf(t, sizeof(t), f, a, b);
        error(t);
    }
    bool vsa() const { return chip == kVsa100; }

    // --- registers of BAR0 ---
    virtual uint32_t read(uint32_t off) {
        if (off == 0x000) return 0x3f; // idle, the FIFO free
        if (off == 0x010) return misc0;
        if (off == 0x014) return misc1;
        if (off == 0x05c) return vid_cfg;
        if (off == 0x0e4) return vid_start;
        if (off == 0x0e8) return vid_stride;
        if (off == 0x078) { // SCL and SDA in: the lines as the card and the monitor drive them
            const bool on = serial >> 18 & 1, scl = !on || serial >> 19 & 1, sda = (!on || serial >> 20 & 1) && ddc.line_sda();
            return (serial & ~(3u << 21)) | uint32_t{scl} << 21 | uint32_t{sda} << 22;
        }
        if (off >= 0x80020 && off < 0x80060) {
            const uint32_t r = (off - 0x80020) / 4;
            if (r == 3) return rdptr;
            if (r == 9) return 0; // depth
            return fifo[r];
        }
        return 0;
    }
    virtual void write(uint32_t off, uint32_t v) {
        if (off == 0x010) return (void)(misc0 = v);
        if (off == 0x014) return (void)(misc1 = v);
        if (off == 0x05c) return (void)(vid_cfg = v);
        if (off == 0x0e4) return (void)(vid_start = v);
        if (off == 0x0e8) return (void)(vid_stride = v);
        if (off == 0x078) {
            serial = v;
            const bool on = v >> 18 & 1;
            return ddc.update(!on || v >> 19 & 1, !on || v >> 20 & 1);
        }
        if (off == 0x80080) return (void)(fifo_thresh = v);
        if (off < 0x80020 || off >= 0x80060) return fail("register %x written directly", off);
        const uint32_t r = (off - 0x80020) / 4;
        if (r == 1) { // baseSize
            fifo_on = v & 0x100;
            if (fifo_on && !(v & 0x400)) fail("command FIFO with holes");
            if (fifo_on && rdptr != fifo[0] << 12 && (rdptr < fifo[0] << 12 || rdptr >= fifo_end())) fail("read pointer %x outside of the FIFO", rdptr);
        } else if (r == 3) {
            rdptr = v;
        } else if (r == 2 && v) {
            if (!fifo_on) return fail("bump without a FIFO");
            if (v > 0xffff) fail("bump of %u", v);
            ++bumps, run(v);
            return;
        }
        fifo[r] = v;
    }
    uint32_t fifo_end() const { return (fifo[0] << 12) + (((fifo[1] & 0xff) + 1) << 12); }

    // --- memory ---
    bool inside(uint64_t at, uint32_t n) const { return at + n <= vram.size(); }
    uint32_t load(uint64_t at, uint32_t n) {
        if (!inside(at, n)) return fail("read of %x outside of the memory", static_cast<uint32_t>(at)), 0;
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v |= uint32_t{vram[at + i]} << 8 * i;
        return v;
    }
    void store(uint64_t at, uint32_t v, uint32_t n) {
        if (!inside(at, n)) return fail("write to %x outside of the memory", static_cast<uint32_t>(at));
        for (uint32_t i = 0; i < n; ++i) vram[at + i] = static_cast<uint8_t>(v >> 8 * i);
    }

    // --- tiled space (spec 17.3): rectilinear memory of 128 byte x 32 line tiles, each one 4 KiB page. The page of
    // byte X of line Y is X / 128 + basepage + (Y / 32) * tilestride, inside it the line and the byte concatenate. ---
    uint64_t tiled(const char* what, uint32_t base, uint32_t stride, uint64_t x, uint32_t y) {
        char t[160];
        if (base & 0xfff) snprintf(t, sizeof(t), "%s in tiles at %x: not on a page", what, base), error(t);
        if (x >= uint64_t{stride} * 128) snprintf(t, sizeof(t), "%s: byte %u of a line beyond %u tiles", what, static_cast<uint32_t>(x), stride), error(t);
        ++tiled_px;
        return (uint64_t{base >> 12} + x / 128 + uint64_t{y / 32} * stride) << 12 | (y % 32) << 7 | x % 128;
    }
    // colBufferAddr / Stride (0x7b, 0x7c), auxBufferAddr / Stride (0x7d, 0x7e): [15] tiled, then [6:0] in tiles
    void buffer_check(uint32_t reg, const char* what) {
        const uint32_t a = F(reg), st = F(reg + 1), tiles = st & 0x8000;
        char t[160];
        if ((a & 15) || (!tiles && (st & 15)) || (tiles && (st & 0x7f80)) || (st & 0xffff4000))
            snprintf(t, sizeof(t), "%s %x stride %x", what, a, st), error(t);
    }
    uint64_t buffer_at(uint32_t reg, uint32_t x, uint32_t y, uint32_t cpp, const char* what) {
        const uint32_t base = F(reg) & 0x3fffff0, st = F(reg + 1);
        if (st & 0x8000) return tiled(what, base, st & 0x7f, uint64_t{x} * cpp, y);
        return base + uint64_t{y} * (st & 0x3fff) + uint64_t{x} * cpp;
    }
    // 2D srcBaseAddr / dstBaseAddr [31] tiled, then the stride of srcFormat / dstFormat [6:0] in tiles
    uint64_t at2d(uint32_t base, uint32_t fmt, uint32_t x, uint32_t y, uint32_t cpp, const char* what) {
        if (base >> 31) {
            if ((base & 0x7f000000) || (fmt & 0x3f80)) fail("2D surface in tiles at %x format %x", base, fmt);
            return tiled(what, base & 0xffffff, fmt & 0x7f, uint64_t{x} * cpp, y);
        }
        return base + uint64_t{y} * (fmt & 0x3fff) + uint64_t{x} * cpp;
    }
    // The pixel of the desktop the display shows: vidProcCfg [24] desktop in tiles, stride [14:0] in bytes or tiles
    uint32_t shown(uint32_t x, uint32_t y, uint32_t cpp) {
        const uint32_t st = vid_stride & 0x7fff;
        return load(vid_cfg >> 24 & 1 ? tiled("desktop", vid_start, st, uint64_t{x} * cpp, y) : vid_start + uint64_t{y} * st + uint64_t{x} * cpp, cpp);
    }

    // --- command FIFO: packets of whole batches ---
    void run(uint32_t n) {
        std::vector<uint32_t> words;
        while (n) {
            if (rdptr < fifo[0] << 12 || rdptr + 4 > fifo_end()) return fail("read pointer %x outside of the FIFO", rdptr);
            const uint32_t w = load(rdptr, 4);
            rdptr += 4, --n;
            if (words.empty() && (w & 7) == 0) { // packet 0
                if ((w >> 3 & 7) == 3) rdptr = (w >> 6) << 2;
                else if ((w >> 3 & 7) != 0) fail("packet 0 function %u", w >> 3 & 7);
                continue;
            }
            words.push_back(w);
            if (words.size() == need(words)) execute(words), words.clear();
        }
        if (!words.empty()) fail("a packet of %u words ends with the bump", static_cast<uint32_t>(words.size()));
    }
    uint32_t vertex_words(uint32_t pmask) const {
        return 2 + ((pmask & 3) ? 1 : 0) + (pmask >> 2 & 1) + (pmask >> 3 & 1) + (pmask >> 4 & 1) + 2 * (pmask >> 5 & 1) + (pmask >> 6 & 1) + 2 * (pmask >> 7 & 1);
    }
    size_t need(const std::vector<uint32_t>& w) const {
        const uint32_t h = w[0];
        switch (h & 7) {
        case 1: return 1 + (h >> 16);
        case 2: return 1 + static_cast<size_t>(__builtin_popcount(h >> 3));
        case 3: return 1 + (h >> 6 & 15) * vertex_words(h >> 10 & 0xfff);
        default: return 1;
        }
    }
    void execute(const std::vector<uint32_t>& w) {
        const uint32_t h = w[0];
        switch (h & 7) {
        case 1: {
            const uint32_t reg = h >> 3 & 0xff, chip = h >> 11 & 15, n = h >> 16, inc = h >> 15 & 1;
            if (n > 1 && !inc) fail("packet 1 without increment");
            for (uint32_t i = 0; i < n; ++i) reg3d(chip, reg + i, w[1 + i]);
            break;
        }
        case 2: {
            size_t k = 1;
            for (uint32_t b = 0; b < 29; ++b)
                if (h >> (3 + b) & 1) reg2d(2 + b, w[k++]);
            break;
        }
        case 3: draw(w); break;
        default: fail("packet type %u", h & 7);
        }
    }

    // --- 3D registers ---
    uint32_t& F(uint32_t r) { return r3d[0][r]; }
    void reg3d(uint32_t chip, uint32_t r, uint32_t v) {
        if (chip & 8 || (chip & 4 && tmus < 2)) fail("register %x of chip %u", r, chip);
        if (!chip) chip = 7;
        if (r == 0x48) { // nopCMD: flushes the texel cache of a TMU whose base was toggled
            for (uint32_t t = 0; t < 2; ++t)
                if (toggled[t]) cache[t].clear(), toggled[t] = false, ++flushes;
            return;
        }
        if (r == 0x49) return fastfill();
        if (r == 0x4a) return fail("swapbufferCMD");
        if ((r == 0x78 || r == 0x79 || r == 0x7a || r == 0x80 || r == 0x81 || r == 0x82) && !vsa()) fail("register %x of the VSA-100", r);
        if (chip & 1) F(r) = v;
        for (uint32_t t = 0; t < 2; ++t)
            if (chip & 2u << t) {
                if (r == 0xc3 && r3d[1 + t][r] != v) toggled[t] = true;
                r3d[1 + t][r] = v;
            }
    }

    // --- 2D engine: fills and screen to screen copies, through packet 2 (register 2 + k for mask bit k) ---
    void reg2d(uint32_t r, uint32_t v) {
        r2d[r] = v;
        if (r == 0x1c && (v & 0x100)) command2d(v);
    }
    static uint32_t cpp_of(uint32_t fmt) {
        switch (fmt >> 16 & 15) {
        case 1: return 1;
        case 3: return 2;
        case 4: return 3;
        case 5: return 4;
        default: return 0;
        }
    }
    void command2d(uint32_t cmd) {
        const uint32_t op = cmd & 15;
        if (op == 0) return;
        if ((cmd >> 24) != 0xcc) fail("ROP %x", cmd >> 24);
        const uint32_t dfmt = r2d[5], dbase = r2d[4], cpp = cpp_of(dfmt);
        if (!cpp || (!(dbase >> 31) && (dbase & 15))) return fail("destination %x format %x", dbase, dfmt);
        const uint32_t w = r2d[0x1a] & 0x1fff, h = r2d[0x1a] >> 16 & 0x1fff, dx = r2d[0x1b] & 0x1fff, dy = r2d[0x1b] >> 16 & 0x1fff;
        const uint32_t cx0 = r2d[2] & 0xfff, cy0 = r2d[2] >> 16 & 0xfff, cx1 = r2d[3] & 0xfff, cy1 = r2d[3] >> 16 & 0xfff;
        auto clipped = [&](uint32_t x, uint32_t y) { return x < cx0 || x >= cx1 || y < cy0 || y >= cy1; };
        if (op == 5) {
            ++fills;
            for (uint32_t y = dy; y < dy + h; ++y)
                for (uint32_t x = dx; x < dx + w; ++x)
                    if (!clipped(x, y)) store(at2d(dbase, dfmt, x, y, cpp, "2D destination"), r2d[0x19], cpp);
            return;
        }
        if (op != 1) return fail("2D command %u", op);
        ++blits;
        const uint32_t sfmt = r2d[0x15], sbase = r2d[13];
        if (cpp_of(sfmt) != cpp || (!(sbase >> 31) && (sbase & 15))) return fail("source %x format %x", sbase, sfmt);
        const bool xrl = cmd & 1u << 14, ybt = cmd & 1u << 15;
        const uint32_t s0x = r2d[0x17] & 0x1fff, s0y = r2d[0x17] >> 16 & 0x1fff; // srcXY
        // pixel by pixel in the order of the directions: a wrong one shows on overlapping copies
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const uint32_t ox = xrl ? -i : i, oy = ybt ? -j : j;
                const uint32_t x = dx + ox, y = dy + oy, a = s0x + ox, b = s0y + oy;
                if (x > 0x1fff || y > 0x1fff || a > 0x1fff || b > 0x1fff) return fail("copy beyond the coordinates");
                if (!clipped(x, y)) store(at2d(dbase, dfmt, x, y, cpp, "2D destination"), load(at2d(sbase, sfmt, a, b, cpp, "2D source"), cpp), cpp);
            }
    }

    // --- 3D: fastfillCMD ---
    virtual uint32_t color_cpp() const { return vsa() && (r3d[0][0x78] & 3) == 2 ? 4 : 2; }
    virtual void target_check() {
        buffer_check(0x7b, "colour buffer");
        if (vsa() && (F(0x78) & ~(3u | 0x1e0000u))) fail("renderMode %x", F(0x78));
        if (vsa() && (F(0x80) || F(0x81))) fail("secondary clip rectangle %x %x", F(0x80), F(0x81));
    }
    virtual void combine_check() {
        if (!vsa()) return;
        for (uint32_t c = 0; c <= tmus; ++c)
            if (r3d[c][0x82]) fail("combineMode %x of chip %u", r3d[c][0x82], c);
    }
    virtual uint32_t channel_masks() const { return vsa() ? r3d[0][0x78] >> 17 & 15 : 15; }
    void fastfill() {
        ++fastfills, target_check();
        const uint32_t fbz = F(0x44);
        if (fbz & (1u << 10)) fail("fastfill of the aux buffer: broken with SDRAM");
        if (!(fbz & 1u << 9)) return;
        const uint32_t cpp = color_cpp(), c = F(0x52);
        const uint32_t v = cpp == 4 ? c : (c >> 19 & 31) << 11 | (c >> 10 & 63) << 5 | (c >> 3 & 31);
        const uint32_t x0 = F(0x46) >> 16 & 0xfff, x1 = F(0x46) & 0xfff, y0 = F(0x47) >> 16 & 0xfff, y1 = F(0x47) & 0xfff;
        for (uint32_t y = y0; y < y1; ++y)
            for (uint32_t x = x0; x < x1; ++x) put_color(x, y, v, cpp);
    }
    void put_color(uint32_t x, uint32_t y, uint32_t v, uint32_t cpp) {
        // the channel write enables of renderMode, assumed to work at 16 bpp too (Glide sets them alike)
        const uint32_t m = channel_masks();
        const uint32_t keep = cpp == 4 ? (m & 1 ? 0 : 0xff0000u) | (m & 2 ? 0 : 0xff00u) | (m & 4 ? 0 : 0xffu) | (m & 8 ? 0 : 0xff000000u)
                                       : (m & 1 ? 0 : 0xf800u) | (m & 2 ? 0 : 0x07e0u) | (m & 4 ? 0 : 0x001fu);
        color_set(x, y, keep ? (v & ~keep) | (color_get(x, y, cpp) & keep) : v, cpp);
    }
    // The buffers the pixel pipeline draws to: colBufferAddr and auxBufferAddr here, the fixed buffers on SST-1 and CVG
    virtual uint32_t color_get(uint32_t x, uint32_t y, uint32_t cpp) { return load(buffer_at(0x7b, x, y, cpp, "colour buffer"), cpp); }
    virtual void color_set(uint32_t x, uint32_t y, uint32_t v, uint32_t cpp) { store(buffer_at(0x7b, x, y, cpp, "colour buffer"), v, cpp); }
    virtual uint32_t aux_get(uint32_t x, uint32_t y, uint32_t cpp) {
        buffer_check(0x7d, "aux buffer");
        return load(buffer_at(0x7d, x, y, cpp, "aux buffer"), cpp);
    }
    virtual void aux_set(uint32_t x, uint32_t y, uint32_t v, uint32_t cpp) { store(buffer_at(0x7d, x, y, cpp, "aux buffer"), v, cpp); }
    // fbzMode bits the driver never sets on this chip
    // the drivers of the chip always iterate s/w, t/w and clamp w (Glide on Voodoo Graphics draws without them too)
    virtual bool persp_only() const { return true; }
    virtual uint32_t fbz_rejected() const {
        return 1u << 3 | 1u << 8 | 1u << 11 | 3u << 14 | 1u << 16 | 1u << 17 | 1u << 18 | 1u << 19 | 1u << 20 | 0xffe00000u | 1u << 1 | 1u << 13;
    }
    // The colour as the buffer stores it: truncated without dither
    virtual uint32_t to_buffer(int x, int y, const Color& c, uint32_t cpp) {
        (void)x, (void)y;
        auto q = [](double v, int m) { return static_cast<uint32_t>(std::floor(v * 255 + 0.5)) >> (8 - m); };
        return cpp == 4 ? q(c.c[3], 8) << 24 | q(c.c[0], 8) << 16 | q(c.c[1], 8) << 8 | q(c.c[2], 8) : q(c.c[0], 5) << 11 | q(c.c[1], 6) << 5 | q(c.c[2], 5);
    }

    // --- triangles ---
    struct Vtx {
        double x, y, a, r, g, b, z, wb, w0, s0, t0, w1, s1, t1;
    };
    void draw(const std::vector<uint32_t>& w) {
        const uint32_t h = w[0], n = h >> 6 & 15, pmask = h >> 10 & 0xfff, cmd = h >> 3 & 7;
        if (cmd != 0 || n % 3 || !(h & 1u << 28) || (h >> 22 & 63) != 8) return fail("packet 3 %x", h);
        if (pmask & ~0xffu) fail("parameters %x", pmask);
        auto f32 = [](uint32_t u) {
            float f;
            memcpy(&f, &u, 4);
            return static_cast<double>(f);
        };
        std::vector<Vtx> v(n);
        size_t k = 1;
        for (uint32_t i = 0; i < n; ++i) {
            Vtx& o = v[i];
            o = {};
            o.x = f32(w[k++]), o.y = f32(w[k++]);
            if (pmask & 3) {
                const uint32_t c = w[k++];
                o.a = (c >> 24) / 255.0, o.r = (c >> 16 & 255) / 255.0, o.g = (c >> 8 & 255) / 255.0, o.b = (c & 255) / 255.0;
            }
            if (pmask & 4) o.z = f32(w[k++]);
            if (pmask & 8) o.wb = f32(w[k++]);
            o.w0 = pmask & 16 ? f32(w[k++]) : o.wb;
            if (pmask & 32) o.s0 = f32(w[k++]), o.t0 = f32(w[k++]);
            o.w1 = pmask & 64 ? f32(w[k++]) : o.w0;
            if (pmask & 128) o.s1 = f32(w[k++]), o.t1 = f32(w[k++]);
            else o.s1 = o.s0, o.t1 = o.t0;
            for (double* c : {&o.x, &o.y}) {
                if (!(*c >= -2048 && *c < 2048)) return fail("vertex outside of 12.4: %d", static_cast<uint32_t>(static_cast<int32_t>(*c)));
                *c = std::floor(*c * 16 + 0.5) / 16;
            }
        }
        for (uint32_t i = 0; i < n; i += 3) triangle(&v[i], pmask);
    }
    void triangle(const Vtx* v, uint32_t pmask) {
        ++triangles, target_check(), combine_check();
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double area = edge(v[0], v[1], v[2].x, v[2].y);
        if (area == 0 || area != area) return fail("degenerate triangle: the setup unit locks up");
        const uint32_t x0c = F(0x46) >> 16 & 0xfff, x1c = F(0x46) & 0xfff, y0c = F(0x47) >> 16 & 0xfff, y1c = F(0x47) & 0xfff;
        if (!(F(0x44) & 1)) fail("triangle without the clip rectangle");
        const int x0 = std::max(static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))), static_cast<int>(x0c));
        const int y0 = std::max(static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))), static_cast<int>(y0c));
        const int x1 = std::min(static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))), static_cast<int>(x1c) - 1);
        const int y1 = std::min(static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))), static_cast<int>(y1c) - 1);
        auto weights = [&](double x, double y, double* wt) {
            for (int i = 0; i < 3; ++i) wt[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / area;
        };
        auto lerp = [&](const double* wt, double Vtx::*m) { return wt[0] * (v[0].*m) + wt[1] * (v[1].*m) + wt[2] * (v[2].*m); };
        // s and t of a TMU over its w at a point
        auto coord = [&](double x, double y, uint32_t t, double* o) {
            double wt[3];
            weights(x, y, wt);
            const double ww = lerp(wt, t ? &Vtx::w1 : &Vtx::w0);
            o[0] = lerp(wt, t ? &Vtx::s1 : &Vtx::s0) / ww, o[1] = lerp(wt, t ? &Vtx::t1 : &Vtx::t0) / ww;
        };
        const bool textured = F(0x41) & 1u << 27;
        if (textured && !(pmask & 32)) fail("texture without coordinates");
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                double wt[3];
                weights(x + 0.5, y + 0.5, wt);
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                    const double ex = (b.x - a.x) * (area > 0 ? 1 : -1), ey = (b.y - a.y) * (area > 0 ? 1 : -1);
                    in = wt[i] > 0 || (wt[i] == 0 && (ey < 0 || (ey == 0 && ex > 0))); // left and top edges
                }
                if (!in) continue;
                Color iter{{sat(lerp(wt, &Vtx::r)), sat(lerp(wt, &Vtx::g)), sat(lerp(wt, &Vtx::b)), sat(lerp(wt, &Vtx::a))}};
                Color tex{};
                if (textured) {
                    Color up{};
                    for (int t = static_cast<int>(tmus) - 1; t >= 0; --t) {
                        double at[3], q[2][2], p[2][2];
                        coord(x + 0.5, y + 0.5, static_cast<uint32_t>(t), at);
                        // one level of detail for 2x2 pixels, from their first row and column, as the software pipe has it
                        const int qx = x & ~1, qy = y & ~1;
                        coord(qx + 0.5, qy + 0.5, static_cast<uint32_t>(t), q[0]), coord(qx + 1.5, qy + 0.5, static_cast<uint32_t>(t), q[1]);
                        coord(qx + 0.5, qy + 0.5, static_cast<uint32_t>(t), p[0]), coord(qx + 0.5, qy + 1.5, static_cast<uint32_t>(t), p[1]);
                        const double rho = std::max(std::hypot(q[1][0] - q[0][0], q[1][1] - q[0][1]), std::hypot(p[1][0] - p[0][0], p[1][1] - p[0][1]));
                        up = tmu(static_cast<uint32_t>(t), at, rho, up);
                    }
                    tex = up;
                }
                shade(x, y, wt, lerp(wt, &Vtx::z), lerp(wt, &Vtx::wb), iter, tex);
            }
    }

    // --- texture units ---
    Color texel(uint32_t t, uint32_t level, int x, int y) {
        const uint32_t* R = r3d[1 + t];
        const uint32_t mode = R[0xc0], lod = R[0xc1], fmt = mode >> 8 & 15, aspect = lod >> 21 & 3, wide = lod >> 20 & 1, big = lod >> 30 & 1;
        const uint32_t top = big ? 11 : 8, l = top - level; // log2 of the larger side of the level
        const uint32_t lw = wide ? l : (l > aspect ? l - aspect : 0), lh = wide ? (l > aspect ? l - aspect : 0) : l, w = 1u << lw, h = 1u << lh;
        auto wrap = [&](int c, uint32_t n, bool clamp, bool mirror) {
            if (clamp) return std::clamp(c, 0, static_cast<int>(n) - 1);
            if (mirror) {
                c &= static_cast<int>(2 * n - 1);
                return c < static_cast<int>(n) ? c : static_cast<int>(2 * n) - 1 - c;
            }
            return c & static_cast<int>(n - 1);
        };
        x = wrap(x, w, mode >> 6 & 1, lod >> 28 & 1), y = wrap(y, h, mode >> 7 & 1, lod >> 29 & 1);
        // levels from the 256x256 one at texBaseAddr: smaller ones after it, larger ones (tBig) before it
        auto texels = [&](uint32_t i) { return (uint64_t{1} << i) << (i > aspect ? i - aspect : 0); };
        const uint32_t cpp = fmt == 15 ? 4 : fmt >= 8 ? 2 : 1;
        int64_t off = 0;
        if (l <= 8) for (uint32_t i = l + 1; i <= 8; ++i) off += static_cast<int64_t>(texels(i));
        else for (uint32_t i = 9; i <= l; ++i) off -= static_cast<int64_t>(texels(i));
        if (fmt == 15 && !vsa()) fail("ARGB8888 textures on this chip");
        if (big && !vsa()) fail("tBig on this chip");
        const uint32_t px = texel_raw(t, l, off, static_cast<uint32_t>(x), static_cast<uint32_t>(y), w, cpp);
        auto f = [px](int shift, int bits) { return (px >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        switch (fmt) {
        case 0: return {{f(5, 3), f(2, 3), f(0, 2), 1}};
        case 2: return {{1, 1, 1, f(0, 8)}};
        case 10: return {{f(11, 5), f(5, 6), f(0, 5), 1}};
        case 11: return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        case 12: return {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        case 3: return {{f(0, 8), f(0, 8), f(0, 8), 1}};
        case 4: return {{f(0, 4), f(0, 4), f(0, 4), f(4, 4)}};
        case 13: return {{f(0, 8), f(0, 8), f(0, 8), f(8, 8)}};
        case 15: return unpack(px);
        default: return fail("texture format %u", fmt), Color{};
        }
    }
    // The texel of a level whose side is 2^l and which starts off texels after the 256x256 one
    virtual uint32_t texel_raw(uint32_t t, uint32_t l, int64_t off, uint32_t x, uint32_t y, uint32_t w, uint32_t cpp) {
        (void)l;
        const uint32_t* R = r3d[1 + t];
        if (R[0xc3] & 1) fail("texture in tiles: the spec leaves the packing of its levels open");
        const uint64_t base = (R[0xc3] & 0xfffff0) | (vsa() && (R[0xc3] & 2) ? 0x1000000u : 0u);
        const int64_t at = static_cast<int64_t>(base) + (off + int64_t{y} * w + x) * cpp;
        if (at < 0 || !inside(static_cast<uint64_t>(at), cpp)) return fail("texel at %x outside of the memory", static_cast<uint32_t>(at)), 0;
        uint32_t px = 0;
        for (uint32_t i = 0; i < cpp; ++i) { // through the texel cache: what it holds stays until a flush
            const uint32_t a = static_cast<uint32_t>(at) + i;
            auto it = cache[t].find(a);
            if (it == cache[t].end()) it = cache[t].emplace(a, vram[a]).first;
            else if (it->second != vram[a]) fail("texel cache of TMU %u holds old data at %x", t, a), it->second = vram[a]; // once
            px |= uint32_t{it->second} << 8 * i;
        }
        return px;
    }
    // A level sampled at (s, v) in texels of the largest level, the narrow side in its own texels
    Color filtered(uint32_t t, uint32_t level, double s, double v, bool lin) {
        const double scale = std::ldexp(1.0, -static_cast<int>(level)), x = s * scale, y = v * scale;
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
    // The combine unit of a TMU: its texel and the output of the one upstream
    Color tmu_combine(uint32_t t, const Color& local, const Color& other) {
        const uint32_t mode = r3d[1 + t][0xc0], tc = mode >> 12 & 511, tca = mode >> 21 & 511;
        Color o;
        for (int k = 0; k < 4; ++k) o.c[k] = unit(k == 3 ? tca : tc, k, local, other, local, false);
        return o;
    }
    // The colour combine of the FBI: other is the iterated colour, the TMUs or color1, local the iterated colour or color0
    Color color_path(const Color& iter, const Color& tex) {
        const uint32_t cp = F(0x41);
        const Color c0 = unpack(F(0x51)), c1 = unpack(F(0x52));
        Color other, local, c;
        const uint32_t rs = cp & 3, as = cp >> 2 & 3, al = cp >> 5 & 3;
        if (rs == 3 || as == 3 || al > 1) fail("colour selects %x", cp);
        for (int k = 0; k < 3; ++k) other.c[k] = rs == 0 ? iter.c[k] : rs == 1 ? tex.c[k] : c1.c[k], local.c[k] = cp & 16 ? c0.c[k] : iter.c[k];
        other.c[3] = as == 0 ? iter.c[3] : as == 1 ? tex.c[3] : c1.c[3];
        local.c[3] = al ? c0.c[3] : iter.c[3];
        for (int k = 0; k < 4; ++k) c.c[k] = unit(k == 3 ? cp >> 17 & 511 : cp >> 8 & 511, k, local, other, tex, true);
        return c;
    }
    // One TMU: the texel from (s, t) / w in units of the 256x256 map, its combine unit with the output of the one upstream
    Color tmu(uint32_t t, const double* c, double rho, const Color& other) {
        const uint32_t* R = r3d[1 + t];
        const uint32_t mode = R[0xc0], lod = R[0xc1];
        if (persp_only() && (!(mode & 1) || !(mode & 8))) fail("textureMode %x without perspective", mode);
        if (mode & (1u << 30 | 1u << 4 | 1u << 5)) fail("textureMode %x", mode);
        if (lod & (1u << 18 | 1u << 19 | 1u << 23 | 1u << 24 | 3u << 25)) fail("tLOD %x", lod);
        if (R[0xc2]) fail("tDetail %x", R[0xc2]);
        const double lodmin = (lod & 63) / 4.0, lodmax = std::min((lod >> 6 & 63) / 4.0, lod >> 30 & 1 ? 11.0 : 8.0);
        const double bias = static_cast<int8_t>(static_cast<uint8_t>((lod >> 12 & 63) << 2)) / 16.0;
        const double raw = std::log2(std::max(rho, 1e-9)) + bias, l = std::clamp(raw, lodmin, lodmax);
        const bool mag = raw <= lodmin; // clamped to lodmin: the filter for magnification (spec 8.68)
        return tmu_combine(t, filtered(t, static_cast<uint32_t>(std::floor(l)), c[0], c[1], mag ? mode >> 2 & 1 : mode >> 1 & 1), other);
    }
    // A combine unit: ((other or 0) - (local or 0)) * factor + (local, local alpha or 0), clamped, maybe inverted
    double unit(uint32_t cu, int k, const Color& local, const Color& other, const Color& tex, bool fbi) {
        const double l = local.c[k], ot = cu & 1 ? 0 : other.c[k];
        double f;
        switch (cu >> 2 & 7) {
        case 0: f = 0; break;
        case 1: f = l; break;
        case 2: f = other.c[3]; break;
        case 3: f = local.c[3]; break;
        case 4: f = fbi ? tex.c[3] : (fail("detail factor"), 0.0); break;
        case 5: f = fbi && k < 3 ? tex.c[k] : fbi ? tex.c[3] : (fail("LOD fraction factor"), 0.0); break;
        default: f = 0, fail("combine factor %u", cu >> 2 & 7);
        }
        if (!(cu & 32)) f = 1 - f;
        double r = (ot - (cu & 2 ? l : 0)) * f;
        if (cu & 64) r += k == 3 ? local.c[3] : l;
        else if (cu & 128) r += local.c[3];
        r = sat(r);
        return cu & 256 ? 1 - r : r;
    }

    // --- the pixel pipeline of the FBI ---
    static bool compare(uint32_t f, double a, double b) {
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
    double fog_alpha(double oow) { // the table entry of the iterated 1/w and the fraction towards the next one
        if (!(oow > 0)) return F(0x58 + 31) >> 24 & 255;
        const int e = std::max(0, static_cast<int>(std::floor(-std::log2(std::min(oow, 1.0)))));
        const double r = std::min(oow, 1.0) * std::ldexp(1.0, e), q = (1 - r) * 8;
        const int kq = std::min(static_cast<int>(std::floor(q)), 3), i = e * 4 + kq;
        if (i >= 63) return F(0x58 + 31) >> 24 & 255;
        const uint32_t reg = F(0x58 + i / 2) >> (i & 1 ? 16 : 0);
        return (reg >> 8 & 255) + (reg & 255) / 4.0 * (q - kq);
    }
    double blend(uint32_t code, bool src, int k, const Color& s, const Color& d) {
        switch (code) {
        case 0: return 0;
        case 1: return s.c[3];
        case 2: return src ? d.c[k] : s.c[k];
        case 3: return d.c[3];
        case 4: return 1;
        case 5: return 1 - s.c[3];
        case 6: return src ? 1 - d.c[k] : 1 - s.c[k];
        case 7: return 1 - d.c[3];
        case 8: return vsa() ? (src ? s.c[k] : d.c[k]) : (fail("blend factor 8"), 0.0);
        case 9: return vsa() ? (src ? 1 - s.c[k] : 1 - d.c[k]) : (fail("blend factor 9"), 0.0);
        case 15: return src ? (k == 3 ? 1 : std::min(s.c[3], 1 - d.c[3])) : (fail("destination factor 15"), 0.0);
        default: return fail("blend factor %u", code), 0.0;
        }
    }
    void shade(int x, int y, const double* wt, double z, double wb, const Color& iter, const Color& tex) {
        (void)wt;
        const uint32_t cp = F(0x41), fbz = F(0x44), am = F(0x43), fm = F(0x42);
        if (fbz & fbz_rejected()) fail("fbzMode %x", fbz);
        if (cp & (1u << 7 | 1u << 26 | 3u << 28)) fail("fbzColorPath %x", cp);
        if (fbz & 4) {
            if (!(fbz & 1u << 12)) fail("stipple rotate mode");
            if (!(F(0x50) >> ((y & 3) * 8 + 7 - (x & 7)) & 1)) return;
        }
        Color c = color_path(iter, tex);
        for (double& v : c.c) v = std::floor(v * 255 + 0.5) / 255; // 8 bits a channel after the colour path

        if (fm & 1) {
            if (fm & 0x3e) fail("fogMode %x", fm);
            const double a = fog_alpha(wb) / 255.0;
            const Color fc = unpack(F(0x4b));
            for (int k = 0; k < 3; ++k) c.c[k] += (fc.c[k] - c.c[k]) * a;
        } else if (fm & 0xff) {
            fail("fogMode %x without fog", fm);
        }
        if ((fm & 0xf00) && !vsa()) fail("blend equation on this chip");
        if (am & 1 && !compare(am >> 1, std::floor(c.c[3] * 255 + 0.5), am >> 24)) return;
        if (am & 0xe0) fail("alphaMode %x", am);

        const uint32_t cpp = color_cpp();
        const bool depth = fbz & 16, z24 = cpp == 4, stencil = vsa() && (F(0x79) & 1u << 24);
        if (depth || stencil) {
            if (stencil && (!z24 || !depth)) fail("stencil without the aux buffer");
            const uint32_t old = aux_get(static_cast<uint32_t>(x), static_cast<uint32_t>(y), cpp), max = z24 ? 0xffffff : 0xffff, oz = old & max, os = z24 ? old >> 24 : 0;
            const double zc = std::clamp(z, 0.0, static_cast<double>(max));
            const auto nz = static_cast<uint32_t>(zc);
            const uint32_t sm = F(0x79), so = F(0x7a), ref = sm & 255, mask = sm >> 8 & 255, wm = sm >> 16 & 255;
            const bool sp = !stencil || compare(sm >> 25, ref & mask, os & mask), zp = compare(fbz >> 5, nz, oz);
            uint32_t s = os;
            if (stencil) s = stencil_op(!sp ? so : !zp ? so >> 4 : so >> 8, os, ref), s = (s & wm) | (os & ~wm);
            else if (z24) s = (ref & wm) | (os & ~wm); // off, the stencil unit replaces under the write mask (Glide h3defs.h)
            const uint32_t nv = sp && zp && (fbz & 1u << 10) ? nz : oz;
            if (nv != oz || s != os) aux_set(static_cast<uint32_t>(x), static_cast<uint32_t>(y), z24 ? nv | s << 24 : nv, cpp);
            if (!sp || !zp) return;
        }

        if (!(fbz & 1u << 9)) return;
        const uint32_t dv = color_get(static_cast<uint32_t>(x), static_cast<uint32_t>(y), cpp);
        const Color d = cpp == 4 ? unpack(dv) : Color{{(dv >> 11) / 31.0, (dv >> 5 & 63) / 63.0, (dv & 31) / 31.0, 1}};
        if (am & 16) {
            const Color s = c;
            for (int k = 0; k < 4; ++k) {
                const bool a = k == 3;
                const double sf = blend(am >> (a ? 16 : 8) & 15, true, k, s, d), df = blend(am >> (a ? 20 : 12) & 15, false, k, s, d);
                const uint32_t eq = fm >> (a ? 10 : 8) & 3;
                const double p = s.c[k] * sf, q = d.c[k] * df;
                c.c[k] = sat(eq == 0 ? p + q : eq == 2 ? p - q : eq == 3 ? q - p : (fail("blend equation %u", eq), 0.0));
            }
        }
        ++pixels, put_color(static_cast<uint32_t>(x), static_cast<uint32_t>(y), to_buffer(x, y, c, cpp), cpp);
    }
};

} // namespace emu
