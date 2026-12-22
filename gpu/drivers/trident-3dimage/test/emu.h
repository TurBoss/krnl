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
#include <cstdarg>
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
    // pages the engine used since it was last seen idle, as it left them: CPU writes to them meanwhile are races
    static constexpr uint32_t kPage = 4096;
    std::vector<uint8_t> snap;
    std::vector<uint32_t> snap_gen, touched;
    uint32_t gen = 1;
    uint32_t bpp_sel = 0, dither = 0, dst_px = 0, src_px = 0, rop = R::kRopCopy, pixel = R::kOpPixelPlain, zstate = R::kOpZState | 7u;
    uint32_t clip_x0 = 0, clip_y0 = 0, clip_x1 = R::kMaxCoord, clip_y1 = R::kMaxCoord;
    bool tex_key = false, extent_tex = false;
    uint32_t start = 0, flip_reads = 0; // display start, status reads until the retrace latches a flip
    uint64_t writes = 0, fills = 0, copies = 0, flips = 0, triangles = 0, pixels = 0;
    // 3D
    uint32_t texmode = 0, texfmt = 0, fire_word = 0;
    uint32_t need = 0, got = 0, blk[32] = {}; // setup block being written
    uint32_t hdr = 0, kind = 0;
    bool in_tri = false;
    // vertex setup: a batch is open from its first mode word after the fire word to the close word
    bool vtx_open = false;
    uint32_t vtx_mode = 0, vtx_n = 0, vtx_got = 0, vtx_words[16] = {};
    uint64_t vtx_triangles = 0;
    struct Edge {
        int32_t x0 = 0, y0 = 0, sigma = 1;
        int64_t S = 0, E = 0;
        int32_t X(int32_t row) const {
            const int64_t q = E + int64_t{row - y0} * S - (S >> 1);
            return x0 + sigma * static_cast<int32_t>(q >= 0 ? q / 2048 : -((-q + 2047) / 2048));
        }
    };
    struct Tri {
        uint32_t flags = 0, fire = 0, last = 0;
        bool right = false;
        Edge major;
        int32_t z0 = 0, dz[2] = {};          // start in 2^24 units, per row of the major edge and per pixel
        int32_t u0 = 0, v0 = 0, du[2] = {}, dv[2] = {}; // 1/256 texels
        int32_t w0 = 0, dw[2] = {}, lod = 0; // 2^15 units
        int32_t c0[4] = {}, dc[4][2] = {};   // R G B A in 8.8
    } tri;
    std::function<bool(int, int)> dbg;

    __attribute__((format(printf, 2, 3))) void fail(const char* f, ...) {
        char s[200];
        va_list ap;
        va_start(ap, f);
        vsnprintf(s, sizeof(s), f, ap);
        va_end(ap);
        if (error) error(s);
    }
    uint32_t& D(uint32_t reg) { return data[(reg - R::kEngineFirst) / 4]; }
    uint32_t cpp() const { return bpp_sel == 0 ? 1 : bpp_sel == 1 ? 2 : 4; }

    void touch(uint64_t at, uint32_t n) {
        if (snap.size() != vram.size()) snap.assign(vram.size(), 0), snap_gen.assign(vram.size() / kPage + 1, 0);
        for (uint64_t p = at / kPage; p <= (at + n - 1) / kPage; ++p)
            if (snap_gen[p] != gen) {
                snap_gen[p] = gen, touched.push_back(static_cast<uint32_t>(p));
                const uint64_t o = p * kPage, len = std::min<uint64_t>(kPage, vram.size() - o);
                memcpy(&snap[o], &vram[o], len);
            }
    }
    uint32_t load(uint64_t at, uint32_t n) {
        if (at + n > vram.size()) return fail("read beyond memory at %x", static_cast<uint32_t>(at)), 0;
        work(), touch(at, n);
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v |= uint32_t{vram[at + i]} << 8 * i;
        return v;
    }
    // Engine writes, kept in the snapshot too
    void store(uint64_t at, uint32_t v, uint32_t n) {
        if (at + n > vram.size()) return fail("write beyond memory at %x", static_cast<uint32_t>(at));
        work(), touch(at, n);
        for (uint32_t i = 0; i < n; ++i) vram[at + i] = snap[at + i] = static_cast<uint8_t>(v >> 8 * i);
    }
    void work() {
        if (!busy) ++gen, touched.clear();
        busy = true, busy_reads = 2;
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
            for (const uint32_t p : touched) {
                const uint64_t o = uint64_t{p} * kPage, len = std::min<uint64_t>(kPage, vram.size() - o);
                if (memcmp(&vram[o], &snap[o], len)) {
                    fail("video memory at %lx written by the CPU while the engine ran", static_cast<unsigned long>(o));
                    break;
                }
            }
            busy = false;
        }
        fifo_n = 0; // room reported
        if (flip_reads) --flip_reads, s |= R::kStatusFlip;
        return s;
    }
    void write(uint32_t off, uint32_t v) {
        if (off & 3 || off < R::kEngineFirst || off >= R::kEngineEnd) return fail("write of %x", off);
        if (++fifo_n > 8) fail("engine write %x without a FIFO room check in the last 8", off);
        ++writes;
        if (need) { // data words of a setup block, from 0x2100 on; they overwrite the colour latches
            if (off != R::kSetupData + 4 * got) return fail("setup data at %x, expected %x", off, R::kSetupData + 4 * got);
            if (off == R::kColorFg || off == R::kColorBg) D(off) = v;
            blk[got++] = v;
            if (got == need) block_done();
            return;
        }
        if (vtx_n) return vtx_word(off, v);
        if (off == R::kVtxMode) return vtx_mode_word(v);
        if (vtx_open) fail("register %x written inside an open vertex batch", off);
        if (off == R::kSetup) return header(v);
        if (in_tri) fail("register %x written inside a triangle's setup", off);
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
    void command3d(uint32_t v) {
        switch (v >> 28) {
        case 0x2: texmode = v; break;
        case 0x5: break;
        case 0xd: texfmt = v; break;
        default: fail("command %x", v);
        }
    }
    void fire3d(uint32_t v) {
        constexpr uint32_t known = R::kFireTri | R::kFireTex | R::kFireModulate | R::kFireBilinear | R::kFireZ | R::kFireRop;
        if (v != R::kFire3dInit && ((v & R::kFireTri) != R::kFireTri || (v & ~known))) return fail("fire %x", v);
        fire_word = v;
    }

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

    // --- edge setup: blocks of a triangle and the walk of their edges ---
    static uint32_t attr_words(uint32_t h) {
        return (h & R::kHdrZ ? 3u : 0u) + (h & R::kHdrTex ? 3u : 0u) + ((h & R::kHdrW) == R::kHdrW ? 2u : 0u) +
               ((h & R::kHdrColor) == R::kHdrColor ? 5u : h & R::kHdrColorRgb ? 4u : 0u);
    }
    void header(uint32_t v) {
        hdr = v, kind = v & R::kHdrKindMask, got = 0;
        if (v == R::kSetupPrelude) { // the one pixel line of the 3D state's start
            if (in_tri) fail("prelude inside a triangle");
            need = 3;
            return;
        }
        if (kind == (R::kHdrFirst & R::kHdrKindMask)) {
            constexpr uint32_t known = R::kHdrKindMask | R::kHdrAttrs | R::kHdrAlways | R::kHdrRight | R::kHdrMinor | R::kHdrLastRow;
            if (in_tri || (v & ~known) || !(v & R::kHdrAlways) || !(v & R::kHdrMinor)) return fail("setup header %x", v);
            if ((fire_word & R::kFireTri) != R::kFireTri) return fail("triangle after fire %x", fire_word);
            need = 3 + attr_words(v) + 3, in_tri = true;
            return;
        }
        if (kind == (R::kHdrNext & R::kHdrKindMask)) {
            if (!in_tri || (v & (R::kHdrAttrs | R::kHdrMinor)) || (v & R::kHdrRight) != (tri.right ? R::kHdrRight : 0u)) return fail("second block %x", v);
            need = 3;
            return;
        }
        if (v == R::kSetupClose && in_tri) {
            in_tri = false, ++triangles;
            work();
            return;
        }
        fail("setup word %x", v);
    }
    Edge edge(const uint32_t* w) {
        Edge e;
        const uint32_t b = w[1] & 0x7ff;
        if ((w[0] & 0xf000f000u) || (w[1] & ~R::kEdgeDec) != (R::kEdgeBase | b << 16 | b)) fail("edge %x %x", w[0], w[1]);
        e.x0 = static_cast<int32_t>(w[0] & 0xfff), e.y0 = static_cast<int32_t>(w[0] >> 16 & 0xfff), e.sigma = w[1] & R::kEdgeDec ? -1 : 1;
        e.S = int64_t{w[2] & 0xffff} * 2048 + b, e.E = static_cast<int16_t>(w[2] >> 16);
        return e;
    }
    static int32_t hi(uint32_t w) { return static_cast<int16_t>(w >> 16); }
    static int32_t lo(uint32_t w) { return static_cast<int16_t>(w & 0xffff); }
    void block_done() {
        need = 0;
        if (hdr == R::kSetupPrelude) {
            if (blk[0] != R::kSetupPreludeXy || blk[1] || blk[2]) fail("prelude %x %x", blk[0], blk[1]);
            return;
        }
        if (kind == (R::kHdrFirst & R::kHdrKindMask)) {
            Tri& t = tri;
            t = Tri{};
            t.flags = hdr & R::kHdrAttrs, t.fire = fire_word, t.right = hdr & R::kHdrRight, t.last = hdr & R::kHdrLastRow;
            t.major = edge(blk);
            const uint32_t* a = blk + 3;
            if (t.flags & R::kHdrZ) t.z0 = static_cast<int32_t>(a[0] * 2), t.dz[0] = static_cast<int32_t>(a[1]), t.dz[1] = static_cast<int32_t>(a[2]), a += 3;
            if (t.flags & R::kHdrTex) t.u0 = lo(a[0]) * 16, t.v0 = hi(a[0]) * 16, t.du[0] = hi(a[1]), t.du[1] = lo(a[1]), t.dv[0] = hi(a[2]), t.dv[1] = lo(a[2]), a += 3;
            if ((t.flags & R::kHdrW) == R::kHdrW) t.w0 = static_cast<int32_t>(a[0] & 0xffff) * 2, t.lod = static_cast<int32_t>(a[0] >> 28), t.dw[0] = hi(a[1]), t.dw[1] = lo(a[1]), a += 2;
            if (t.flags & (R::kHdrColor | R::kHdrColorRgb)) {
                const bool rgb = (t.flags & R::kHdrColor) != R::kHdrColor;
                static constexpr uint32_t kShift[4] = {16, 8, 0, 24};
                for (uint32_t i = 0; i < 4; ++i) t.c0[i] = static_cast<int32_t>(a[0] >> kShift[i] & 255) * 256;
                for (uint32_t i = 0; i < (rgb ? 3u : 4u); ++i) t.dc[i][0] = hi(a[1 + i]), t.dc[i][1] = lo(a[1 + i]);
                a += rgb ? 4 : 5;
            }
            const Edge minor = edge(a);
            if (minor.y0 != t.major.y0 || t.last < static_cast<uint32_t>(minor.y0)) return fail("first block rows %x %x", blk[0], hdr);
            rows(minor, minor.y0, static_cast<int32_t>(t.last));
            return;
        }
        const Edge minor = edge(blk);
        const uint32_t last = hdr & R::kHdrLastRow;
        if (static_cast<uint32_t>(minor.y0) != tri.last + 1 || last < tri.last + 1) return fail("second block rows %x %x", blk[0], hdr);
        rows(minor, minor.y0, static_cast<int32_t>(last));
        tri.last = last;
    }
    void rows(const Edge& minor, int32_t y0, int32_t y1) {
        const Tri& t = tri;
        if (bpp_sel == 0 || D(R::kDstBase) & 7 || dst_px & 7) return fail("3D target base %x pitch %x", D(R::kDstBase), dst_px);
        // the starts belong to the column of the major edge's start vertex; spans from a right major edge step once
        // before their first pixel (hypothesis: keeps the vendor's starts at their vertices)
        const int32_t sdir = t.right ? -1 : 1, I = static_cast<int32_t>(t.major.S >> 11), xm0 = t.major.x0;
        for (int32_t y = y0; y <= y1; ++y) {
            const int32_t xm = t.major.X(y), xn = minor.X(y), k = y - t.major.y0;
            const int64_t cm = int64_t{xm - xm0} - int64_t{t.major.sigma} * k * I; // carries of the major edge
            const int32_t from = t.right ? xn : xm, to = t.right ? xm : xn, ref = xm;
            auto at = [&](int32_t base, const int32_t* d, int32_t x) {
                const int64_t j = t.right ? ref - x : x - ref;
                return static_cast<int64_t>(base) + k * int64_t{d[0]} + cm * sdir * d[1] + j * d[1];
            };
            for (int32_t x = from; x < to; ++x) {
                if (!in_clip(static_cast<uint32_t>(x), static_cast<uint32_t>(y)) || x < 0) continue;
                Frag f;
                f.z = at(t.z0, t.dz, x);
                f.u = at(t.u0, t.du, x), f.v = at(t.v0, t.dv, x), f.w = at(t.w0, t.dw, x);
                for (uint32_t i = 0; i < 4; ++i) f.c[i] = at(t.c0[i], t.dc[i], x);
                shade(f, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
            }
        }
    }

    // --- vertex setup: three vertex records, the engine's own edges and gradients ---
    // Hypothesis (unverified on hardware): the engine derives what the vendor HAL computes for the edge setup of the same
    // whole pixel vertices (Bresenham terms of the 16.16 reciprocal, planes over the vertices, the HAL's LOD formula).
    void vtx_mode_word(uint32_t v) {
        if (v == R::kVtxClose) {
            vtx_open = false;
            return;
        }
        constexpr uint32_t known = R::kVtxCull | R::kVtxFull | R::kVtxZOn | R::kVtxWOn | R::kVtxTexOn | R::kVtxColorOn | R::kVtxTieTop | R::kVtxTieBottom | 0x3fu;
        if ((v & ~known) || !(v & R::kVtxFull) || ((v & R::kVtxColorOn) && (v & R::kVtxColorOn) != R::kVtxColorOn) || ((v & R::kVtxWOn) && !(v & R::kVtxTexOn)))
            return fail("vertex setup mode %x", v);
        if (in_tri || need) return fail("vertex setup inside an edge setup");
        if ((fire_word & R::kFireTri) != R::kFireTri) return fail("vertex setup after fire %x", fire_word);
        const uint32_t t = v >> 4 & 3, m = v >> 2 & 3, b = v & 3;
        if (t == m || m == b || t == b || t > 2 || m > 2 || b > 2) return fail("vertex setup order %x", v);
        vtx_mode = v, vtx_got = 0, vtx_n = 3 * (1 + (v & R::kVtxZOn ? 1 : 0) + (v & R::kVtxColorOn ? 1 : 0) + (v & R::kVtxTexOn ? 1 : 0) + (v & R::kVtxWOn ? 1 : 0));
        vtx_open = true;
    }
    uint32_t vtx_reg(uint32_t i) const { // register of the i-th vertex word
        uint32_t regs[5], n = 0;
        if (vtx_mode & R::kVtxZOn) regs[n++] = R::kVtxZ;
        if (vtx_mode & R::kVtxColorOn) regs[n++] = R::kVtxColor;
        if (vtx_mode & R::kVtxTexOn) regs[n++] = R::kVtxUv;
        if (vtx_mode & R::kVtxWOn) regs[n++] = R::kVtxW;
        regs[n++] = R::kVtxXy;
        return regs[i % n];
    }
    void vtx_word(uint32_t off, uint32_t v) {
        if (off != vtx_reg(vtx_got)) return fail("vertex word at %x, expected %x", off, vtx_reg(vtx_got)), (void)(vtx_n = 0);
        vtx_words[vtx_got++] = v;
        if (vtx_got < vtx_n) return;
        vtx_n = 0, ++vtx_triangles;
        vtx_draw();
        work();
    }
    static double vtx_grad(const int32_t x[3], const int32_t y[3], const double a[3], double& gy) {
        const double det = static_cast<double>(x[1] - x[0]) * (y[2] - y[0]) - static_cast<double>(x[2] - x[0]) * (y[1] - y[0]);
        if (det == 0.0) return gy = 0.0, 0.0;
        gy = (static_cast<double>(x[1] - x[0]) * (a[2] - a[0]) - static_cast<double>(x[2] - x[0]) * (a[1] - a[0])) / det;
        return ((a[1] - a[0]) * (y[2] - y[0]) - (a[2] - a[0]) * (y[1] - y[0])) / det;
    }
    static Edge vtx_edge(int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
        Edge e;
        const int32_t dx = x1 - x0, dy = y1 - y0;
        uint32_t b = 0, i = 0;
        if (dy) {
            const uint32_t q = (0x10000u / static_cast<uint32_t>(dy)) * static_cast<uint32_t>(std::abs(dx));
            b = q >> 5 & 0x7f8, i = q >> 16;
        }
        e.x0 = x0, e.y0 = y0, e.sigma = dx < 0 ? -1 : 1, e.S = int64_t{i} * 2048 + b, e.E = b;
        return e;
    }
    void vtx_draw() {
        const uint32_t per = vtx_got / 3;
        int32_t x[3], y[3];
        double z[3] = {}, c[4][3] = {}, u[3] = {}, v[3] = {}, w[3] = {};
        for (uint32_t k = 0; k < 3; ++k) {
            const uint32_t* r = vtx_words + k * per;
            if (vtx_mode & R::kVtxZOn) z[k] = static_cast<double>(*r++);
            if (vtx_mode & R::kVtxColorOn) {
                static constexpr uint32_t kShift[4] = {16, 8, 0, 24};
                for (uint32_t i = 0; i < 4; ++i) c[i][k] = static_cast<double>(*r >> kShift[i] & 255);
                ++r;
            }
            if (vtx_mode & R::kVtxTexOn) u[k] = lo(*r), v[k] = hi(*r), ++r;
            if (vtx_mode & R::kVtxWOn) w[k] = static_cast<double>(*r++);
            if (*r & 0x000f000fu) return fail("vertex setup position %x with a fraction", *r);
            x[k] = lo(*r) >> 4, y[k] = hi(*r) >> 4;
        }
        const uint32_t t = vtx_mode >> 4 & 3, m = vtx_mode >> 2 & 3, b = vtx_mode & 3;
        if (y[t] > y[m] || y[m] > y[b]) return fail("vertex setup order %x for rows %d %d %d", vtx_mode, y[0], y[1], y[2]);
        if (y[t] == y[b]) return;
        const int64_t cross = int64_t{x[b] - x[t]} * (y[m] - y[t]) - int64_t{x[m] - x[t]} * (y[b] - y[t]);
        if (!cross) return;
        Tri& tr = tri;
        tr = Tri{};
        tr.fire = fire_word, tr.right = cross > 0, tr.major = vtx_edge(x[t], y[t], x[b], y[b]);
        const double sdir = tr.right ? -1.0 : 1.0, step = static_cast<double>(tr.major.sigma) * static_cast<double>(tr.major.S >> 11);
        auto grads = [&](const double a[3], double scale, int32_t d[2]) {
            double gy;
            const double gx = vtx_grad(x, y, a, gy);
            d[0] = static_cast<int32_t>(std::nearbyint((gy + step * gx) * scale)), d[1] = static_cast<int32_t>(std::nearbyint(sdir * gx * scale));
            return gx;
        };
        if (vtx_mode & R::kVtxZOn) tr.flags |= R::kHdrZ, tr.z0 = static_cast<int32_t>(z[t] * 16), grads(z, 16, tr.dz);
        if (vtx_mode & R::kVtxColorOn) {
            tr.flags |= R::kHdrColor;
            for (uint32_t i = 0; i < 4; ++i) tr.c0[i] = static_cast<int32_t>(c[i][t]) * 256, grads(c[i], 256, tr.dc[i]);
        }
        if (vtx_mode & R::kVtxTexOn) {
            tr.flags |= R::kHdrTex, tr.u0 = static_cast<int32_t>(u[t]) * 16, tr.v0 = static_cast<int32_t>(v[t]) * 16;
            double g[4];
            g[0] = vtx_grad(x, y, u, g[1]), g[2] = vtx_grad(x, y, v, g[3]);
            grads(u, 16, tr.du), grads(v, 16, tr.dv);
            float mx = 0.0f; // the HAL's LOD: the largest gradient against half a texel in 12.4
            for (const double q : g) mx = std::max(mx, std::fabs(static_cast<float>(q)));
            int e = 1;
            if (mx >= 8.0f) std::frexp(mx / 8.0f, &e);
            tr.lod = std::min<int32_t>({e - 1, 7, static_cast<int32_t>((texfmt >> 8 & 15) + 1)});
        }
        if (vtx_mode & R::kVtxWOn) tr.flags |= R::kHdrW, tr.w0 = static_cast<int32_t>(w[t]), grads(w, 1, tr.dw);
        if (y[m] == y[t]) {
            tr.last = static_cast<uint32_t>(y[b] - 1);
            rows(vtx_edge(x[m], y[m], x[b], y[b]), y[t], y[b] - 1);
            return;
        }
        tr.last = static_cast<uint32_t>((y[m] < y[b] ? y[m] : y[b]) - 1);
        rows(vtx_edge(x[t], y[t], x[m], y[m]), y[t], static_cast<int32_t>(tr.last));
        if (y[m] < y[b]) rows(vtx_edge(x[m], y[m], x[b], y[b]), y[m], y[b] - 1);
    }

    // --- pixels ---
    struct Frag {
        int64_t z = 0, u = 0, v = 0, w = 0, c[4] = {};
    };
    static uint32_t c8(int64_t acc) { return static_cast<uint32_t>(std::clamp<int64_t>(acc >> 8, 0, 255)); }
    uint32_t to_argb(uint32_t px) const {
        if (cpp() == 4) return px;
        const uint32_t r = px >> 11 & 31, g = px >> 5 & 63, b = px & 31;
        return 0xff000000u | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
    }
    uint32_t from_argb(uint32_t c) const {
        if (cpp() == 4) return c;
        return (c >> 19 & 31) << 11 | (c >> 10 & 63) << 5 | (c >> 3 & 31);
    }
    // A texel of the level, the key reported
    uint32_t texel(uint32_t level, int32_t x, int32_t y, bool& keyed) {
        const uint32_t lw = std::max(1u << (texfmt & 15), 1u) >> level, lh = (1u << (texfmt >> 4 & 15)) >> level;
        const uint32_t w = std::max(lw, 1u), h = std::max(lh, 1u);
        if (texfmt & 0x01000000u && !(texfmt & 0x02000000u)) x &= static_cast<int32_t>(w - 1), y &= static_cast<int32_t>(h - 1); // wrap
        else x = std::clamp<int32_t>(x, 0, static_cast<int32_t>(w) - 1), y = std::clamp<int32_t>(y, 0, static_cast<int32_t>(h) - 1);
        const uint32_t raw = load(D(R::kTexBase + 4 * level) + (uint64_t{static_cast<uint32_t>(y)} * w + static_cast<uint32_t>(x)) * cpp(), cpp());
        keyed |= tex_key && cpp() == 2 && raw == (D(R::kColorFg) & 0xffff);
        return to_argb(raw);
    }
    uint32_t sample(const Frag& f, uint32_t x, uint32_t y, bool bilinear, bool& keyed) {
        const uint32_t levels = (texfmt >> 8 & 15) + 1;
        if ((texfmt & 0xf0000000u) != R::kOpTexFmt || (texfmt & 15) > R::kMaxTexLog2 || (texfmt >> 4 & 15) > R::kMaxTexLog2) fail("texture format %x", texfmt);
        // the LOD exponent minus one, the exponent clamped to 7 (the 8th level is never drawn)
        const uint32_t e = std::min<uint32_t>(static_cast<uint32_t>(tri.lod), 7), level = texmode & R::kTexModeMipmap ? std::min<uint32_t>(e ? e - 1 : 0, levels - 1) : 0;
        double u = static_cast<double>(f.u) / 256.0, v = static_cast<double>(f.v) / 256.0;
        if (texmode & R::kTexModePerspective) {
            if ((tri.flags & R::kHdrW) != R::kHdrW || f.w <= 0) fail("perspective texture without W: %lld at start %d, steps %d %d; pixel %u,%u, %s major %d,%d right %d", static_cast<long long>(f.w), tri.w0, tri.dw[0], tri.dw[1], x, y, vtx_open ? "vertex" : "edge", tri.major.x0, tri.major.y0, tri.right);
            const double w = static_cast<double>(f.w) / 32768.0;
            if (w > 0) u /= w, v /= w;
        }
        u = std::ldexp(u, -static_cast<int>(level)), v = std::ldexp(v, -static_cast<int>(level));
        if (!bilinear || tex_key) return texel(level, static_cast<int32_t>(std::floor(u)), static_cast<int32_t>(std::floor(v)), keyed);
        const double fu = u - 0.5, fv = v - 0.5, iu = std::floor(fu), iv = std::floor(fv), a = fu - iu, b = fv - iv;
        uint32_t t[4];
        for (uint32_t i = 0; i < 4; ++i) t[i] = texel(level, static_cast<int32_t>(iu) + static_cast<int32_t>(i & 1), static_cast<int32_t>(iv) + static_cast<int32_t>(i >> 1), keyed);
        uint32_t r = 0;
        for (uint32_t s = 0; s < 32; s += 8) {
            const double c = (1 - b) * ((1 - a) * (t[0] >> s & 255) + a * (t[1] >> s & 255)) + b * ((1 - a) * (t[2] >> s & 255) + a * (t[3] >> s & 255));
            r |= static_cast<uint32_t>(c + 0.5) << s;
        }
        return r;
    }
    static uint32_t factor(uint32_t code, uint32_t s, uint32_t d, uint32_t as, uint32_t ad, uint32_t k) {
        switch (code) {
        case 0: return 0;
        case 1: return 255;
        case 2: return s;
        case 3: return 255 - s;
        case 4: return as;
        case 5: return 255 - as;
        case 6: return ad;
        case 7: return 255 - ad;
        case 8: return d;
        case 9: return 255 - d;
        case 10: return k == 24 ? 255 : std::min(as, 255 - ad);
        default: return 0;
        }
    }
    static bool compare(uint32_t f, uint32_t a, uint32_t b) {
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
    void shade(const Frag& f, uint32_t x, uint32_t y) {
        const Tri& t = tri;
        const bool color = t.flags & (R::kHdrColor | R::kHdrColorRgb);
        uint32_t c = 0xffffffffu;
        if (color) c = c8(f.c[3]) << 24 | c8(f.c[0]) << 16 | c8(f.c[1]) << 8 | c8(f.c[2]);
        uint32_t texa = 255;
        if (t.fire & R::kFireTex) {
            if (!(t.flags & R::kHdrTex)) return fail("textured triangle without coordinates");
            bool keyed = false;
            const uint32_t tx = sample(f, x, y, t.fire & R::kFireBilinear, keyed);
            if (keyed) return;
            texa = tx >> 24;
            if (t.fire & R::kFireModulate) {
                if (!color || pixel != R::kOpPixelModulate) return fail("modulate without colour or its pixel word %x", pixel);
                uint32_t m = 0;
                for (uint32_t s = 0; s < 32; s += 8) m |= ((c >> s & 255) * (tx >> s & 255) + 127) / 255 << s;
                c = m;
            } else {
                c = tx;
            }
        } else if (!color) {
            return fail("untextured triangle without colour");
        }
        if (dbg && dbg(static_cast<int>(x), static_cast<int>(y)))
            printf("  pixel %u,%u (%s): colour %08x z %lld u %lld v %lld w %lld\n", x, y, vtx_open ? "vertex" : "edge", c, static_cast<long long>(f.z), static_cast<long long>(f.u), static_cast<long long>(f.v), static_cast<long long>(f.w));
        const bool fog = pixel == R::kOpPixelFog, plain = pixel == R::kOpPixelModulate || pixel == R::kOpPixelPlain;
        if (!fog && !plain && (pixel & 0xfc800000u) != R::kOpPixel) return fail("pixel word %x", pixel);
        if (fog) {
            const uint32_t k = c >> 24, fc = D(R::kColorBg);
            uint32_t m = c & 0xff000000u;
            for (uint32_t s = 0; s < 24; s += 8) m |= (((c >> s & 255) * k + (fc >> s & 255) * (255 - k) + 127) / 255) << s;
            c = m;
        }
        // the source alpha: texels at 32 bpp, the vertex alpha only without a texture, the constant one per triangle
        const bool textured = t.fire & R::kFireTex;
        const uint32_t src_a = textured ? (cpp() == 4 ? texa : 255u) : c >> 24;
        if (!plain && !fog && (pixel & R::kPixelAlphaTest)) {
            if (!compare(pixel >> 16, src_a, pixel >> 8 & 255)) return;
        }
        const uint64_t za = D(R::kZBase) + (uint64_t{y} * dst_px + x) * 2;
        if (t.fire & R::kFireZ) {
            if (!(t.flags & R::kHdrZ)) return fail("depth test without Z");
            const uint32_t z = static_cast<uint32_t>(std::clamp<int64_t>(f.z >> 8, 0, 0xffff));
            if (!compare(zstate, z, load(za, 2))) return;
            if (!(zstate & R::kZWriteOff)) store(za, z, 2);
        }
        const uint64_t at = D(R::kDstBase) + (uint64_t{y} * dst_px + x) * cpp();
        const uint32_t dpx = load(at, cpp()), d = to_argb(dpx);
        if (!plain && !fog && (pixel & R::kPixelBlend)) {
            const uint32_t sf = pixel & 15, df = pixel >> 4 & 15;
            const bool reads = sf == 4 || sf == 5 || sf == 10 || df == 4 || df == 5 || df == 10;
            uint32_t as = src_a;
            if (pixel & R::kPixelConstAlpha) as = D(R::kConstAlpha) >> 8 & 255;
            else if (reads && (!textured || cpp() == 2)) return fail("blending reads a source alpha the engine has not (%x)", pixel);
            if (cpp() == 2 && (sf == 6 || sf == 7 || df == 6 || df == 7)) return fail("destination alpha at 16 bpp (%x)", pixel);
            const uint32_t ad = d >> 24;
            uint32_t r = 0;
            for (uint32_t s = 0; s < 32; s += 8) {
                const uint32_t sc = s == 24 ? as : c >> s & 255, dc = d >> s & 255;
                const uint32_t v = (sc * factor(sf, sc, dc, as, ad, s) + dc * factor(df, sc, dc, as, ad, s) + 127) / 255;
                r |= std::min(v, 255u) << s;
            }
            c = r;
        }
        uint32_t px = from_argb(c);
        if (t.fire & R::kFireRop) px = rop3(rop, px, dpx);
        store(at, px, cpp());
        ++pixels;
    }
};

} // namespace emu
