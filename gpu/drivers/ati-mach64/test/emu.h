// Model of the ATI Mach64 (3D Rage Pro family) for host tests, from the register definitions of Mesa, Linux atyfb and
// the mesa-remeber DRM: GUI-master bus mastering and its register stream, 2D fills, copies and colour expansion, the
// triangle setup engine with two textures, fog, blending, depth and the alpha test, the PLL, DAC and DDC lines.
// It stands for the documented behaviour, not for a real card: sample positions, level of detail and precision are
// ideal, and what the sources leave open is rejected.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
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
    // registers, block 1 at 0x000, block 0 at 0x400
    enum : uint32_t {
        kVertex1 = 0x240, kVertex2 = 0x260, kVertex3 = 0x280, kOneOverArea = 0x29c, kVertex3Sec = 0x2a0, kSetupCntl = 0x304,
        kVertex1Sec = 0x328, kVertex2Sec = 0x334, kBmGuiTable = 0x1b8, kMemBufCntl = 0x42c, kI2cCntl0 = 0x43c, kClockCntl = 0x490,
        kBusCntl = 0x4a0, kDacRegs = 0x4c0, kDstOffPitch = 0x500, kDstYX = 0x50c, kDstHeightWidth = 0x518, kDstCntl = 0x530,
        kZOffPitch = 0x548, kZCntl = 0x54c, kAlphaTst = 0x550, kSrcOffPitch = 0x580, kSrcYX = 0x58c, kSrcWidth1 = 0x590,
        kSrcCntl = 0x5b4, kTex0Off = 0x5c0, kScale3d = 0x5fc, kHostData0 = 0x600, kHostCntl = 0x640, kBmGuiTableCmd = 0x64c,
        kScLeftRight = 0x6a8, kScTopBottom = 0x6b4, kBkgdClr = 0x6c0, kFrgdClr = 0x6c4, kWriteMask = 0x6c8, kPixWidth = 0x6d0,
        kMix = 0x6d4, kSrc = 0x6d8, kClrCmpCntl = 0x708, kFifoStat = 0x710, kGuiStat = 0x738, kTexSizePitch = 0x770,
        kTexCntl = 0x774, kSecTexOff = 0x778,
    };

    std::vector<uint8_t> vram;
    uint8_t* dma = nullptr; // system memory at bus address dma_pa
    uint32_t dma_pa = 0, dma_bytes = 0;
    std::function<void(const std::string&)> error;
    bool trace = false;
    DdcSlave ddc;

    uint32_t reg[0x800 / 4] = {};
    uint8_t pll[32] = {};
    uint8_t dac[256][3] = {};
    uint32_t dac_index = 0, dac_comp = 0;
    bool stream = false;  // the writes come from bus mastering
    bool written = false; // the engine wrote memory after the last read-back cache invalidation
    uint64_t triangles = 0, pixels = 0, fills = 0, blits = 0, expands = 0, kicks = 0;

    // colour expansion from host data
    struct Expand {
        int x = 0, y = 0, w = 0, h = 0, col = 0, row = 0;
        bool triple = false;
    } ex;
    uint32_t ex_bits = 0; // bits the expansion still takes

    uint32_t R(uint32_t off) const { return reg[off / 4]; }
    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char t[200];
        snprintf(t, sizeof(t), f, a, b);
        error(t);
    }
    // whether the CPU sees what the engine wrote: the driver invalidated the read-back cache
    bool clean() const { return !written; }

    // --- registers ---
    uint32_t read(uint32_t off) {
        if (off >= 0x800 || (off & 3)) return fail("read of register %x", off), 0;
        if (off == kGuiStat || off == kFifoStat) return 0; // the model runs every command at once
        return R(off);
    }
    void write(uint32_t off, uint32_t v) {
        if (off >= 0x800 || (off & 3)) return fail("write of register %x", off);
        if (off == kDstHeightWidth && (R(kSrcCntl) & 0x100)) return reg[off / 4] = v, bus_master();
        poke(off, v);
    }
    uint8_t read8(uint32_t off) {
        if (off == kClockCntl + 2) return pll[R(kClockCntl) >> 10 & 0x1f];
        if (off == kI2cCntl0 + 1) return static_cast<uint8_t>((reg[off / 4] >> 8 & 0x40) | (ddc.line_sda() && (reg[off / 4] >> 8 & 0x80) ? 0x80 : 0));
        return static_cast<uint8_t>(R(off & ~3u) >> (off & 3) * 8);
    }
    void write8(uint32_t off, uint8_t v) {
        if (off >= 0x800) return fail("byte write of register %x", off);
        if (off == kClockCntl + 2) {
            if (!(R(kClockCntl) & 0x200)) return fail("PLL write without PLL_WR_EN");
            pll[R(kClockCntl) >> 10 & 0x1f] = v;
            return;
        }
        if (off == kDacRegs) dac_index = v, dac_comp = 0;
        if (off == kDacRegs + 1) {
            dac[dac_index][dac_comp] = v;
            if (++dac_comp == 3) dac_comp = 0, dac_index = (dac_index + 1) & 255;
            return;
        }
        uint32_t& r = reg[off / 4];
        const uint32_t s = (off & 3) * 8;
        r = (r & ~(0xffu << s)) | uint32_t{v} << s;
        if (off == kI2cCntl0 + 1) ddc.update(v & 0x40, v & 0x80);
    }

    void poke(uint32_t off, uint32_t v) {
        if (stream && (off == kBmGuiTableCmd || off == kSrcCntl || off == kBusCntl || off == kMemBufCntl || off == kClockCntl))
            return fail("register %x in the bus master stream", off);
        reg[off / 4] = v;
        if (off == kMemBufCntl && (v & 1u << 23)) written = false, reg[off / 4] &= ~(1u << 23);
        else if (off == kDstHeightWidth) operation(v);
        else if (off >= kHostData0 && off < kHostData0 + 64) host_data(v);
        else if (off == kOneOverArea) triangle();
    }

    // GUI-master: descriptors of the table at BM_GUI_TABLE_CMD move register streams, the end of list stops
    void bus_master() {
        const uint32_t cmd = R(kBmGuiTableCmd);
        if ((R(kSrcCntl) & 0xf00) != 0xf00) return fail("SRC_CNTL %x for bus mastering", R(kSrcCntl));
        if (cmd & 0xf) return fail("BM_GUI_TABLE_CMD %x", cmd);
        const uint32_t base = cmd & ~0x3fffu;
        uint32_t at = cmd;
        std::vector<uint8_t> s;
        for (uint32_t n = 0;; ++n) {
            const uint8_t* d = system(at, 16);
            if (!d || n == 1024) return fail("descriptor table at %x without an end", cmd);
            uint32_t w[4];
            for (int i = 0; i < 4; ++i) w[i] = le(d + 4 * i);
            const uint32_t bytes = w[2] & 0xfffff;
            if (w[0] != 0x7ff800 + 0x648) return fail("descriptor for %x", w[0]);
            if (!(w[2] & 1u << 30) || !bytes || bytes > 4096 || (bytes & 3)) return fail("descriptor command %x", w[2]);
            const uint8_t* p = system(w[1], bytes);
            if (!p) return;
            s.insert(s.end(), p, p + bytes);
            at = base | ((at + 16) & 0x3fff);
            if (w[2] & 1u << 31) break;
        }
        reg[kBmGuiTable / 4] = at;
        stream = true;
        for (size_t i = 0; i + 4 <= s.size();) {
            const uint32_t h = le(&s[i]), n = (h >> 16) + 1;
            if (h & 0xfe00) return stream = false, fail("stream header %x", h);
            uint32_t r = h & 0x100 ? (h & 0xff) << 2 : 0x400 + ((h & 0xff) << 2);
            i += 4;
            if (i + size_t{n} * 4 > s.size()) return stream = false, fail("packet of %u registers past the end of the stream", n);
            for (uint32_t k = 0; k < n; ++k, i += 4, r += 4) {
                if (r >= 0x800) return stream = false, fail("stream register %x", r);
                poke(r, le(&s[i]));
            }
        }
        stream = false;
        ++kicks;
    }
    static uint32_t le(const uint8_t* p) { return p[0] | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }
    const uint8_t* system(uint32_t pa, uint32_t n) {
        if (pa < dma_pa || uint64_t{pa} + n > uint64_t{dma_pa} + dma_bytes) return fail("bus master read at %x", pa), nullptr;
        return dma + (pa - dma_pa);
    }

    // --- memory ---
    uint32_t load(uint64_t at, uint32_t n) {
        if (at + n > vram.size()) return fail("read beyond the memory at %x", static_cast<uint32_t>(at)), 0;
        uint32_t v = 0;
        memcpy(&v, &vram[at], n);
        return v;
    }
    void store(uint64_t at, uint32_t v, uint32_t n) {
        if (at + n > vram.size()) return fail("write beyond the memory at %x", static_cast<uint32_t>(at));
        memcpy(&vram[at], &v, n);
        written = true;
    }
    static uint32_t cpp_of(uint32_t pix) { return pix == 2 || pix == 7 ? 1 : pix == 3 || pix == 4 || pix == 15 ? 2 : pix == 6 ? 4 : 0; }
    // DST_OFF_PITCH and friends: 8-byte units of the offset, the pitch in 8 pixels
    static uint64_t offset(uint32_t r) { return uint64_t{r & 0xfffff} * 8; }
    static uint32_t pitch(uint32_t r) { return (r >> 22) * 8; }
    bool scissored(int x, int y) const {
        const int l = static_cast<int>(R(kScLeftRight) & 0x1fff), r = static_cast<int>(R(kScLeftRight) >> 16 & 0x1fff);
        const int t = static_cast<int>(R(kScTopBottom) & 0x7fff), b = static_cast<int>(R(kScTopBottom) >> 16 & 0x7fff);
        return x < l || x > r || y < t || y > b;
    }
    // A pixel of the destination through the scissor, the write mask and the mix
    void put(int x, int y, uint32_t v, bool fore = true) {
        if (scissored(x, y)) return;
        const uint32_t pix = R(kPixWidth) & 15, n = cpp_of(pix), mix = fore ? R(kMix) >> 16 & 31 : R(kMix) & 31;
        const uint64_t at = offset(R(kDstOffPitch)) + (uint64_t{static_cast<uint32_t>(y)} * pitch(R(kDstOffPitch)) + static_cast<uint32_t>(x)) * n;
        const uint32_t d = load(at, n), m = R(kWriteMask);
        if (mix == 3) return;
        if (mix != 7) return fail("mix %u", mix);
        store(at, (v & m) | (d & ~m), n);
        ++pixels;
    }

    // --- 2D ---
    // colour of byte x of an operation at 24 bpp: the engine runs at 8 bpp and rotates the colour
    uint32_t lane(uint32_t c, int x) const {
        if (!(R(kDstCntl) & 0x80)) return c;
        return c >> (8 * (static_cast<uint32_t>(x) % 3)) & 255;
    }
    void check_rotation(int x, bool ltor) {
        if (!(R(kDstCntl) & 0x80)) return;
        if ((R(kPixWidth) & 15) != 2) return fail("24 bpp rotation at DP_PIX_WIDTH %x", R(kPixWidth));
        // atyfb rotation24bpp: the start byte, of a whole pixel, gives the rotation
        const uint32_t want = ((ltor ? static_cast<uint32_t>(x) : static_cast<uint32_t>(x) + 2) / 4) % 6;
        if ((R(kDstCntl) >> 8 & 7) != want || (ltor ? x : x - 2) % 3) fail("24 bpp rotation %u at byte %u", R(kDstCntl) >> 8 & 7, static_cast<uint32_t>(x));
    }
    void operation(uint32_t v) {
        const int w = static_cast<int>(v >> 16 & 0x1fff), h = static_cast<int>(v & 0x7fff);
        const uint32_t src = R(kSrc), frgd = src >> 8 & 7, mono = src >> 16 & 3, pix = R(kPixWidth) & 15;
        if (!w || !h) return fail("operation of %ux%u", w, h);
        if (R(kScale3d) || R(kZCntl) || R(kClrCmpCntl)) return fail("2D with SCALE_3D_CNTL %x, Z_CNTL %x", R(kScale3d), R(kZCntl));
        if (!cpp_of(pix) || pix == 15) return fail("destination DP_PIX_WIDTH %x", R(kPixWidth));
        if (offset(R(kDstOffPitch)) & 7 || !pitch(R(kDstOffPitch))) return fail("DST_OFF_PITCH %x", R(kDstOffPitch));
        const bool ltor = R(kDstCntl) & 1, ttob = R(kDstCntl) & 2;
        const int x = static_cast<int>(R(kDstYX) >> 16 & 0x1fff), y = static_cast<int>(R(kDstYX) & 0x7fff);
        const int x0 = ltor ? x : x - w + 1, y0 = ttob ? y : y - h + 1;
        if (x0 < 0 || y0 < 0) return fail("operation from %d, %d", static_cast<uint32_t>(x0), static_cast<uint32_t>(y0));
        check_rotation(x, ltor);
        if (mono == 2) { // expansion of host bits, MSB first, each row from a new byte
            if (frgd != 1 || (src & 7) != 0 || (R(kPixWidth) >> 16 & 15) || (R(kPixWidth) & 1u << 24)) return fail("colour expansion with DP_SRC %x, DP_PIX_WIDTH %x", src, R(kPixWidth));
            if (!(R(kHostCntl) & 1) || !ltor || !ttob) return fail("colour expansion with HOST_CNTL %x, DST_CNTL %x", R(kHostCntl), R(kDstCntl));
            ex = {x0, y0, w, h, 0, 0, (R(kPixWidth) & 0x2000) != 0};
            if (ex.triple && (w % 3 || !(R(kDstCntl) & 0x80))) return fail("tripled expansion of %u bytes", w);
            const uint32_t bits = static_cast<uint32_t>(ex.triple ? w / 3 : w);
            ex_bits = (bits + 7) / 8 * 8 * static_cast<uint32_t>(h);
            ++expands;
            return;
        }
        if (mono) return fail("DP_SRC %x", src);
        if (frgd == 1) {
            for (int j = 0; j < h; ++j)
                for (int i = 0; i < w; ++i) put(x0 + i, y0 + j, lane(R(kFrgdClr), x0 + i));
            ++fills;
        } else if (frgd == 3) {
            if (static_cast<int>(R(kSrcWidth1)) != w) return fail("SRC_WIDTH1 %u for %u", R(kSrcWidth1), static_cast<uint32_t>(w));
            const int sx = static_cast<int>(R(kSrcYX) >> 16 & 0x1fff), sy = static_cast<int>(R(kSrcYX) & 0x7fff);
            const int sx0 = ltor ? sx : sx - w + 1, sy0 = ttob ? sy : sy - h + 1;
            if (sx0 < 0 || sy0 < 0 || offset(R(kSrcOffPitch)) & 7 || !pitch(R(kSrcOffPitch))) return fail("copy from %d, %d", static_cast<uint32_t>(sx0), static_cast<uint32_t>(sy0));
            const uint32_t n = cpp_of(pix);
            for (int jj = 0; jj < h; ++jj)
                for (int ii = 0; ii < w; ++ii) { // in the order of the engine: overlapping copies see what it wrote
                    const int i = ltor ? ii : w - 1 - ii, j = ttob ? jj : h - 1 - jj;
                    const uint64_t at = offset(R(kSrcOffPitch)) + (uint64_t{static_cast<uint32_t>(sy0 + j)} * pitch(R(kSrcOffPitch)) + static_cast<uint32_t>(sx0 + i)) * n;
                    put(x0 + i, y0 + j, load(at, n));
                }
            ++blits;
        } else {
            fail("foreground source %u of a 2D operation", frgd);
        }
    }
    void host_data(uint32_t v) {
        for (uint32_t b = 0; b < 32 && ex_bits; ++b, --ex_bits) {
            const uint32_t byte = v >> (b / 8 * 8) & 255, bit = byte >> (7 - b % 8) & 1;
            const int cols = ex.triple ? ex.w / 3 : ex.w;
            if (ex.col < cols) {
                const uint32_t c = bit ? R(kFrgdClr) : R(kBkgdClr);
                for (int k = 0; k < (ex.triple ? 3 : 1); ++k) {
                    const int x = ex.x + (ex.triple ? ex.col * 3 + k : ex.col);
                    put(x, ex.y + ex.row, lane(c, x), bit);
                }
            }
            if (++ex.col == (cols + 7) / 8 * 8) ex.col = 0, ++ex.row;
        }
    }

    // --- triangles ---
    struct Tex {
        uint32_t fmt = 0, lw = 0, lh = 0, lmax = 0, off[11] = {};
        bool clamp_s = false, clamp_t = false;
    };
    static Color unpack_px(uint32_t fmt, uint32_t v) {
        auto f = [v](int shift, int bits) { return (v >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        switch (fmt) {
        case 3: return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        case 4: return {{f(11, 5), f(5, 6), f(0, 5), 1}};
        case 15: return {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        case 7: return {{f(5, 3), f(2, 3), f(0, 2), 1}};
        default: return unpack(v);
        }
    }
    static uint32_t pack_px(uint32_t fmt, const Color& c, bool round) {
        auto u = [&](double v, int m) { return static_cast<uint32_t>(std::floor(sat(v) * m + (round ? 0.5 : 0.0))); };
        switch (fmt) {
        case 3: return u(c.c[3], 1) << 15 | u(c.c[0], 31) << 10 | u(c.c[1], 31) << 5 | u(c.c[2], 31);
        case 4: return u(c.c[0], 31) << 11 | u(c.c[1], 63) << 5 | u(c.c[2], 31);
        default: return u(c.c[3], 255) << 24 | u(c.c[0], 255) << 16 | u(c.c[1], 255) << 8 | u(c.c[2], 255);
        }
    }
    Color texel(const Tex& t, uint32_t level, int x, int y) {
        const int w = std::max(1 << t.lw >> level, 1), h = std::max(1 << t.lh >> level, 1);
        x = t.clamp_s ? std::clamp(x, 0, w - 1) : x & (w - 1), y = t.clamp_t ? std::clamp(y, 0, h - 1) : y & (h - 1);
        const uint32_t n = cpp_of(t.fmt);
        return unpack_px(t.fmt, load(t.off[t.lmax - level] + (uint64_t{static_cast<uint32_t>(y)} * w + static_cast<uint32_t>(x)) * n, n));
    }
    Color filtered(const Tex& t, uint32_t level, double s, double v, bool lin) {
        const double x = s * std::max(1 << t.lw >> level, 1), y = v * std::max(1 << t.lh >> level, 1);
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
    // The primary texture: levels by the level of detail as SCALE_3D_CNTL selects them
    Color sample_primary(const Tex& t, double s, double v, double rho, bool composite) {
        const uint32_t sc = R(kScale3d), fcn = sc >> 26 & 3;
        const double lod = std::log2(std::max(rho, 1e-9));
        if (fcn == 1) return fail("TEX_BLEND_FCN 1"), Color{};
        if (lod <= 0) return filtered(t, 0, s, v, sc & 1u << 25);
        const bool mip = !(sc & 1u << 24);
        if (!mip) return filtered(t, 0, s, v, fcn != 0);
        const double top = t.lmax, l = std::min(lod, top);
        if (composite || fcn != 3) { // the nearest level; while compositing bilinear in it
            const uint32_t lv = l <= 0.5 ? 0 : static_cast<uint32_t>(std::min(std::ceil(l + 0.5) - 1, top));
            return filtered(t, lv, s, v, composite || fcn == 2);
        }
        const auto a = static_cast<uint32_t>(std::floor(l)), b = std::min(a + 1, t.lmax);
        const Color p = filtered(t, a, s, v, true), q = filtered(t, b, s, v, true);
        Color r;
        for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (l - a);
        return r;
    }
    Tex primary() {
        Tex t;
        const uint32_t sp = R(kTexSizePitch);
        t.fmt = R(kPixWidth) >> 28 & 15, t.lw = sp & 15, t.lmax = sp >> 4 & 15, t.lh = sp >> 8 & 15;
        t.clamp_s = R(kTexCntl) & 1u << 17, t.clamp_t = R(kTexCntl) & 1u << 18;
        for (uint32_t i = 0; i < 11; ++i) t.off[i] = R(kTex0Off + 4 * i);
        return t;
    }
    Tex secondary() {
        Tex t;
        const uint32_t sp = R(kTexSizePitch) >> 16;
        t.fmt = R(kPixWidth) >> 4 & 15, t.lw = sp & 15, t.lmax = 0, t.lh = sp >> 8 & 15;
        t.clamp_s = R(kTexCntl) & 1u << 24, t.clamp_t = R(kTexCntl) & 1u << 25;
        t.off[0] = R(kSecTexOff);
        if ((sp >> 4 & 15) != std::max(t.lw, t.lh)) fail("secondary TEX_SIZE_PITCH %x", sp);
        return t;
    }
    bool texture_ok(const Tex& t, bool primary) {
        if (!cpp_of(t.fmt) || t.fmt == 2 || t.lw > 10 || t.lh > 10) return fail("texture format %u, size %x", t.fmt, R(kTexSizePitch)), false;
        if (primary && t.lmax != std::max(t.lw, t.lh)) return fail("TEX_SIZE_PITCH %x", R(kTexSizePitch)), false;
        for (uint32_t i = 0; i <= t.lmax; ++i)
            if (t.off[i] & 7) return fail("TEX_%u_OFF %x", i, t.off[i]), false;
        return true;
    }

    struct Vtx {
        double x, y, z, w, s, t, w2, s2, t2;
        uint32_t argb, spec;
    };
    Vtx vertex(uint32_t at, uint32_t sec) {
        auto f = [&](uint32_t off) {
            float v;
            const uint32_t r = R(off);
            memcpy(&v, &r, 4);
            return double{v};
        };
        const uint32_t xy = R(at + 0x18);
        Vtx v{};
        v.x = static_cast<int16_t>(xy >> 16) / 4.0, v.y = static_cast<int16_t>(xy & 0xffff) / 4.0;
        v.z = (R(at + 0x10) >> 15) / 2.0, v.argb = R(at + 0x14), v.spec = R(at + 0xc);
        v.s = f(at) * f(at + 8), v.t = f(at + 4) * f(at + 8), v.w = f(at + 8); // TEX_ST_MULT_W: S and T times W
        v.s2 = f(sec) * f(sec + 8), v.t2 = f(sec + 4) * f(sec + 8), v.w2 = f(sec + 8);
        return v;
    }

    void triangle() {
        const uint32_t sc = R(kScale3d), fcn = sc >> 6 & 3, tc = R(kTexCntl), dst = R(kPixWidth) & 15;
        if ((R(kSrc) & 0x30707) != 0x505) return fail("DP_SRC %x for triangles", R(kSrc));
        if (R(kMix) != 0x70007 || R(kClrCmpCntl) || R(kSetupCntl)) return fail("DP_MIX %x, SETUP_CNTL %x", R(kMix), R(kSetupCntl));
        if (fcn != 2 && fcn != 3) return fail("SCALE_3D_CNTL %x", sc);
        if (sc & 1u << 2) return fail("dithering");
        if (dst != 3 && dst != 4 && dst != 6) return fail("3D destination %u", dst);
        if ((R(kDstCntl) & 3) != 3) return fail("DST_CNTL %x for triangles", R(kDstCntl));
        const bool tex = fcn == 2, composite = tex && (tc & 1u << 8);
        Tex t0, t1;
        if (tex) {
            t0 = primary();
            if (!texture_ok(t0, true)) return;
            if (!(tc & 1u << 23)) fail("textures without TEX_CACHE_FLUSH");
            if (composite) {
                t1 = secondary();
                if (!texture_ok(t1, false)) return;
                if (!(tc & 1u << 9)) return fail("composite blend with the factor");
                if ((sc >> 26 & 3) != 3 || !(sc & 1u << 9)) return fail("composite without TRILINEAR and TEX_CACHE_SPLIT, SCALE_3D_CNTL %x", sc);
                if (!(tc & 1u << 31)) return fail("composite without SECONDARY_STW");
            }
        }
        const Vtx v[3] = {vertex(kVertex1, kVertex1Sec), vertex(kVertex2, kVertex2Sec), vertex(kVertex3, kVertex3Sec)};
        for (const Vtx& p : v)
            if (p.x < 0 || p.y < 0 || p.x > 4095 || p.y > 4095) return fail("vertex at %d, %d", static_cast<uint32_t>(p.x), static_cast<uint32_t>(p.y));
        const double area = (v[0].x - v[2].x) * (v[1].y - v[2].y) - (v[0].y - v[2].y) * (v[1].x - v[2].x);
        float ooa;
        const uint32_t ro = R(kOneOverArea);
        memcpy(&ooa, &ro, 4);
        if (area == 0 || std::fabs(ooa * area - 1) > 1e-4) return fail("ONE_OVER_AREA for an area of %d/16", static_cast<uint32_t>(area * 16));
        ++triangles;
        if (trace) {
            printf("tri SCALE %08x TEX %08x ALPHA %08x Z %08x PIX %08x MASK %08x SC %08x %08x\n", sc, tc, R(kAlphaTst), R(kZCntl), R(kPixWidth), R(kWriteMask), R(kScLeftRight), R(kScTopBottom));
            for (const Vtx& p : v) printf("  %.3f %.3f z %.1f argb %08x spec %08x\n", p.x, p.y, p.z, p.argb, p.spec);
        }
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double ar = edge(v[0], v[1], v[2].x, v[2].y);
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / ar;
        };
        auto lin = [&](const double* w, double Vtx::*m) { return w[0] * (v[0].*m) + w[1] * (v[1].*m) + w[2] * (v[2].*m); };
        auto byte = [&](const double* w, uint32_t Vtx::*m, int shift) {
            double r = 0;
            for (int i = 0; i < 3; ++i) r += w[i] * ((v[i].*m) >> shift & 255) / 255.0;
            return sat(r);
        };
        // texture coordinates at a position: S * W and W interpolated on the screen
        auto st = [&](double x, double y, bool second, double& s, double& t) {
            double w[3];
            weights(x, y, w);
            const double q = second ? lin(w, &Vtx::w2) : lin(w, &Vtx::w);
            s = (second ? lin(w, &Vtx::s2) : lin(w, &Vtx::s)) / q, t = (second ? lin(w, &Vtx::t2) : lin(w, &Vtx::t)) / q;
        };
        auto rho = [&](int x, int y, bool second, const Tex& tx) { // one level of detail for 2x2 pixels
            const int qx = x & ~1, qy = y & ~1;
            double s0, t0_, sx, tx_, sy, ty;
            st(qx + 0.5, qy + 0.5, second, s0, t0_), st(qx + 1.5, qy + 0.5, second, sx, tx_), st(qx + 0.5, qy + 1.5, second, sy, ty);
            const double sw = 1 << tx.lw, sh = 1 << tx.lh;
            return std::max(std::hypot((sx - s0) * sw, (tx_ - t0_) * sh), std::hypot((sy - s0) * sw, (ty - t0_) * sh));
        };
        const int x0 = static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))), x1 = static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x})));
        const int y0 = static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))), y1 = static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y})));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                if (scissored(x, y)) continue;
                double w[3];
                weights(x + 0.5, y + 0.5, w);
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) { // top-left rule
                    const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                    const double ex = (b.x - a.x) * (ar > 0 ? 1 : -1), ey = (b.y - a.y) * (ar > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0)));
                }
                if (!in) continue;
                Color c, spec;
                for (int k = 0; k < 4; ++k) c.c[k] = byte(w, &Vtx::argb, k == 3 ? 24 : 16 - 8 * k);
                for (int k = 0; k < 3; ++k) spec.c[k] = byte(w, &Vtx::spec, 16 - 8 * k);
                const double fog = byte(w, &Vtx::spec, 24);
                if (tex) {
                    double s, t;
                    st(x + 0.5, y + 0.5, false, s, t);
                    Color tx = sample_primary(t0, s, t, rho(x, y, false, t0), composite);
                    if (composite) {
                        st(x + 0.5, y + 0.5, true, s, t);
                        const bool mag = rho(x, y, true, t1) <= 1;
                        const Color u = filtered(t1, 0, s, t, tc & (mag ? 1u << 12 : 1u << 11));
                        for (int k = 0; k < 3; ++k) tx.c[k] *= u.c[k];
                        if (tc & 1u << 13) tx.c[3] *= u.c[3];
                    }
                    c = light(sc, c, tx);
                }
                shade(x, y, c, spec, fog, w, v);
            }
    }
    // The light function of the texture: REPLACE, MODULATE or ALPHA_DECAL; TEX_MAP_AEN takes the texture's alpha
    static Color light(uint32_t sc, const Color& f, const Color& t) {
        const bool aen = sc & 1u << 30;
        Color r = f;
        switch (sc >> 22 & 3) {
        case 0:
            for (int k = 0; k < 3; ++k) r.c[k] = t.c[k];
            if (aen) r.c[3] = t.c[3];
            break;
        case 1:
            for (int k = 0; k < 3; ++k) r.c[k] = f.c[k] * t.c[k];
            if (aen) r.c[3] = f.c[3] * t.c[3];
            break;
        default: {
            const double a = aen ? t.c[3] : 1;
            for (int k = 0; k < 3; ++k) r.c[k] = f.c[k] * (1 - a) + t.c[k] * a;
        }
        }
        return r;
    }
    static bool compare(uint32_t f, double a, double b) {
        switch (f) {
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
    void shade(int x, int y, Color c, const Color& spec, double fog, const double* w, const Vtx* v) {
        const uint32_t sc = R(kScale3d), at = R(kAlphaTst), dst = R(kPixWidth) & 15, n = cpp_of(dst);
        if (at & 1u << 31)
            for (int k = 0; k < 3; ++k) c.c[k] = sat(c.c[k] + spec.c[k]);
        if ((at & 1) && !compare(at >> 4 & 7, std::floor(c.c[3] * 255 + 0.5), at >> 16 & 255)) return;
        if (R(kZCntl) & 1) {
            const uint64_t za = offset(R(kZOffPitch)) + (uint64_t{static_cast<uint32_t>(y)} * pitch(R(kZOffPitch)) + static_cast<uint32_t>(x)) * 2;
            const double z = w[0] * v[0].z + w[1] * v[1].z + w[2] * v[2].z;
            const uint32_t nz = static_cast<uint32_t>(std::clamp(std::floor(z + 0.5), 0.0, 65535.0)), old = load(za, 2);
            if (!compare(R(kZCntl) >> 4 & 7, nz, old)) return;
            if (R(kZCntl) & 1u << 8) store(za, nz, 2);
        }
        const uint64_t pa = offset(R(kDstOffPitch)) + (uint64_t{static_cast<uint32_t>(y)} * pitch(R(kDstOffPitch)) + static_cast<uint32_t>(x)) * n;
        const uint32_t dv = load(pa, n);
        const Color d = unpack_px(dst, dv);
        const bool dst_alpha = dst != 4;
        const uint32_t en = sc >> 11 & 3, sf = sc >> 16 & 7, df = sc >> 19 & 7;
        double src_a = c.c[3];
        Color o = c;
        if (en == 2) { // fog: the fog colour is the destination, the fog factor the source alpha; alpha 1 - f is written
            if (sf != 4 || df != 5) return fail("fog with blend factors %u %u", sf, df);
            const Color fc = unpack(R(kFrgdClr));
            for (int k = 0; k < 3; ++k) o.c[k] = c.c[k] * fog + fc.c[k] * (1 - fog);
            src_a = 1 - fog;
        } else if (en == 1) {
            if (!dst_alpha && (sf >= 6 || df >= 6 || (sc & 1u << 13))) return fail("destination alpha of a format without it");
            const double sa = c.c[3], da = d.c[3];
            for (int k = 0; k < 3; ++k) {
                const double fs[8] = {0, 1, d.c[k], 1 - d.c[k], sc & 1u << 13 ? std::min(sa, 1 - da) : sa, 1 - sa, da, 1 - da};
                const double fd[8] = {0, 1, c.c[k], 1 - c.c[k], sa, 1 - sa, da, 1 - da};
                o.c[k] = sat(c.c[k] * fs[sf] + d.c[k] * fd[df]);
            }
        } else if (en) {
            return fail("ALPHA_FOG_EN 3");
        }
        if (dst_alpha) {
            const double ka[8] = {0, 1, -1, -1, src_a, 1 - src_a, d.c[3], 1 - d.c[3]};
            const uint32_t sel = at >> 8 & 7;
            if (ka[sel] < 0) return fail("ALPHA_DST_SEL %u", sel);
            o.c[3] = ka[sel];
        }
        const uint32_t m = R(kWriteMask);
        store(pa, (pack_px(dst, o, sc & 1u << 4) & m) | (dv & ~m), n);
        ++pixels;
    }
};

} // namespace emu
