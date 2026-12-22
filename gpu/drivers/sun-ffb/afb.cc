// Elite3D float processors: Sun's microcode (afb.ucode), float commands, the texture colour table, drains
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/common/firmware.h"
#include "drivers/sun-ffb/ffb_internal.h"
#include "usr/usr.h"

namespace fb::ffb {

namespace {

constexpr uint32_t kKcsrFields = 0x555;
constexpr uint32_t kAscrFloats = 0x3f;
constexpr uint32_t kStatusEmpty = 0x80;
constexpr uint32_t kClutOff = 0x1000, kClutEntries = 256, kClutPkt = 11;

// afb.ucode: 8 byte ident, word count, 2 unused words, the words (big-endian)
constexpr uint32_t kUcodeHeader = 20, kUcodeRevWord = 0x404 / 4;

uint32_t kreg_rd(const FfbDev& d, uint32_t off) { return rd(kregs(d) + off); }
void kreg_wr(const FfbDev& d, uint32_t off, uint32_t v) { wr(kregs(d) + off, v); }

bool wait_raster_idle(FfbDev& d) {
    for (uint32_t i = 0; i < kSpin; ++i) {
        const uint32_t ucsr = fbc_rd(d, kRegUcsr);
        if (!(ucsr & kUcsrAllBusy)) {
            d.fifo = (ucsr & kUcsrFifoMask) > kFifoReserve ? (ucsr & kUcsrFifoMask) - kFifoReserve : 0u;
            return true;
        }
        if (ucsr & kUcsrAllErrors) wr(fbc(d) + kRegUcsr, kUcsrAllErrors);
    }
    ++d.lost, d.fifo = 0;
    return false;
}

// Sun's load_sram: room for a block, then 16 words through the kernel register port by one block store
bool sram_load(FfbDev& d, const uint32_t* ucode, uint32_t blocks) {
    put(d, kRegAfbSramAr, 0);
    for (uint32_t b = 0; b < blocks; ++b) {
        uint32_t i = 0;
        while ((fbc_rd(d, kRegUcsr) & kUcsrFifoMask) < 16u)
            if (++i == kSpin) return ++d.lost, false;
        block_store(kregs(d) + kKregSram, ucode + size_t{b} * 16u, true);
    }
    if (!wait_raster_idle(d)) return false;
    block_load(kregs(d) + kKregSram); // the read back makes sure the last block arrived
    return true;
}

// Sun's afb_floatcmd_complete: PATTERN0 written back once per float processor as a drain marker
bool floatcmd_complete(FfbDev& d, uint32_t floats) {
    if (!wait_raster_idle(d)) return false;
    const uint32_t v = fbc_rd(d, kRegPattern0);
    for (uint32_t i = 0; (fbc_rd(d, kRegAfbStatus) & 0xfff) < 14u;)
        if (++i == kSpin) return ++d.lost, false;
    for (uint32_t i = 0; i < (floats == 0x07 ? 3u : 6u); ++i) put(d, kRegPattern0, v);
    return wait_raster_idle(d);
}

bool upload(FfbDev& d, const uint32_t* ucode, uint32_t blocks) {
    const uint32_t floats = kreg_rd(d, kKregAscr) & kAscrFloats;
    // touching the enable mask while the floats run can lock up
    if (!wait_raster_idle(d)) return false;
    put(d, kRegAfbFem, floats);
    kreg_wr(d, kKregAscr, kAscrStop);
    if (!wait_raster_idle(d)) return false;
    // floats 1..n first, float 0 on its own
    if (floats & ~1u) {
        put(d, kRegAfbFem, floats & ~1u);
        if (!sram_load(d, ucode, blocks)) return false;
    }
    put(d, kRegAfbFem, floats & 1u);
    if (!sram_load(d, ucode, blocks)) return false;
    // Sun's afb_ucode_loaded
    kreg_wr(d, kKregKcsr, (kreg_rd(d, kKregKcsr) & ~kKcsrFields) | 0x41);
    put(d, kRegAfbFem, floats);
    kreg_wr(d, kKregAscr, kAscrRestart);
    if (!floatcmd_complete(d, floats)) return false;
    const uint32_t inmode = fbc_rd(d, kRegAfbInMode);
    put(d, kRegAfbInMode, 0x17);
    put(d, kRegAfbFloatCmd, 0x05);
    put(d, kRegAfbFloatLast, 0);
    put(d, kRegAfbInMode, inmode);
    wr(fbc(d) + kRegUcsr, kUcsrReadErr);
    kreg_wr(d, kKregKcsr, (kreg_rd(d, kKregKcsr) & ~kKcsrFields) | 0x40);
    return wait_raster_idle(d);
}

uint32_t tex_rd(const FfbDev& d, uint32_t off) { return rd(fbc(d) + kAfbTexOff + off); }

bool clut_identity(const FfbDev& d) {
    return tex_rd(d, kClutOff + 4) == 0x01010101u && tex_rd(d, kClutOff + 12) == 0x03030303u &&
           tex_rd(d, kClutOff + 4 * 255) == 0xffffffffu;
}

// The table address wraps at 256 entries: padding continues the ramp
bool clut_packet(FfbDev& d, uint32_t& next, uint32_t n) {
    if (!fifo_reserve(d, n)) return false;
    for (uint32_t i = 0; i < n; ++i, ++next) put(d, i + 1 < n ? kRegAfbFloatCmd : kRegAfbTexEnd, next % kClutEntries * 0x01010101u);
    return true;
}

// Identity ramp the way the Solaris kernel restores texture memory: download mode, the last word to 0x11c0
bool clut_load(FfbDev& d) {
    const uint32_t full = kClutEntries / kClutPkt, rest = kClutEntries % kClutPkt;
    const uint32_t tail = (rest > 7u ? rest : 7u) | 1u; // odd and at least 7 words
    uint32_t next = 0;
    if (!fifo_reserve(d, 5)) return false;
    put(d, kRegAfbTexFmt, 0x1400 | kClutPkt << 2);
    put(d, kRegAfbDlCtl, 0x03800020u | (kClutPkt + 1));
    put(d, kRegAfbInMode, 0x3e);
    put(d, kRegAfbPrim, 0x600);
    put(d, kRegAfbDlAddr, 0);
    for (uint32_t i = 0; i < full; ++i)
        if (!clut_packet(d, next, kClutPkt)) return false;
    if (rest) {
        if (!fifo_reserve(d, 1)) return false;
        put(d, kRegAfbDlCtl, 0x03800020u | (tail + 1));
        if (!clut_packet(d, next, tail)) return false;
    }
    if (!fifo_reserve(d, 2)) return false;
    put(d, kRegAfbInMode, 0x17);
    put(d, kRegAfbPrim, 0x600);
    return wait_idle(d) && clut_identity(d);
}

} // namespace

bool afb_ucode_missing(const FfbDev& d) { return afb(d) && (fbc_rd(d, kRegAfbFem) & kFemMask) == kFemBootOnly; }

bool afb_load_ucode(FfbDev& d) {
    if (!afb_ucode_missing(d)) return true;
    uint8_t* buf = nullptr;
    size_t len = 0;
    if (!fw::Reader(*d.ring).load("afb.ucode", &buf, &len, kUcodeHeader + 0x408u, 1u << 20)) {
        usr::KlogLine(*d.ring).s("sun-ffb: no afb.ucode in the firmware directories: Elite3D without acceleration");
        return false;
    }
    const uint32_t words = static_cast<uint32_t>(buf[8]) << 24 | static_cast<uint32_t>(buf[9]) << 16 |
                           static_cast<uint32_t>(buf[10]) << 8 | buf[11];
    bool ok = words && !(words % 16u) && words * 4u >= 0x408u && len >= kUcodeHeader + size_t{words} * 4u;
    uint32_t* ucode = ok ? static_cast<uint32_t*>(usr::malloc(size_t{words} * 4u)) : nullptr;
    if (ucode) {
        for (uint32_t i = 0; i < words; ++i) {
            const uint8_t* p = buf + kUcodeHeader + size_t{i} * 4u;
            ucode[i] = static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
        }
        ok = afb_upload_ucode(d, ucode, words);
        usr::free(ucode);
    } else {
        usr::KlogLine(*d.ring).s("sun-ffb: afb.ucode is malformed");
        ok = false;
    }
    usr::free(buf);
    return ok;
}

bool afb_upload_ucode(FfbDev& d, const uint32_t* ucode, uint32_t words) {
    const bool ok = upload(d, ucode, words / 16u) && !afb_ucode_missing(d);
    forget_regs(d);
    usr::KlogLine(*d.ring).s("sun-ffb: float microcode ").u(ucode[kUcodeRevWord] >> 16 & 0xff).s(".").u(ucode[kUcodeRevWord] >> 8 & 0xff)
        .s(".").u(ucode[kUcodeRevWord] & 0xff).s(ok ? " loaded, FEM 0x" : " failed, FEM 0x").x(fbc_rd(d, kRegAfbFem) & kFemMask, 2);
    return ok;
}

bool afb_float_cmd(FfbDev& d, uint32_t op, const uint32_t* w, uint32_t n) {
    if (!(d.caps & kCapFloats) || !n || !fifo_reserve(d, n + 1)) return false;
    put(d, kRegAfbFloatCmd, op);
    for (uint32_t i = 0; i + 1 < n; ++i) put(d, kRegAfbFloatCmd, w[i]);
    put(d, kRegAfbFloatLast, w[n - 1]);
    return true;
}

// Sun's register init of the floats, then the texture colour table once
bool afb_restore(FfbDev& d) {
    static constexpr uint32_t kInit[][2] = {{0x6c, 2}, {0x6f, 1}, {0x05, 0}};
    if (!(d.caps & kCapFloats)) return true;
    if (!fifo_reserve(d, 3)) return false;
    put(d, kRegAfbPrim, 0);
    put(d, kRegAfbInMode, 0x17);
    put(d, kRegMer, 0x03);
    for (const auto& c : kInit)
        if (!afb_float_cmd(d, c[0], &c[1], 1)) return false;
    if (!d.afb_clut_ok) {
        if (!wait_idle(d) || (!clut_identity(d) && !clut_load(d))) return false;
        d.afb_clut_ok = true;
    }
    return true;
}

// Queued float work still feeds the raster processor after the FBC reports idle
bool afb_drain(FfbDev& d) {
    if (!(d.caps & kCapFloats)) return true;
    for (uint32_t i = 0; i < kSpin; ++i) {
        const uint32_t v = fbc_rd(d, kRegAfbStatus);
        if ((v & kAfbStatusIdle) && (v & 0xfff) == kStatusEmpty) {
            d.fifo = 0;
            return true;
        }
    }
    ++d.lost;
    return false;
}

} // namespace fb::ffb
