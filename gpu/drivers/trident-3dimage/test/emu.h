// Model of the Trident 3DImage 9750 / 9850 for the host test: the VGA and extension registers with the DDC lines, the
// engine FIFO and status, 2D fills and copies, display start flips, and what the hardware notes of mesa-remeber found
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
#include "drivers/common/test/model.h"
#include "drivers/trident-3dimage/trident_regs.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace emu {

namespace R = fb::trident;

struct Card {
    std::vector<uint8_t> vram;
    uint16_t device = R::kDev9750;
    std::function<void(const std::string&)> error;
    DdcSlave ddc;
    // VGA
    uint8_t sr[256] = {}, cr[256] = {}, gr[256] = {}, attr[32] = {}, misc = 0, sr_idx = 0, cr_idx = 0, gr_idx = 0, attr_idx = 0;
    bool attr_flip = false;
    uint8_t pal[256][3] = {}, pel_mask = 0xff, dac_hidden = 0;
    uint32_t dac_w = 0, pel_reads = 0;
    // Engine
    uint32_t data[(R::kEngineEnd - R::kEngineFirst) / 4] = {}; // latches of the data registers
    uint32_t fifo_n = 0;      // writes since the driver last saw room
    bool busy = false;        // work since the CPU last saw the engine idle
    uint32_t busy_reads = 0;  // status reads that still report busy
    std::vector<uint8_t> after; // memory when the work ended
    uint32_t bpp_sel = 0, dither = 0, dst_px = 0, src_px = 0, rop = R::kRopCopy, pixel = R::kOpPixelPlain, zstate = R::kOpZState | 7u;
    uint32_t clip_x0 = 0, clip_y0 = 0, clip_x1 = R::kMaxCoord, clip_y1 = R::kMaxCoord;
    bool tex_key = false, extent_tex = false;
    uint32_t start = 0, flip_reads = 0; // display start, status reads until the retrace latches a flip
    uint64_t writes = 0, fills = 0, copies = 0, flips = 0;

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char s[200];
        snprintf(s, sizeof(s), f, a, b);
        if (error) error(s);
    }
    uint32_t& D(uint32_t reg) { return data[(reg - R::kEngineFirst) / 4]; }
    uint32_t cpp() const { return bpp_sel == 0 ? 1 : bpp_sel == 1 ? 2 : 4; }

    uint32_t load(uint64_t at, uint32_t n) {
        if (at + n > vram.size()) return fail("read beyond memory at %x", static_cast<uint32_t>(at)), 0;
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v |= uint32_t{vram[at + i]} << 8 * i;
        return v;
    }
    void store(uint64_t at, uint32_t v, uint32_t n) {
        if (at + n > vram.size()) return fail("write beyond memory at %x", static_cast<uint32_t>(at));
        for (uint32_t i = 0; i < n; ++i) vram[at + i] = static_cast<uint8_t>(v >> 8 * i);
    }
    void work() {
        busy = true, busy_reads = 2;
        after = vram;
    }

    // --- VGA through the register BAR ---
    uint8_t vga_in(uint32_t port) {
        switch (port) {
        case 0x3c4: return sr_idx;
        case 0x3c5: return sr[sr_idx];
        case 0x3d4: return cr_idx;
        case 0x3d5:
            if (cr_idx == R::kCrI2c) { // the lines as the monitor and the outputs leave them
                const uint8_t outs = cr[R::kCrI2c] & (R::kDdcSclOut | R::kDdcSdaOut);
                return static_cast<uint8_t>(outs | (ddc.line_sda() ? R::kDdcSdaIn : 0) | (ddc.scl ? R::kDdcSclIn : 0));
            }
            return cr[cr_idx];
        case 0x3ce: return gr_idx;
        case 0x3cf: return gr[gr_idx];
        case 0x3cc: return misc;
        case 0x3c6:
            if (++pel_reads == 5) return pel_reads = 0, dac_hidden;
            return pel_mask;
        case 0x3c8: return pel_reads = 0, static_cast<uint8_t>(dac_w / 3);
        case 0x3da: {
            attr_flip = false;
            static uint32_t t = 0;
            return ++t & 1 ? 0x08 : 0x00; // retrace every other read
        }
        case 0x3c1: return attr[attr_idx & 31];
        default: fail("VGA port %x read", port); return 0xff;
        }
    }
    void vga_out(uint32_t port, uint8_t v) {
        if (port != 0x3c6) pel_reads = 0;
        switch (port) {
        case 0x3c4: sr_idx = v; break;
        case 0x3c5: sr[sr_idx] = v; break;
        case 0x3d4: cr_idx = v; break;
        case 0x3d5:
            if (cr_idx <= 7 && (cr[0x11] & 0x80) && cr_idx != 7) break; // write protected
            cr[cr_idx] = v;
            if (cr_idx == R::kCrI2c) ddc.update(v & R::kDdcSclOut, !(v & R::kDdcSdaOut));
            break;
        case 0x3ce: gr_idx = v; break;
        case 0x3cf: gr[gr_idx] = v; break;
        case 0x3c2: misc = v; break;
        case 0x3c0:
            if (!attr_flip) attr_idx = v;
            else attr[attr_idx & 31] = v;
            attr_flip = !attr_flip;
            break;
        case 0x3c6:
            if (pel_reads == 4) dac_hidden = v;
            else pel_mask = v;
            pel_reads = 0;
            break;
        case 0x3c8: dac_w = v * 3u; break;
        case 0x3c9:
            if (v > 63) fail("DAC value %x beyond 6 bits", v);
            if (dac_w < 768) pal[dac_w / 3][dac_w % 3] = v, ++dac_w;
            break;
        default: fail("VGA port %x written", port);
        }
    }

    // --- engine registers ---
    uint32_t read(uint32_t off) {
        if (off & 3) return fail("unaligned read of %x", off), 0;
        if (off < R::kEngineFirst || off >= R::kEngineEnd) return fail("read of %x", off), 0;
        // every engine register reads the status
        uint32_t s = 0x00900000u & ~R::kStatusFifo;
        if (device == R::kDev9750) s |= R::kStatusFifo; // room on the 9750, never full on the 9850
        if (busy_reads) --busy_reads, s |= 0x30000000u;
        else if (busy) {
            if (vram != after) fail("video memory written by the CPU while the engine ran");
            busy = false;
        }
        if (!busy_reads) fifo_n = 0;
        if (flip_reads) --flip_reads, s |= R::kStatusFlip;
        return s;
    }
    void write(uint32_t off, uint32_t v) {
        if (off & 3 || off < R::kEngineFirst || off >= R::kEngineEnd) return fail("write of %x", off);
        if (++fifo_n > 8) fail("engine write %x without a FIFO room check in the last 8", off);
        ++writes;
        switch (off) {
        case R::kCmd: return command(v);
        case R::kFire: return fire(v);
        case R::kExtent:
            if (extent_tex) extent_tex = false, D(off) = v;
            else clip_x1 = v & 0xfff, clip_y1 = v >> 16 & 0xfff;
            return;
        case R::kDisplayStart:
            if (!(v & R::kDisplayStartGo)) fail("display start %x without its go bit", v);
            start = (v & 0x7fffffffu) << 2, flip_reads = 2, ++flips;
            work();
            return;
        default: D(off) = v;
        }
    }

    void command(uint32_t v) {
        const uint32_t op = v >> 28;
        switch (op) {
        case 0x1: clip_x0 = v & 0xfff, clip_y0 = v >> 16 & 0xfff; break;
        case 0x4:
            bpp_sel = v & 3, dither = v & R::kDstBppDither;
            if (bpp_sel == 3) fail("DSTBPP %x", v);
            break;
        case 0x6: dst_px = v >> 16 & 0x1fff, src_px = v & 0x1fff; break;
        case 0x7: tex_key = (v & R::kTexKeyOn) == R::kTexKeyOn; break;
        case 0x8: break;
        case 0x9: rop = v & 0xff; break;
        case 0xa: zstate = v; break;
        case 0xb: pixel = v; break;
        case 0xe: extent_tex = true; break;
        case 0xf: break;
        default: command3d(v); break;
        }
    }
    virtual void command3d(uint32_t) {}
    virtual void fire3d(uint32_t v) { fail("fire %x", v); }
    virtual ~Card() = default;

    static uint32_t rop3(uint32_t rop, uint32_t s, uint32_t d) {
        uint32_t r = 0;
        for (uint32_t b = 0; b < 32; ++b) r |= (rop >> ((s >> b & 1) * 6 | (d >> b & 1)) & 1) << b; // pattern as the source
        return r;
    }
    bool in_clip(uint32_t x, uint32_t y) const { return x >= clip_x0 && x <= clip_x1 && y >= clip_y0 && y <= clip_y1; }
    void check_2d() {
        if (pixel != R::kOpPixelPlain) fail("2D operation with the 3D pixel word %x", pixel);
        if (tex_key) fail("2D operation with the texture key on");
        if (dst_px & 7 || src_px & 7) fail("pitch %x / %x not a multiple of 8 pixels", dst_px, src_px);
        if (D(R::kDstBase) & 7 || D(R::kSrcBase) & 7) fail("2D base %x / %x not 8 byte aligned", D(R::kDstBase), D(R::kSrcBase));
    }

    void fire(uint32_t v) {
        if (v == R::kFireFill) return fill();
        if ((v & ~R::kFireReverse) == R::kFireCopy) return copy(v & R::kFireReverse);
        fire3d(v);
    }
    void fill() {
        check_2d();
        const uint32_t x0 = D(R::kDst1) & 0xfff, y0 = D(R::kDst1) >> 16 & 0xfff, x1 = D(R::kDst2) & 0xfff, y1 = D(R::kDst2) >> 16 & 0xfff;
        if (x1 < x0 || y1 < y0) return fail("fill corners %x %x", D(R::kDst1), D(R::kDst2));
        const uint32_t n = cpp(), fg = D(R::kColorFg);
        if (n < 4 && fg != (n == 1 ? (fg & 0xff) * 0x01010101u : (fg & 0xffff) * 0x10001u)) fail("fill colour %x not replicated", fg);
        for (uint32_t y = y0; y <= y1; ++y)
            for (uint32_t x = x0; x <= x1; ++x) {
                if (!in_clip(x, y)) continue;
                const uint64_t a = D(R::kDstBase) + uint64_t{y} * dst_px * n + x * n;
                store(a, rop3(rop, fg, load(a, n)), n);
            }
        ++fills;
        work();
    }
    // Pixel by pixel in the engine's order: forward from the first corner, reverse from the given last corner
    void copy(bool reverse) {
        check_2d();
        auto xy = [](uint32_t w, uint32_t& x, uint32_t& y) { x = w & 0xfff, y = w >> 16 & 0xfff; };
        uint32_t sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1;
        xy(D(R::kSrc1), sx0, sy0), xy(D(R::kSrc2), sx1, sy1), xy(D(R::kDst1), dx0, dy0), xy(D(R::kDst2), dx1, dy1);
        if (reverse) std::swap(sx0, sx1), std::swap(sy0, sy1), std::swap(dx0, dx1), std::swap(dy0, dy1);
        if (sx1 < sx0 || sy1 < sy0 || dx1 - dx0 != sx1 - sx0 || dy1 - dy0 != sy1 - sy0) return fail("copy corners %x %x", D(R::kSrc1), D(R::kDst1));
        const uint32_t n = cpp(), w = sx1 - sx0 + 1, h = sy1 - sy0 + 1;
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const uint32_t r = reverse ? h - 1 - j : j, c = reverse ? w - 1 - i : i;
                if (!in_clip(dx0 + c, dy0 + r)) continue;
                const uint64_t s = D(R::kSrcBase) + uint64_t{sy0 + r} * src_px * n + (sx0 + c) * n;
                const uint64_t d = D(R::kDstBase) + uint64_t{dy0 + r} * dst_px * n + (dx0 + c) * n;
                store(d, rop3(rop, load(s, n), load(d, n)), n);
            }
        ++copies;
        work();
    }
};

} // namespace emu
