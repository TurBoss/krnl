// Model of the SGI O2 CRIME graphics for the host test: GBE registers, timing generator, tile list scanout, DDC
// monitor, and the rendering engine's interface, TLBs and FIFO status
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
#include "drivers/sgi-crime/regs.h"

#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace emu {

namespace C = fb::crime;

struct Card {
    std::function<void(const std::string&)> error;
    void fail(const std::string& s) {
        if (error) error(s);
    }

    // Main memory as the devices see it: 64 KiB tiles by device tile number
    std::map<uint32_t, uint8_t*> tiles;
    void map_tile(uint32_t dev, uint8_t* host) { tiles[dev >> C::kTileShift] = host; }
    uint8_t* dev_ptr(uint64_t dev) {
        auto it = tiles.find(static_cast<uint32_t>(dev >> C::kTileShift));
        return it == tiles.end() ? nullptr : it->second + (dev & (C::kTileBytes - 1));
    }

    // --- GBE ---
    std::map<uint32_t, uint32_t> gbe;
    std::vector<std::pair<uint32_t, uint32_t>> gbe_log; // writes in order
    uint32_t revision = 2;
    uint32_t y = 0;      // timing generator line, one step a read of vt_xy
    bool latch = true;   // frm_inhwctrl takes frm_control at once (frame start is always near)
    uint32_t cmap_writes = 0;
    DdcSlave ddc;
    bool ddc_fp = false; // the monitor on the flat panel lines
    uint32_t i2c_crt = 0, i2c_fp = 0;

    uint32_t g(uint32_t off) const {
        auto it = gbe.find(off);
        return it == gbe.end() ? 0 : it->second;
    }

    void reset_gbe() {
        gbe.clear(), gbe_log.clear();
        gbe[C::kGbeCtrlStat] = revision;
        gbe[C::kGbeVtXyMax] = 806u << 12 | 1344u; // a PROM mode runs
        gbe[C::kGbeVtVpixen] = C::on_off(806, 768);
        gbe[C::kGbeDotClock] = C::kDotClkRun;
        gbe[C::kGbeFrmControl] = 0x00300000u | C::kFrmDmaEnable;
        gbe[C::kGbeFrmInhwctrl] = gbe[C::kGbeFrmControl];
        y = 0, cmap_writes = 0, i2c_crt = i2c_fp = 0;
    }

    uint32_t gbe_r32(uint32_t off) {
        switch (off) {
        case C::kGbeVtXy: {
            const uint32_t vt = (g(C::kGbeVtXyMax) >> 12 & 0xfff) + 1;
            if (!(g(C::kGbeVtXy) & C::kVtXyFreeze)) y = (y + 1) % vt;
            return (g(C::kGbeVtXy) & C::kVtXyFreeze) | y << 12;
        }
        case C::kGbeCmFifo: return 0;
        case C::kGbeI2c:
        case C::kGbeI2cFp: {
            const bool mine = (off == C::kGbeI2cFp) == ddc_fp;
            const uint32_t drive = off == C::kGbeI2c ? i2c_crt : i2c_fp;
            const bool scl = !(drive & C::kI2cSclLow), sda = !(drive & C::kI2cSdaLow) && (!mine || ddc.line_sda());
            return (sda ? 0 : C::kI2cSdaLow) | (scl ? 0 : C::kI2cSclLow);
        }
        default: return g(off);
        }
    }

    void gbe_w32(uint32_t off, uint32_t v) {
        gbe_log.emplace_back(off, v);
        switch (off) {
        case C::kGbeFrmControl:
            if (latch) gbe[C::kGbeFrmInhwctrl] = v;
            break;
        case C::kGbeOvrControl: gbe[C::kGbeOvrInhwctrl] = v & 1; break;
        case C::kGbeDidControl: gbe[C::kGbeDidInhwctrl] = v & 1; break;
        case C::kGbeI2c:
        case C::kGbeI2cFp: {
            (off == C::kGbeI2c ? i2c_crt : i2c_fp) = v & 3;
            if ((off == C::kGbeI2cFp) == ddc_fp) ddc.update(!(v & C::kI2cSclLow), !(v & C::kI2cSdaLow));
            return;
        }
        default:
            if (off >= C::kGbeCmap && off < C::kGbeCmap + 0x6000) ++cmap_writes;
            break;
        }
        gbe[off] = v;
    }

    // The pixels the GBE scans for the frame programmed now: rows of width pixels of bpp/8 bytes each
    bool scan(uint32_t width, uint32_t height, std::vector<uint8_t>& out) {
        const uint32_t st = g(C::kGbeFrmSizeTile), sp = g(C::kGbeFrmSizePixel), ctl = g(C::kGbeFrmControl);
        const uint32_t depth = st >> 13 & 3, cpp = depth == 0 ? 1 : depth == 1 ? 2 : 4, whole = st >> 5 & 0xff, rhs = st & 0x1f;
        const uint32_t lines = sp >> 16;
        if (!(ctl & C::kFrmDmaEnable)) return false;
        const uint8_t* list = dev_ptr(ctl & C::kFrmTilePtrMask);
        if (!list) return false;
        out.assign(size_t{width} * height * cpp, 0);
        auto id = [&](uint32_t i) { return static_cast<uint32_t>(list[2 * i] << 8 | list[2 * i + 1]); };
        if (whole == 1 && !rhs && lines * 512u >= uint64_t{width} * height * cpp && lines != height) {
            // a one tile wide frame: the screen's bytes run through the tiles in list order
            for (size_t b = 0; b < out.size(); ++b) {
                const uint8_t* p = dev_ptr(uint64_t{id(static_cast<uint32_t>(b >> 16))} << 16 | (b & 0xffff));
                if (!p) return false;
                out[b] = *p;
            }
            return true;
        }
        const uint32_t used = whole + (rhs ? 1 : 0);
        if (lines != height || whole * 512 / cpp + rhs * 32 / cpp != width) return false;
        for (uint32_t yy = 0; yy < height; ++yy)
            for (uint32_t xb = 0; xb < width * cpp; ++xb) {
                const uint32_t t = (yy / 128) * used + xb / 512;
                const uint8_t* p = dev_ptr(uint64_t{id(t)} << 16 | (yy % 128) * 512 | xb % 512);
                if (!p) return false;
                out[size_t{yy} * width * cpp + xb] = *p;
            }
        return true;
    }

    // --- Rendering engine interface ---
    uint32_t intf_ctl = 0x7fffffffu; // reset value: count 127 overflows the 64 entries
    uint64_t tlb[0x800 / 8] = {};    // RE + 0x1000 .. 0x17ff
    uint32_t resets = 0, tlb_syncs = 0;
    bool stuck = false;              // the engine stays busy until the next reset
    std::function<void(uint32_t off, uint64_t v, bool is64)> pipe; // stores to 0x2000 .. 0x3fff

    uint32_t re_r32(uint32_t off) {
        if (off == C::kReStatus) return stuck ? 5u << 18 : C::kStatusIdle | C::kStatusSetupIdle | C::kStatusPipeIdle | C::kStatusMteIdle;
        if (off == C::kReIntfCtl) return intf_ctl;
        fail("RE read of " + std::to_string(off));
        return 0;
    }
    void re_store(uint32_t off, uint64_t v, bool is64) {
        if (off == C::kReIntfReset) {
            ++resets, stuck = false;
            return;
        }
        if (off == C::kReIntfCtl && !is64) {
            intf_ctl = static_cast<uint32_t>(v);
            if (C::intf_full(intf_ctl) > 63) fail("IntfBuf.ctl full beyond the 64 FIFO entries");
            return;
        }
        if (off == C::kReTlbSync) {
            ++tlb_syncs;
            return;
        }
        if (off >= C::kReTlbFb && off < C::kReTlbFb + 0x800) {
            if (!is64 || (off & 7)) fail("TLB store not 64 bit");
            tlb[(off - C::kReTlbFb) / 8] = v;
            return;
        }
        if (off >= 0x2000 && off < 0x4000) {
            if (C::intf_full(intf_ctl) > 63) fail("RE work before IntfBuf.ctl");
            if (pipe) pipe(off, v, is64);
            return;
        }
        fail("RE store to " + std::to_string(off));
    }

    // Window accessors of the driver
    uint32_t r32(uint32_t off) { return off >= C::kGbe ? gbe_r32(off - C::kGbe) : re_r32(off); }
    void w32(uint32_t off, uint32_t v) {
        if (off >= C::kGbe) gbe_w32(off - C::kGbe, v);
        else re_store(off, v, false);
    }
    void w64(uint32_t off, uint64_t v) {
        if (off >= C::kGbe) fail("64-bit GBE store");
        else re_store(off, v, true);
    }
};

} // namespace emu
