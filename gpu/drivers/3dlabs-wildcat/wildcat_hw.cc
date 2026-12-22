// 3Dlabs Wildcat II board bring-up: configuration decode, PLLs, the external clock synthesizers, clocks, units,
// memory controller and display timing. The sequences follow the vendor miniport wcgmpd.sys 06.04.02.20 (VAs in the
// comments) with the class checks of the W2K 05.05.02.09 build, which knows the 07a2 board of the Sun XVR-500.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "wildcat_hw.h"

namespace fb::wildcat {

namespace {

constexpr uint32_t kPollUs = 1000000;

uint32_t rd(Hw& hw, uint32_t off) { return hw.ops->rd(hw, off); }
void wr(Hw& hw, uint32_t off, uint32_t v) { hw.ops->wr(hw, off, v); }
uint8_t rd8(Hw& hw, uint32_t off) { return hw.ops->rd8(hw, off); }
void udelay(Hw& hw, uint32_t us) { hw.ops->udelay(hw, us); }
void fifo(Hw& hw, uint32_t v) { wr(hw, kFifo, v); }

// 0x154a8: n times 1000 single microsecond stalls
void mdelay(Hw& hw, uint32_t ms) {
    while (ms--) udelay(hw, 1000);
}

void log(Hw& hw, const char* msg, uint32_t a, uint32_t b) {
    if (hw.ops->log) hw.ops->log(hw, msg, a, b);
}

// 16.16 helpers 0x1206e, 0x120a2
int32_t fixmul(int32_t a, int32_t b) { return static_cast<int32_t>((int64_t{a} * b + (1 << 15)) >> 16); }
int32_t fixdiv(int32_t a, int32_t b) { return static_cast<int32_t>((int64_t{a} << 16) / b); }

uint32_t div_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

bool poll_set(Hw& hw, uint32_t off, uint32_t mask) {
    for (uint32_t n = kPollUs; n; --n) {
        udelay(hw, 1);
        if (rd(hw, off) & mask) return true;
    }
    return false;
}

} // namespace

// 0x16754: unit select with ten settle writes when the unit byte changes
void unit_select(Hw& hw, uint32_t sel) {
    const uint32_t old = rd(hw, kUnitSel), settle = rd(hw, kSettle);
    wr(hw, kUnitSel, sel);
    if ((old ^ sel) & 0xff00)
        for (int i = 0; i < 10; ++i) wr(hw, kSettle, settle);
}

// 0x15a00: FIFO empty (0x100 free), then idle bit 15
bool fifo_wait_empty(Hw& hw) {
    uint32_t n = kPollUs;
    for (; n; --n) {
        udelay(hw, 1);
        if ((rd(hw, kFifoStatus) & 0x3ff) == 0x100) break;
    }
    return n && poll_set(hw, kFifoStatus, 0x8000);
}

// 0x18198: configuration block decode, Wildcat II layout
bool cfg_decode(Hw& hw) {
    Cfg& c = hw.cfg;
    const uint8_t* b = c.blk;
    for (uint32_t i = 0; i < kCfgBlkSize; ++i) c.blk[i] = rd8(hw, kCfgBlk + i);

    c.heads = b[0x05];
    c.units_x = b[0x04] & 0xf;
    c.units_y = b[0x04] >> 4;
    c.units = c.units_x * c.units_y;
    c.memfill = uint32_t{b[0x30]} << 24;
    c.family = b[0x21] >> 3;
    if (c.family > 2) return false;

    c.features = b[0x19] & 0x0f;
    if (b[0x19] & 0x80) c.features |= 0x20;
    if (b[0x19] & 0x40) c.features |= 0x40;
    c.i2c_synth = b[0x1a] >> 7;
    c.tex_clock = (b[0x19] >> 4) & 1;
    c.ser_synth_off = (b[0x1a] >> 6) & 1;
    c.ctl3198 = !((b[0x19] >> 5) & 1);
    c.core1_alt = b[0x1b] & 1;
    c.cfg_28a = (b[0x1b] >> 1) & 1;
    if (c.cfg_28a && !(rd(hw, kCtl31d8) & 1)) c.features |= 0x80;
    if (!c.ser_synth_off && hw.is_5110) c.features &= ~0x20u;

    c.tclk_tune = b[0x22] & 0x3f;
    c.tclk_range = (b[0x20] >> 4) & 7;
    c.tclk_mult = b[0x20] & 0xf;
    c.busctl = b[0x2d] & 0x3f;
    c.tbus_pll = ((((((b[0x26] & 0x30u) << 4 | b[0x23]) << 4 | (b[0x20] & 0xfu)) << 4 | (b[0x21] & 7u)) << 4)) | (b[0x21] & 7u);
    c.tbus_delay = ((b[0x42] & 0x7fu) << 8 | (b[0x41] & 0x7fu)) << 8 | (b[0x40] & 0x7fu);
    c.cbus_delay = 0;
    c.xclk_pll = ((((((b[0x24] & 0xc0u) << 2 | b[0x26]) << 4 | (b[0x24] & 0xfu)) << 7 | (b[0x25] & 0x38u)) << 1)) | (b[0x25] & 7u);
    c.xclk_delay = 0;
    c.cbus_pll = ((((((b[0x43] & 0x30u) << 4 | b[0x2b]) << 4 | (b[0x20] & 0xfu)) << 4 | (b[0x2c] & 7u)) << 4)) | (b[0x2c] & 7u);
    c.cbus_tdelay = ((b[0x4c] & 0x7fu) << 8 | (b[0x4b] & 0x7fu)) << 8 | (b[0x4a] & 0x7fu);
    c.tex_pll = ((((((b[0x43] & 3u) << 8 | b[0x28]) << 7 | (b[0x27] & 0x78u)) << 1 | (b[0x27] & 7u)) << 4)) | (b[0x27] & 7u);
    c.tex_delay = ((b[0x46] & 0x7fu) << 8 | (b[0x45] & 0x7fu)) << 8 | (b[0x44] & 0x7fu);
    c.fb_pll = ((((((b[0x43] & 0xcu) << 6 | b[0x2a]) << 7 | (b[0x29] & 0x78u)) << 1 | (b[0x29] & 7u)) << 4)) | (b[0x29] & 7u);
    c.fb_delay = ((b[0x49] & 0x7fu) << 8 | (b[0x48] & 0x7fu)) << 8 | (b[0x47] & 0x7fu);

    c.f_ser = 0x320000;
    c.f_bus = uint32_t{b[0x06]} << 16;
    c.f_core = uint32_t{b[0x13]} << 16;
    c.f_fb = uint32_t{b[0x12]} << 16;
    c.f_tex = c.tex_clock ? uint32_t{b[0x07]} << 16 : c.f_fb;
    c.f_cougar = (uint32_t{b[0x18]} + 0x32) << 16;
    c.f_cougar1 = (uint32_t{c.core1_alt ? b[0x4f] : b[0x18]} + 0x32) << 16;

    c.pll_fb = pll_word(c.f_fb);
    if (!c.pll_fb) return false;
    if (c.tex_clock && !(c.pll_tex = pll_word(c.f_tex))) return false;
    c.pll_bus = pll_word(0x42aac1);
    c.pll_core = pll_word(c.f_cougar);
    c.pll_core1 = pll_word(c.f_cougar1);
    if (!c.pll_bus || !c.pll_core || !c.pll_core1) return false;

    switch (b[0x37] >> 3) {
        case 4: c.memsize = 0x800000; break;
        case 5: case 0x14: c.memsize = 0x1000000; break;
        case 0x18: c.memsize = 0x2000000; break;
        case 0x19: case 0x1c: c.memsize = 0x4000000; break;
        case 0x1a: case 0x1d: c.memsize = 0x8000000; break;
        case 0x1e: c.memsize = 0x10000000; break;
        default: c.memsize = 0; return false;
    }
    c.r8098 = uint32_t{b[0x37]} << 24 | uint32_t{b[0x36]} << 16 | uint32_t{b[0x35]} << 8 | b[0x34];
    c.r80e8 = (b[0x39] & 0xfu) << 8 | b[0x38];
    c.r80d8 = (uint32_t{b[0x33]} << 8 | b[0x32]) << 17 | (b[0x31] & 0x7fu) | 0x10000u;
    return c.heads == 1 || c.heads == 2 || c.heads == 4 || c.heads == 8;
}

namespace {

// PLL tables of the miniport (0x19720, 0x19738, 0x19744, 0x19750, 0x19758)
constexpr uint8_t kPllMbits[0x18] = {
    0x00, 0xbc, 0x70, 0xfa, 0x3b, 0x6e, 0xf1, 0xb3, 0x4d, 0xec, 0x2b, 0x29,
    0xcb, 0x83, 0x84, 0xa2, 0x7b, 0x72, 0x18, 0x73, 0x69, 0x00, 0x00, 0x00,
};
constexpr uint8_t kPllNbits[0xc] = {0x00, 0x14, 0x19, 0x22, 0x34, 0x06, 0x17, 0x18, 0x1d, 0x1e, 0x1f, 0x00};
constexpr uint8_t kPllPost[0xc] = {0x00, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, 0x00, 0x00, 0x00, 0x00};
constexpr uint8_t kPllRange[6] = {0x21, 0x29, 0x2a, 0x32, 0x73, 0x7b};
constexpr uint8_t kPllDiv[30] = {
    0x88, 0x87, 0x77, 0x86, 0x76, 0x85, 0x66, 0x75, 0x84, 0x65, 0x74, 0x55, 0x83, 0x73, 0x54,
    0x63, 0x82, 0x53, 0x72, 0x62, 0x52, 0x33, 0x81, 0x71, 0x61, 0x51, 0x41, 0x31, 0x21, 0x11,
};

// 0x17306
uint32_t pll_encode(uint32_t m, uint32_t n, uint32_t b, uint32_t a) {
    const uint32_t k = m >> 3, r = m & 7;
    const uint8_t mc = static_cast<uint8_t>(static_cast<uint8_t>(kPllMbits[k + 1] << (8 - r)) | static_cast<uint8_t>(kPllMbits[k] >> r));
    uint8_t nc = 0x3f;
    if (n != 1) {
        const uint32_t q = n / 6, s = n - 6 * q;
        nc = (static_cast<uint8_t>(kPllNbits[q + 1] << (6 - s)) | static_cast<uint8_t>(kPllNbits[q] >> s)) & 0x3f;
    }
    const uint32_t range = m < 5 ? kPllRange[0] : m < 0x11 ? kPllRange[1] : m < 0x23 ? kPllRange[2]
                         : m < 0x47 ? kPllRange[3] : m < 0x79 ? kPllRange[4] : kPllRange[5];
    return (((((range | 0x80u) << 4 | kPllPost[a]) << 4 | kPllPost[b]) << 8 | nc) << 8) | mc;
}

uint32_t freq_target(uint32_t freq) {
    return static_cast<uint32_t>(static_cast<int32_t>((freq & 0xffff) * 0x3d09) / 0x400 + static_cast<int32_t>(freq >> 16) * 1000000) >> 4;
}

} // namespace

// 0x17d20: frequency in MHz 16.16 to a PLL word, 0 if there is none
uint32_t pll_word(uint32_t freq) {
    const uint32_t target = freq_target(freq);
    uint32_t scaled = target * 4;
    for (uint32_t idx = 4; idx < 0x13; ++idx, scaled += target) {
        const uint32_t tol = scaled / 1000, lo = target - tol, hi = target + tol;
        for (uint32_t n = 1; n < 0x41; ++n) {
            const uint32_t ref = 4375000 / n;
            if (ref < 125000) break;
            if (ref > 12500000) continue;
            for (uint32_t t = 0; t < 30; ++t) {
                const uint32_t b = kPllDiv[t] & 0xf, a = kPllDiv[t] >> 4;
                uint32_t acc = 437500000, fm = ref * 100, m = 100;
                for (;;) {
                    if (fm <= 37500000) {
                        if (fm < 21875000) break;
                        const uint32_t f = acc / (a * b * n);
                        if (f <= hi) {
                            if (f >= lo) return pll_encode(m, n, b, a);
                            break;
                        }
                    }
                    fm -= ref;
                    acc -= 4375000;
                    --m;
                    if (acc <= 8750000) break;
                }
            }
        }
    }
    return 0;
}

namespace {

// Configuration byte 0x19 bit 7: the pixel clock comes from the serial clock chip at 0x3194 instead of the PLL at
// 0x80f0 (W2K wcgdd 0x97fe1, the XVR-500)
bool pclk_external(const Hw& hw) { return hw.cfg.features & 0x20; }

// VCO limit of the display driver's search: 396 MHz when modes above 260 MHz exist
int32_t pclk_vco_max(const Hw& hw) { return hw.cfg.blk[0x2f] + 100 > 260 ? 396 << 16 : 260 << 16; }

} // namespace

// wcgdd 0x6158c: pixel clock search of the display driver: the same tables and encoder, M from 34 and a VCO up to
// 43.75 MHz x 16
uint32_t pclk_word(uint32_t freq) {
    const uint32_t target = freq_target(freq);
    uint32_t scaled = target * 4;
    for (uint32_t idx = 4; idx < 0x13; ++idx, scaled += target) {
        const uint32_t tol = scaled / 1000, lo = target - tol, hi = target + tol;
        for (uint32_t n = 1; n < 0x41; ++n) {
            const uint32_t ref = 4375000 / n;
            if (ref < 125000) break;
            if (ref > 12500000) continue;
            for (uint32_t t = 0; t < 30; ++t) {
                const uint32_t b = kPllDiv[t] & 0xf, a = kPllDiv[t] >> 4;
                for (uint32_t m = 0x22; m > 2; --m) {
                    const uint32_t acc = m * 4375000, vco = m * ref;
                    if (vco > 43750000) continue;
                    if (vco < 21875000) break;
                    const uint32_t f = acc / (n * a * b);
                    if (f > hi) continue;
                    if (f >= lo) return pll_encode(m, n, b, a);
                    break;
                }
            }
        }
    }
    return 0;
}

namespace {

// 0x15612: dividers of the I2C clock synthesizer
struct Synth {
    int32_t n, m, q, p, vco;
};

bool synth_search(int32_t freq, int32_t pmax, Synth& out) {
    int32_t best = 0;
    int found = 0;
    for (int32_t p = 2; p <= pmax; p += p)
        for (int32_t q = 1; q <= 0x80; q += q)
            for (int32_t n = 1; n + 3 <= 0x82; ++n)
                for (int32_t m = 1; m + 2 <= 0x81; ++m) {
                    const int32_t vco = fixmul(p << 16, fixmul(0xe5174, fixdiv((n + 3) << 16, (m + 2) << 16)));
                    if (vco < 0x280000 || vco > 0x5a0000) continue;
                    const int32_t f = fixdiv(vco, q << 16);
                    if (fixdiv(f >= freq ? f - freq : freq - f, freq) > 0x106) continue;
                    if (++found == 1 || vco > best) out = {n, m, q, p, vco}, best = vco;
                }
    return found;
}

bool ser_triple(Hw& hw, uint32_t word) {
    static constexpr uint32_t reg[3] = {kSerB0, kSerB1, kSerB2};
    for (int i = 0; i < 3; ++i) {
        const uint32_t v = (word >> (8 * i)) & 0xff;
        wr(hw, reg[i], v);
        if ((rd(hw, reg[i]) & 0xff) != v) return false;
    }
    wr(hw, kSerGo, 1);
    for (uint32_t n = kPollUs; rd(hw, kSerGo) & 1; --n)
        if (!n) return false;
    return !(rd(hw, kSerGo) & 2);
}

constexpr int32_t kSynthVcoLo[13] = {0x320000, 0x33199a, 0x354ccd, 0x3a999a, 0x3ccccd, 0x408000, 0x42e667,
                                     0x498000, 0x4bb333, 0x510000, 0x534ccd, 0x5b999a, 0x64199a};
constexpr int32_t kSynthVcoHi[13] = {0x330000, 0x353333, 0x3a8000, 0x3cb333, 0x406667, 0x42cccd, 0x498000,
                                     0x4b999a, 0x50e667, 0x533333, 0x5b8000, 0x640000, 0x780000};

// 0x15744: one output of the I2C synthesizer; p gets the post divider
bool synth_program(Hw& hw, int32_t freq, int sel, int32_t& p) {
    Synth s{};
    const bool ok = synth_search(freq, sel == 2 ? 2 : 4, s);
    p = s.p;
    if (!ok) return false;
    uint32_t word = static_cast<uint32_t>(s.m), q = 0;
    while (q < 8 && (1 << q) != s.q) ++q;
    if (q == 8) return false;
    word |= q << 7 | static_cast<uint32_t>(s.n) << 10;
    if (sel == 2) {
        word |= 0x600000;
    } else {
        uint32_t i = 0;
        while (i < 13 && !(s.vco >= kSynthVcoLo[i] && s.vco <= kSynthVcoHi[i])) ++i;
        word |= i << 17;
    }
    if (!ser_triple(hw, word)) return false;
    mdelay(hw, 10);
    return true;
}

// 0x17cca: one register of the serial clock chip through 0x3194; hold keeps the strobe of the other head high
// (wcgdd 0x997b8: 0x20 for head 0)
void serclk_write(Hw& hw, uint32_t idx, uint32_t val, uint32_t hold) {
    wr(hw, kSerClk, (idx * 2) | 0x21);
    udelay(hw, 1);
    wr(hw, kSerClk, (idx * 2) | hold);
    udelay(hw, 1);
    wr(hw, kSerClk, (val * 2) | hold);
    udelay(hw, 1);
    wr(hw, kSerClk, (val * 2) | 0x21);
    udelay(hw, 1);
}

struct SerClk {
    int32_t b, a, prod, m, post, c, vco, f;
};

// 0x17a40 with a fresh search; the display driver's copy (W2K 0x959dc) allows a VCO up to vco_max
bool serclk_search(const Hw& hw, int32_t freq, SerClk& o, int32_t vco_max) {
    const int32_t ref = hw.cfg.features & 0x40 ? 0x118000 : 0xe5174;
    if (freq > vco_max) return false;
    for (int32_t k = 4; k < 0x13; ++k) {
        const int32_t tol = fixmul(freq, fixdiv(k << 16, 1000 << 16)), lo = freq - tol, hi = freq + tol;
        for (int32_t post = 4; post > 0; --post) {
            if (post == 3) continue;
            for (int32_t c = 1; c >= 0; --c)
                for (int32_t b = 7; b >= 0; --b)
                    for (int32_t a = 0x3f; a >= 0; --a) {
                        if (a < b) continue;
                        const int32_t prod = !b ? (a + 1) * (c + 1) * 7 : (b + 6 * a + 6) * (c + 1);
                        if (prod < (c ? 0x1c0 : 0x25) || prod >= (c ? 0x380 : 0x1c0)) continue;
                        for (int32_t m = 1; m <= 0x80; ++m) {
                            const int32_t vco = fixmul(ref, fixdiv(prod << 16, m << 16));
                            if (vco > vco_max) continue;
                            if (vco < 0x280000) break;
                            const int32_t f = fixdiv(vco, post << 16);
                            if (f > hi) continue;
                            if (f < lo) break;
                            o = {b, a, prod, m, post, c, vco, f};
                            return true;
                        }
                    }
        }
    }
    return false;
}

// 0x1896c
void serclk_program(Hw& hw, const SerClk& o, uint32_t hold) {
    const uint32_t m1 = static_cast<uint32_t>(o.m - 1), a = static_cast<uint32_t>(o.a);
    serclk_write(hw, 0, m1 & 0xf, hold);
    serclk_write(hw, 1, (m1 >> 4) & 7, hold);
    serclk_write(hw, 2, static_cast<uint32_t>(o.b), hold);
    serclk_write(hw, 3, a & 0xf, hold);
    serclk_write(hw, 4, ((a >> 4) & 3) | static_cast<uint32_t>(o.c) << 3, hold);
    for (uint32_t i = 5; i < 8; ++i) serclk_write(hw, i, 0, hold);
    serclk_write(hw, 8, o.vco <= 0x780000 ? 4 : o.vco > 0xc80000 ? 6 : 5, hold);
    serclk_write(hw, 9, 0xa, hold);
    serclk_write(hw, 10, 0, hold);
    serclk_write(hw, 11, o.post == 4 ? 2 : o.post == 2, hold);
    for (uint32_t i = 12; i < 16; ++i) serclk_write(hw, i, 0, hold);
    for (uint32_t i = 0; i < 16; ++i) serclk_write(hw, 0xe, 0, hold);
}

constexpr uint32_t kUnitCode[9] = {0, 0, 1, 0, 2, 0, 0, 0, 3}; // 0x19690

void pulse_reset(Hw& hw) {
    const uint32_t v = rd(hw, kReset) | 1;
    wr(hw, kReset, v);
    udelay(hw, 10);
    wr(hw, kReset, v & ~1u);
}

void pulse(Hw& hw, uint32_t off, uint32_t v) {
    wr(hw, off, v);
    udelay(hw, 10);
    wr(hw, off, 0);
}

// 0x18a7a: clocks, reset sequencing and unit setup
bool clocks_init(Hw& hw) {
    Cfg& c = hw.cfg;
    SerClk o{};
    int32_t p = 0, p2 = 0;

    wr(hw, kReset, rd(hw, kReset) | 0xc);
    wr(hw, kReset, rd(hw, kReset) & ~3u);
    hw.ops->cfg_wr(hw, 0x4c, 1);
    wr(hw, kBusCtl, rd(hw, kBusCtl) | 0x8000);
    wr(hw, kClkCtl, rd(hw, kClkCtl) | 0xc00000);
    // W2K 0x1ab87: the Bobcat (XVR-500) keeps bit 4 of 0x3184 set
    if (hw.cls == Class::kBobcat) wr(hw, kReset, rd(hw, kReset) | 0x10);
    if (c.ser_synth_off) wr(hw, kCtl31d0, rd(hw, kCtl31d0) & ~1u);
    if (hw.pci_lite) wr(hw, kClkCtl, (rd(hw, kClkCtl) & 0x8c0ffff) | 0x21230000);
    wr(hw, kBusCtl, (rd(hw, kBusCtl) & 0xffffc0ff) | c.busctl << 8);
    if (c.ctl3198) {
        wr(hw, kCtl3198, 2);
        mdelay(hw, 1);
        wr(hw, kCtl3198, 3);
    }
    wr(hw, kBusCtl, rd(hw, kBusCtl) & ~0x8000u);
    mdelay(hw, 1);
    hw.ops->cfg_wr(hw, 0x4c, 0);
    if (hw.cls != Class::kPro) wr(hw, kBusCtl, rd(hw, kBusCtl) | 0x80000);

    if (c.i2c_synth) {
        if (!synth_program(hw, static_cast<int32_t>(c.f_ser), 1, p) || !synth_program(hw, static_cast<int32_t>(c.f_core), 2, p2) ||
            !ser_triple(hw, p == 4 ? 0xc91000 : 0xc90000))
            return false;
        mdelay(hw, 1);
        if (!c.ser_synth_off && hw.is_5110) {
            if (!serclk_search(hw, static_cast<int32_t>(c.f_ser), o, 0x1040000)) return false;
            serclk_program(hw, o, 0);
            mdelay(hw, 1);
        }
    }

    wr(hw, kClkCtl, rd(hw, kClkCtl) & ~0x800000u);
    mdelay(hw, 1);
    wr(hw, kClkCtl, rd(hw, kClkCtl) & ~0x400000u);
    wr(hw, kReset, rd(hw, kReset) & ~4u);
    mdelay(hw, 2);
    wr(hw, kPllBus, c.pll_bus);
    wr(hw, kPllCore, c.pll_core);
    wr(hw, kPllCore1, c.pll_core1);
    wr(hw, kCtl6080, c.xclk_pll);
    wr(hw, kCtl6090, c.xclk_delay);
    pulse(hw, kCtl60c0, 0x1110);
    pulse_reset(hw);
    mdelay(hw, 11);
    wr(hw, kReset, rd(hw, kReset) & ~8u);
    mdelay(hw, 1000);

    wr(hw, kUnitSel, kUnitAll);
    for (uint32_t i = 0; i < c.heads; ++i) {
        unit_select(hw, unit(i));
        const uint32_t x = i ? i - 1 : c.heads - 1;
        wr(hw, kUnitCfg, ((i << 4 | x) << 12) | kUnitCode[c.heads]);
    }
    unit_select(hw, kUnitAll);
    wr(hw, kCtl80d8, c.r80d8 & ~0x10000u);
    mdelay(hw, 1);
    wr(hw, kCtl80d8, c.r80d8);
    mdelay(hw, 1);
    wr(hw, kCtl8098, c.r8098);
    wr(hw, kCtl8140, c.cbus_pll);
    wr(hw, kCtl8140 + 0xc, c.cbus_tdelay);
    wr(hw, kCtl8140 + 4, c.tex_pll);
    wr(hw, kCtl8140 + 0x10, c.tex_delay);
    wr(hw, kCtl8140 + 8, c.fb_pll);
    wr(hw, kCtl8140 + 0x14, c.fb_delay);
    mdelay(hw, 1);
    wr(hw, kCtl6050, c.tbus_pll);
    wr(hw, kCtl6060, c.tbus_delay);
    wr(hw, kCtl6070, c.cbus_delay);
    wr(hw, kPllFb, c.pll_fb);
    if (c.tex_clock) {
        wr(hw, kPllTex, c.pll_tex);
        pulse(hw, kCtl60c0, 0x100);
    } else {
        pulse(hw, kCtl40c0, 0x100);
    }
    if (!hw.pci_lite) pulse_reset(hw);
    mdelay(hw, 100);
    for (uint32_t i = 0; i < c.heads; ++i) {
        unit_select(hw, unit(i));
        if (!poll_set(hw, kUnitStatus, 4)) {
            log(hw, "unit not ready", i, rd(hw, kUnitStatus));
            return false;
        }
    }
    pulse(hw, kCtl60c0, 1);
    wr(hw, kClkCtl, rd(hw, kClkCtl) | 0xc00000);
    wr(hw, kReset, rd(hw, kReset) | 3);
    const uint32_t v = rd(hw, kClkCtl) & 0x8c0ffff;
    wr(hw, kClkCtl, v | ((c.tclk_mult << 4 | c.tclk_range) << 8 | c.tclk_tune) << 16);

    if (c.i2c_synth) {
        if (!synth_program(hw, static_cast<int32_t>(c.f_bus), 1, p) || !ser_triple(hw, p == 4 ? 0xc91000 : 0xc90000)) return false;
        mdelay(hw, 1);
        if (!c.ser_synth_off && hw.is_5110) {
            if (!serclk_search(hw, static_cast<int32_t>(c.f_fb), o, 0x1040000)) return false;
            serclk_program(hw, o, 0);
            mdelay(hw, 1);
        }
    }
    if (c.ser_synth_off) wr(hw, kCtl31d0, rd(hw, kCtl31d0) | 1);
    wr(hw, kClkCtl, rd(hw, kClkCtl) & ~0x800000u);
    mdelay(hw, 1);
    wr(hw, kClkCtl, rd(hw, kClkCtl) & ~0x400000u);
    wr(hw, kReset, rd(hw, kReset) & ~1u);
    wr(hw, kReset, rd(hw, kReset) & ~2u);
    mdelay(hw, 1000);
    return true;
}

// 0x17474 head: memory mode words through 0x3008, 8 completions each
bool sdram_mode(Hw& hw, uint32_t word, bool wait) {
    wr(hw, kSdramMode, word);
    if (!wait) return true;
    for (int i = 0; i < 8; ++i) {
        mdelay(hw, 1);
        if (!(rd(hw, kSdramMode) & 0x2000000)) return false;
        wr(hw, kSdramMode, 0x2000000);
    }
    return true;
}

bool readback_wait(Hw& hw) {
    for (uint32_t n = kPollUs; n; --n) {
        udelay(hw, 1);
        if (rd(hw, kFifoStatus) & 0xffff0000) return true;
    }
    return false;
}

// 0x15a66: address-as-data test of every unit and both banks of the texture memory
bool memtest(Hw& hw) {
    const Cfg& c = hw.cfg;
    const uint32_t end = (c.memsize >> 3) - 4;
    if (!fifo_wait_empty(hw)) return false;
    wr(hw, kCtl302c, 0xa000);
    fifo(hw, kOpMemSeq);
    for (uint32_t u = 0; u < c.heads; ++u) {
        fifo(hw, kOpUnits | 0x101u << u);
        for (uint32_t bank = 0; bank < 2; ++bank) {
            for (uint32_t addr = 0; addr < end; addr += 0x1000) {
                if (!fifo_wait_empty(hw)) return false;
                const uint32_t v = bank << 31 | addr;
                fifo(hw, kOpMemWr), fifo(hw, v), fifo(hw, 1), fifo(hw, v);
            }
            if (!fifo_wait_empty(hw)) return false;
            for (uint32_t addr = 0; addr < end; addr += 0x1000) {
                if (!fifo_wait_empty(hw)) return false;
                const uint32_t v = bank << 31 | addr;
                fifo(hw, kOpMemRd), fifo(hw, v), fifo(hw, 1);
                wr(hw, kFifoReadback, 4);
                if (!readback_wait(hw) || rd(hw, kFifo) != v) return false;
            }
        }
    }
    fifo(hw, kOpMemSeq | 1);
    if (!fifo_wait_empty(hw)) return false;
    wr(hw, kCtl302c, 0x6000);
    return true;
}

// 0x173f4: memory controller words and the memory test, three tries
bool memtest_retry(Hw& hw) {
    for (int tries = 3; tries--;) {
        unit_select(hw, kUnitAll);
        wr(hw, kCtl8098, hw.cfg.r8098);
        wr(hw, kCtl80e8, hw.cfg.r80e8);
        if (memtest(hw)) return tries != 0;
    }
    return false;
}

// 0x15c5e: frame buffer interface pattern write (0x58) and lane checks (0x59)
bool memiface_test(Hw& hw) {
    const Cfg& c = hw.cfg;
    const uint32_t n = c.memfill / (c.heads << 13);
    if (!fifo_wait_empty(hw)) return false;
    wr(hw, kCtl302c, 0xa000);
    fifo(hw, kOpMemSeq);
    fifo(hw, kOpUnits | 0x1ff);
    if (!fifo_wait_empty(hw)) return false;
    fifo(hw, kOpMemFill);
    for (uint32_t b = 0; b < 2; ++b)
        for (uint32_t j = 0; j < n; ++j) {
            const uint32_t base = (((j | 0xfff80000u) << 1) | b) << 8;
            for (uint32_t k = 0; k < 0x100; ++k) {
                if (!(k & 0x3f) && !fifo_wait_empty(hw)) return false;
                fifo(hw, base + k), fifo(hw, base + k);
            }
        }
    fifo(hw, 0xffffffff);
    bool ok = true;
    for (uint32_t u = 0; u < c.heads; ++u) {
        fifo(hw, kOpUnits | 0x101u << u);
        for (uint32_t b = 0; b < 2; ++b)
            for (uint32_t lane = 0; lane < 4; ++lane)
                for (uint32_t j = 0; ok && j < n; ++j) {
                    if (!fifo_wait_empty(hw)) return false;
                    uint32_t v = (1u << (lane + 0x1c)) | (j * 2 | b) << 8;
                    fifo(hw, kOpMemChk), fifo(hw, v), fifo(hw, 0xa);
                    wr(hw, kFifoReadback, 0x28);
                    for (uint32_t left = 10; left;) {
                        uint32_t cnt = 0;
                        for (uint32_t w = kPollUs; w && !cnt; --w) {
                            udelay(hw, 1);
                            cnt = (rd(hw, kFifoStatus) >> 15) & 0x1fffe;
                        }
                        if (!cnt || cnt > left) return false;
                        left -= cnt;
                        while (cnt--) {
                            if (rd(hw, kFifo) != (v | 0xf0000000u)) ok = false;
                            ++v;
                        }
                    }
                }
        fifo(hw, kOpUnits | 0x1ff);
        fifo(hw, 0x61080000), fifo(hw, 0);
    }
    fifo(hw, kOpMemSeq | 1);
    if (!fifo_wait_empty(hw)) return false;
    wr(hw, kCtl302c, 0x6000);
    return ok;
}

// 0x17474: memory controller
bool mem_init(Hw& hw) {
    const Cfg& c = hw.cfg;
    const bool ii = hw.cls != Class::kPro;
    const uint32_t b3a = rd8(hw, kCfgBlk + 0x3a), b3b = rd8(hw, kCfgBlk + 0x3b), b3c = rd8(hw, kCfgBlk + 0x3c);
    const uint32_t b3d = rd8(hw, kCfgBlk + 0x3d), b3e = rd8(hw, kCfgBlk + 0x3e), b4d = rd8(hw, kCfgBlk + 0x4d);
    const uint32_t b4e = rd8(hw, kCfgBlk + 0x4e), per = c.heads;

    if (!sdram_mode(hw, (((b3e & 0x1f) | 0x20000) << 7 | (b3d & 0x7f)) | (ii ? (b3e & 0x20) << 21 : 0), true)) return false;
    if (ii) {
        sdram_mode(hw, (((b4e & 0x20) << 14 | (b4e & 0x1f) | 0x120) << 7) | (b4d & 0x7f), false);
        sdram_mode(hw, (((b3b & 0x20) << 5 | (b3c & 0x7f)) << 16) | 0x808100, false);
        if (!sdram_mode(hw, (((b3e & 0x20) | 8) << 14 | (b3e & 0x1f)) << 7 | (b3d & 0x7f), true) ||
            !sdram_mode(hw, (((((b3b & 0x20) << 5 | (b3c & 0x7f)) << 9) | (b3b & 0x1f) | 0x10100) << 7) | (b3a & 0x7f), true))
            return false;
    } else if (!sdram_mode(hw, ((((b3c & 0x7f) << 9) | (b3b & 0x1f) | 0x10100) << 7) | (b3a & 0x7f), true)) {
        return false;
    }

    wr(hw, kIntr, 0x88000000);
    wr(hw, kCtl3068, 0x200020);
    wr(hw, kCtl306c, 0x200020);
    wr(hw, kCtl3010, ii ? 0x40 : 4);
    wr(hw, kBusCtl, (rd(hw, kBusCtl) & 0xdfffffff) | 0x10000000);
    wr(hw, kCtl302c, 0x6000);
    wr(hw, kCtl301c, 0x8000);
    wr(hw, kCtl31bc, 0x40);
    if (c.units == 1) wr(hw, kCtl4040, 0x5020802);
    else wr(hw, kCtl6040, (((c.units_y - 1) | 0x502080) << 4) | (c.units_x - 1));
    auto unit_reg = [](uint32_t x, uint32_t y) { return (((y << 2 | x) & 0xffffbf) << 6 | 0x1004) << 2; };
    for (uint32_t y = 0; y < c.units_y; ++y)
        for (uint32_t x = 0; x < c.units_x; ++x) (void)rd(hw, unit_reg(x, y));
    wr(hw, kCtl6010, 1);
    for (uint32_t y = 0; y < c.units_y; ++y)
        for (uint32_t x = 0; x < c.units_x; ++x)
            if (!poll_set(hw, unit_reg(x, y), 4)) return false;
    for (uint32_t i = 0; i < c.heads; ++i) {
        unit_select(hw, unit(i));
        const uint32_t x = i ? i - 1 : c.heads - 1;
        wr(hw, kUnitCfg, ((((i << 4 | x) << 4 | (i % per)) << 4 | kUnitCode[per]) << 4) | kUnitCode[c.heads]);
    }
    unit_select(hw, kUnitAll);
    wr(hw, kUnitStatus, 0x100001);
    for (uint32_t i = 0; i < c.heads; ++i) {
        unit_select(hw, unit(i));
        if (!poll_set(hw, kUnitStatus, 4)) return false;
    }
    unit_select(hw, kUnitAll);
    if (!memtest_retry(hw)) {
        log(hw, "memory test failed", c.memsize, 0);
        return false;
    }
    wr(hw, kCtl80d8, c.r80d8);
    if (hw.is_5110) wr(hw, kCtl31c8, per > 1);
    wr(hw, kCtl80f4, 0x1000002);
    for (uint32_t tries = 10; tries; --tries) {
        if (memiface_test(hw)) return true;
        if (!fifo_wait_empty(hw)) return false;
        mdelay(hw, 1);
        wr(hw, kCtl80d8, c.r80d8 & ~0x10000u);
        mdelay(hw, 1);
        wr(hw, kCtl80d8, c.r80d8);
    }
    log(hw, "memory interface test failed", 0, 0);
    return false;
}

} // namespace

// a pixel clock the board can generate
bool pclk_ok(Hw& hw, uint32_t freq) {
    SerClk o{};
    if (pclk_external(hw)) return serclk_search(hw, static_cast<int32_t>(freq), o, pclk_vco_max(hw));
    return pclk_word(freq) != 0;
}

// HwInitialize 0x13b7a, the hardware part: clocks (up to 100 tries), memory
bool hw_init(Hw& hw) {
    if (!cfg_decode(hw)) {
        log(hw, "bad configuration block", hw.cfg.blk[0x21], hw.cfg.blk[0x37]);
        return false;
    }
    int i = 0;
    while (i < 100 && !clocks_init(hw)) ++i;
    if (i == 100) {
        log(hw, "clocks would not initialize", 0, 0);
        return false;
    }
    return mem_init(hw);
}

// units driven by one head (wcgdd [0x6efd0])
uint32_t units_per_head(const Hw& hw) {
    const uint32_t n = hw.cfg.units / (hw.cfg.heads ? hw.cfg.heads : 1);
    return n ? n : 1;
}

// the display engine runs: firmware (OBP, BIOS) or an earlier driver set a mode
bool hw_running(Hw& hw) { return (rd(hw, kDispSync) & 1) && rd(hw, kDispCfg) && (rd(hw, kUnitStatus) & 4); }

// wcgdd 0x6311e (EnableSurface, AssertMode): timing, pixel clock and memory request thresholds of head 0, then
// 0x5feee (frame line trigger) and 0x46d34. Horizontal values in 2 pixel units, vertical in half lines; a
// progressive mode uses only the last of the six field register pairs.
bool display_mode(Hw& hw, const Mode& m) {
    static constexpr uint32_t unit80c4[8] = {0, 0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x7000};
    static constexpr uint32_t unit80f4[8] = {0, 0, 1, 0, 2, 0, 0, 0};
    const uint32_t units = units_per_head(hw), head = unit(0);
    const uint32_t hvis = m.hdisplay / 2, hss = m.hsync_start / 2, hse = m.hsync_end / 2, htot = m.htotal / 2;
    const uint32_t vvis = m.vdisplay * 2, vss = m.vsync_start * 2, vse = m.vsync_end * 2, vtot = m.vtotal * 2;
    if (units > 8) return false;

    const uint32_t pclk = khz_to_mhz16(m.clock);
    SerClk ext{};
    uint32_t pll = 0;
    if (pclk_external(hw)) {
        if (!serclk_search(hw, static_cast<int32_t>(pclk), ext, pclk_vco_max(hw))) return false;
    } else if (!(pll = pclk_word(pclk))) {
        return false;
    }

    // request thresholds: pclk / (4 units) / frame buffer clock (0x633f1)
    const int32_t ratio = fixdiv(fixdiv(static_cast<int32_t>(pclk), static_cast<int32_t>(units << 18)), static_cast<int32_t>(hw.cfg.f_fb));
    const uint32_t rc = static_cast<uint32_t>((ratio * 0x41 + 0xffff) >> 16) + 6;
    const uint32_t c16 = static_cast<uint32_t>((ratio * 0x10 + 0xffff) >> 16);
    const uint32_t ra = static_cast<uint32_t>((ratio * (hw.fb96 ? 0x37 : 0x3c) + 0xffff) >> 16) + 6;

    uint32_t sync = 2 | ((units * 4 + 1 + (units != 1 ? 0xc : 0)) << 8);
    if (m.hsync_pos) sync |= 0x1000000;
    if (m.vsync_pos) sync |= 0x2000000;
    uint32_t t = unit80f4[units];
    uint32_t ctl = ((t << 4 | t) << 4 | t) << 12;
    // bit 1 only for one unit on the internal PLL (W2K 0x97fe1)
    if (units == 1 && pll) ctl |= 2;

    const uint32_t n32 = div_up((m.hdisplay + units - 1) / units, tile_px(hw));
    const uint32_t rem = m.hdisplay - (n32 - 1) * units * tile_px(hw);
    const uint32_t hround = (m.hdisplay + 4 * units - 1) / (4 * units) * units * 2;

    if (hw.cls != Class::kPro) wr(hw, kCtl300c, rd(hw, kCtl300c) & ~0x8000u);
    uint32_t old = rd(hw, kSense);
    wr(hw, kSense, (old & 8 ? 5 : 4) | (old & 0x20 ? 0x10 : 0));
    uint32_t or80c4 = (old & 8) ? 0x300000 : 0;
    or80c4 |= units == 1 ? 0x70000 : units == 2 ? 0x30000 : 0x10000;

    unit_select(hw, head);
    wr(hw, kDispSync, sync);
    mdelay(hw, 1);
    wr(hw, kCtl80f4, ctl);
    if (pll) wr(hw, 0x80f0, pll);
    else serclk_program(hw, ext, 0x20);
    mdelay(hw, 1);
    ctl |= 0x1000000;
    wr(hw, kCtl80f4, ctl);
    mdelay(hw, 1);
    ctl |= 1;
    wr(hw, kCtl80f4, ctl);
    mdelay(hw, 1);
    wr(hw, kDispSync, sync);
    mdelay(hw, 1);
    wr(hw, 0x80e4, 3);
    wr(hw, kCtl80f4, ctl | 0x2000000);
    wr(hw, 0x805c, ((((rem + 4 * units - 1) / (4 * units)) << 12 | (m.vdisplay - 1)) << 8 | n32) << 8 | hw.fb96);
    wr(hw, 0x80d0, (0x80 | (c16 + ra)) << 24 | ra << 16 | (c16 + rc) << 8 | rc);
    t = hw.fb96 ? 0x3a : 0x3b;
    wr(hw, 0x80d4, t << 24 | (c16 + ra) << 16 | t << 8 | (c16 + rc));
    wr(hw, kCursorMode, rd(hw, kCursorMode) & ~0x80000u);
    wr(hw, 0x80fc, hse << 16 | hss);
    wr(hw, 0x80f8, htot << 16 | hvis);
    wr(hw, 0x8100, hround << 16 | htot);
    for (uint32_t r = 0x811c; r < 0x8130; r += 4) wr(hw, r, 0);
    wr(hw, 0x8130, vse << 16 | vss);
    for (uint32_t r = 0x8104; r < 0x8118; r += 4) wr(hw, r, 0);
    wr(hw, 0x8118, vtot << 16 | vvis);
    wr(hw, 0x80dc, 1);
    for (uint32_t i = 0; i < units; ++i) {
        unit_select(hw, unit(i));
        wr(hw, 0x80c4, unit80c4[i] | or80c4);
    }
    unit_select(hw, head);
    wr(hw, kDispSync, ((sync | 1) & ~2u) | 0xf0000);
    mdelay(hw, 1);
    unit_select(hw, kUnitAll);
    wr(hw, kCtl31a0, 0);

    // 0x5feee: frame line trigger at the vertical sync start
    wr(hw, 0x813c, 0);
    wr(hw, 0x8138, m.vsync_start << 7 | 0x11);
    old = rd(hw, kCtl3188) & ~0xeu;
    for (int i = 0; i < 10; ++i) {
        wr(hw, kCtl3188, old | 0xc);
        wr(hw, kCtl3188, old | 0xe);
        mdelay(hw, 1);
    }
    wr(hw, 0x8138, 0);

    // 0x46d34: 128 planes add 0x400 (W2K 0x7ad0b)
    unit_select(hw, head);
    t = hw.fb96 ? 0 : 0x400;
    wr(hw, 0x809c, 0x10001 | t);
    wr(hw, 0x80a0, 0x10001 | t);
    wr(hw, 0x80a4, 0x80001 | t);
    wr(hw, 0x80a8, 0x10001 | t);
    unit_select(hw, kUnitAll);
    return true;
}

// Screen sized accumulation buffer, the first allocation of the offscreen tile heap (wcgdd 0x140b4/0x3f3ee): 8 KiB
// tiles, the screen in [0, start), top-down from end; 0 when it does not fit
uint32_t heap_accum(const Hw& hw, uint32_t w, uint32_t h) {
    const Cfg& c = hw.cfg;
    const uint32_t units = c.heads > 1 ? c.heads : 1;
    const uint32_t end = (c.memfill / units) >> 13;
    const uint32_t start = (h / 16 + 1) * div_up(div_up(w, units), tile_px(hw));
    const uint32_t rt = div_up(w, units * 64);
    const uint32_t size = (rt * div_up(h, 16) + 1) & ~1u;
    if (start >= end || size > ((end - start) & ~1u)) return 0;
    return rt << 16 | (end - size);
}

// wcgdd 0x38fa2: the four buffers follow each other with a 4 KiB gap: screen A, screen B, the 32 bit depth/stencil
// buffer and one of unknown role; the pitch is a power of two. Bus addresses are taken modulo 512 MiB.
void display_layout(Hw& hw, Layout& l) {
    if (!l.pitch) l.pitch = layout_pitch(l.width);
    uint32_t log2 = 0;
    while ((1u << log2) < l.pitch) ++log2;
    const uint32_t b = l.height * l.pitch * l.cpp + 0x1000, c = l.height * l.pitch * 4 + 0x1000;
    l.back = l.base + b;
    l.depth = l.base + 2 * b;
    l.aux = l.base + 2 * b + c;
    l.size = 2 * b + 2 * c;

    unit_select(hw, unit(0));
    wr(hw, kDispWh, (l.height - 1) << 16 | (l.width - 1));
    wr(hw, kDispCfg, 0x1a000000 | log2 << 16 | (l.cpp == 4 ? 0x88 : 0x44) | 0x11);
    wr(hw, kDispFront, l.base & 0x1fffffff);
    wr(hw, 0x807c, l.back & 0x1fffffff);
    wr(hw, 0x8080, l.depth & 0x1fffffff);
    wr(hw, 0x8084, l.depth & 0x1fffffff);
    wr(hw, 0x8088, l.depth & 0x1fffffff);
    wr(hw, 0x808c, l.aux & 0x1fffffff);
    wr(hw, 0x8090, l.aux & 0x1fffffff);
    unit_select(hw, kUnitAll);
    wr(hw, 0x8068, 0);
    wr(hw, 0x806c, l.height << 16 | (l.width - 1));
    unit_select(hw, unit(0));
    wr(hw, kDispWh, (l.height - 1) << 16 | (l.width - 1));
    unit_select(hw, kUnitAll);
}

// wcgdd 0x46e10: LUT 0 holds 10 bit ramps, b << 20 | g << 10 | r
void display_lut(Hw& hw, const uint16_t* r, const uint16_t* g, const uint16_t* b) {
    wr(hw, kLutIndex, 0);
    for (uint32_t i = 0; i < 256; ++i) wr(hw, kLutData, static_cast<uint32_t>(b[i] >> 6) << 20 | static_cast<uint32_t>(g[i] >> 6) << 10 | static_cast<uint32_t>(r[i] >> 6));
}

} // namespace fb::wildcat
