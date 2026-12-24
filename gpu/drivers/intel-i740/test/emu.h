// Model of the Intel i740 for host tests: the DRAM registers, memory clock and refresh as the Intel740 datasheet
// 290618-002 and the specification update 290622-002 describe them; the other VGA, XR and MR registers, VCLK2, DAC,
// cursor, the DDC lines and the blitter behind the FIFO from the register definitions of xf86-video-i740 1.4.0
// (i740_reg.h), the programming sequences of its i740_driver.c and i740_accel.c and of Linux i740fb.
// It stands for the documented behaviour, not for a real chip: packets run when the driver looks at the FIFO count or
// the busy bit, copies run byte by byte in the programmed directions, and what the sources leave open is rejected.
// The 3D engine follows the encoding traced from Intel's Win9x Direct3D HAL (i740_3d_regs.h, docs/I740.md): batches in
// AGP memory run when their start is complete in the FIFO, states only as the HAL sends them, D3D rasterization rules.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
#include "drivers/common/test/model.h"
#include "drivers/intel-i740/i740_3d_regs.h"
#include <algorithm>
#include <map>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace emu {

struct I740 {
    enum : uint32_t { kFifo = 0x1000, kCount = 0x3040, kFwBlc = 0x6000, kBr = 0x40000, kBltData = 0x50000, kMmio = 0x80000 };
    static constexpr uint8_t kRefDiv1 = 0x01;
    static constexpr uint32_t kDepth = 16, kRefNum = 200000, kRefDen = 3; // FIFO entries, the 66.67 MHz reference in kHz

    std::vector<uint8_t> mem; // local memory as BAR0 shows it
    bool sgram = true;
    std::function<void(const std::string&)> error;
    DdcSlave ddc;

    uint8_t xr[256] = {}, mr[256] = {}, sr[256] = {}, cr[256] = {}, gr[256] = {}, ar[32] = {}, dac[256][3] = {}, cursor_dac[8][3] = {};
    uint8_t misc = 0, pel_mask = 0, xr_i = 0, mr_i = 0, sr_i = 0, cr_i = 0, gr_i = 0, ar_i = 0, dac_i = 0, dac_c = 0;
    bool ar_flip = false, retrace = false;
    uint32_t fwblc = 0x00000000;
    std::deque<uint32_t> fifo;
    uint32_t need = 0; // dwords until the packet being written is complete
    bool batch_hdr = false;
    uint32_t br[11] = {};
    uint64_t fills = 0, copies = 0, packets = 0, vclk_writes = 0, overflows = 0;

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char t[200];
        snprintf(t, sizeof(t), f, a, b);
        error(t);
    }

    // Memory as the BIOS configured it (datasheet 290618-002 3.2, Table 4-4): row 0 of mb0 MiB, row 1 of mb1 MiB;
    // DRB1 is the total even with row 1 empty. SGRAM with the fast RAS timings, SDRAM with the defaults (XR51 1Ch).
    void configure(uint32_t mb0, uint32_t mb1, bool sg, uint8_t mclk = 0x03) {
        mem.assign(size_t{mb0 + mb1} << 20, 0);
        sgram = sg;
        xr[0x50] = static_cast<uint8_t>((mb0 ? 0u : 7u) | (mb1 ? 0u : 7u << 3));
        xr[0x51] = sg ? 0x10 : 0x1c;
        xr[0x52] = 0x10, xr[0x54] = 0x78;
        xr[0x55] = static_cast<uint8_t>(mb0), xr[0x56] = static_cast<uint8_t>(mb0 + mb1);
        xr[0x53] = 0x01, xr[0xce] = mclk;
    }

    // --- BAR1 ---
    uint8_t read8(uint32_t off) {
        if (off >= 0x3c0 && off < 0x3e0) return vga_in(off);
        if (off == kCount) return step(), static_cast<uint8_t>(fifo.size());
        fail("byte read of register %x", off);
        return 0;
    }
    void write8(uint32_t off, uint8_t v) {
        if (off >= 0x3c0 && off < 0x3e0) return vga_out(off, v);
        fail("byte write of register %x", off);
    }
    uint32_t read32(uint32_t off) {
        if (off == kFwBlc) return fwblc;
        if (off >= fb::i740::kRegFence && off < fb::i740::kRegFence + 4 * fb::i740::kFences && !(off & 3)) return fence[(off - fb::i740::kRegFence) / 4];
        if (off >= kBr && off < kBr + 0x2c && !(off & 3)) {
            static constexpr uint8_t kOrder[11] = {0, 1, 2, 3, 4, 5, 6, 7, 10, 8, 9}; // BR08 sits at 0x20, the FIFO loads it last
            return br[kOrder[(off - kBr) / 4]];
        }
        fail("read of register %x", off);
        return 0;
    }
    void write32(uint32_t off, uint32_t v) {
        if (off == kFwBlc) return void(fwblc = v);
        if (off == kFifo) {
            if (fifo.size() >= kDepth) return ++overflows, fail("FIFO overflow at %x", v);
            fifo.push_back(v);
            if (!need) need = packet_dwords(v), batch_hdr = (v & 0xffff0000u) == fb::i740::kCtlBatch;
            if (!--need && batch_hdr) drain(); // a batch runs with what is queued before it
            return;
        }
        if (off >= fb::i740::kRegFence && off < fb::i740::kRegFence + 4 * fb::i740::kFences && !(off & 3)) return fence_write((off - fb::i740::kRegFence) / 4, v);
        if (off >= kBltData && off < kBltData + 0x10000) return fail("BLTDATA write: immediate data locks the engine up (erratum 6)");
        fail("write of register %x", off);
    }

    // --- VGA, XR and MR ---
    uint8_t vga_in(uint32_t a) {
        switch (a) {
        case 0x3c1: return ar[ar_i & 31];
        case 0x3c5: return sr[sr_i];
        case 0x3c6: return pel_mask;
        case 0x3cc: return misc;
        case 0x3cf: return gr[gr_i];
        case 0x3d2: return mr_i;
        case 0x3d3: return mr[mr_i];
        case 0x3d4: return cr_i;
        case 0x3d5: return cr[cr_i];
        case 0x3d6: return xr_i;
        case 0x3d7: return xr_read(xr_i);
        case 0x3da: ar_flip = false, retrace = !retrace; return retrace ? 8 : 0;
        default: fail("VGA read %x", a); return 0;
        }
    }
    void vga_out(uint32_t a, uint8_t v) {
        switch (a) {
        case 0x3c0:
            if (!ar_flip) ar_i = v;
            else ar[ar_i & 31] = v;
            ar_flip = !ar_flip;
            break;
        case 0x3c2: misc = v; break;
        case 0x3c4: sr_i = v; break;
        case 0x3c5: sr[sr_i] = v; break;
        case 0x3c6: pel_mask = v; break;
        case 0x3c8: dac_i = v, dac_c = 0; break;
        case 0x3c9: // the extended palette holds the cursor colours (I740SetCursorColors)
            if (xr[0x80] & 1) {
                if (dac_i >= 8) fail("extended palette entry %u", dac_i);
                else cursor_dac[dac_i][dac_c] = v;
            } else {
                dac[dac_i][dac_c] = v;
            }
            if (++dac_c == 3) dac_c = 0, ++dac_i;
            break;
        case 0x3ce: gr_i = v; break;
        case 0x3cf: gr[gr_i] = v; break;
        case 0x3d2: mr_i = v; break;
        case 0x3d3: mr[mr_i] = v; break;
        case 0x3d4: cr_i = v; break;
        case 0x3d5:
            if (cr_i <= 7 && (cr[0x11] & 0x80)) break;
            if (cr_i == 0x70 && (v & 0x80)) fail("interlace: no interlaced monitors (specification change 4)");
            cr[cr_i] = v;
            break;
        case 0x3d6: xr_i = v; break;
        case 0x3d7: xr_write(xr_i, v); break;
        default: fail("VGA write %x", a);
        }
    }
    uint8_t xr_read(uint8_t i) {
        if (i == 0x20) return step(), static_cast<uint8_t>((xr[0x20] & ~1u) | (fifo.empty() ? 0u : 1u));
        if (i == 0x63) { // released lines read back what the bus holds
            const uint8_t drive = xr[0x62];
            const bool scl = drive & 8 ? (xr[0x63] & 8) : true, sda = (drive & 4 ? (xr[0x63] & 4) != 0 : true) && ddc.line_sda();
            return static_cast<uint8_t>((xr[0x63] & ~0x0cu) | (scl ? 8u : 0u) | (sda ? 4u : 0u));
        }
        return xr[i];
    }
    void xr_write(uint8_t i, uint8_t v) {
        if (i >= 0x50 && i <= 0x56 && i != 0x53) return fail("write of memory configuration XR%x", i);
        // XR53 bits 7:2 reserved, refresh 1X reserved (3.2.5); the BIOS picks the memory clock by its sizing tests (4.8.3)
        if (i == 0x53 && ((v ^ xr[0x53]) & 0xfc || (v & 2))) return fail("DRAM extended control %x", v);
        if (i == 0xce && v != xr[0xce]) return fail("memory clock XRCE %x over the BIOS's %x", v, xr[0xce]);
        if (i >= 0xc8 && i <= 0xcb) { // the DAC clock changes with DRAM refresh off (DoRestore)
            if (xr[0x53] & 3) fail("VCLK2 XR%x written with refresh on", i);
            ++vclk_writes;
        }
        if (i == 0xcb && ((v & 0x87) != kRefDiv1 || (v >> 4 & 7) > 5)) fail("VCLK2 divisor select %x", v); // loop /4M, reference /1
        if (i == 0x20 && (v & 0x30) == 0x30) fail("colour expansion depth reserved: the blitter has 8, 16 and 24 bpp (4.4.1)");
        xr[i] = v;
        if (i == 0x62 || i == 0x63) {
            const uint8_t drive = xr[0x62];
            ddc.update(drive & 8 ? (xr[0x63] & 8) != 0 : true, drive & 4 ? (xr[0x63] & 4) != 0 : true);
        }
    }

    // --- the blitter ---
    uint32_t ecpp() const { return (xr[0x20] >> 4 & 3) + 1; }
    // One packet if a whole one is queued
    static uint32_t packet_dwords(uint32_t v) { return v == 0x6000000au ? 12 : (v & 0xffff0000u) == fb::i740::kCtlBatch ? 2 : 1; }
    void step() {
        if (fifo.empty()) return;
        if ((fifo.front() & 0xffff0000u) == fb::i740::kCtlBatch) {
            if (fifo.size() < 2) return;
            const uint32_t qwords = (fifo.front() & 0xffff) + 1;
            fifo.pop_front();
            const uint32_t at = fifo.front();
            fifo.pop_front();
            return batch(at, qwords * 2);
        }
        if (fifo.front() != 0x6000000au) {
            fail("FIFO command %x", fifo.front());
            fifo.clear(), need = 0;
            return;
        }
        if (fifo.size() < 12) return;
        fifo.pop_front();
        for (uint32_t& v : br) v = fifo.front(), fifo.pop_front();
        blit();
    }
    bool in_mem(uint64_t a) const { return a < mem.size(); }
    void blit() {
        ++packets;
        const uint32_t b04 = br[4], rop = b04 & 0xff, bytes = br[10] & 0x1fff, rows = br[10] >> 16 & 0x1fff;
        const uint32_t dpitch = br[0] >> 16 & 0x1fff, spitch = br[0] & 0x1fff, e = ecpp();
        constexpr uint32_t kSolid = 1u << 19 | 1u << 18, kDirs = 3u << 8;
        if ((br[10] & 0xe000e000u) || (br[0] & 0xe000e000u)) return fail("BR08 %x or BR00 %x beyond 13 bits", br[10], br[0]);
        if (!bytes || !rows || bytes % e) return fail("blit of %u bytes by %u rows", bytes, rows);
        if (br[2] || br[3] || br[5] || br[8] || br[9]) return fail("unused blit register set");
        if (rop == 0xf0 && (b04 & ~0xffu) == kSolid) {
            if (br[1] >> 8 * e || br[6]) return fail("fill colour %x at %u bytes", br[1], e);
            for (uint32_t r = 0; r < rows; ++r) {
                const uint64_t a = br[7] + uint64_t{r} * dpitch;
                if (!in_mem(a + bytes - 1)) return fail("fill beyond memory at %x", static_cast<uint32_t>(a));
                for (uint32_t i = 0; i < bytes; ++i) mem[a + i] = static_cast<uint8_t>(br[1] >> 8 * (i % e));
            }
            ++fills;
            return;
        }
        if (rop != 0xcc || (b04 & ~(0xffu | kDirs)) || br[1]) return fail("BR04 %x not modelled", b04);
        const bool up = b04 & 1u << 9, rtl = b04 & 1u << 8;
        for (uint32_t r = 0; r < rows; ++r) {
            const int64_t step_d = up ? -int64_t{dpitch} : int64_t{dpitch}, step_s = up ? -int64_t{spitch} : int64_t{spitch};
            const int64_t d0 = br[7] + step_d * r, s0 = br[6] + step_s * r;
            const int64_t dl = rtl ? d0 - bytes + 1 : d0, sl = rtl ? s0 - bytes + 1 : s0;
            if (dl < 0 || sl < 0 || !in_mem(static_cast<uint64_t>(dl + bytes - 1)) || !in_mem(static_cast<uint64_t>(sl + bytes - 1)))
                return fail("copy beyond memory at %x from %x", static_cast<uint32_t>(dl), static_cast<uint32_t>(sl));
            for (uint32_t i = 0; i < bytes; ++i) {
                const int64_t k = rtl ? -int64_t{i} : int64_t{i};
                mem[static_cast<size_t>(d0 + k)] = mem[static_cast<size_t>(s0 + k)];
            }
        }
        ++copies;
    }
    void drain() {
        for (uint32_t i = 0; i < 1000000 && !fifo.empty(); ++i) step();
    }

    // --- fences: the CPU, the blitter and the engine see linear rows through them; memory here is the linear view ---
    uint32_t fence[fb::i740::kFences] = {};
    uint64_t fence_writes = 0;
    struct Range {
        uint64_t from, to;
        uint32_t pitch;
    };
    Range fence_range(uint32_t v) const { return {(v & 0xfffu) * 2048ull, (v >> 12 & 0xfffu) * 2048ull, (v >> 24 & 31u) * 128u}; }
    void fence_write(uint32_t i, uint32_t v) {
        ++fence_writes;
        if (v & 0xe0000000u) return fail("fence %u bits %x", i, v);
        fence[i] = v;
        const Range r = fence_range(v);
        if (!r.pitch || r.to <= r.from) return; // free, or written field by field as the HAL does
        if (r.to > mem.size()) return fail("fence %u beyond local memory, %x", i, v);
        for (uint32_t k = 0; k < fb::i740::kFences; ++k) {
            const Range o = fence_range(fence[k]);
            if (k != i && o.pitch && o.to > o.from && r.from < o.to && o.from < r.to) return fail("fences %u and %u overlap", i, k);
        }
    }
    // A buffer of the engine at pitch: inside one fence of the same pitch, or outside every fence
    bool fence_ok(uint64_t from, uint64_t to, uint32_t pitch) {
        for (uint32_t k = 0; k < fb::i740::kFences; ++k) {
            const Range r = fence_range(fence[k]);
            if (!r.pitch || r.to <= r.from || to <= r.from || from >= r.to) continue;
            if (from < r.from || to > r.to || r.pitch != pitch) return fail("buffer at %x across fence %u", static_cast<uint32_t>(from), k), false;
        }
        return true;
    }

    // --- AGP memory: the host pages the test bound in the GART, by bus address ---
    std::function<uint8_t*(uint64_t bus, uint32_t n)> agp;
    uint8_t* at_agp(uint64_t bus, uint32_t n) {
        uint8_t* p = bus >= mem.size() && agp ? agp(bus, n) : nullptr;
        if (!p) fail("engine access to %x, not in bound AGP pages", static_cast<uint32_t>(bus));
        return p;
    }

    // --- the 3D engine ---
    uint64_t batches = 0, stores = 0, flushes = 0, triangles = 0, pixels = 0, map_loads = 0;
    uint32_t st[0x27] = {};
    uint64_t seen = 0; // single states, bit per op
    bool have_color = false, have_depth = false, have_map = false, have_fog = false;
    uint32_t color_at = 0, color_info = 0, depth_at = 0, depth_pitch = 0, fog = 0, stipple[32] = {};
    struct Map {
        uint32_t n = 0, fmt = 0, size = 0, at[fb::i740::kMapMaxLevels] = {};
    } map;
    std::map<uint64_t, uint64_t> cached; // texels of the maps since the last flush

    void batch(uint32_t at, uint32_t dwords) {
        using namespace fb::i740;
        ++batches;
        const uint8_t* b = at_agp(at, dwords * 4);
        if (!b || (at & 7)) return fail("batch at %x", at);
        std::vector<uint32_t> w(dwords);
        memcpy(w.data(), b, dwords * 4);
        for (uint32_t i = 0; i < dwords;) {
            const uint32_t c = w[i], client = c >> kClientShift, left = dwords - i;
            uint32_t n = 1;
            if (client == kCmdPrim >> kClientShift) {
                n = 2 + (c & 0xffff);
                if (left < n) return fail("primitive of %u dwords beyond the batch", n);
                prim(c, w[i + 1], &w[i + 2]);
            } else if (client == kCmdState >> kClientShift) {
                const uint32_t op = c >> 16 & 0xff;
                n = op & 0x80 ? 2 + (c & 0xffff) : 1;
                if (left < n) return fail("state %x beyond the batch", c);
                state(op, c & 0xffff, &w[i + 1]);
            } else if (client == kCmdStipple >> kClientShift) {
                n = 2 + (c & 0xffff);
                if (left < n) return fail("stipple %x beyond the batch", c);
                if (c != kOpStippleRow || w[i + 1] > 31) return fail("stipple or palette %x", c); // palettes: no paletted maps modelled
                stipple[w[i + 1]] = w[i + 2];
            } else if (c == kCtlStore) {
                n = 3;
                if (left < n) return fail("store beyond the batch");
                if (uint8_t* p = at_agp(w[i + 1], 4)) memcpy(p, &w[i + 2], 4);
                ++stores;
            } else if (c == kCtlFlush) {
                cached.clear(), ++flushes;
            } else if (c != kCmdNoop) {
                return fail("batch instruction %x", c);
            }
            i += n;
        }
    }

    void state(uint32_t op, uint32_t v, const uint32_t* p) {
        using namespace fb::i740;
        auto bad = [&] { fail("state %x value %x", op, v); };
        switch (op) {
        case kOpMap: {
            const uint32_t n = p[0];
            if (v != n + 2 || !n || n > kMapMaxLevels) return bad();
            map.n = n, map.fmt = p[1], map.size = p[2], have_map = true;
            for (uint32_t l = 0; l < n; ++l) map.at[l] = p[3 + l];
            return;
        }
        case kOpColor:
            if (v != 1) return bad();
            color_at = p[0], color_info = p[1], have_color = true;
            return;
        case kOpDepth:
            if (v != 1) return bad();
            depth_at = p[0], depth_pitch = p[1] * 8, have_depth = true;
            return;
        case kOpFog:
            if (v != 0 || (p[0] >> 24)) return bad();
            fog = p[0], have_fog = true;
            return;
        default: break;
        }
        if (op >= 0x27 || (op & 0x80)) return bad();
        // values as the HAL sends them; others are not modelled
        bool ok = true;
        switch (op) {
        case kSDither: ok = v == kDitherOff; break; // the 5/6 bit dither pattern is not known
        case kSZEnable: ok = v <= kZOn; break;
        case kSZWrite: ok = (v | kZWriteOn) == (kZWriteKeep | kZWriteOn); break;
        case kSAlphaTest: case kSBlend: case kSFog: case kSSpecular: case kSStipple: case kSTexture: ok = v <= 1; break;
        case kSLodDither: ok = v == 0 || v == kLodDitherDefault; break;
        case kSWrapU: case kSWrapV: ok = v == kWrapRepeat || v == kWrapMirror || v == kWrapClamp; break;
        case kSMinFilter: ok = v >= kMinNearest && v <= kMinMipLinear; break;
        case kSMagFilter: ok = v == kMagNearest || v == kMagLinear; break;
        case kSTexBlend: ok = v <= kTexBlendModulateAlpha; break;
        case kSLodBias: break;
        case kSSrcBlend: case kSDstBlend: ok = v >= kBlendZero && v <= kBlendInvDstColor && v != kBlendDstAlpha && v != kBlendInvDstAlpha; break;
        case kSCull: ok = v == kCullNone; break;
        case kSZFunc: case kSAlphaFunc: ok = v >= kCmpNever && v <= kCmpAlways; break;
        case kSAlphaRef: ok = !(v & ~kAlphaRefMask); break;
        case kSFill: ok = v == kFillSolid; break;
        case kSShade: ok = v == kShadeGouraud; break;
        case kSAaMode: ok = v == kAaModeDefault; break;
        case kSUnk20: ok = v == kUnk20Default; break;
        case kSColorKey: ok = v == kKeyOff; break;
        case kSEdgeAa: case kSMono: case kSUnk0b: case kSUnk0c: case kSUnk14: case kSZBias: case kSUnk1f: case kSUnk21: case kSUnk25: ok = !v; break;
        default: ok = false; break;
        }
        if (!ok) return bad();
        st[op] = v, seen |= uint64_t{1} << op;
    }

    // --- textures: tiles of the HAL in AGP memory ---
    uint32_t lw(uint32_t l) const { return std::max((1u << (map.size & 15)) >> l, 1u); }
    uint32_t lh(uint32_t l) const { return std::max((1u << (map.size >> 16 & 15)) >> l, 1u); }
    bool map_ok() {
        using namespace fb::i740;
        const uint32_t f = map.fmt & 0x3f0000u, lw2 = map.size & 0xffff, lh2 = map.size >> 16;
        if (f != kMapRgb565 && f != kMapArgb1555 && f != kMapArgb4444) return fail("map format %x", map.fmt), false;
        if (lw2 > kMapMaxLog2 || lh2 > kMapMaxLog2 || map.n > std::max(lw2, lh2) + 1) return fail("map size %x with %u levels", map.size, map.n), false;
        const uint32_t tile = map.fmt >> kMapTileShift & 7;
        if (!(map.fmt & kMapBase) || (map.fmt & ~(7u << kMapTileShift | kMapBase | 0x3f0000u)) || (tile && 1u << tile != tile_rows(lh(0), 16)))
            return fail("map format %x for height %u", map.fmt, lh(0)), false;
        uint64_t hash = 1469598103934665603ull;
        for (uint32_t l = 0; l < map.n; ++l) {
            const uint32_t w = lw(l), h = lh(l);
            if (map.at[l] < mem.size()) return fail("map level %u in local memory at %x (SDM: textures in AGP memory only)", l, map.at[l]), false;
            if (map.at[l] & 7) return fail("map level address %x", map.at[l]), false;
            if (!at_agp(map.at[l], static_cast<uint32_t>(tile ? tiled_bytes(w, h, 16) : uint64_t{w} * h * 2))) return false;
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) hash = (hash ^ texel_bits(l, x, y)) * 1099511628211ull;
        }
        const uint64_t key = uint64_t{map.at[0]} | uint64_t{map.n} << 32 | uint64_t{map.size & 0xf000f} << 36;
        auto [it, fresh] = cached.emplace(key, hash);
        if (!fresh && it->second != hash) return fail("map at %x holds older texels without a flush", map.at[0]), false;
        ++map_loads;
        return true;
    }
    uint32_t texel_bits(uint32_t l, uint32_t x, uint32_t y) {
        const uint32_t w = lw(l), h = lh(l), tile = map.fmt >> fb::i740::kMapTileShift & 7;
        const uint64_t off = tile ? fb::i740::tiled_offset(x, y, w, fb::i740::tile_rows(h, 16), 16) : (uint64_t{y} * w + x) * 2;
        const uint8_t* p = agp ? agp(map.at[l] + off, 2) : nullptr;
        return p ? p[0] | p[1] << 8 : 0;
    }
    Color texel(uint32_t l, int x, int y) {
        const int n[2] = {static_cast<int>(lw(l)), static_cast<int>(lh(l))};
        int v[2] = {x, y};
        for (int i = 0; i < 2; ++i) {
            int& c = v[i];
            const int m = n[i];
            switch (st[i ? fb::i740::kSWrapV : fb::i740::kSWrapU]) {
            case fb::i740::kWrapRepeat: c = ((c % m) + m) % m; break;
            case fb::i740::kWrapMirror: c = ((c % (2 * m)) + 2 * m) % (2 * m), c = c < m ? c : 2 * m - 1 - c; break;
            default: c = std::clamp(c, 0, m - 1); break;
            }
        }
        const uint32_t p = texel_bits(l, static_cast<uint32_t>(v[0]), static_cast<uint32_t>(v[1]));
        auto f = [p](int shift, int bits) { return (p >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        switch (map.fmt & 0x3f0000u) {
        case fb::i740::kMapRgb565: return {{f(11, 5), f(5, 6), f(0, 5), 1}};
        case fb::i740::kMapArgb1555: return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        default: return {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        }
    }
    Color filtered(uint32_t l, double s, double t, bool lin) {
        const double x = s * lw(l), y = t * lh(l);
        if (!lin) return texel(l, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)));
        const int x0 = static_cast<int>(std::floor(x - 0.5)), y0 = static_cast<int>(std::floor(y - 0.5));
        const double fx = x - 0.5 - x0, fy = y - 0.5 - y0;
        Color r{};
        for (int i = 0; i < 4; ++i) {
            const double wgt = (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
            if (wgt == 0) continue;
            const Color c = texel(l, x0 + (i & 1), y0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r.c[k] += c.c[k] * wgt;
        }
        return r;
    }
    // Minification 3 and 4 with mipmaps: the nearest level, or between the two nearest ones (the HAL's MIP and LINEARMIP
    // filters); texels bilinear with the LOD dither weight 0, as the HAL sends D3D LINEARMIP* (UNVERIFIED, also the
    // interpolation between levels, which the SDM's dither weight suggests is a dither)
    Color sample(double s, double t, double rho) {
        using namespace fb::i740;
        const double bias = (static_cast<int16_t>(st[kSLodBias]) + static_cast<int32_t>(kLodBiasOffset)) / static_cast<double>(kLodBiasOne);
        double lod = std::log2(std::max(rho, 1e-9)) + bias;
        const uint32_t minf = st[kSMinFilter];
        if (lod <= 0) return filtered(0, s, t, st[kSMagFilter] == kMagLinear);
        if (minf <= kMinLinear || map.n == 1) return filtered(0, s, t, minf == kMinLinear || (minf > kMinLinear && !st[kSLodDither]));
        const bool lin = !st[kSLodDither];
        lod = std::min(lod, static_cast<double>(map.n - 1));
        if (minf == kMinMipNearest) return filtered(std::min(static_cast<uint32_t>(std::ceil(lod + 0.5) - 1), map.n - 1), s, t, lin);
        const auto a = static_cast<uint32_t>(std::floor(lod)), b = std::min(a + 1, map.n - 1);
        const Color p = filtered(a, s, t, lin), q = filtered(b, s, t, lin);
        Color r;
        for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (lod - a);
        return r;
    }

    // --- triangles ---
    struct Vtx {
        double x, y, z, w, u, v;
        uint32_t argb, spec;
    };
    static double f32(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
    uint32_t cw() const { return ((color_info & 0x1ff) + 1) * 4; }
    uint32_t ch() const { return ((color_info >> 9 & 0xff) + 1) * 4; }
    uint32_t cpitch() const { return (color_info >> 17 & 0x1ff) * 8; }
    void prim(uint32_t c, uint32_t count, const uint32_t* p) {
        using namespace fb::i740;
        const uint32_t dwords = c & 0xffff, kTri = 3 * kVertexDwords;
        if ((c & 0x1fff0000u) != kPrimTriList) return fail("primitive %x", c);
        if (!dwords || dwords % kTri || count != dwords / kTri - 1) return fail("%u dwords of %u triangles", dwords, count + 1);
        constexpr uint64_t kSingles = ((uint64_t{1} << (kSColorKey + 1)) - 1) | uint64_t{1} << kSUnk25; // the key values only with a key
        if ((seen & kSingles) != kSingles || !have_color || !have_depth || !have_fog) return fail("triangles before all of the state, %x", static_cast<uint32_t>(seen));
        if (!(color_info >> 26 & 1) || (color_info >> 27)) return fail("colour buffer %x", color_info);
        const uint32_t h = ch(), pitch = cpitch();
        if (color_at >= mem.size() || depth_at >= mem.size()) return fail("render target in AGP memory (SDM: local memory only)");
        if ((color_at & 7) || (depth_at & 7) || !pitch || cw() * 2 > pitch + 6 || uint64_t{color_at} + uint64_t{pitch} * h > mem.size()) return fail("colour buffer at %x, %x", color_at, color_info);
        if (!fence_ok(color_at, color_at + uint64_t{pitch} * h, pitch)) return;
        if (st[kSZEnable] || (st[kSZWrite] & kZWriteOn)) {
            if (!depth_pitch || uint64_t{depth_at} + uint64_t{depth_pitch} * h > mem.size()) return fail("depth buffer at %x, pitch %u", depth_at, depth_pitch);
            if (!fence_ok(depth_at, depth_at + uint64_t{depth_pitch} * h, depth_pitch)) return;
        }
        if (st[kSTexture] && (!have_map || !map_ok())) return fail("texture without a valid map");
        for (uint32_t i = 0; i < dwords; i += kTri) {
            Vtx v[3];
            for (Vtx& o : v) {
                o.x = f32(*p++), o.y = f32(*p++), o.z = f32(*p++), o.w = f32(*p++), o.argb = *p++, o.spec = *p++, o.u = f32(*p++), o.v = f32(*p++);
            }
            triangle(v);
        }
    }
    void triangle(const Vtx* v) {
        using namespace fb::i740;
        ++triangles;
        for (int i = 0; i < 3; ++i)
            if (!(v[i].x >= -1 && v[i].x <= 2048 && v[i].y >= -1 && v[i].y <= 1024 && v[i].w > 0 && v[i].z >= 0 && v[i].z <= 1))
                return fail("vertex outside of the range");
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double area = edge(v[0], v[1], v[2].x, v[2].y);
        if (area == 0) return;
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))));
        const int x1 = std::min(static_cast<int>(cw()) - 1, static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))));
        const int y1 = std::min(static_cast<int>(ch()) - 1, static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))));
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / area;
        };
        auto coord = [&](double x, double y, double& s, double& t) { // u, v with perspective through 1/w
            double w[3], q = 0;
            weights(x, y, w);
            s = t = 0;
            for (int i = 0; i < 3; ++i) q += w[i] * v[i].w, s += w[i] * v[i].w * v[i].u, t += w[i] * v[i].w * v[i].v;
            s /= q, t /= q;
        };
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                double w[3];
                weights(x, y, w); // D3D: samples at the integer positions, top-left fill rule
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                    const double ex = (b.x - a.x) * (area > 0 ? 1 : -1), ey = (b.y - a.y) * (area > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0)));
                }
                if (!in) continue;
                if (st[kSStipple] && !(stipple[y & 31] >> (31 - (x & 31)) & 1)) continue; // bit 31 the left pixel: UNVERIFIED
                auto byte = [&](uint32_t Vtx::*m, int shift) {
                    double r = 0;
                    for (int i = 0; i < 3; ++i) r += w[i] * ((v[i].*m) >> shift & 255) / 255.0;
                    return sat(r);
                };
                Color c, spec;
                for (int k = 0; k < 4; ++k) c.c[k] = byte(&Vtx::argb, k == 3 ? 24 : 16 - 8 * k), spec.c[k] = byte(&Vtx::spec, k == 3 ? 24 : 16 - 8 * k);
                if (st[kSTexture]) {
                    const int qx = x & ~1, qy = y & ~1;
                    double s0, t0, sx, tx, sy, ty, s, t;
                    coord(qx, qy, s0, t0), coord(qx + 1, qy, sx, tx), coord(qx, qy + 1, sy, ty);
                    const double rho = std::max(std::hypot((sx - s0) * lw(0), (tx - t0) * lh(0)), std::hypot((sy - s0) * lw(0), (ty - t0) * lh(0)));
                    coord(x, y, s, t);
                    c = blend_texel(c, sample(s, t, rho));
                }
                if (st[kSSpecular])
                    for (int k = 0; k < 3; ++k) c.c[k] = sat(c.c[k] + spec.c[k]);
                if (st[kSFog]) {
                    const double f = spec.c[3];
                    for (int k = 0; k < 3; ++k) c.c[k] = c.c[k] * f + (fog >> (16 - 8 * k) & 255) / 255.0 * (1 - f);
                }
                shade(x, y, w[0] * v[0].z + w[1] * v[1].z + w[2] * v[2].z, c);
            }
    }
    // D3D's texture blends of the HAL (op 12)
    Color blend_texel(const Color& f, const Color& t) const {
        using namespace fb::i740;
        const bool alpha = (map.fmt & 0x3f0000u) != kMapRgb565;
        Color r;
        switch (st[kSTexBlend]) {
        case kTexBlendDecal: return t;
        case kTexBlendModulate:
            for (int k = 0; k < 3; ++k) r.c[k] = f.c[k] * t.c[k];
            r.c[3] = alpha ? t.c[3] : f.c[3];
            return r;
        case kTexBlendDecalAlpha:
            for (int k = 0; k < 3; ++k) r.c[k] = f.c[k] * (1 - t.c[3]) + t.c[k] * t.c[3];
            r.c[3] = f.c[3];
            return r;
        default:
            for (int k = 0; k < 4; ++k) r.c[k] = f.c[k] * t.c[k];
            return r;
        }
    }
    static bool compare(uint32_t f, double a, double b) {
        switch (f) {
        case 1: return false;
        case 2: return a < b;
        case 3: return a == b;
        case 4: return a <= b;
        case 5: return a > b;
        case 6: return a != b;
        case 7: return a >= b;
        default: return true;
        }
    }
    void shade(int x, int y, double z, Color c) {
        using namespace fb::i740;
        if (st[kSAlphaTest] && !compare(st[kSAlphaFunc], std::floor(sat(c.c[3]) * 255 + 0.5), st[kSAlphaRef])) return;
        if (st[kSZEnable] || (st[kSZWrite] & kZWriteOn)) {
            const uint64_t at = depth_at + uint64_t(y) * depth_pitch + uint64_t(x) * 2;
            const uint32_t old = mem[at] | mem[at + 1] << 8, nz = static_cast<uint32_t>(std::floor(sat(z) * 65535 + 0.5)); // z * 65535: UNVERIFIED
            if (st[kSZEnable] && !compare(st[kSZFunc], nz, old)) return;
            if (st[kSZWrite] & kZWriteOn) mem[at] = static_cast<uint8_t>(nz), mem[at + 1] = static_cast<uint8_t>(nz >> 8);
        }
        const uint64_t at = color_at + uint64_t(y) * cpitch() + uint64_t(x) * 2;
        const uint32_t d16 = mem[at] | mem[at + 1] << 8;
        const Color d{{(d16 >> 11) / 31.0, (d16 >> 5 & 63) / 63.0, (d16 & 31) / 31.0, 1}};
        if (st[kSBlend]) {
            const double sa = sat(c.c[3]);
            auto factor = [&](uint32_t code, int k) -> double {
                switch (code) {
                case kBlendZero: return 0;
                case kBlendOne: return 1;
                case kBlendSrcColor: return sat(c.c[k]);
                case kBlendInvSrcColor: return 1 - sat(c.c[k]);
                case kBlendSrcAlpha: return sa;
                case kBlendInvSrcAlpha: return 1 - sa;
                case kBlendDstColor: return d.c[k];
                case kBlendInvDstColor: return 1 - d.c[k];
                default: return 0;
                }
            };
            for (int k = 0; k < 3; ++k) c.c[k] = sat(sat(c.c[k]) * factor(st[kSSrcBlend], k) + d.c[k] * factor(st[kSDstBlend], k));
        }
        auto q = [](double v, int m) { return static_cast<uint32_t>(std::floor(sat(v) * m + 0.5)); };
        const uint32_t o = q(c.c[0], 31) << 11 | q(c.c[1], 63) << 5 | q(c.c[2], 31);
        mem[at] = static_cast<uint8_t>(o), mem[at + 1] = static_cast<uint8_t>(o >> 8);
        ++pixels;
    }

    // --- the display as programmed ---
    uint32_t vclk_m() const { return (xr[0xc8] | (xr[0xca] & 3u) << 8) + 2u; }
    uint32_t vclk_n() const { return (xr[0xc9] | (xr[0xca] >> 4 & 3u) << 8) + 2u; }
    uint32_t vclk_p() const { return xr[0xcb] >> 4 & 7u; }
    double vclk_khz() const { return 4.0 * kRefNum / kRefDen * vclk_m() / (vclk_n() * double(1u << vclk_p())); }
    double vco_khz() const { return vclk_khz() * (1u << vclk_p()); }
    uint32_t pitch_of_crtc() const { return (cr[0x13] | (cr[0x41] & 15) << 8) * 8u; }
    uint32_t start_of_crtc() const { return (cr[0x0d] | cr[0x0c] << 8 | (cr[0x40] & 0x3f) << 16 | cr[0x42] << 22) * 4u; }
    uint32_t hdisp() const { return (cr[1] + 1u) * 8; }
    uint32_t vdisp() const { return (cr[0x12] | (cr[7] & 2) << 7 | (cr[7] & 0x40) << 3 | (cr[0x31] & 0xf) << 8) + 1u; }
    uint32_t htotal() const { return ((cr[0] | cr[0x35] << 8) + 5u) * 8; }
    uint32_t vtotal() const { return (cr[6] | (cr[7] & 1) << 8 | (cr[7] & 0x20) << 4 | (cr[0x30] & 0xf) << 8) + 2u; }
    uint32_t shown(uint32_t x, uint32_t y, uint32_t cpp) const {
        const uint64_t a = start_of_crtc() + uint64_t{y} * pitch_of_crtc() + x * cpp;
        uint32_t v = 0;
        for (uint32_t i = 0; i < cpp && a + i < mem.size(); ++i) v |= uint32_t{mem[a + i]} << 8 * i;
        return v;
    }
    uint32_t cursor_base() const { return (xr[0xa2] >> 4 & 15u) << 12 | (xr[0xa3] & 0x3fu) << 16; }
    int32_t cursor_x() const { const int32_t v = xr[0xa4] | (xr[0xa5] & 7) << 8; return xr[0xa5] & 0x80 ? -v : v; }
    int32_t cursor_y() const { const int32_t v = xr[0xa6] | (xr[0xa7] & 7) << 8; return xr[0xa7] & 0x80 ? -v : v; }
};

} // namespace emu
