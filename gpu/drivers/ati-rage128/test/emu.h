// Model of the ATI Rage 128 for host tests, from the register definitions of Mesa r128, xf86-video-r128 and the
// mesa-remeber DRM: the CCE ring behind the PCI GART and its packets, 2D fills, copies and colour expansion, the 3D
// engine with two texture combiners, fog, blending, stencil, depth and the alpha test, tiles, the PLL, DAC, cursor and
// the DDC lines of GPIO_MONID. It stands for the documented behaviour, not for a real card: sample positions, level of
// detail and precision are ideal, the tile layout is an arbitrary bijection, and what the sources leave open is rejected.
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
#include <map>
#include <set>
#include <string>
#include <vector>

namespace emu {

struct Card {
    enum : uint32_t {
        kClockCntlIndex = 0x08, kClockCntlData = 0x0c, kCrtcGenCntl = 0x50, kCrtcStatus = 0x5c, kGpioMonid = 0x68,
        kPaletteIndex = 0xb0, kPaletteData = 0xb4, kGenResetCntl = 0xf0, kConfigMemsize = 0xf8, kPciGartPage = 0x17c,
        kPcNguiCtlstat = 0x184, kPm4BufferOffset = 0x700, kPm4BufferCntl = 0x704, kPm4DlRptr = 0x710, kPm4DlWptr = 0x714,
        kPm4IwIndOff = 0x738, kPm4MicrocodeAddr = 0x7d4, kPm4MicrocodeDataH = 0x7dc, kPm4MicrocodeDataL = 0x7e0,
        kPm4MicroCntl = 0x7fc, kSrcPitchOffset = 0x1428, kDstPitchOffset = 0x142c, kSrcYX = 0x1434, kDstYX = 0x1438,
        kDstHeightWidth = 0x143c, kGuiMaster = 0x146c, kBrushBkgd = 0x1478, kBrushFrgd = 0x147c, kDstWidthHeight = 0x1598,
        kSrcFrgd = 0x15d8, kSrcBkgd = 0x15dc, kAuxScCntl = 0x1660, kDpCntl = 0x16c0, kDpDatatype = 0x16c4,
        kWriteMask = 0x16cc, kDefaultScBottomRight = 0x16e8, kScTopLeft = 0x16ec, kScBottomRight = 0x16f0, kGuiStat = 0x1740,
        kPcGuiCtlstat = 0x1748, kHostData0 = 0x17c0, kHostDataLast = 0x17e0, kScale3d = 0x1a00, kSetupCntl = 0x1bc4,
        kWindowXY = 0x1bcc, kDstPoC = 0x1c80, kGmcC = 0x1c84, kScTlC = 0x1c88, kScBrC = 0x1c8c, kZOff = 0x1c90,
        kZPitch = 0x1c94, kZSten = 0x1c98, kTexCntl = 0x1c9c, kMisc = 0x1ca0, kFogColor = 0x1cac, kPrimCntl = 0x1cb0,
        kPrimComb = 0x1cb4, kSizePitch = 0x1cb8, kPrimOff = 0x1cbc, kSecCntl = 0x1d00, kSecComb = 0x1d04, kSecOff = 0x1d08,
        kConstColor = 0x1d34, kPrimBorder = 0x1d38, kSecBorder = 0x1d3c, kStenRef = 0x1d40, kPlaneMask = 0x1d44,
        kVcFpuSetup = 0x71c, kRegs = 0x4000,
    };
    static constexpr uint32_t kTileBytes = 128, kTileLines = 64, kPage = 4096;

    std::vector<uint8_t> vram;
    uint8_t* dma = nullptr; // system memory at bus address dma_pa
    uint32_t dma_pa = 0, dma_bytes = 0;
    std::function<void(const std::string&)> error;
    bool trace = false;
    DdcSlave ddc;
    uint32_t ddc_sda = 1, ddc_scl = 2; // the pins of the monitor's port

    uint32_t reg[kRegs / 4] = {};
    uint32_t pll[64] = {};
    uint8_t dac[256][3] = {};
    uint32_t dac_index = 0, ucode_words = 0;
    bool in_ring = false;
    // pages the engine wrote that sit in the pixel cache; pages in the texture cache as they were read
    std::set<uint32_t> pc_dirty;
    std::map<uint32_t, std::vector<uint8_t>> tc_pages;
    uint64_t triangles = 0, pixels = 0, fills = 0, blits = 0, expands = 0, kicks = 0;

    // colour expansion from host data
    struct Expand {
        int x = 0, y = 0, w = 0, h = 0, col = 0, row = 0;
        uint32_t left = 0; // dwords still to come
    } ex;

    uint32_t R(uint32_t off) const { return reg[off / 4]; }
    void fail(const char* f, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
        char t[240];
        snprintf(t, sizeof(t), f, a, b, c);
        error(t);
    }
    // the CPU sees what the engine wrote: no lines in the pixel cache
    bool clean() const { return pc_dirty.empty(); }

    // --- registers ---
    bool gpio_line(uint32_t pin) const { return !(R(kGpioMonid) >> (16 + pin) & 1) || (R(kGpioMonid) >> pin & 1); }
    uint32_t read(uint32_t off) {
        if (off >= kRegs || (off & 3)) return fail("read of register %x", off), 0;
        switch (off) {
        case kGuiStat: return 64; // the model runs every command at once: an empty FIFO, idle
        case kPcNguiCtlstat: return R(off) & ~(1u << 31);
        case kClockCntlData: return pll[R(kClockCntlIndex) & 0x3f];
        case kCrtcStatus: return R(off) | 2u; // in the vertical blank
        case kGpioMonid: {
            uint32_t v = R(off) & ~(0xfu << 8);
            for (uint32_t p = 0; p < 4; ++p) {
                bool line = gpio_line(p);
                if (p == ddc_sda) line = line && ddc.line_sda();
                if (line) v |= 1u << (8 + p);
            }
            return v;
        }
        default: return R(off);
        }
    }
    uint8_t read8(uint32_t off) { return static_cast<uint8_t>(read(off & ~3u) >> (off & 3) * 8); }
    void write8(uint32_t off, uint8_t v) {
        if (off == kPaletteIndex) return void(dac_index = v);
        if (off != kClockCntlIndex) return fail("byte write of register %x", off);
        reg[off / 4] = (R(off) & ~0xffu) | v;
    }
    void write(uint32_t off, uint32_t v) {
        if (off >= kRegs || (off & 3)) return fail("write of register %x", off);
        switch (off) {
        case kClockCntlData:
            if (!(R(kClockCntlIndex) & 0x80)) return fail("PLL write without PLL_WR_EN");
            pll[R(kClockCntlIndex) & 0x3f] = (R(kClockCntlIndex) & 0x3f) == 3 ? v & ~(1u << 15) : v; // updates at once
            return;
        case kPaletteData:
            dac[dac_index][0] = static_cast<uint8_t>(v >> 16), dac[dac_index][1] = static_cast<uint8_t>(v >> 8), dac[dac_index][2] = static_cast<uint8_t>(v);
            dac_index = (dac_index + 1) & 255;
            return;
        case kGpioMonid:
            reg[off / 4] = v;
            ddc.update(gpio_line(ddc_scl), gpio_line(ddc_sda));
            return;
        case kPm4MicrocodeAddr: reg[off / 4] = v, ucode_words = 0; return;
        case kPm4MicrocodeDataH: reg[off / 4] = v; return;
        case kPm4MicrocodeDataL: reg[off / 4] = v, ++ucode_words; return;
        case kPm4DlWptr:
            reg[off / 4] = v;
            if (cce_running()) cce();
            return;
        case kPm4DlRptr:
            if (cce_running()) return fail("RPTR written while the CCE runs");
            reg[off / 4] = v;
            return;
        case kPcNguiCtlstat:
            reg[off / 4] = v;
            if (v & 0xff) pc_dirty.clear();
            return;
        default: poke(off, v);
        }
    }
    bool cce_running() const { return (R(kPm4MicroCntl) & 1u << 30) && (R(kPm4BufferCntl) >> 28) == 8; }

    void poke(uint32_t off, uint32_t v) {
        if (in_ring && (off < 0x1400 || (off >= 0x700 && off < 0x800)) && off != kPm4IwIndOff && off != kVcFpuSetup &&
            off != kAuxScCntl && off != kWindowXY)
            return fail("register %x in the ring", off);
        reg[off / 4] = v;
        if (off == kDstWidthHeight) fill(v);
        else if (off == kDstHeightWidth) operation(v);
        else if (off >= kHostData0 && off <= kHostDataLast) host_data(off, v);
        else if (off == kPcGuiCtlstat && (v & 3)) pc_dirty.clear();
        else if (off == kTexCntl && (v & 1u << 23)) tc_pages.clear();
    }

    // --- CCE: the ring behind the GART, packets 0, 1, 2 and 3 ---
    const uint8_t* system(uint32_t pa, uint32_t n) {
        if (pa < dma_pa || uint64_t{pa} + n > uint64_t{dma_pa} + dma_bytes) return fail("bus master read at %x", pa), nullptr;
        return dma + (pa - dma_pa);
    }
    static uint32_t le(const uint8_t* p) { return p[0] | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }
    // A GART address of the PCI GART: 4 KB pages through the table at PCI_GART_PAGE
    bool gart(uint32_t a, uint32_t& pa) {
        if (a >= 8192u * kPage) return fail("GART address %x beyond the table", a), false;
        const uint8_t* e = system(R(kPciGartPage) + (a / kPage) * 4, 4);
        if (!e) return false;
        pa = (le(e) & ~(kPage - 1)) + (a & (kPage - 1));
        return true;
    }
    bool gart_dword(uint32_t a, uint32_t& v) {
        uint32_t pa;
        if ((a & 3) || !gart(a, pa)) return false;
        const uint8_t* p = system(pa, 4);
        return p && (v = le(p), true);
    }
    void cce() {
        if (ucode_words != 256) return fail("CCE started with %u microcode words", ucode_words);
        if (R(kPciGartPage) & (kPage - 1)) return fail("PCI_GART_PAGE %x", R(kPciGartPage));
        const uint32_t base = R(kPm4BufferOffset), dw = 2u << (R(kPm4BufferCntl) & 0x3f);
        if (!(base & 0x02000000u) || (base & 0xfff)) return fail("PM4_BUFFER_OFFSET %x", base);
        const uint32_t ring = base & 0x01ffffffu, wptr = R(kPm4DlWptr);
        if (wptr >= dw) return fail("WPTR %u in a ring of %u dwords", wptr, dw);
        uint32_t at = R(kPm4DlRptr);
        auto next = [&](uint32_t& v) {
            if (at == wptr) return fail("packet beyond WPTR %u", wptr), false;
            if (!gart_dword(ring + at * 4, v)) return false;
            uint32_t shadow;
            if (at < 32 && gart_dword(ring + (dw + at) * 4, shadow) && shadow != v) return fail("ring dword %u without its copy past the end", at), false;
            at = (at + 1) & (dw - 1);
            return true;
        };
        in_ring = true;
        while (at != wptr) {
            uint32_t h;
            if (!next(h)) break;
            const uint32_t type = h >> 30, n = (h >> 16 & 0x3fff) + 1;
            bool ok = true;
            if (type == 0) {
                const bool one = h & 0x8000;
                uint32_t r = (h & 0x7fff) << 2;
                for (uint32_t k = 0; ok && k < n; ++k, r += one ? 0 : 4) {
                    uint32_t v;
                    ok = next(v);
                    if (ok) poke(r, v);
                }
            } else if (type == 1) {
                uint32_t a, b;
                ok = next(a) && next(b);
                if (ok) poke((h & 0x7ff) << 2, a), poke((h >> 11 & 0x7ff) << 2, b);
            } else if (type == 2) {
            } else {
                std::vector<uint32_t> p(n);
                for (uint32_t k = 0; ok && k < n; ++k) ok = next(p[k]);
                if (ok) packet3(h >> 8 & 0xff, p);
            }
            if (!ok) break;
        }
        in_ring = false;
        reg[kPm4DlRptr / 4] = at;
        ++kicks;
    }
    void packet3(uint32_t op, const std::vector<uint32_t>& p) {
        if (op != 0x23 || p.size() != 4) return fail("packet 3 opcode %x of %u dwords", op, static_cast<uint32_t>(p.size()));
        const uint32_t vb = p[0], count = p[1], fmt = p[2], cntl = p[3];
        if ((cntl & 0xf) != 4 || (cntl >> 4 & 3) != 2 || cntl >> 16 != count || !count || count % 3) return fail("primitive %x of %u vertices", cntl, count);
        if (vb & 31) return fail("vertex buffer at %x", vb);
        if (fmt & ~0x1c9u) return fail("vertex format %x", fmt);
        const uint32_t dwords = 3 + (fmt & 1 ? 1 : 0) + (fmt & 8 ? 1 : 0) + (fmt & 0x40 ? 1 : 0) + (fmt & 0x80 ? 2 : 0) + (fmt & 0x100 ? 2 : 0);
        if (!(fmt & 8)) return fail("vertices without a colour");
        std::vector<Vtx> v(count);
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t d[10] = {}, k = 0;
            for (uint32_t j = 0; j < dwords; ++j)
                if (!gart_dword(vb + (i * dwords + j) * 4, d[j])) return;
            Vtx& x = v[i];
            x.x = f32(d[k++]), x.y = f32(d[k++]), x.z = f32(d[k++]), x.w = fmt & 1 ? f32(d[k++]) : 1.0;
            x.argb = d[k++], x.spec = fmt & 0x40 ? d[k++] : 0xff000000u;
            if (fmt & 0x80) x.s[0] = f32(d[k]), x.t[0] = f32(d[k + 1]), k += 2;
            if (fmt & 0x100) x.s[1] = f32(d[k]), x.t[1] = f32(d[k + 1]), k += 2;
        }
        for (uint32_t i = 0; i < count; i += 3) triangle(&v[i], fmt);
    }
    static double f32(uint32_t b) {
        float f;
        memcpy(&f, &b, 4);
        return f;
    }

    // --- memory: linear rows, or tiles of 128 bytes by 64 lines in an arbitrary order of their bytes ---
    bool address(uint32_t base, uint32_t pitch, bool tiled, uint32_t bx, uint32_t y, uint64_t& at) {
        if (!tiled) return at = base + uint64_t{y} * pitch + bx, true;
        if ((base & (kPage - 1)) || !pitch || pitch % kTileBytes) return fail("tiled surface at %x, pitch %u", base, pitch), false;
        const uint32_t l = y % kTileLines, c = bx % kTileBytes;
        const uint64_t tile = uint64_t{y / kTileLines} * (pitch / kTileBytes) + bx / kTileBytes;
        at = base + tile * kTileBytes * kTileLines + (l * 37 % kTileLines) * kTileBytes + (c ^ (l & 7) << 4);
        return true;
    }
    uint32_t load(uint64_t at, uint32_t n) {
        if (at + n > vram.size()) return fail("read beyond the memory at %x", static_cast<uint32_t>(at)), 0;
        uint32_t v = 0;
        memcpy(&v, &vram[at], n);
        return v;
    }
    void store(uint64_t at, uint32_t v, uint32_t n) {
        if (at + n > vram.size()) return fail("write beyond the memory at %x", static_cast<uint32_t>(at));
        memcpy(&vram[at], &v, n);
        pc_dirty.insert(static_cast<uint32_t>(at / kPage));
    }
    // Texel reads through the texture cache: what it holds of a page since TEX_CACHE_FLUSH, whoever wrote there since
    uint32_t fetch(uint64_t at, uint32_t n) {
        const uint32_t page = static_cast<uint32_t>(at / kPage);
        if (at + n > vram.size() || (at & (kPage - 1)) + n > kPage) return load(at, n);
        if (pc_dirty.count(page)) fail("texture read at %x of lines in the pixel cache", static_cast<uint32_t>(at));
        auto it = tc_pages.find(page);
        if (it == tc_pages.end()) it = tc_pages.emplace(page, std::vector<uint8_t>(&vram[size_t{page} * kPage], &vram[size_t{page} * kPage] + kPage)).first;
        const uint8_t* held = &it->second[at & (kPage - 1)];
        if (memcmp(held, &vram[at], n)) fail("texture read at %x of a stale texture cache", static_cast<uint32_t>(at));
        uint32_t v = 0;
        memcpy(&v, held, n);
        return v;
    }
    static uint32_t cpp_of(uint32_t dt) { return dt == 2 || dt == 7 ? 1 : dt == 3 || dt == 4 || dt == 15 ? 2 : dt == 5 ? 3 : dt == 6 ? 4 : 0; }
    // DST_PITCH_OFFSET and friends: the offset in 32 bytes, the pitch in 8 pixels (24 bpp: 8 bytes), bit 31 tiles
    struct Surf {
        uint32_t base = 0, pitch = 0; // bytes
        bool tiled = false;
    };
    static Surf surf(uint32_t po, uint32_t dt) {
        const uint32_t units = (po >> 21 & 0x3ff) * 8;
        return {(po & 0x1fffff) * 32, dt == 5 ? units : units * cpp_of(dt), (po & 1u << 31) != 0};
    }

    // --- 2D ---
    bool clipped(int x, int y) const {
        const uint32_t br = R(kDefaultScBottomRight);
        if (x > static_cast<int>(br & 0x3fff) || y > static_cast<int>(br >> 16 & 0x3fff)) return true;
        if (!(R(kGuiMaster) & 8)) return false;
        const uint32_t tl = R(kScTopLeft), b = R(kScBottomRight);
        return x < static_cast<int>(tl & 0x3fff) || y < static_cast<int>(tl >> 16 & 0x3fff) || x > static_cast<int>(b & 0x3fff) ||
               y > static_cast<int>(b >> 16 & 0x3fff);
    }
    void put2d(const Surf& d, uint32_t n, int x, int y, uint32_t v) {
        if (clipped(x, y)) return;
        uint64_t at;
        if (!address(d.base, d.pitch, d.tiled, static_cast<uint32_t>(x) * n, static_cast<uint32_t>(y), at)) return;
        const uint32_t m = R(kWriteMask), old = load(at, n);
        store(at, (v & m) | (old & ~m), n);
        ++pixels;
    }
    bool gmc_2d(uint32_t& dt, uint32_t& rop) {
        const uint32_t g = R(kGuiMaster);
        dt = g >> 8 & 15, rop = g >> 16 & 0xff;
        if (g & 1u << 27) return fail("2D with GMC_3D_FCN_EN"), false;
        if (!(g & 2) || !cpp_of(dt) || dt == 15) return fail("2D DP_GUI_MASTER_CNTL %x", g), false;
        if (!(g & 1u << 28) || !(g & 1u << 29)) return fail("2D with colour compare or auxiliary clipping, %x", g), false;
        if (R(kDpDatatype)) return fail("DP_DATATYPE %x: host data byte swapping", R(kDpDatatype)), false;
        return true;
    }
    void fill(uint32_t v) {
        uint32_t dt, rop;
        if (!gmc_2d(dt, rop)) return;
        const uint32_t g = R(kGuiMaster);
        if ((g >> 4 & 15) != 13 || rop != 0xf0 || (g >> 12 & 3) != 3) return fail("fill with DP_GUI_MASTER_CNTL %x", g);
        if ((R(kDpCntl) & 3) != 3) return fail("fill with DP_CNTL %x", R(kDpCntl));
        const int w = static_cast<int>(v >> 16 & 0x3fff), h = static_cast<int>(v & 0x3fff);
        const int x = static_cast<int>(R(kDstYX) & 0x3fff), y = static_cast<int>(R(kDstYX) >> 16 & 0x3fff);
        if (!w || !h) return fail("fill of %ux%u", w, h);
        const Surf d = surf(R(kDstPitchOffset), dt);
        if (!d.pitch) return fail("fill with DST_PITCH_OFFSET %x", R(kDstPitchOffset));
        const uint32_t n = cpp_of(dt);
        for (int j = 0; j < h; ++j)
            for (int i = 0; i < w; ++i) put2d(d, n, x + i, y + j, R(kBrushFrgd));
        ++fills;
    }
    void operation(uint32_t v) {
        uint32_t dt, rop;
        if (!gmc_2d(dt, rop)) return;
        const uint32_t g = R(kGuiMaster), src = g >> 24 & 7, n = cpp_of(dt);
        const int h = static_cast<int>(v >> 16 & 0x3fff), w = static_cast<int>(v & 0x3fff);
        if (!w || !h) return fail("operation of %ux%u", w, h);
        if ((g >> 4 & 15) != 15 || rop != 0xcc) return fail("operation with DP_GUI_MASTER_CNTL %x", g);
        const Surf d = surf(R(kDstPitchOffset), dt);
        if (!d.pitch) return fail("DST_PITCH_OFFSET %x", R(kDstPitchOffset));
        const bool ltor = R(kDpCntl) & 1, ttob = R(kDpCntl) & 2;
        const int x = static_cast<int>(R(kDstYX) & 0x3fff), y = static_cast<int>(R(kDstYX) >> 16 & 0x3fff);
        const int x0 = ltor ? x : x - w + 1, y0 = ttob ? y : y - h + 1;
        if (x0 < 0 || y0 < 0) return fail("operation from %d, %d", static_cast<uint32_t>(x0), static_cast<uint32_t>(y0));
        if (src == 3) { // monochrome host data, LSB first, rows of whole dwords
            if ((g >> 12 & 3) != 0 || !(g & 1u << 14) || !(g & 8) || !ltor || !ttob || dt == 5) return fail("colour expansion with %x, DP_CNTL %x", g, R(kDpCntl));
            if (w % 32) return fail("colour expansion %u wide", w);
            ex = {x0, y0, w, h, 0, 0, static_cast<uint32_t>(w / 32 * h)};
            ++expands;
            return;
        }
        if (src != 2 || !(g & 1) || (g >> 12 & 3) != 3) return fail("copy with DP_GUI_MASTER_CNTL %x", g);
        const Surf s = surf(R(kSrcPitchOffset), dt);
        if (!s.pitch) return fail("SRC_PITCH_OFFSET %x", R(kSrcPitchOffset));
        if ((s.tiled || d.tiled) && (!ltor || !ttob)) return fail("tiled copy backwards");
        const int sx = static_cast<int>(R(kSrcYX) & 0x3fff), sy = static_cast<int>(R(kSrcYX) >> 16 & 0x3fff);
        const int sx0 = ltor ? sx : sx - w + 1, sy0 = ttob ? sy : sy - h + 1;
        if (sx0 < 0 || sy0 < 0) return fail("copy from %d, %d", static_cast<uint32_t>(sx0), static_cast<uint32_t>(sy0));
        for (int jj = 0; jj < h; ++jj)
            for (int ii = 0; ii < w; ++ii) { // in the order of the engine: overlapping copies see what it wrote
                const int i = ltor ? ii : w - 1 - ii, j = ttob ? jj : h - 1 - jj;
                uint64_t at;
                if (!address(s.base, s.pitch, s.tiled, static_cast<uint32_t>(sx0 + i) * n, static_cast<uint32_t>(sy0 + j), at)) return;
                put2d(d, n, x0 + i, y0 + j, load(at, n));
            }
        ++blits;
    }
    void host_data(uint32_t off, uint32_t v) {
        if (!ex.left) return fail("host data %x without an expansion", off);
        --ex.left;
        if ((off == kHostDataLast) != !ex.left) return fail("HOST_DATA_LAST with %u dwords left", ex.left);
        uint32_t dt, rop;
        if (!gmc_2d(dt, rop)) return;
        const Surf d = surf(R(kDstPitchOffset), dt);
        for (uint32_t b = 0; b < 32; ++b) {
            put2d(d, cpp_of(dt), ex.x + ex.col, ex.y + ex.row, v >> b & 1 ? R(kSrcFrgd) : R(kSrcBkgd));
            if (++ex.col == ex.w) ex.col = 0, ++ex.row;
        }
    }

    // --- triangles ---
    struct Vtx {
        double x, y, z, w, s[2] = {}, t[2] = {};
        uint32_t argb, spec;
    };
    struct Tex {
        uint32_t cntl = 0, comb = 0, dt = 0, lw = 0, lh = 0, ls = 0, lmin = 0, off[11] = {}, border = 0;
    };
    static Color unpack_px(uint32_t dt, uint32_t v) {
        auto f = [v](int shift, int bits) { return (v >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        switch (dt) {
        case 3: return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        case 4: return {{f(11, 5), f(5, 6), f(0, 5), 1}};
        case 15: return {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        case 7: return {{f(5, 3), f(2, 3), f(0, 2), 1}};
        default: return unpack(v);
        }
    }
    static uint32_t pack_px(uint32_t dt, const Color& c) {
        auto u = [&](double v, int m) { return static_cast<uint32_t>(std::floor(sat(v) * m + 0.5)); };
        switch (dt) {
        case 3: return u(c.c[3], 1) << 15 | u(c.c[0], 31) << 10 | u(c.c[1], 31) << 5 | u(c.c[2], 31);
        case 4: return u(c.c[0], 31) << 11 | u(c.c[1], 63) << 5 | u(c.c[2], 31);
        default: return u(c.c[3], 255) << 24 | u(c.c[0], 255) << 16 | u(c.c[1], 255) << 8 | u(c.c[2], 255);
        }
    }
    bool unit(uint32_t k, Tex& t) {
        t.cntl = R(k ? kSecCntl : kPrimCntl), t.comb = R(k ? kSecComb : kPrimComb), t.border = R(k ? kSecBorder : kPrimBorder);
        const uint32_t sp = R(kSizePitch) >> (k ? 16 : 0) & 0xffff;
        t.lw = sp & 15, t.ls = sp >> 4 & 15, t.lh = sp >> 8 & 15, t.lmin = sp >> 12 & 15, t.dt = t.cntl >> 16 & 15;
        for (uint32_t i = 0; i < 11; ++i) t.off[i] = R((k ? kSecOff : kPrimOff) + 4 * i);
        if (k && !(t.cntl & 1)) return fail("second texture without SEC_SELECT_SEC_ST"), false;
        if ((t.cntl & ~0xf1b9fu) || (!k && (t.cntl & 1)) || (t.cntl >> 1 & 7) > 5)
            return fail("texture %u TEX_CNTL %x", k, t.cntl), false;
        const uint32_t c = cpp_of(t.dt);
        if (!c || c == 3 || t.dt == 2 || t.lw > 10 || t.lh > 10 || t.ls != std::max(t.lw, t.lh) || t.lmin > t.ls)
            return fail("texture %u format %u, size %x", k, t.dt, sp), false;
        const uint32_t n = t.cntl & 0x80 ? 1 : t.ls - t.lmin + 1;
        for (uint32_t j = 0; j < n; ++j) {
            const uint32_t level = n - 1 - j, bytes = std::max(1u << t.lw >> level, 1u) * std::max(1u << t.lh >> level, 1u) * c;
            if ((t.off[j] & 31) || t.off[j] + std::max(bytes, 32u) > vram.size()) return fail("texture %u offset %u at %x", k, j, t.off[j]), false;
        }
        if (!(R(kTexCntl) & (k ? 0x20u : 0x10u))) return fail("texture %u not enabled", k), false;
        return true;
    }
    // texel (x, y) of level `level` with the wrap of the unit; false: the border
    bool texel_at(const Tex& t, uint32_t level, int& x, int& y) const {
        const int w = std::max(1 << t.lw >> level, 1), h = std::max(1 << t.lh >> level, 1);
        auto wrap = [](uint32_t mode, int v, int n, bool& border) {
            switch (mode) {
            case 0: return ((v % n) + n) % n;
            case 1: {
                const int p = ((v % (2 * n)) + 2 * n) % (2 * n);
                return p < n ? p : 2 * n - 1 - p;
            }
            case 2: return std::clamp(v, 0, n - 1);
            default: border |= v < 0 || v >= n; return std::clamp(v, 0, n - 1);
            }
        };
        bool border = false;
        x = wrap(t.cntl >> 8 & 3, x, w, border), y = wrap(t.cntl >> 11 & 3, y, h, border);
        return !border;
    }
    Color texel(const Tex& t, uint32_t level, int x, int y) {
        if (!texel_at(t, level, x, y)) return unpack(t.border);
        const uint32_t n = cpp_of(t.dt), w = std::max(1u << t.lw >> level, 1u);
        const uint32_t j = t.cntl & 0x80 ? 0 : t.ls - t.lmin - level;
        Color c = unpack_px(t.dt, fetch(t.off[j] + (uint64_t{static_cast<uint32_t>(y)} * w + static_cast<uint32_t>(x)) * n, n));
        if (t.dt == 4) c.c[3] = -1; // no alpha: the combiner must not take it
        return c;
    }
    Color filtered(const Tex& t, uint32_t level, double s, double v, bool lin) {
        // positive coordinates sample 1/64 texel of the base level too low (Mesa r128SetupTexShift, probed)
        if (s >= 0) s -= 1.0 / (64 << t.lw);
        if (v >= 0) v -= 1.0 / (64 << t.lh);
        // the border mode clamps the coordinates to [0, 1] like GL_CLAMP
        if ((t.cntl >> 8 & 3) == 3) s = std::clamp(s, 0.0, 1.0);
        if ((t.cntl >> 11 & 3) == 3) v = std::clamp(v, 0.0, 1.0);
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
    // Levels by the level of detail and the bias of TEX_CNTL_C, in 1/128 levels from 0x3f
    Color sample(const Tex& t, double s, double v, double rho) {
        const int8_t field = static_cast<int8_t>(R(kTexCntl) >> 24);
        const double lod = std::log2(std::max(rho, 1e-9)) + (0x3f - field) / 128.0;
        const uint32_t min = t.cntl >> 1 & 7;
        const bool mag_lin = t.cntl & 0x10, mip = !(t.cntl & 0x80);
        if (lod <= 0) return filtered(t, 0, s, v, mag_lin);
        if (!mip || min < 2) {
            if (min >= 2) fail("mipmap filter %u without mipmaps", min);
            return filtered(t, 0, s, v, min & 1);
        }
        const double top = t.ls - t.lmin, l = std::min(lod, top);
        if (min < 4) {
            const uint32_t lv = l <= 0.5 ? 0 : static_cast<uint32_t>(std::min(std::ceil(l + 0.5) - 1, top));
            return filtered(t, lv, s, v, min == 3);
        }
        const auto a = static_cast<uint32_t>(std::floor(l)), b = std::min(a + 1, static_cast<uint32_t>(top));
        const Color p = filtered(t, a, s, v, min == 5), q = filtered(t, b, s, v, min == 5);
        Color r;
        for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (l - a);
        return r;
    }
    // One combiner (PRIM/SEC_TEXTURE_COMBINE_CNTL_C): a factor and an input through a function
    Color combine(uint32_t c, uint32_t k, const Color& tex, const Color& prim, const Color& prev, const Color& cc) {
        auto need_alpha = [&](double a) {
            if (a < 0) fail("texture alpha of a format without alpha");
            return a < 0 ? 0 : a;
        };
        auto prev_ok = [&] {
            if (!k) fail("previous stage of the first combiner");
        };
        Color o;
        const uint32_t fn = c & 15, fsel = c >> 4 & 15, isel = c >> 10 & 15;
        // factor and input only where the function takes them
        for (int ch = 0; ch < 3; ++ch) {
            const bool use_f = fn != 2, use_i = fn > 1;
            double f = 0, in = 0;
            if (use_f) switch (fsel) {
                case 0: f = cc.c[ch]; break;
                case 1: f = 1 - cc.c[ch]; break;
                case 4: f = tex.c[ch]; break;
                case 5: f = 1 - tex.c[ch]; break;
                case 6: f = need_alpha(tex.c[3]); break;
                case 7: f = 1 - need_alpha(tex.c[3]); break;
                case 8: prev_ok(), f = prev.c[ch]; break;
                default: fail("colour factor %u", fsel);
                }
            if (use_i) switch (isel) {
                case 2: in = cc.c[ch]; break;
                case 3: in = cc.c[3]; break;
                case 4: in = prim.c[ch]; break;
                case 5: in = prim.c[3]; break;
                case 8: prev_ok(), in = prev.c[ch]; break;
                case 9: prev_ok(), in = prev.c[3]; break;
                default: fail("colour input %u", isel);
                }
            double r;
            switch (fn | (c & 0x100)) {
            case 0: case 1: r = f; break;
            case 2: r = in; break;
            case 3: r = f * in; break;
            case 4: r = 2 * f * in; break;
            case 5: r = 4 * f * in; break;
            case 6: r = f + in; break;
            case 7: r = f + in - 0.5; break;
            case 8: r = f * prim.c[3] + in * (1 - prim.c[3]); break;
            case 9: r = f * need_alpha(tex.c[3]) + in * (1 - need_alpha(tex.c[3])); break;
            case 10: r = f * cc.c[3] + in * (1 - cc.c[3]); break;
            case 12: prev_ok(), r = f * prev.c[3] + in * (1 - prev.c[3]); break;
            case 14: r = 2 * (f + in - 0.5); break;
            case 0x104: // the Pro's GL_BLEND: weighted by the texture colour
                if (plain) fail("COMB_FCN_MSB on a Rage 128 without it");
                r = f * tex.c[ch] + in * (1 - tex.c[ch]);
                break;
            default: r = 0, fail("colour function %x", fn | (c & 0x100));
            }
            o.c[ch] = sat(r);
        }
        const uint32_t afn = c >> 14 & 15, af = c >> 18 & 15, ai = c >> 25 & 7;
        double f = 0, in = 0;
        if (afn != 2) {
            if (af == 6) f = need_alpha(tex.c[3]);
            else if (af == 7) f = 1 - need_alpha(tex.c[3]);
            else fail("alpha factor %u", af);
        }
        if (afn > 1) {
            if (ai == 1) in = cc.c[3];
            else if (ai == 2) in = prim.c[3];
            else if (ai == 4) prev_ok(), in = prev.c[3];
            else fail("alpha input %u", ai);
        }
        double r;
        switch (afn) {
        case 0: case 1: r = f; break;
        case 2: r = in; break;
        case 3: r = f * in; break;
        case 4: r = 2 * f * in; break;
        case 5: r = 4 * f * in; break;
        case 6: r = f + in; break;
        case 7: r = f + in - 0.5; break;
        case 14: r = 2 * (f + in - 0.5); break;
        default: r = 0, fail("alpha function %u", afn);
        }
        o.c[3] = sat(r);
        return o;
    }
    bool plain = false; // Rage 128 GL/VR/4X: no COMB_FCN_MSB

    void triangle(const Vtx* in, uint32_t fmt) {
        const uint32_t tc = R(kTexCntl), g = R(kGmcC), dt = g >> 8 & 15;
        if (!(g & 1u << 27) || !(g & 2) || !(g & 8) || (g >> 24 & 7) != 2 || (g >> 16 & 0xff) != 0xcc) return fail("3D DP_GUI_MASTER_CNTL_C %x", g);
        if (dt != 3 && dt != 4 && dt != 6) return fail("3D destination %u", dt);
        if ((R(kScale3d) >> 6 & 3) != 2 || (R(kMisc) >> 8 & 3) != 2) return fail("SCALE_3D_CNTL %x, MISC %x", R(kScale3d), R(kMisc));
        if ((R(kSetupCntl) >> 3 & 7) != 4 || (R(kSetupCntl) >> 7 & 3) || (R(kSetupCntl) & 1u << 9) || !(R(kSetupCntl) & 1u << 19))
            return fail("SETUP_CNTL %x", R(kSetupCntl));
        if (R(kWindowXY) || R(kAuxScCntl)) return fail("WINDOW_XY_OFFSET %x, AUX_SC_CNTL %x", R(kWindowXY), R(kAuxScCntl));
        if (tc & (1u << 8 | 1u << 12 | 1u << 21 | 0xfu << 14 | 7u << 18)) return fail("TEX_CNTL_C %x", tc);
        if ((tc & 8) && !(tc & 1)) return fail("stencil without Z_ENABLE");
        const uint32_t units = (tc >> 4 & 3);
        if (units == 2) return fail("the second texture unit alone");
        Tex t[2];
        const uint32_t n = units == 3 ? 2 : units;
        for (uint32_t k = 0; k < n; ++k)
            if (!unit(k, t[k])) return;
        if (n && !(fmt & 0x80)) return fail("textures without coordinates");
        if (n == 2 && !(fmt & 0x100)) return fail("two textures without the second coordinates");
        if (n == 2 && !(R(kScale3d) & 1u << 9)) return fail("two textures without TEX_CACHE_SPLIT");
        Vtx v[3];
        for (int i = 0; i < 3; ++i) {
            v[i] = in[i];
            if (v[i].x < 0 || v[i].y < 0 || v[i].x > 4095 || v[i].y > 4095) return fail("vertex at %d, %d", static_cast<uint32_t>(v[i].x), static_cast<uint32_t>(v[i].y));
            v[i].x = std::floor(v[i].x * 16) / 16, v[i].y = std::floor(v[i].y * 16) / 16; // 4 bits of subpixel, truncated
        }
        ++triangles;
        if (trace) {
            printf("tri TEX %08x MISC %08x Z %08x DST %08x C0 %08x C1 %08x PLANE %08x SC %08x %08x\n", tc, R(kMisc), R(kZSten), R(kDstPoC), t[0].comb, t[1].comb,
                   R(kPlaneMask), R(kScTlC), R(kScBrC));
            for (const Vtx& p : v) printf("  %.4f %.4f z %.6f w %g argb %08x spec %08x st %g %g\n", p.x, p.y, p.z, p.w, p.argb, p.spec, p.s[0], p.t[0]);
        }
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double ar = edge(v[0], v[1], v[2].x, v[2].y);
        if (ar == 0) return;
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / ar;
        };
        auto lin = [&](const double* w, auto get) { return w[0] * get(v[0]) + w[1] * get(v[1]) + w[2] * get(v[2]); };
        auto byte = [&](const double* w, uint32_t Vtx::*m, int shift) {
            double r = 0;
            for (int i = 0; i < 3; ++i) r += w[i] * ((v[i].*m) >> shift & 255) / 255.0;
            return sat(r);
        };
        // TEXTURE_ST_MULT_W: s * w, t * w and w interpolate on the screen
        auto st = [&](double x, double y, uint32_t k, double& s, double& tt) {
            double w[3];
            weights(x, y, w);
            const double q = lin(w, [](const Vtx& p) { return p.w; });
            s = lin(w, [k](const Vtx& p) { return p.s[k] * p.w; }) / q, tt = lin(w, [k](const Vtx& p) { return p.t[k] * p.w; }) / q;
        };
        auto rho = [&](int x, int y, uint32_t k) { // one level of detail for 2x2 pixels
            const int qx = x & ~1, qy = y & ~1;
            double s0, t0, sx, tx, sy, ty;
            st(qx + 0.5, qy + 0.5, k, s0, t0), st(qx + 1.5, qy + 0.5, k, sx, tx), st(qx + 0.5, qy + 1.5, k, sy, ty);
            const double sw = 1 << t[k].lw, sh = 1 << t[k].lh;
            return std::max(std::hypot((sx - s0) * sw, (tx - t0) * sh), std::hypot((sy - s0) * sw, (ty - t0) * sh));
        };
        const uint32_t tl = R(kScTlC), br = R(kScBrC);
        const int cx0 = static_cast<int>(tl & 0x3fff), cy0 = static_cast<int>(tl >> 16 & 0x3fff);
        const int cx1 = static_cast<int>(br & 0x3fff), cy1 = static_cast<int>(br >> 16 & 0x3fff);
        const int x0 = std::max(cx0, static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))));
        const int x1 = std::min(cx1, static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))));
        const int y0 = std::max(cy0, static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))));
        const int y1 = std::min(cy1, static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                double w[3];
                weights(x + 0.5, y + 0.5, w);
                bool inside = true;
                for (int i = 0; i < 3 && inside; ++i) { // top-left rule
                    const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                    const double ex = (b.x - a.x) * (ar > 0 ? 1 : -1), ey = (b.y - a.y) * (ar > 0 ? 1 : -1);
                    inside = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0)));
                }
                if (!inside) continue;
                Color prim, spec;
                for (int k = 0; k < 4; ++k) prim.c[k] = byte(w, &Vtx::argb, k == 3 ? 24 : 16 - 8 * k);
                for (int k = 0; k < 3; ++k) spec.c[k] = byte(w, &Vtx::spec, 16 - 8 * k);
                const double fog = byte(w, &Vtx::spec, 24);
                Color c = prim;
                const Color cc = unpack(R(kConstColor));
                for (uint32_t k = 0; k < n; ++k) {
                    double s, tt;
                    st(x + 0.5, y + 0.5, k, s, tt);
                    const Color tx = sample(t[k], s, tt, rho(x, y, k));
                    if (trace && getenv("R128_PIX") && x == atoi(getenv("R128_PIX")) && y == atoi(strchr(getenv("R128_PIX"), ',') + 1))
                        printf("pix %d,%d unit %u: s %g t %g rho %g tex %g %g %g %g prim %g %g %g %g border %08x cntl %08x\n", x, y, k, s, tt, rho(x, y, k), tx.c[0], tx.c[1], tx.c[2], tx.c[3], prim.c[0], prim.c[1], prim.c[2], prim.c[3], t[k].border, t[k].cntl);
                    c = combine(t[k].comb, k, tx, prim, c, cc);
                }
                const double z = lin(w, [](const Vtx& p) { return p.z; });
                shade(x, y, c, spec, fog, z);
            }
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
    static uint32_t stencil_op(uint32_t op, uint32_t s, uint32_t ref) {
        switch (op) {
        case 0: return s;
        case 1: return 0;
        case 2: return ref;
        case 3: return s < 255 ? s + 1 : 255;
        case 4: return s ? s - 1 : 0;
        case 5: return ~s & 255;
        case 6: return (s + 1) & 255;
        default: return (s - 1) & 255;
        }
    }
    void shade(int x, int y, Color c, const Color& spec, double fog, double z) {
        const uint32_t tc = R(kTexCntl), misc = R(kMisc), dt = R(kGmcC) >> 8 & 15, n = cpp_of(dt);
        if (tc & 1u << 11)
            for (int k = 0; k < 3; ++k) c.c[k] = sat(c.c[k] + spec.c[k]);
        if (tc & 1u << 7) {
            const Color fc = unpack(R(kFogColor));
            for (int k = 0; k < 3; ++k) c.c[k] = c.c[k] * fog + fc.c[k] * (1 - fog);
        }
        if ((tc & 1u << 10) && !compare(misc >> 24 & 7, std::floor(c.c[3] * 255 + 0.5), misc & 255)) return;
        if (tc & 1) {
            const uint32_t zst = R(kZSten), zp = R(kZPitch), wide = zst >> 1 & 3;
            if (wide > 1) return fail("Z_PIX_WIDTH %u", wide);
            const uint32_t zn = wide ? 4 : 2;
            uint64_t za;
            if (!address(R(kZOff), (zp & 0x3ff) * 8 * zn, zp & 1u << 16, static_cast<uint32_t>(x) * zn, static_cast<uint32_t>(y), za)) return;
            const uint32_t old = load(za, zn), zmax = wide ? 0xffffffu : 0xffffu;
            const uint32_t nz = static_cast<uint32_t>(std::clamp(std::floor(z * zmax + 0.5), 0.0, double(zmax)));
            uint32_t word = old;
            bool pass = true;
            if (tc & 8) {
                if (!wide) return fail("stencil in a 16-bit depth buffer");
                const uint32_t sr = R(kStenRef), ref = sr & 255, mask = sr >> 16 & 255, wm = sr >> 24 & 255, s = old >> 24;
                auto update = [&](uint32_t op) { word = (word & 0xffffffu) | ((stencil_op(op, s, ref) & wm) | (s & ~wm)) << 24; };
                if (!compare(zst >> 12 & 7, ref & mask, s & mask)) return update(zst >> 16 & 7), store(za, word, zn);
                pass = compare(zst >> 4 & 7, nz, old & zmax);
                update(pass ? zst >> 20 & 7 : zst >> 24 & 7);
            } else {
                pass = compare(zst >> 4 & 7, nz, old & zmax);
            }
            if (pass && (tc & 2)) word = (word & ~zmax) | nz;
            if (word != old) store(za, word, zn);
            if (!pass) return;
        }
        const Surf d = surf(R(kDstPoC), dt);
        uint64_t pa;
        if (!address(d.base, d.pitch, d.tiled, static_cast<uint32_t>(x) * n, static_cast<uint32_t>(y), pa)) return;
        const uint32_t dv = load(pa, n);
        const Color dc = unpack_px(dt, dv);
        Color o = c;
        if (tc & 1u << 9) {
            const uint32_t sf = misc >> 16 & 15, df = misc >> 20 & 15, fcn = misc >> 12 & 3;
            const bool dst_alpha = dt != 4;
            if (!dst_alpha && (sf == 6 || sf == 7 || sf == 10 || df == 6 || df == 7)) return fail("destination alpha of a format without it");
            if (df == 10 || sf > 10 || df > 10 || (fcn != 0 && fcn != 2)) return fail("blend %x", misc);
            const double sa = c.c[3], da = dc.c[3];
            for (int k = 0; k < 4; ++k) {
                auto factor = [&](uint32_t f) {
                    const double fv[11] = {0, 1, k == 3 ? sa : c.c[k], 1 - (k == 3 ? sa : c.c[k]), sa, 1 - sa, da, 1 - da, k == 3 ? da : dc.c[k],
                                           1 - (k == 3 ? da : dc.c[k]), k == 3 ? 1 : std::min(sa, 1 - da)};
                    return fv[f];
                };
                const double a = c.c[k] * factor(sf), b = dc.c[k] * factor(df);
                o.c[k] = sat(fcn ? a - b : a + b);
            }
        }
        const uint32_t m = R(kPlaneMask) & (n == 2 ? 0xffffu : 0xffffffffu) & R(kWriteMask);
        store(pa, (pack_px(dt, o) & m) | (dv & ~m), n);
        ++pixels;
    }
};

} // namespace emu
