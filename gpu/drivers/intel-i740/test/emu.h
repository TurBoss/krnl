// Model of the Intel i740 for host tests: the DRAM registers, memory clock and refresh as the Intel740 datasheet
// 290618-002 and the specification update 290622-002 describe them; the other VGA, XR and MR registers, VCLK2, DAC,
// cursor, the DDC lines and the blitter behind the FIFO from the register definitions of xf86-video-i740 1.4.0
// (i740_reg.h), the programming sequences of its i740_driver.c and i740_accel.c and of Linux i740fb.
// It stands for the documented behaviour, not for a real chip: packets run when the driver looks at the FIFO count or
// the busy bit, copies run byte by byte in the programmed directions, and what the sources leave open is rejected.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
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
            return;
        }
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
    void step() {
        if (fifo.empty()) return;
        if (fifo.front() != 0x6000000au) {
            fail("FIFO command %x", fifo.front());
            fifo.clear();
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
