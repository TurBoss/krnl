// Model of the 3Dlabs GLINT Gamma with one or two GLINT MX, the GLINT Delta with one rasterizer and the 500TX or 300SX
// alone for the host test: logical command DMA through the page table or the input FIFO, the broadcast to the MX and
// their Sync tags, the interleaved frame buffer aperture, fills, copies, local buffer downloads, Delta triangles
// with depth, stencil and textures in the local buffer, and Gouraud trapezoids of the rasterizer's DDA. What it rejects follows the X driver, Mesa gamma and Linux
// glint; none of it was measured on a card.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "drivers/3dlabs-common/setup.h"
#include "drivers/3dlabs-common/test/glint_model.h"

namespace emu {

namespace R = fb::gl;
namespace G = fb::glint;

struct Card {
    struct Mx {
        std::vector<uint32_t> tag = std::vector<uint32_t>(0x800);
        std::vector<uint32_t> ctl = std::vector<uint32_t>(0x8000 / 4);
        std::deque<uint32_t> out;
        std::vector<uint64_t> lb; // local buffer pixels
        glint::TrapDda dda;       // of the last Render, for ContinueNewSub
        bool dda_live = false;
    };
    uint32_t nmx = 1, bmask = 1;
    R::Front front = R::Front::kGamma;
    R::Raster raster = R::Raster::kMx;
    Mx mx[2];
    // what the CPU sees: the only MX's memory or the interleaved aperture, fb_bytes of it; the rest takes the shared
    // tests' writes to GPU-only offsets, which nothing reads
    std::vector<uint8_t> vram;
    size_t fb_bytes = 0;
    std::vector<uint32_t> gctl = std::vector<uint32_t>(0x1000 / 4);
    std::vector<uint32_t> gtag = std::vector<uint32_t>(0x800); // the Gamma's Delta unit and modes
    uint64_t gmode_set = 0; // Gamma mode registers written so far (undefined after reset)
    uint8_t* bus = nullptr; // host memory behind bus address bus_pa
    uint32_t bus_pa = 0;
    size_t bus_bytes = 0;
    uint32_t palette[256] = {}, pal_index = 0, pal_step = 0, pal_rgb = 0;
    uint8_t rd[0x400] = {}; // IBM indexed registers
    // TI TVP3026/3030: indexed registers, N, M, P of the pixel, memory and loop PLL and their PLL address
    R::Dac dac = R::Dac::kRgb640;
    uint32_t dac_mx = 0; // the MX that reaches the RAMDAC (the second on a GMX 2000)
    uint8_t ti[64] = {}, ti_pll[3][3] = {}, ti_pll_addr = 0, ti_index = 0;
    std::function<void(const std::string&)> error;
    std::function<bool(int, int)> dbg;
    uint64_t triangles = 0, fills = 0, copies = 0, lb_fills = 0, batches = 0, words = 0, pixels = 0, texels = 0, interrupts = 0;

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char s[200];
        snprintf(s, sizeof(s), f, a, b);
        if (error) error(s);
    }
    void open(uint32_t n, size_t fb, size_t lb_bytes, R::Front f = R::Front::kGamma, R::Raster r = R::Raster::kMx) {
        nmx = n, bmask = (1u << n) - 1, front = f, raster = r;
        if (r == R::Raster::k300sx) mx[0].ctl[R::kFbModeSel / 4] = R::kSxFbModeSel32; // as a BIOS left it
        if (r != R::Raster::kMx) // strapped: the local buffer as visible region, 32 bits wide
            mx[0].ctl[R::kLbMemoryCtl / 4] = static_cast<uint32_t>(__builtin_ctzll(lb_bytes >> 20)) << R::kLbVisibleShift | R::kLbWidth32 << R::kLbWidthShift;
        vram.assign(fb + lb_bytes, 0), fb_bytes = fb;
        for (uint32_t k = 0; k < n; ++k) mx[k].lb.assign(lb_bytes / R::kLbPixelBytes, 0);
        set_dac(R::Dac::kRgb640);
    }
    void set_dac(R::Dac k) {
        dac = k;
        std::fill(std::begin(rd), std::end(rd), 0), std::fill(std::begin(ti), std::end(ti), 0);
        if (k == R::Dac::kRgb640) rd[R::kRgbId] = R::kRgb640Id, rd[R::kRgbRev] = R::kRgb640Rev;
        if (k == R::Dac::kRgb526 || k == R::Dac::kRgb526db) rd[1] = 0x02, rd[0] = k == R::Dac::kRgb526 ? 0xc0 : 0x80;
        if (tvp()) ti[0x3f] = k == R::Dac::kTvp3026 ? 0x26 : 0x30, ti[0x01] = 0x21;
    }
    bool tvp() const { return dac == R::Dac::kTvp3026 || dac == R::Dac::kTvp3030; }
    // A TVP PLL's output in Hz: VCO = 8 * 14.31818 MHz * (65 - M) / (65 - N), 110 to 220 MHz, divided by 2^P
    struct TvpClock {
        bool ok;
        double hz;
    };
    TvpClock tvp_clock(int pll) const {
        const uint32_t n = ti_pll[pll][0] & 0x3fu, m = ti_pll[pll][1] & 0x3fu, p = ti_pll[pll][2] & 3u;
        if (n < 40 || n > 62 || m < 1 || m > 62) return {false, 0};
        const double vco = 8 * 14.31818e6 * (65 - m) / (65 - n);
        return {vco >= 110e6 && vco <= 220e6, vco / (1u << p)};
    }
    // PLL data steps the PLL's index up to its status, which stays; the loop PLL locks once the pixel PLL runs
    uint8_t ti_read(uint8_t i) {
        const int pll = i == 0x2d ? 0 : i == 0x2e ? 1 : i == 0x2f ? 2 : -1;
        if (pll < 0) return i < 64 ? ti[i] : 0;
        const uint32_t at = ti_pll_addr >> (2 * pll) & 3u;
        if (at == 3) return tvp_clock(0).ok ? 0x40 : 0x00;
        return ti_pll[pll][at];
    }
    void ti_write(uint8_t i, uint8_t v) {
        if (i >= 64) return fail("TVP index %x beyond 0x3f", i);
        if (i == 0x01 || i == 0x3f) return fail("TVP ID register %x written", i);
        const int pll = i == 0x2d ? 0 : i == 0x2e ? 1 : i == 0x2f ? 2 : -1;
        if (pll >= 0) {
            const uint32_t at = ti_pll_addr >> (2 * pll) & 3u;
            if (at == 3) return fail("TVP PLL %u status written", pll);
            ti_pll[pll][at] = v;
            ti_pll_addr = static_cast<uint8_t>((ti_pll_addr & ~(3u << (2 * pll))) | (at + 1) << (2 * pll));
            return;
        }
        if (i == 0x2c) return void(ti_pll_addr = v);
        ti[i] = v;
    }

    // --- host side ---
    uint32_t read(uint32_t off) {
        const uint32_t n = off >> 16, o = off & 0xffff;
        if (n >= nmx || (n && !(gctl[R::kGCsrAperture / 4] & R::kCsrSecondary))) return fail("read of MX %u at %x", n, o), 0;
        Mx& m = mx[n];
        if (o == G::kOutFifoWords) return static_cast<uint32_t>(m.out.size());
        if (o == G::kOutputFifo) {
            if (m.out.empty()) return fail("output FIFO of MX %u read when empty", n), 0;
            const uint32_t v = m.out.front();
            m.out.pop_front();
            return v;
        }
        if (!n && o == G::kDmaCount) return 0;
        if (n == dac_mx && o == R::kRdIndexData) return tvp() ? 0 : rd[(m.ctl[R::kRdIndexHigh / 4] << 8 | m.ctl[R::kRdIndexLow / 4]) & 0x3ff];
        if (n == dac_mx && o == R::kTiIndexData) return tvp() ? ti_read(ti_index) : 0;
        if (front != R::Front::kGamma) {
            if (o == G::kInFifoSpace) return 15; // FIFOSize of the X driver (glint_driver.c:1611, 1643)
            if (o >= 0x800 && o < 0x1000 && front == R::Front::kNone && o != R::kDFifoDis) return fail("read of Delta register %x without a Delta", o), 0;
            return m.ctl[o / 4];
        }
        if (!n && o == R::kGCommandStatus) return R::kCommandReady;
        if (!n && o < 0x1000) return gctl[o / 4];
        if (o >= G::kTagBase) return m.tag[(o - G::kTagBase) / 8 & 0x7ff];
        return m.ctl[o / 4];
    }
    void write(uint32_t off, uint32_t v) {
        const uint32_t n = off >> 16, o = off & 0xffff;
        if (n >= nmx || (n && !(gctl[R::kGCsrAperture / 4] & R::kCsrSecondary))) return fail("write of MX %u at %x", n, o);
        if (o >= G::kTagBase) return ++words, exec((o - G::kTagBase) / 8 & 0x7ff, v);
        if (front != R::Front::kGamma && o < 0x1000) {
            if (o == G::kDmaCount || o == G::kDmaAddress) return fail("DMA register %x: commands go through the input FIFO", o);
            if (o >= 0x800 && front == R::Front::kNone && o != R::kDFifoDis) return fail("write of Delta register %x without a Delta", o);
            if (raster == R::Raster::k300sx && front == R::Front::kNone && o == G::kFifoDiscon) return fail("FIFODis of a 300SX alone");
            mx[0].ctl[o / 4] = v;
            return;
        }
        if (!n && o < 0x1000) {
            gctl[o / 4] = v;
            if (o == G::kDmaCount && v) run(gctl[G::kDmaAddress / 4], v);
            return;
        }
        if (raster == R::Raster::k300sx && front == R::Front::kNone && o == R::kVtgModeCtl) return fail("VTGModeCtl of a 300SX alone");
        mx[n].ctl[o / 4] = v;
        if (n != dac_mx && ((o >= R::kRdWriteAddr && o <= R::kRdIndexData) || o == R::kTiIndexData)) return fail("RAMDAC access through MX %u at %x", n, o);
        if (o == R::kRdWriteAddr) pal_index = v & 255, pal_step = 0, pal_rgb = 0, ti_index = static_cast<uint8_t>(v);
        if (o == R::kTiIndexData) {
            if (!tvp()) return fail("TI indexed data written on an IBM RAMDAC");
            ti_write(ti_index, static_cast<uint8_t>(v));
        }
        if (tvp() && o == R::kRdIndexData) return fail("IBM indexed data written on a TVP");
        if (o == R::kRdData) {
            pal_rgb = pal_rgb << 8 | (v & 255);
            if (++pal_step == 3) palette[pal_index] = pal_rgb & 0xffffff, pal_index = (pal_index + 1) & 255, pal_step = 0, pal_rgb = 0;
        }
        if (o == R::kRdIndexData) rd[(mx[n].ctl[R::kRdIndexHigh / 4] << 8 | mx[n].ctl[R::kRdIndexLow / 4]) & 0x3ff] = static_cast<uint8_t>(v);
    }

    // --- logical command DMA: words through the page table ---
    uint32_t bus_read(uint32_t pa) {
        if (pa < bus_pa || pa - bus_pa + 4ull > bus_bytes) return fail("bus read at %x", pa), 0;
        uint32_t v;
        memcpy(&v, bus + (pa - bus_pa), 4);
        return abi::le32_to_cpu(v);
    }
    void run(uint32_t la, uint32_t n) {
        if (gctl[R::kGCommandMode / 4] != R::kCommandMode) return fail("DMA in command mode %x", gctl[R::kGCommandMode / 4]);
        const uint32_t entries = gctl[R::kGPageTableLength / 4] * 1024, table = gctl[R::kGPageTableAddr / 4];
        std::vector<uint8_t> batch(size_t{n} * 4);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t at = la + 4 * i, page = at >> R::kPageShift;
            if (page >= entries) return fail("logical address %x past the page table of %u entries", at, entries);
            const uint32_t pte = bus_read(table + page * 4);
            if ((pte & R::kPteFlags) != R::kPteFlags) return fail("page table entry %x of page %u", pte, page);
            const uint32_t w = abi::cpu_to_le32(bus_read((pte & ~0xfffu) | (at & 0xfffu)));
            memcpy(&batch[size_t{i} * 4], &w, 4);
        }
        ++batches, words += n;
        glint::run_stream(batch.data(), n, [this](uint32_t t, uint32_t v) { exec(t, v); },
                          [this](const char* m, uint32_t a, uint32_t b) { fail(m, a, b); });
    }

    // The Gamma takes BroadcastMask, its interrupt and the Delta unit, the rest goes to the MX of the mask
    // Tags of the MX's texture unit and scanline interleave that the X driver never writes to a 500TX or 300SX, and
    // the 500TX's PixelSize, pattern RAM and texture download the 300SX lacks (500TX PRM appendix E)
    bool has_tag(uint32_t t) const {
        if (raster == R::Raster::kMx) return true;
        if (t == R::kScanlineOwnership || t == R::kChromaTestMode || t == R::kLbWindowOffset || (t >= R::kTxBaseAddr0 && t < R::kTxBaseAddr0 + R::kTxBaseAddrs))
            return false;
        return raster != R::Raster::k300sx || (t != R::kPixelSize && t != R::kPatternRamMode && t != G::kTextureDownloadOffset);
    }
    void exec(uint32_t t, uint32_t v) {
        const bool gamma_tag = t == R::kBroadcastMask || t == R::kCommandInterrupt || (t >= R::kPointMode && t <= R::kMaterialMode);
        if (gamma_tag && front != R::Front::kGamma) return fail("Gamma tag %x without a Gamma", t);
        if (t >= G::kV0Float && t <= G::kDrawTriangle && front == R::Front::kNone) return fail("Delta tag %x without a Delta", t);
        if (!has_tag(t)) return fail("tag %x the rasterizer has not", t);
        if (t == R::kBroadcastMask) {
            if (!v || v >> nmx) fail("broadcast mask %x", v);
            bmask = v & ((1u << nmx) - 1);
            return;
        }
        if (t == R::kCommandInterrupt) return (void)++interrupts;
        if (t >= R::kPointMode && t <= R::kMaterialMode) {
            gtag[t] = v, gmode_set |= 1ull << (t - R::kPointMode);
            return;
        }
        if (t >= G::kV0Float && t <= G::kDrawTriangle) {
            gtag[t] = v;
            if (t == G::kDrawTriangle && front == R::Front::kDelta) return delta_triangle(v);
            if (t == G::kDrawTriangle)
                for (uint32_t k = 0; k < nmx; ++k)
                    if (bmask >> k & 1) triangle(k, v);
            return;
        }
        for (uint32_t k = 0; k < nmx; ++k)
            if (bmask >> k & 1) mx_exec(k, t, v);
    }
    void mx_exec(uint32_t k, uint32_t t, uint32_t v) {
        Mx& m = mx[k];
        m.tag[t] = v;
        switch (t) {
        case G::kSync:
            if (!(m.tag[G::kFilterMode] & R::kFilterSyncTag)) fail("Sync without FilterMode");
            m.out.push_back(G::kSync);
            if (m.tag[G::kFilterMode] & 0x800) m.out.push_back(v);
            break;
        case G::kRender: render(k, v); break;
        case G::kContinueNewSub:
            if (!m.dda_live) return fail("ContinueNewSub without a trapezoid before");
            m.dda.new_sub([&m](uint32_t g) { return m.tag[g]; }), dda_run(k, v);
            break;
        case G::kTextureData: {
            const uint32_t at = m.tag[G::kLbWindowBase] + m.tag[G::kTextureDownloadOffset]++;
            if (at >= m.lb.size()) return fail("texture download to local buffer pixel %x", at);
            m.lb[at] = v, ++texels;
            break;
        }
        default: break;
        }
    }

    // --- addressing ---
    uint32_t pp_width(uint32_t mode) {
        const uint32_t code = mode & 0x1ff;
        for (uint32_t i = 0; i < sizeof(R::kMxPp) / sizeof(R::kMxPp[0]); ++i)
            if (R::kMxPp[i] >= 0 && static_cast<uint32_t>(R::kMxPp[i]) == code) return 32 * i;
        return fail("partial products %x", code), 32;
    }
    // Rows of each MX: ScanlineOwnership enable and the parity (X driver: 1 for the first, 5 for the second)
    bool owns(uint32_t k, int y) {
        if (nmx == 1) return true;
        const uint32_t so = mx[k].tag[R::kScanlineOwnership];
        if (!(so & 1)) return fail("MX %u without scanline ownership", k), false;
        return static_cast<uint32_t>(y & 1) == (so >> 2 & 1);
    }
    uint32_t local_row(int y) const { return nmx == 2 ? static_cast<uint32_t>(y) >> 1 : static_cast<uint32_t>(y); }
    uint32_t cpp(uint32_t k) {
        if (raster == R::Raster::k300sx) {
            const uint32_t sel = mx[k].ctl[R::kFbModeSel / 4] & 0xfff;
            if (sel != R::kSxFbModeSel8 && sel != R::kSxFbModeSel16 && sel != R::kSxFbModeSel32) fail("300SX FBModeSel %x", sel);
            return sel == R::kSxFbModeSel8 ? 1 : sel == R::kSxFbModeSel16 ? 2 : 4;
        }
        const uint32_t s = mx[k].tag[R::kPixelSize];
        if (s > 2) fail("pixel size %u", s);
        return s == 0 ? 4 : s == 1 ? 2 : 1;
    }
    // MX k's byte at local address a in the aperture: rows of the GMultGLINTAperture product, alternating MX
    uint64_t aperture(uint32_t k, uint64_t a) {
        if (nmx == 1) return a;
        const uint32_t ap = gctl[R::kGMultGlintAperture / 4], post = ap >> 7 & 7, pe = ap >> 3 & 15;
        const uint32_t odd = ap & 4 ? 0x10 | (pe & 0xd) : pe, row = odd << post << 3, stride = 1024u << (ap & 3);
        if (!row || row > stride) return fail("aperture product of %u bytes for a %u byte span", row, stride), 0;
        return (2 * (a / row) + k) * stride + a % row;
    }
    uint64_t fb_at(uint32_t k, int x, int y, uint32_t n) {
        const uint32_t mode = mx[k].tag[G::kFbReadMode];
        if (nmx == 2 && (mode & R::kFbScanline2) == 0) fail("frame buffer of two MX without scanline interleave");
        return aperture(k, (uint64_t{mx[k].tag[G::kFbWindowBase]} + uint64_t{local_row(y)} * pp_width(mode) + uint32_t(x)) * n);
    }
    uint32_t load(uint64_t at, uint32_t n) {
        if (at + n > fb_bytes) return fail("read at %x", static_cast<uint32_t>(at)), 0;
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v |= uint32_t{vram[at + i]} << 8 * i;
        return v;
    }
    void store(uint64_t at, uint32_t v, uint32_t n) {
        if (at + n > fb_bytes) return fail("write at %x", static_cast<uint32_t>(at));
        for (uint32_t i = 0; i < n; ++i) vram[at + i] = static_cast<uint8_t>(v >> 8 * i);
    }
    static uint32_t pattern(uint32_t v, uint64_t at) { // 32 bit patterns over memory: each byte takes the byte of its address
        const uint32_t r = 8 * static_cast<uint32_t>(at & 3);
        return r ? v >> r | v << (32 - r) : v;
    }
    uint64_t* lb_at(uint32_t k, int x, int y) {
        Mx& m = mx[k];
        const uint32_t mode = m.tag[G::kLbReadMode];
        if (nmx == 2 && !(mode & R::kLbScanline2)) fail("local buffer of two MX without scanline interleave");
        const uint64_t at = m.tag[G::kLbWindowBase] + uint64_t{local_row(y)} * pp_width(mode) + uint32_t(x);
        if (at >= m.lb.size()) return fail("local buffer pixel %x", static_cast<uint32_t>(at)), &m.lb[0];
        return &m.lb[at];
    }

    // --- trapezoids: block fills, copies, local buffer fills ---
    void render(uint32_t k, uint32_t cmd) {
        Mx& m = mx[k];
        auto& t = m.tag;
        if ((cmd & (3u << 6)) != G::kRenderTrapezoid) return fail("render %x: only trapezoids", cmd);
        m.dda_live = false;
        if ((t[G::kColorDdaMode] & 3) == 3) return dda_render(k, cmd);
        if (cmd & (G::kRenderSubPixel | G::kRenderTexture | G::kRenderFog)) return fail("render %x without the Delta unit", cmd);
        if (!!(t[G::kRasterizerMode] & R::kRmMultiGlint) != (nmx == 2)) return fail("RasterizerMode %x with %u MX", t[G::kRasterizerMode], nmx);
        if (t[G::kdXDom] || t[G::kdXSub] || (t[G::kdY] != 1u << 16 && t[G::kdY] != 0xffffu << 16)) return fail("trapezoid slopes %x %x", t[G::kdXDom], t[G::kdY]);
        const int x0 = static_cast<int16_t>(t[G::kStartXDom] >> 16), x1 = static_cast<int16_t>(t[G::kStartXSub] >> 16);
        const int y0 = static_cast<int16_t>(t[G::kStartY] >> 16), h = static_cast<int>(t[G::kCount]), dy = t[G::kdY] == 1u << 16 ? 1 : -1;
        const int ylast = y0 + dy * (h - 1);
        if (x0 < 0 || x1 > static_cast<int>(R::kMxMaxCoord) + 1 || x0 > x1 || std::min(y0, ylast) < 0 || std::max(y0, ylast) > static_cast<int>(R::kMxMaxCoord))
            return fail("trapezoid to %u, %u", static_cast<uint32_t>(x1), static_cast<uint32_t>(std::max(y0, ylast)));
        const bool fast = cmd & G::kRenderFastFill, span = cmd & R::kRenderSpan;
        const uint32_t n4 = cpp(k);
        if (raster == R::Raster::k300sx && (span || (fast && n4 > 2))) return fail("render %x on a 300SX at %u bytes per pixel", cmd, n4);
        if (!fast && (t[G::kFbWriteMode] & 1)) {
            // fragments of a constant colour or of the source, no Delta unit (sx_accel.c fills and copies)
            const uint32_t mask = t[G::kFbHardwareWriteMask] & t[G::kFbSoftwareWriteMask], cdda = t[G::kColorDdaMode] & 3;
            const bool src = t[G::kFbReadMode] & R::kFbReadSrc;
            if (src == (cdda == 1) || (!src && cdda != 1) || (t[G::kLogicalOpMode] & 1 && (t[G::kLogicalOpMode] & 0x1f) != (G::kLogicOpEnable | 3u << 1)) ||
                (t[G::kLbWriteMode] & 1) || (t[G::kDepthMode] & 1) || (t[G::kAlphaBlendMode] & 1) || (t[G::kDitherMode] & 1) || (t[G::kTextureAddressMode] & 1) || (t[G::kFogMode] & 1))
                return fail("trapezoid of fragments without the Delta unit: ColorDDAMode %x, FBReadMode %x", t[G::kColorDdaMode], t[G::kFbReadMode]);
            if (!src && n4 != 4) return fail("constant colour at %u bytes per pixel", n4);
            const int64_t delta = static_cast<int32_t>(t[G::kFbSourceOffset]);
            const uint32_t pitch = pp_width(t[G::kFbReadMode]);
            src ? ++copies : ++fills;
            for (int j = 0; j < h; ++j) {
                const int y = y0 + dy * j;
                if (!owns(k, y)) continue;
                for (int x = x0; x < x1; ++x) {
                    const int64_t to = int64_t{t[G::kFbWindowBase]} + int64_t{local_row(y)} * pitch + x, from = to + delta;
                    if (src && from < 0) return fail("copy from before the memory");
                    const uint64_t d = aperture(k, static_cast<uint64_t>(to) * n4);
                    const uint32_t old = load(d, n4), mk = pattern(mask, d);
                    const uint32_t v = src ? load(aperture(k, static_cast<uint64_t>(from) * n4), n4) : t[G::kConstantColor];
                    store(d, (old & ~mk) | (v & mk), n4), ++pixels;
                }
            }
            return;
        }
        if (!fast) {
            if (t[G::kFbWriteMode] & 1) return fail("trapezoid of fragments without the Delta unit");
            if (!(t[G::kLbWriteMode] & 1)) return fail("local buffer fill without local buffer writes");
            if ((t[G::kDepthMode] & 0xc) != 8 && (t[G::kDepthMode] & 1)) return fail("local buffer fill with DepthMode %x", t[G::kDepthMode]);
            ++lb_fills;
            for (int j = 0; j < h; ++j)
                if (owns(k, y0 + dy * j))
                    for (int x = x0; x < x1; ++x) (void)depth_stencil(k, 0, x, y0 + dy * j, true);
            return;
        }
        if (!(t[G::kFbWriteMode] & 1)) return fail("fill without frame buffer writes");
        const uint32_t mask = t[G::kFbHardwareWriteMask] & t[G::kFbSoftwareWriteMask];
        if (!span) {
            if (t[G::kFbReadMode] & (R::kFbReadSrc | R::kFbReadDst)) return fail("block fill with frame buffer reads %x", t[G::kFbReadMode]);
            if (t[G::kLogicalOpMode] & 1) return fail("block fill with a logic op");
            ++fills;
            for (int j = 0; j < h; ++j) {
                const int y = y0 + dy * j;
                if (!owns(k, y)) continue;
                for (int x = x0; x < x1; ++x) {
                    const uint64_t at = fb_at(k, x, y, n4);
                    const uint32_t old = load(at, n4), mk = pattern(mask, at);
                    store(at, (old & ~mk) | (pattern(t[G::kFbBlockColor], at) & mk), n4), ++pixels;
                }
            }
            return;
        }
        if (!(t[G::kFbReadMode] & R::kFbReadSrc) || (t[G::kLogicalOpMode] & 0x1f) != (G::kLogicOpEnable | 3u << 1)) return fail("span copy %x %x", t[G::kFbReadMode], t[G::kLogicalOpMode]);
        ++copies;
        // left to right within a span (X driver: ONLY_LEFT_TO_RIGHT_BITBLT), the source at a pixel offset of the MX
        const int64_t delta = static_cast<int32_t>(t[G::kFbSourceOffset]);
        const uint32_t pitch = pp_width(t[G::kFbReadMode]);
        for (int j = 0; j < h; ++j) {
            const int y = y0 + dy * j;
            if (!owns(k, y)) continue;
            for (int x = x0; x < x1; ++x) {
                const int64_t to = int64_t{t[G::kFbWindowBase]} + int64_t{local_row(y)} * pitch + x, from = to + delta;
                if (from < 0) return fail("copy from before the memory");
                const uint64_t d = aperture(k, static_cast<uint64_t>(to) * n4), s = aperture(k, static_cast<uint64_t>(from) * n4);
                const uint32_t old = load(d, n4), mk = pattern(mask, d);
                store(d, (old & ~mk) | (load(s, n4) & mk), n4), ++pixels;
            }
        }
    }

    // --- 3D ---
    struct Rgba {
        double c[4];
    };
    static Rgba argb(uint32_t v) { return {{(v >> 16 & 255) / 255.0, (v >> 8 & 255) / 255.0, (v & 255) / 255.0, (v >> 24) / 255.0}}; }
    static int wrap(int v, int size, uint32_t mode) {
        switch (mode) {
        case R::kWrapRepeat: return ((v % size) + size) % size;
        case R::kWrapMirror: {
            const int p = ((v % (2 * size)) + 2 * size) % (2 * size);
            return p < size ? p : 2 * size - 1 - p;
        }
        default: return std::clamp(v, 0, size - 1);
        }
    }
    struct Unit {
        uint32_t wl = 0, hl = 0, swrap = 0, twrap = 0, min = 0, levels = 1;
        bool mag_linear = false;
    };
    // Level l of the map: rows of its width from TxBaseAddr l, one texel per local buffer pixel
    Rgba texel(uint32_t k, const Unit& u, uint32_t l, int x, int y) {
        const int w = std::max((1 << u.wl) >> l, 1), h = std::max((1 << u.hl) >> l, 1);
        x = wrap(x, w, u.swrap), y = wrap(y, h, u.twrap);
        const uint64_t at = (mx[k].tag[R::kTxBaseAddr0 + l] >> R::kTxBaseShift) + uint64_t(y) * w + uint32_t(x);
        if (at >= mx[k].lb.size()) return fail("texel at local buffer pixel %x", static_cast<uint32_t>(at)), Rgba{};
        return argb(static_cast<uint32_t>(mx[k].lb[at]));
    }
    Rgba filter(uint32_t k, const Unit& u, uint32_t l, double s, double t, bool linear) {
        s /= 1 << l, t /= 1 << l;
        if (!linear) return texel(k, u, l, static_cast<int>(std::floor(s)), static_cast<int>(std::floor(t)));
        const double x = s - 0.5, y = t - 0.5;
        const int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
        const double fx = x - x0, fy = y - y0;
        Rgba r{};
        for (int i = 0; i < 4; ++i) {
            const Rgba c = texel(k, u, l, x0 + (i & 1), y0 + (i >> 1));
            for (int c4 = 0; c4 < 4; ++c4) r.c[c4] += c.c[c4] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        return r;
    }
    // Per pixel level of detail as GL describes it
    Rgba sample(uint32_t k, const Unit& u, double s, double t, double lambda) {
        if (lambda <= 0 || u.min < 2) return filter(k, u, 0, s, t, lambda <= 0 ? u.mag_linear : (u.min & 1));
        const bool linear = u.min == 4 || u.min == 5, mip_linear = u.min == 3 || u.min == 5;
        const uint32_t last = u.levels - 1;
        if (!mip_linear) return filter(k, u, std::min(static_cast<uint32_t>(std::max(std::ceil(lambda + 0.5) - 1, 0.0)), last), s, t, linear);
        const uint32_t a = std::min(static_cast<uint32_t>(std::floor(lambda)), last), b = std::min(a + 1, last);
        const double fr = a == last ? 0 : lambda - std::floor(lambda);
        const Rgba ca = filter(k, u, a, s, t, linear), cb = filter(k, u, b, s, t, linear);
        Rgba r;
        for (int c = 0; c < 4; ++c) r.c[c] = ca.c[c] * (1 - fr) + cb.c[c] * fr;
        return r;
    }
    Unit unit(uint32_t k) {
        auto& t = mx[k].tag;
        Unit u;
        const uint32_t tam = t[G::kTextureAddressMode], trm = t[G::kTextureReadMode], tcm = t[G::kTextureColorMode];
        if (!(tam & R::kTamEnable) || !(trm & R::kTrmEnable) || !(tcm & R::kTcmEnable) || !(t[R::kTextureFilterMode] & R::kTfmEnable))
            fail("texture units off with a textured primitive");
        if ((trm & (7u << 9)) != R::kTrmDepth32 || !(trm & R::kTrm2D) || t[R::kTextureFormat] != R::kTexFormatRgba) fail("texture of read mode %x format %x", trm, t[R::kTextureFormat]);
        u.wl = trm >> R::kTrmWidthShift & 15, u.hl = trm >> R::kTrmHeightShift & 15;
        if ((tam >> R::kTamWidthShift & 15) != u.wl || (tam >> R::kTamHeightShift & 15) != u.hl || u.wl > 11 || u.hl > 11) fail("texture sizes %x %x", tam, trm);
        u.swrap = trm >> R::kTrmUWrapShift & 3, u.twrap = trm >> R::kTrmVWrapShift & 3;
        if (u.swrap != (tam >> R::kTamSWrapShift & 3) || u.twrap != (tam >> R::kTamTWrapShift & 3) || u.swrap == 3 || u.twrap == 3) fail("wrap modes %x %x", tam, trm);
        u.mag_linear = trm & R::kTrmMagLinear, u.min = trm >> R::kTrmMinShift & 7;
        if (u.min > 5 || (u.min >= 2) != !!(trm & R::kTrmMipmap) || (u.min >= 2) != !!(tam & R::kTamLod)) fail("filters of read mode %x", trm);
        if ((tcm & (7u << 7)) != R::kTcmRgba || (tcm & 0x70)) fail("texture colour mode %x", tcm);
        if (u.min >= 2) // the levels whose base addresses differ
            for (u.levels = 1; u.levels < R::kTxBaseAddrs && t[R::kTxBaseAddr0 + u.levels] != t[R::kTxBaseAddr0 + u.levels - 1]; ++u.levels) {}
        return u;
    }

    // Depth and stencil in the local buffer; reg: depth from the Depth register (fills)
    bool depth_stencil(uint32_t k, double z, int x, int y, bool reg) {
        auto& t = mx[k].tag;
        const uint32_t dm = t[G::kDepthMode], sm = t[G::kStencilMode], fmt = t[G::kLbReadFormat];
        if (!(dm & 1) && !(sm & 1)) return true;
        if (t[G::kLbWriteFormat] != fmt) fail("local buffer read and write formats %x %x", fmt, t[G::kLbWriteFormat]);
        const bool z24 = (fmt & 3) == R::kLbfDepth24;
        if ((fmt & 3) > 1 || (z24 && (fmt & ~3u) != (R::kLbfStencil8 | R::kLbfStencilPos24)) || (!z24 && fmt)) fail("local buffer format %x", fmt);
        if (!(t[G::kLbReadMode] & R::kLbReadDst)) return fail("depth or stencil without local buffer reads"), false;
        uint64_t* p = lb_at(k, x, y);
        const uint32_t old = static_cast<uint32_t>(*p), zmask = z24 ? 0xffffffu : 0xffffu;
        const uint32_t nz = reg ? t[G::kDepth] & zmask : static_cast<uint32_t>(std::clamp(z, 0.0, 1.0) * zmask + 0.5);
        if (!reg && (dm & 0xc)) fail("depth source %x for fragments", dm);
        const bool zpass = !(dm & 1) || glint::compare(dm >> R::kDepthFuncShift, nz, old & zmask);
        uint32_t nv = old;
        bool spass = true;
        if (sm & 1) {
            if (!z24 || (sm & (0x1fu << 15)) != R::kStencilWidth8) fail("stencil mode %x of format %x", sm, fmt);
            const uint32_t sd = t[G::kStencilData], ref = sd & 255, mask = sd >> 8 & 255, wmask = sd >> 16 & 255, s = old >> 24;
            spass = glint::compare(sm >> R::kStencilFuncShift, ref & mask, s & mask);
            const uint32_t op = (spass ? (zpass ? sm >> R::kStencilPassShift : sm >> R::kStencilZFailShift) : sm >> R::kStencilFailShift) & 7;
            uint32_t ns = s;
            switch (op) {
            case 0: break;
            case 1: ns = 0; break;
            case 2: ns = ref; break;
            case 3: ns = s < 255 ? s + 1 : 255; break;
            case 4: ns = s ? s - 1 : 0; break;
            case 5: ns = ~s & 255; break;
            default: fail("stencil operation %u", op);
            }
            nv = (nv & 0xffffffu) | ((s & ~wmask) | (ns & wmask)) << 24;
        }
        if ((dm & 1) && zpass && spass && (dm & R::kDepthWrite)) nv = (nv & ~zmask) | nz;
        if ((t[G::kLbWriteMode] & 1) && nv != old) *p = (*p & ~uint64_t{0xffffffffu}) | nv;
        return zpass && spass;
    }

    void fragment(uint32_t k, int x, int y, const glint::Vtx& p, double lambda, const Unit& u, bool tex, bool fog) {
        auto& t = mx[k].tag;
        double c[4] = {p.c[0], p.c[1], p.c[2], p.c[3]};
        if (tex) {
            const Rgba tx = sample(k, u, p.s[0][0], p.s[0][1], lambda), e = argb(t[R::kTextureEnvColor]);
            if (dbg && dbg(x, y))
                fprintf(stderr, "DBG %d,%d st %.4f %.4f lambda %.3f tex %.3f %.3f %.3f %.3f c %.3f %.3f %.3f %.3f\n", x, y, p.s[0][0], p.s[0][1], lambda,
                        tx.c[0], tx.c[1], tx.c[2], tx.c[3], c[0], c[1], c[2], c[3]);
            const uint32_t op = t[G::kTextureColorMode] & 0xe;
            for (int i = 0; i < 3; ++i)
                c[i] = op == R::kTcmModulate ? c[i] * tx.c[i] : op == R::kTcmDecal ? c[i] * (1 - tx.c[3]) + tx.c[i] * tx.c[3]
                       : op == R::kTcmBlend  ? c[i] * (1 - tx.c[i]) + e.c[i] * tx.c[i]
                                             : tx.c[i];
            c[3] = op == R::kTcmDecal ? c[3] : op == R::kTcmReplace ? tx.c[3] : c[3] * tx.c[3];
        }
        if (fog) {
            const Rgba fc = argb(t[G::kFogColor]);
            const double f = std::clamp(p.f, 0.0, 1.0);
            for (int i = 0; i < 3; ++i) c[i] = c[i] * f + fc.c[i] * (1 - f);
        }
        uint32_t c8[4];
        for (int i = 0; i < 4; ++i) c8[i] = static_cast<uint32_t>(std::clamp(c[i], 0.0, 1.0) * 255 + 0.5);
        const uint32_t at_mode = t[G::kAlphaTestMode];
        if ((at_mode & 1) && !glint::compare(at_mode >> R::kAlphaFuncShift, c8[3], at_mode >> R::kAlphaRefShift & 255)) return;
        if (!depth_stencil(k, p.z, x, y, false)) return;
        if (!(t[G::kFbWriteMode] & 1)) return;
        const uint64_t at = fb_at(k, x, y, 4);
        const uint32_t old = load(at, 4), fbr = t[G::kFbReadMode];
        double s[4], d[4] = {(old >> 16 & 255) / 255.0, (old >> 8 & 255) / 255.0, (old & 255) / 255.0, (old >> 24) / 255.0};
        for (int i = 0; i < 4; ++i) s[i] = c8[i] / 255.0;
        const uint32_t ab = t[G::kAlphaBlendMode];
        if (ab & 1) {
            if (!(fbr & R::kFbReadDst)) fail("blending without destination reads");
            if ((ab & 0xf00) || !(ab & R::kAbRgb)) fail("alpha blend mode %x", ab);
            const double o[4] = {s[0], s[1], s[2], s[3]};
            auto factor = [&](uint32_t code, bool src, int i) {
                switch (code) {
                case 0: return 0.0;
                case 1: return 1.0;
                case 2: return src ? d[i] : o[i];
                case 3: return src ? 1 - d[i] : 1 - o[i];
                case 4: return o[3];
                case 5: return 1 - o[3];
                case 6: return d[3];
                case 7: return 1 - d[3];
                default:
                    if (code == 8 && src) return i == 3 ? 1.0 : std::min(o[3], 1 - d[3]);
                    fail("blend factor %u", code);
                    return 0.0;
                }
            };
            for (int i = 0; i < 4; ++i)
                s[i] = std::min(o[i] * factor(ab >> R::kAbSrcShift & 15, true, i) + d[i] * factor(ab >> R::kAbDstShift & 7, false, i), 1.0);
        }
        auto q = [](double v) { return static_cast<uint32_t>(std::clamp(v, 0.0, 1.0) * 255 + 0.5); };
        uint32_t px = q(s[3]) << 24 | q(s[0]) << 16 | q(s[1]) << 8 | q(s[2]);
        if (t[G::kLogicalOpMode] & 1) {
            if (!(fbr & R::kFbReadDst)) fail("logic op without destination reads");
            px = glint::rop(t[G::kLogicalOpMode] >> 1 & 15, px, old);
        }
        const uint32_t mask = t[G::kFbHardwareWriteMask] & t[G::kFbSoftwareWriteMask];
        if (dbg && dbg(x, y)) fprintf(stderr, "DBG old %08x new %08x mask %08x\n", old, px, mask);
        store(at, (old & ~mask) | (px & mask), 4), ++pixels;
    }

    // Gouraud trapezoids of the rasterizer's DDA (500TX PRM 5.3): from the host's setup or the Delta's
    bool from_delta = false; // the Delta sends the Render
    void dda_render(uint32_t k, uint32_t cmd) {
        Mx& m = mx[k];
        auto& t = m.tag;
        if (!(cmd & G::kRenderSubPixel) || (cmd & (G::kRenderTexture | G::kRenderFastFill | R::kRenderSpan))) return fail("Gouraud render %x", cmd);
        if (!!(cmd & G::kRenderFog) != !!(t[G::kFogMode] & 1)) return fail("render %x with FogMode %x", cmd, t[G::kFogMode]);
        if (!!(t[G::kRasterizerMode] & R::kRmMultiGlint) != (nmx == 2)) return fail("RasterizerMode %x with %u MX", t[G::kRasterizerMode], nmx);
        if (raster != R::Raster::k300sx && t[R::kPixelSize] != 0) return fail("triangles at pixel size %u", t[R::kPixelSize]);
        if (raster == R::Raster::k300sx && cpp(k) != 4) return fail("triangles on a 300SX at %u bytes per pixel", cpp(k));
        if ((t[G::kDitherMode] & 0x3e) || !(t[G::kDitherMode] & R::kDitherRgb)) return fail("DitherMode %x", t[G::kDitherMode]);
        if (t[G::kTextureAddressMode] & 1) return fail("texture addresses without a texture render");
        const uint32_t rm = t[G::kRasterizerMode] >> 4 & 3, bias = (rm == 1 ? 0x8000u : rm == 2 ? 0x7fffu : 0u) + (from_delta ? fb::glint::kSetupBias : 0u);
        if (k == 0) ++triangles;
        m.dda.load([&t](uint32_t g) { return t[g]; }, bias), m.dda_live = true;
        dda_run(k, t[G::kCount]);
    }
    void dda_run(uint32_t k, uint32_t count) {
        auto& t = mx[k].tag;
        const bool fog = t[G::kFogMode] & 1;
        const double zmax = (t[G::kLbReadFormat] & 3) == R::kLbfDepth24 ? 16777215.0 : 65535.0;
        const uint32_t sm = t[G::kScissorMode], ss = t[G::kScreenSize];
        int x0 = 0, y0 = 0, x1 = static_cast<int>(R::kMxMaxCoord) + 1, y1 = x1;
        if (sm & G::kScissorScreen) x1 = std::min<int>(x1, ss & 0xffff), y1 = std::min<int>(y1, ss >> 16);
        if (sm & G::kScissorUser) {
            x0 = std::max<int>(x0, t[G::kScissorMinXY] & 0xffff), y0 = std::max<int>(y0, t[G::kScissorMinXY] >> 16);
            x1 = std::min<int>(x1, t[G::kScissorMaxXY] & 0xffff), y1 = std::min<int>(y1, t[G::kScissorMaxXY] >> 16);
        }
        // the integer parts of colour and depth, fog as a fraction
        mx[k].dda.run(count, [&](int x, int y, const int64_t* v) {
            if (x < x0 || x >= x1 || y < y0 || y >= y1 || !owns(k, y)) return;
            glint::Vtx p{};
            for (int i = 0; i < 4; ++i) p.c[i] = static_cast<double>(v[i] >> 15) / 255;
            p.z = static_cast<double>(v[4] >> 16) / zmax, p.f = static_cast<double>(v[5]) / (1 << 22);
            if (dbg && dbg(x, y))
                fprintf(stderr, "DBG %d,%d DDA z %lld r %lld g %lld b %lld a %lld f %lld\n", x, y, static_cast<long long>(v[4] >> 16), static_cast<long long>(v[0] >> 15),
                        static_cast<long long>(v[1] >> 15), static_cast<long long>(v[2] >> 15), static_cast<long long>(v[3] >> 15), static_cast<long long>(v[5]));
            fragment(k, x, y, p, 0, Unit{}, false, fog);
        });
    }
    // The GLINT Delta: DeltaMode bits as the Gamma's (Gamma PRM 11), the rasterizer's registers of setup.h, nearly a
    // half added to the start coordinates as behind the Gamma (RasterizerMode 0); how the Delta does it is not documented
    void delta_triangle(uint32_t cmd) {
        const uint32_t dm = gtag[G::kDeltaMode];
        if (!!(dm & R::kDeltaTargetMx) != (raster != R::Raster::k300sx)) return fail("DeltaMode %x: target chip", dm);
        if (!(dm & G::kDeltaSubPixel) || !(dm & G::kDeltaSmooth) || (dm & G::kDeltaTexture) || (dm & (3u << 14)) || (dm & (1u << 12)) || (dm >> 16))
            return fail("DeltaMode %x", dm);
        if (!!(cmd & G::kRenderFog) != !!(dm & G::kDeltaFog) || (cmd & G::kRenderTexture)) return fail("Render %x and DeltaMode %x", cmd, dm);
        auto& t = mx[0].tag;
        if ((t[G::kDepthMode] & 1) && ((dm >> 2 & 3) == 2) != ((t[G::kLbReadFormat] & 3) == R::kLbfDepth24)) return fail("Delta depth %x for local buffer format %x", dm, t[G::kLbReadFormat]);
        if (t[G::kRasterizerMode] & (3u << 4)) return fail("RasterizerMode %x biased behind the Delta", t[G::kRasterizerMode]);
        fb::glint::SetupVtx v[3];
        auto f = [this](uint32_t g) { float x; memcpy(&x, &gtag[g], 4); return x; };
        for (uint32_t i = 0; i < 3; ++i) {
            const uint32_t s = G::kV0Float + i * 16 + G::kVsR;
            v[i] = fb::glint::SetupVtx{f(s + 5), f(s + 6), f(s + 7), {f(s), f(s + 1), f(s + 2), f(s + 3)}, f(s + 4)};
            if (!(std::fabs(v[i].x) <= 32767 && std::fabs(v[i].y) <= 32767)) return fail("vertex outside the Delta coordinate range");
        }
        fb::glint::TriSetup st;
        if (!fb::glint::setup_triangle(v, (dm >> 2 & 3) == 2 ? 16777215.0 : 65535.0, st)) return;
        const uint32_t what = fb::glint::kSetupColor | (dm & G::kDeltaDepth ? fb::glint::kSetupDepth : 0u) | (dm & G::kDeltaFog ? fb::glint::kSetupFog : 0u);
        from_delta = true;
        fb::glint::setup_regs(st, what, cmd, [this](uint32_t g, uint32_t x) { exec(g, x); });
        from_delta = false;
    }

    void triangle(uint32_t k, uint32_t cmd) {
        auto& t = mx[k].tag;
        const uint32_t dm = gtag[G::kDeltaMode];
        if ((cmd & (3u << 6)) != G::kRenderTrapezoid || !(cmd & G::kRenderSubPixel)) fail("DrawTriangle render %x", cmd);
        if (!(dm & R::kDeltaTargetMx) || !(dm & G::kDeltaSubPixel) || !(dm & G::kDeltaSmooth) || (dm & (3u << 14)) || (dm & (1u << 12)) || (dm >> 16))
            fail("DeltaMode %x", dm);
        for (uint32_t m : R::kGammaModes)
            if (!(gmode_set >> (m - R::kPointMode) & 1) || gtag[m]) fail("Gamma mode register %x not zero for Delta triangles", m);
        if (!!(cmd & G::kRenderTexture) != !!(dm & G::kDeltaTexture) || !!(cmd & G::kRenderFog) != !!(dm & G::kDeltaFog)) fail("Render %x and DeltaMode %x", cmd, dm);
        if (!!(t[G::kRasterizerMode] & R::kRmMultiGlint) != (nmx == 2)) fail("RasterizerMode %x with %u MX", t[G::kRasterizerMode], nmx);
        if ((t[G::kColorDdaMode] & 3) != 3) fail("ColorDDAMode %x", t[G::kColorDdaMode]);
        if (t[R::kPixelSize] != 0) fail("triangles at pixel size %u", t[R::kPixelSize]);
        if ((t[G::kDitherMode] & 0x3e) || !(t[G::kDitherMode] & R::kDitherRgb)) fail("DitherMode %x", t[G::kDitherMode]);
        if ((t[G::kDepthMode] & 1) && ((dm >> 2 & 3) == 2) != ((t[G::kLbReadFormat] & 3) == R::kLbfDepth24)) fail("Delta depth %x for local buffer format %x", dm, t[G::kLbReadFormat]);
        if (k == 0) ++triangles;
        glint::Vtx v[3];
        for (uint32_t i = 0; i < 3; ++i) v[i] = glint::vertex([this](uint32_t g) { float f; memcpy(&f, &gtag[g], 4); return static_cast<double>(f); }, G::kV0Float + i * 16, 0);
        for (const glint::Vtx& w : v)
            if (!(std::fabs(w.x) <= 32767 && std::fabs(w.y) <= 32767)) fail("vertex outside the Delta coordinate range");
        const bool tex = cmd & G::kRenderTexture, fog = cmd & G::kRenderFog;
        const Unit u = tex ? unit(k) : Unit{};
        const uint32_t sm = t[G::kScissorMode], ss = t[G::kScreenSize];
        int x0 = 0, y0 = 0, x1 = static_cast<int>(R::kMxMaxCoord) + 1, y1 = x1;
        if (sm & G::kScissorScreen) x1 = std::min<int>(x1, ss & 0xffff), y1 = std::min<int>(y1, ss >> 16);
        if (sm & G::kScissorUser) {
            x0 = std::max<int>(x0, t[G::kScissorMinXY] & 0xffff), y0 = std::max<int>(y0, t[G::kScissorMinXY] >> 16);
            x1 = std::min<int>(x1, t[G::kScissorMaxXY] & 0xffff), y1 = std::min<int>(y1, t[G::kScissorMaxXY] >> 16);
        }
        const double tw = 1 << u.wl, th = 1 << u.hl;
        glint::rasterize(v, x0, y0, x1, y1, tex ? 1 : 0, &tw, &th, [&](int x, int y, const glint::Vtx& p, const double* lambda) {
            if (owns(k, y)) fragment(k, x, y, p, lambda[0], u, tex, fog);
        });
    }
};

} // namespace emu
