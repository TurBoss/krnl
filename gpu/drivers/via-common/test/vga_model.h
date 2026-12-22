// Model of the VIA VGA register file for host tests: sequencer, CRTC, graphics, attribute and DAC registers
// behind fb::vga::Io, with DDC slaves on SR26 and SR31
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
#include "drivers/common/vga_io.h"
#include <cstdint>
#include <functional>

namespace emu {

struct ViaVga {
    uint8_t sr[256] = {}, cr[256] = {}, gr[256] = {}, attr[32] = {};
    uint8_t misc = 0, sr_idx = 0, cr_idx = 0, gr_idx = 0, attr_idx = 0, pel_mask = 0xff;
    uint8_t dac[256][3] = {};
    uint32_t dac_w = 0, dac_r = 0, dac_comp = 0;
    bool attr_flip = false;
    DdcSlave ddc26, ddc31;
    std::function<void(uint8_t)> on_sr; // after a sequencer write, with its index
    uint32_t locked_writes = 0;         // writes to CR00-CR07 while CR11[7] protected them

    uint8_t ddc_read(uint8_t idx) const {
        const DdcSlave& d = idx == 0x26 ? ddc26 : ddc31;
        const uint8_t v = sr[idx];
        const bool scl = v & 0x20, sda = (v & 0x10) && (d.edid.empty() || d.line_sda()); // no slave without an EDID
        return static_cast<uint8_t>((v & 0xf3u) | (scl ? 0x08u : 0) | (sda ? 0x04u : 0));
    }
    uint8_t in(uint16_t off) {
        switch (off) {
        case fb::vga::kSrIdx + 1: return sr_idx == 0x26 || sr_idx == 0x31 ? ddc_read(sr_idx) : sr[sr_idx];
        case fb::vga::kCrIdx + 1: return cr[cr_idx];
        case fb::vga::kGrIdx + 1: return gr[gr_idx];
        case fb::vga::kSrIdx: return sr_idx;
        case fb::vga::kCrIdx: return cr_idx;
        case fb::vga::kGrIdx: return gr_idx;
        case fb::vga::kMiscR: return misc;
        case fb::vga::kInStat: return attr_flip = false, 0x08;
        case fb::vga::kAttrR: return attr[attr_idx & 31];
        case fb::vga::kPelMask: return pel_mask;
        case fb::vga::kDacData: {
            const uint8_t v = dac[dac_r & 255][dac_comp];
            if (++dac_comp == 3) dac_comp = 0, ++dac_r;
            return v;
        }
        default: return 0;
        }
    }
    void out(uint16_t off, uint8_t v) {
        switch (off) {
        case fb::vga::kSrIdx: sr_idx = v; break;
        case fb::vga::kSrIdx + 1:
            sr[sr_idx] = v;
            if (sr_idx == 0x26) ddc26.update(v & 0x20, v & 0x10);
            if (sr_idx == 0x31) ddc31.update(v & 0x20, v & 0x10);
            if (on_sr) on_sr(sr_idx);
            break;
        case fb::vga::kCrIdx: cr_idx = v; break;
        case fb::vga::kCrIdx + 1:
            if (cr_idx < 8 && (cr[0x11] & 0x80)) {
                ++locked_writes;
                if (cr_idx == 7) cr[7] = static_cast<uint8_t>((cr[7] & ~0x10u) | (v & 0x10u)); // only line compare bit 8
                break;
            }
            cr[cr_idx] = v;
            break;
        case fb::vga::kGrIdx: gr_idx = v; break;
        case fb::vga::kGrIdx + 1: gr[gr_idx] = v; break;
        case fb::vga::kMiscW: misc = v; break;
        case fb::vga::kAttr:
            if (!attr_flip) attr_idx = v;
            else attr[attr_idx & 31] = v;
            attr_flip = !attr_flip;
            break;
        case fb::vga::kPelMask: pel_mask = v; break;
        case fb::vga::kDacWIdx: dac_w = v, dac_comp = 0; break;
        case fb::vga::kDacRIdx: dac_r = v, dac_comp = 0; break;
        case fb::vga::kDacData:
            dac[dac_w & 255][dac_comp] = v;
            if (++dac_comp == 3) dac_comp = 0, ++dac_w;
            break;
        default: break;
        }
    }
    // fb::vga::Io whose base is 0: offsets from 0x3c0 arrive as addresses
    fb::vga::Io io() {
        fb::vga::Io r;
        r.ctx = this;
        r.in = [](void* c, uintptr_t a) { return static_cast<ViaVga*>(c)->in(static_cast<uint16_t>(a)); };
        r.out = [](void* c, uintptr_t a, uint8_t v) { static_cast<ViaVga*>(c)->out(static_cast<uint16_t>(a), v); };
        return r;
    }
};

} // namespace emu
