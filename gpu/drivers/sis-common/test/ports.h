// Model of the relocated VGA ports of SiS cards for host tests: SR/CR/GR/attribute arrays, DAC, misc, the SR05
// password and the SR11 DDC lines
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/sis-common/sis.h"

namespace fb::sis::test {

struct Ports {
    uint8_t sr[256]{}, cr[256]{}, gr[256]{}, ar[32]{}, dac[256 * 3]{}, misc = 0;
    uint8_t sr_i = 0, cr_i = 0, gr_i = 0, ar_i = 0, dac_i = 0, dac_c = 0;
    bool ar_flip = false, unlocked = false, retrace = false;
    bool sda_in = true; // what the monitor drives
    uint32_t writes = 0;
    uintptr_t base = 0x1000 + kRelIo3c0; // where 0x3c0 is
    void (*on_sr)(Ports& p, uint8_t i, uint8_t v) = nullptr; // after a write of a sequencer register
};

inline uint8_t port_in(void* ctx, uintptr_t a) {
    auto& p = *static_cast<Ports*>(ctx);
    switch (a - p.base) {
    case vga::kSrIdx + 1:
        if (p.sr_i == 0x05) return p.unlocked ? kUnlocked : 0x21;
        if (p.sr_i == 0x11) return static_cast<uint8_t>((p.sr[0x11] & ~2u) | ((p.sr[0x11] & 2u) && p.sda_in ? 2u : 0u));
        return p.unlocked ? p.sr[p.sr_i] : 0;
    case vga::kCrIdx + 1: return p.cr[p.cr_i];
    case vga::kGrIdx + 1: return p.gr[p.gr_i];
    case vga::kAttrR: return p.ar[p.ar_i & 0x1f];
    case vga::kMiscR: return p.misc;
    case vga::kInStat:
        p.ar_flip = false;
        p.retrace = !p.retrace;
        return p.retrace ? 8 : 0;
    }
    return 0xff;
}

inline void port_out(void* ctx, uintptr_t a, uint8_t v) {
    auto& p = *static_cast<Ports*>(ctx);
    ++p.writes;
    switch (a - p.base) {
    case vga::kSrIdx: p.sr_i = v; break;
    case vga::kSrIdx + 1:
        if (p.sr_i == 0x05) p.unlocked = v == kUnlockKey;
        else if (p.unlocked) p.sr[p.sr_i] = v;
        if (p.on_sr && p.unlocked) p.on_sr(p, p.sr_i, v);
        break;
    case vga::kCrIdx: p.cr_i = v; break;
    case vga::kCrIdx + 1:
        if (p.cr_i <= 7 && (p.cr[0x11] & 0x80)) break; // CR0-7 protected
        p.cr[p.cr_i] = v;
        break;
    case vga::kGrIdx: p.gr_i = v; break;
    case vga::kGrIdx + 1: p.gr[p.gr_i] = v; break;
    case vga::kAttr:
        if (!p.ar_flip) p.ar_i = v;
        else p.ar[p.ar_i & 0x1f] = v;
        p.ar_flip = !p.ar_flip;
        break;
    case vga::kMiscW: p.misc = v; break;
    case vga::kDacWIdx: p.dac_i = v, p.dac_c = 0; break;
    case vga::kDacData:
        p.dac[p.dac_i * 3 + p.dac_c] = v;
        if (++p.dac_c == 3) p.dac_c = 0, ++p.dac_i;
        break;
    }
}

inline vga::Io io_for(Ports& p) {
    vga::Io io;
    io.ctx = &p, io.base = p.base, io.in = port_in, io.out = port_out;
    return io;
}

} // namespace fb::sis::test
