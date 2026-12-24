// IBM RGB524/526/528 RAMDACs: indexed registers, identification, the pixel PLL in its two programming forms and the
// pixel formats. Shared by the boards that have one (number9-i128, 3dlabs-glint); how a board reaches the registers
// and which of its other registers it sets stays with the driver. Register map and values: X ramdac IBM.h / IBM.c
// (xorg-server 1.19), the Imagine 128 and GLINT X drivers; no RGB52x datasheet is at hand.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::ibm52x {

// Indexed registers (IBM.h)
constexpr uint8_t kRev = 0x00, kId = 0x01, kMiscClock = 0x02, kSync = 0x03, kHsyncPos = 0x04, kPwrMgmt = 0x05, kDacOp = 0x06,
                  kPalCtrl = 0x07, kSysclk = 0x08, kPixFmt = 0x0a, k8bpp = 0x0b, k16bpp = 0x0c, k24bpp = 0x0d, k32bpp = 0x0e,
                  kPllCtrl1 = 0x10, kPllCtrl2 = 0x11, kSysRefDiv = 0x15, kSysVcoDiv = 0x16, kSysN = 0x15, kSysM = 0x16,
                  kSysP = 0x17, kSysC = 0x18, kF0 = 0x20, kMisc1 = 0x70, kMisc2 = 0x71, kMisc3 = 0x72, kMisc4 = 0x73,
                  kKeyCtl = 0x78;
// The M/N pair n of PLL control 1 mode 3 (Imagine 128 driver), the M, N, P, C group n of mode 5 (GLINT driver)
constexpr uint8_t pair_m(uint32_t n) { return static_cast<uint8_t>(kF0 + 2 * n); }
constexpr uint8_t pair_n(uint32_t n) { return static_cast<uint8_t>(kF0 + 2 * n + 1); }
constexpr uint8_t group(uint32_t n, uint32_t i) { return static_cast<uint8_t>(kF0 + 4 * n + i); }

// misc1, misc2 bits of the GLINT driver (IBM.h)
constexpr uint8_t kSensDisable = 0x10, kVram64 = 0x01, kPclkPll = 0x40, kColRes8 = 0x04, kPortVram = 0x01;

// IBMramdacProbe: id 2 with revision 0xc0 an RGB526, 0x80 an RGB526DB, 0xf0 / 0xe0 an RGB524 / 524A; misc1 bits 0-1 both
// set on an RGB528
constexpr uint8_t kId52x = 0x02, kRev526 = 0xc0, kRev526db = 0x80;
enum class Kind : uint8_t { kUnknown, k524, k526, k526db, k528 };
inline Kind kind(uint8_t id, uint8_t rev, uint8_t misc1) {
    if (id != kId52x) return Kind::kUnknown;
    if ((misc1 & 3u) == 3u) return Kind::k528;
    return rev == kRev526 ? Kind::k526 : rev == kRev526db ? Kind::k526db : rev == 0xf0 || rev == 0xe0 ? Kind::k524 : Kind::kUnknown;
}

// Pixel format and the register of the depth with its value (IBMramdac526SetBpp); fmt keeps bits 3-7 of kPixFmt
struct Format {
    uint8_t fmt, reg, value;
};
inline Format pixel_format(uint32_t depth, uint8_t fmt) {
    fmt &= 0xf8u;
    if (depth == 32) return {static_cast<uint8_t>(fmt | 6u), k32bpp, 0x03};
    if (depth == 15 || depth == 16) return {static_cast<uint8_t>(fmt | 4u), k16bpp, static_cast<uint8_t>(depth == 15 ? 0xc5 : 0xc7)};
    return {static_cast<uint8_t>(fmt | 3u), k8bpp, 0x00};
}

// Mode 3: reference ref / N (with DF < 3 halved) from min_vref to max_vref, VCO = vref * M from min_vco to max_vco, the
// output VCO >> (2 - DF) below DF 2; registers M = DF << 6 | (M & 0x3f) and N (i128IBMDAC.c:249-450). The closest
// within 1 %.
struct PairPll {
    uint32_t ref, min_vref, max_vref, min_vco, max_vco; // kHz
};
inline bool pair_pll(const PairPll& pll, uint32_t khz, uint32_t& m, uint32_t& n, uint32_t& df, uint32_t& out_khz) {
    if (khz < 25000 || khz > pll.max_vco) return false;
    const uint64_t want = uint64_t{khz} * 1000;
    uint64_t best = want;
    for (uint32_t f = 0; f < 4; ++f) {
        const uint32_t max_n = pll.ref / pll.min_vref >> (f < 3 ? 1 : 0);
        for (uint32_t tn = 2; tn < max_n; ++tn)
            for (uint32_t tm = 65; tm <= 128; ++tm) {
                const uint64_t vrf = uint64_t{pll.ref} * 1000 / tn >> (f < 3 ? 1 : 0);
                if (vrf > pll.max_vref * 1000ull || vrf < pll.min_vref * 1000ull) continue;
                const uint64_t vco = vrf * tm, out = f < 2 ? vco >> (2 - f) : vco;
                if (vco > pll.max_vco * 1000ull || vco < pll.min_vco * 1000ull) continue;
                const uint64_t diff = out > want ? out - want : want - out;
                if (diff < best) best = diff, m = tm, n = tn, df = f, out_khz = static_cast<uint32_t>(out / 1000);
            }
    }
    return best <= want / 100;
}

// Mode 5: VCO = ref / (N + 1) * (M + 1) with ref / (N + 1) at least 1 MHz, the output VCO / 2P (P 0: the VCO), C 1 up
// to a VCO of 128 MHz, else 2 (IBMramdac526CalculateMNPCForClock in its 100 Hz units; the GLINT driver passed kHz,
// which left N at 0 to 3). A pixel clock is rounded up; min_p is P's lower limit. Returns the clock, 0 for none.
inline uint32_t direct_pll(uint32_t ref, uint32_t khz, bool pixel, uint32_t min_p, uint32_t min_vco, uint32_t max_vco,
                           uint8_t& m, uint8_t& n, uint8_t& p, uint8_t& c) {
    uint32_t best = 0, err = ~0u;
    for (uint32_t nn = 0; nn <= 63 && ref / (nn + 1) >= 1000; ++nn)
        for (uint32_t mm = 0; mm <= 63; ++mm) {
            const uint32_t vco = ref / (nn + 1) * (mm + 1);
            if (vco < min_vco || vco > max_vco) continue;
            for (uint32_t pp = min_p; pp <= 4; ++pp) {
                const uint32_t clock = pp ? static_cast<uint32_t>(uint64_t{ref} * (mm + 1) / ((nn + 1) * 2 * pp)) : vco;
                if (pixel && clock < khz) continue;
                const uint32_t e = clock > khz ? clock - khz : khz - clock;
                if (e >= err) continue;
                err = e, best = clock;
                m = static_cast<uint8_t>(mm), n = static_cast<uint8_t>(nn), p = static_cast<uint8_t>(pp), c = vco <= 128000 ? 1 : 2;
                if (!err) return best;
            }
        }
    return best;
}

} // namespace fb::ibm52x
