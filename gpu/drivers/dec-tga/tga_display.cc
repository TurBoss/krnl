// DEC TGA / TGA2: video timing, ICS1562 / AV9110 / IBM561 clocks, Bt485 / Bt463 / IBM561 RAMDACs, scanout flips
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/dec-tga/tga_internal.h"

#include "common/klog.h"

namespace fb::tga {

namespace {

constexpr int64_t kAvRef = 14318180, kAvVcoMin = 50000000, kAvVcoMax = 220000000;
constexpr uint32_t kAvMMax = 65; // larger reference dividers gave a jittery picture on a 3D30
constexpr int64_t kIbmRef = 2 * kAvRef, kIbmVcoMin = 260000000, kIbmVcoMax = 505000000;
constexpr uint32_t kIcsBase = 14318, kIcsMax = 230000;
constexpr uint64_t kRetraceUs = 100000;

// within 0.5 % of the request
bool clock_ok(int64_t err, int64_t target) { return err * 200 <= target; }
int64_t absdiff(int64_t a, int64_t b) { return a > b ? a - b : b - a; }

// The 24 bit AV9110 word as six stores: store k carries bits 4k..4k+3 in its bytes
void av9110_write(TgaDev* d, uint32_t word) {
    const uintptr_t clk = d->card + kClockOff;
    w32(clk, kAvSelect, 0), w32(clk, kAvLatch, 0);
    for (uint32_t k = 0; k < 6; ++k) {
        uint32_t v = 0;
        for (uint32_t j = 0; j < 4; ++j) v |= (word >> (4 * k + j) & 1u) << (8 * j);
        w32(clk, kAvData, v);
    }
    w32(clk, kAvSelect, 0);
}

// Bt485: TGA through the RAMDAC setup and data registers, TGA2 at its own address
void bt485_w(TgaDev* d, uint32_t r, uint32_t v) {
    if (d->tga2) return w32(d->card + kDacOff, kTga2BtBase + (r << 7), v & 0xffu);
    reg_w(d, kRamdacSetup, r);
    reg_w(d, kRamdac, (v & 0xffu) | r << 8);
}

void bt485_init(TgaDev* d) {
    bt485_w(d, kBtCmd0, 0xa2); // command 3 behind bit 7, 8 bit DAC
    bt485_w(d, kBtCmd1, 0x40); // 8 bpp through the palette
    bt485_w(d, kBtCmd2, 0x20); // cursor off
    bt485_w(d, kBtWriteAddr, 0x01);
    bt485_w(d, kBtCmd3, d->tga2 ? 0x0c : 0x14); // the X driver's value on TGA2, tgafb's on TGA
    bt485_w(d, kBtPixelMask, 0xff);
    bt485_w(d, kBtWriteAddr, 0);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t c = rgb332_palette(i);
        bt485_w(d, kBtPalData, c >> 16), bt485_w(d, kBtPalData, c >> 8), bt485_w(d, kBtPalData, c);
    }
}

void bt463_addr(TgaDev* d, uint32_t a) {
    reg_w(d, kRamdacSetup, kBt463AddrLo << 2), reg_w(d, kRamdac, kBt463AddrLo << 10 | (a & 0xffu));
    reg_w(d, kRamdacSetup, kBt463AddrHi << 2), reg_w(d, kRamdac, kBt463AddrHi << 10 | a >> 8);
}
void bt463_w(TgaDev* d, uint32_t a, uint32_t v) {
    bt463_addr(d, a);
    reg_w(d, kRamdacSetup, kBt463RegAcc << 2), reg_w(d, kRamdac, kBt463RegAcc << 10 | v);
}

// The end of a frame, or none within 100 ms
bool retrace(TgaDev* d) {
    reg_w(d, kIntrStat, kIntrEof);
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0; !(reg(d, kIntrStat) & kIntrEof); ++polls) {
        if (!d->ring) return false;
        if (polls > 64 && now_us(d) - start > kRetraceUs) return false;
        if (polls > 64) sleep_ms(d, 1);
    }
    return true;
}

// As tgafb: direct colour through identity ramps, all window types 24 bit true colour
void bt463_init(TgaDev* d) {
    bt463_w(d, kBt463Cmd0, 0x40), bt463_w(d, kBt463Cmd1, 0x08), bt463_w(d, kBt463Cmd2, 0x40);
    for (uint32_t i = 0; i < 4; ++i) bt463_w(d, kBt463ReadMask0 + i, i == 3 ? 0x0f : 0xff), bt463_w(d, kBt463BlinkMask0 + i, 0);
    bt463_addr(d, 0);
    reg_w(d, kRamdacSetup, kBt463Palette << 2);
    for (uint32_t i = 0; i < 256; ++i)
        for (uint32_t k = 0; k < 3; ++k) reg_w(d, kRamdac, i); // streams carry the bare bytes, as tgafb writes them
    // the window type table after the start of a vertical retrace
    (void)retrace(d), (void)retrace(d);
    bt463_addr(d, kBt463WindowType);
    reg_w(d, kRamdacSetup, kBt463RegAcc << 2);
    for (uint32_t i = 0; i < 16; ++i) reg_w(d, kRamdac, 0x00), reg_w(d, kRamdac, 0x01), reg_w(d, kRamdac, 0x00);
}

void ibm_addr(TgaDev* d, uint32_t a) {
    const uintptr_t dac = d->card + kDacOff;
    w32(dac, kIbmOneByte | kIbmAddrLo, a & 0xffu), w32(dac, kIbmOneByte | kIbmAddrHi, a >> 8 & 0xffu);
}
void ibm_data(TgaDev* d, uint32_t cmd, uint32_t v) { w32(d->card + kDacOff, kIbmOneByte | cmd, v & 0xffu); }
void ibm_w(TgaDev* d, uint32_t r, uint32_t v) { ibm_addr(d, r), ibm_data(d, kIbmRegs, v); }

// IBM561ramdacHWInit of the X driver with the vendor's AV9110 reference word; every frame buffer window tag shows 24 bit
// true colour, so the top byte of a pixel never selects another format
void ibm561_init(TgaDev* d, uint32_t vco_div, uint32_t ref) {
    // 28.636 MHz reference of the 561 PLL: N 3, M 3, V 1, R 3 with the clock output enable (bit 20) of the vendor
    av9110_write(d, 3u | 3u << 7 | 1u << 14 | 3u << 17 | 1u << 19 | 1u << 20 | 1u << 23);
    ibm_w(d, kIbmCfg1, 0x2a), ibm_w(d, kIbmCfg3, 0x41), ibm_w(d, kIbmCfg4, 0x20);
    ibm_w(d, kIbmPllVcoDiv, vco_div), ibm_w(d, kIbmPllRef, ref);
    ibm_w(d, kIbmDivDotClk, 0xb0), ibm_w(d, kIbmSync, 0x01), ibm_w(d, kIbmCfg2, 0x19);
    reg_w(d, kPlanemask, ~0u);
    ibm_w(d, kIbmCfg1, 0x2a), ibm_w(d, kIbmCfg4, 0x20);
    ibm_addr(d, kIbmWatSeg);
    for (uint32_t i = 0; i < 4; ++i) ibm_data(d, kIbmRegs, 0);
    ibm_addr(d, kIbmChromaKey0);
    for (uint32_t i = 0; i < 4; ++i) ibm_data(d, kIbmRegs, 0);
    ibm_w(d, kIbmCursorCtrl, 0);
    ibm_addr(d, kIbmCursorHs);
    constexpr uint8_t kHotSpot[] = {0x00, 0x00, 0xff, 0x00, 0xff, 0x00};
    for (const uint8_t v : kHotSpot) ibm_data(d, kIbmRegs, v);
    ibm_addr(d, kIbmVramMask);
    for (uint32_t i = 0; i < 7; ++i) ibm_data(d, kIbmRegs, 0xff);
    ibm_addr(d, kIbmColorTable);
    for (uint32_t bank = 0; bank < 4; ++bank)
        for (uint32_t i = 0; i < 256; ++i) ibm_data(d, kIbmCmap, i), ibm_data(d, kIbmCmap, i), ibm_data(d, kIbmCmap, i);
    for (uint32_t t = 0; t < 3; ++t) { // bypassed by the auxiliary window tags, as the X driver loads them
        ibm_addr(d, kIbmGammaRed + t * 0x400);
        for (uint32_t i = 0; i < 256; ++i) ibm_data(d, kIbmCmap, i ? 0xff : 0), ibm_data(d, kIbmCmap, i ? 0xff : 0);
    }
    constexpr uint32_t kTrue24 = 0x36, kOverlay = 0x231; // 24 plane true colour; 4 bpp opaque index overlay
    ibm_addr(d, kIbmFbWat);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t v = i < 16 ? kTrue24 : 0u;
        ibm_data(d, kIbmWat, (v >> 2 & 0x3fu) | (v >> 8 & 3u) << 6), ibm_data(d, kIbmWat, (v & 3u) << 6);
    }
    ibm_addr(d, kIbmAuxFbWat);
    for (uint32_t i = 0; i < 16; ++i) ibm_data(d, kIbmAuxWat, 0x04); // gamma bypass
    ibm_addr(d, kIbmOlWat);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t v = i < 16 ? kOverlay : 0u;
        ibm_data(d, kIbmWat, (v >> 2 & 0x3fu) | (v >> 8 & 3u) << 6), ibm_data(d, kIbmWat, (v & 3u) << 6);
    }
    ibm_addr(d, kIbmAuxOlWat);
    for (uint32_t i = 0; i < 16; ++i) ibm_data(d, kIbmAuxWat, 0x0c);
}

uint32_t scan_unit(TgaDev* d) { return (reg(d, kDeep) & kDeepHalfBase ? 2048u : 4096u) * d->cpp; }

} // namespace

// AV9110: f = 14.31818 MHz * N / M * (V ? 8 : 1) / 2^(R - 1), the VCO within 50 to 220 MHz
bool av9110_word(uint32_t khz, uint32_t& word, uint32_t& out_khz) {
    const int64_t target = int64_t{khz} * 1000;
    int64_t best_err = -1, best_f = 0;
    for (uint32_t m = 1; m <= kAvMMax; ++m)
        for (uint32_t v = 0; v <= 1; ++v)
            for (uint32_t r = 1; r <= 3; ++r) {
                const int64_t mul = kAvRef << (3 * v), den = int64_t{m} << (r - 1);
                const int64_t n0 = target * den / mul;
                for (int64_t n = n0; n <= n0 + 1; ++n) {
                    if (n < 1 || n > 127) continue;
                    const int64_t vco = mul * n / m;
                    if (vco < kAvVcoMin || vco > kAvVcoMax) continue;
                    const int64_t f = mul * n / den, err = absdiff(f, target);
                    if (best_err >= 0 && err >= best_err) continue;
                    best_err = err, best_f = f;
                    word = static_cast<uint32_t>(n) | m << 7 | v << 14 | 1u << 15 | r << 17 | 1u << 19 | 1u << 20 | 1u << 23;
                }
            }
    if (best_err < 0 || !clock_ok(best_err, target)) return false;
    out_khz = static_cast<uint32_t>((best_f + 500) / 1000);
    return true;
}

// IBM RGB561 PLL: f = 28.63636 MHz * (M + 65) / N / 2^(4 - PFR), the VCO within 260 to 505 MHz
bool ibm561_pll(uint32_t khz, uint32_t& vco_div, uint32_t& ref, uint32_t& out_khz) {
    const int64_t target = int64_t{khz} * 1000;
    int64_t best_err = -1, best_f = 0;
    for (int64_t n = 1; n <= 255; ++n)
        for (int64_t pfr = 3; pfr >= 0; --pfr) {
            const int64_t den = n << (4 - pfr);
            for (int64_t m = 0; m <= 63; ++m) {
                const int64_t vco = kIbmRef * (m + 65) / n;
                if (vco < kIbmVcoMin || vco > kIbmVcoMax) continue;
                const int64_t f = kIbmRef * (m + 65) / den, err = absdiff(f, target);
                if (best_err >= 0 && err >= best_err) continue;
                best_err = err, best_f = f;
                vco_div = static_cast<uint32_t>(pfr << 6 | m), ref = static_cast<uint32_t>(n);
            }
        }
    if (best_err < 0 || !clock_ok(best_err, target)) return false;
    out_khz = static_cast<uint32_t>((best_f + 500) / 1000);
    return true;
}

// ICS1562 of the TGA as tgafb programs it: 56 bits shifted into CLOCK bit 0, the last one with the hold bit;
// f = 14.318 MHz * X / (R << shift), X = 7 (M + 1) or 6 (M + 1) + A
uint32_t ics1562_bits(uint32_t khz, uint8_t* bits) {
    uint32_t f = khz < kIcsMax ? khz : kIcsMax, n_bits = 0;
    auto put = [&](uint32_t v) { bits[n_bits++] = static_cast<uint8_t>(v & 1u); };
    for (uint32_t r = 0; r < 12; ++r) put(!r);
    const uint32_t shift = f >= kIcsMax / 2 ? 0 : f >= kIcsMax / 4 ? 1 : 2;
    put(shift & 1), put(shift >> 1);
    for (uint32_t r = 0; r < 10; ++r) put(0);
    put(f > 120000 && f <= 200000), put(f > 200000);
    constexpr uint8_t kFixed[] = {1, 0, 0, 1, 0, 1};
    for (const uint8_t b : kFixed) put(b);
    const uint32_t target = (f << shift) / kIcsBase;
    uint32_t min_diff = kIcsMax, vm = 34, va = 1, vr = 30, got = 0;
    auto check = [&](uint32_t m, uint32_t a, uint32_t r, uint32_t x) {
        if (m > 0x3f) return;
        const uint32_t g = kIcsBase * x / (r << shift), diff = g > f ? g - f : f - g;
        if (diff < min_diff) min_diff = diff, vm = m, va = a, vr = r, got = g;
    };
    uint32_t r = target ? 7 / target : 7;
    if (!r) r = 1;
    for (uint32_t base = target * r; base < 449 && target; ++r, base += target)
        for (uint32_t n = base < 7 ? 7 : base; n < base + target && n < 449; ++n) {
            uint32_t m = (n + 3) / 7 - 1;
            check(m, 0, r, (m + 1) * 7);
            ++m;
            check(m, 0, r, (m + 1) * 7);
            m = n / 6 - 1;
            if (const uint32_t a = n % 6) check(m, a, r, n);
        }
    --vr;
    for (uint32_t i = 0; i < 8; ++i) put(vm >> i);
    for (uint32_t i = 0; i < 8; ++i) put(va >> i);
    for (uint32_t i = 0; i < 8; ++i) put(vr >> i);
    return got;
}

bool tga_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    TgaDev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth)) || !width || !height || width > kMaxCoord || height > kMaxCoord) return false;
    // whole 8 byte groups per line, the horizontal timing counts 4 pixels
    if (width % 4 || (width * d->cpp) % 8 || uint64_t{width} * height * d->cpp > d->vram) return false;
    modes::ModeTiming m;
    if (!modes::mode_pick(nullptr, width, height, d->max_clock, m) || m.flags & modes::kModeInterlace) return false;
    const uint32_t hfp = m.hsync_start - m.hdisplay, hs = m.hsync_end - m.hsync_start, hbp = m.htotal - m.hsync_end;
    const uint32_t vfp = m.vsync_start - m.vdisplay, vs = m.vsync_end - m.vsync_start, vbp = m.vtotal - m.vsync_end;
    if (hfp % 4 || hs % 4 || hbp % 4 || hfp / 4 > 31 || hs / 4 > 127 || hbp / 4 > 127 || vfp > 31 || vs > 63 || vbp > 63) return false;
    uint32_t av = 0, vco_div = 0, ref = 0, got = 0;
    uint8_t ics[56];
    if (!d->tga2) got = ics1562_bits(m.clock, ics);
    else if (d->dac == Dac::kBt485 ? !av9110_word(m.clock, av, got) : !ibm561_pll(m.clock, vco_div, ref, got)) return false;
    if (!wait_idle(d)) return false;

    // video off (on TGA2 VALID 0 shows the VGA companion), then DEEP between idle engines
    reg_w(d, kValid, d->tga2 ? 0u : kValidVideo | kValidBlank);
    // TGA2 deep boards keep what the console set (open question in docs/TGA.md); 0x10000: no sync on green
    if (!d->tga2) reg_w(d, kDeep, kTga1DeepPreset[static_cast<uint32_t>(d->board)] | 0x10000u);
    else if (d->board == Board::k8Plane) reg_w(d, kDeep, kTga2DeepInit);
    if (!wait_idle(d)) return false;
    simple_mode(d);
    reg_w(d, kBaseAddr, 0);
    reg_w(d, kPixelmask, ~0u);
    if (!d->tga2)
        for (uint32_t i = 0; i < 56; ++i) reg_w(d, kClock, ics[i] | (i == 55 ? 2u : 0u));
    else if (d->dac == Dac::kBt485)
        av9110_write(d, av);
    const uint32_t act = m.hdisplay / 4;
    reg_w(d, kHoriz, (act & kHorizActLsb) | (act & 0x600u) << 19 | hfp / 4 << kHorizFpShift | hs / 4 << kHorizSyncShift |
                         hbp / 4 << kHorizBpShift | (m.flags & modes::kModePHSync ? kHorizPol : 0u));
    reg_w(d, kVert, m.vdisplay | vfp << kVertFpShift | vs << kVertSyncShift | vbp << kVertBpShift | (m.flags & modes::kModePVSync ? kVertPol : 0u));
    if (d->dac == Dac::kBt485) bt485_init(d);
    else if (d->dac == Dac::kBt463) bt463_init(d);
    else ibm561_init(d, vco_div, ref);
    reg_w(d, kValid, d->tga2 ? kTga2ValidOn : kValidVideo);

    d->scan_off = 0;
    self->width = width, self->height = height, self->pitch = width * d->cpp;
    self->set_depth(depth);
    self->fb_bytes = size_t{self->pitch} * height;
    const uint32_t unit = scan_unit(d);
    self->scanout_align = unit > 4096 ? unit : 4096;
    if (d->ring) usr::KlogLine(*d->ring).s("[tga] mode ").u(width).s("x").u(height).s(" ").u(depth).s(" bpp, ").u(got).s(" kHz");
    return true;
}

// VVBR counts units of 4096 pixels (2048 with DEEP bit 9); written at the end of a frame with the engine idle
bool tga_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    TgaDev* d = dev_of(self);
    const uint32_t unit = scan_unit(d);
    if (vram_off % unit || uint64_t{vram_off} + self->fb_bytes > d->vram) return false;
    if (!wait_idle(d)) return false;
    if (vsync) (void)retrace(d);
    reg_w(d, kBaseAddr, vram_off / unit);
    reg_w(d, kIntrStat, kIntrEof);
    d->scan_off = vram_off;
    ++d->flips;
    return true;
}

// The resolution the console left, else 640x480
bool tga_display_init(TgaDev* d) {
    const uint32_t h = reg(d, kHoriz), v = reg(d, kVert);
    const uint32_t w = ((h & kHorizActLsb) | (h >> 19 & 0x600u)) * 4, ht = v & kVertActive;
    const uint32_t depth = d->cpp == 1 ? 8 : 32;
    if (w >= 640 && ht >= 480 && tga_hw_set_mode(&d->base, w, ht, depth)) return true;
    return tga_hw_set_mode(&d->base, 640, 480, depth);
}

} // namespace fb::tga
