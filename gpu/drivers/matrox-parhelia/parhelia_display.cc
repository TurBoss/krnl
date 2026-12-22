// Matrox Parhelia: modesetting, HSLPAR/SUN90 pixel PLLs, DC/DCT timing, LUT, DDC EDID
// Ported from René Rebe's Linux DRM Parhelia driver (parhelia_kms.c, parhelia_ddc.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/matrox-parhelia/parhelia_internal.h"
#include "drivers/common/edid.h"

namespace fb::parhelia {

namespace {

// ---------------------------------------------------------------------------
// Bit-banged DDC over 0x1C48 open-drain GPIO
// ---------------------------------------------------------------------------
void ddc_set_lines(void* ctx, bool sda_hi, bool scl_hi) {
    auto* d = static_cast<ParheliaDev*>(ctx);
    if (d->chip->output_family == OutputFamily::kOriginal) {
        rmw32(d->mmio, kRegDdcChannel, ~0u, kDdcChannelOn);
    }
    const uint32_t sda_d = 1u << d->ddc_sda, sda_oe = 1u << (d->ddc_sda + 16u);
    const uint32_t scl_d = 1u << d->ddc_scl, scl_oe = 1u << (d->ddc_scl + 16u);
    uint32_t v = r32(d->mmio, kRegDdc) & ~(sda_d | sda_oe | scl_d | scl_oe);
    if (!sda_hi) v |= sda_oe;
    if (!scl_hi) v |= scl_oe;
    w32(d->mmio, kRegDdc, v);
}
bool ddc_getsda(void* ctx) {
    auto* d = static_cast<ParheliaDev*>(ctx);
    return (r32(d->mmio, kRegDdc) & (1u << d->ddc_sda)) != 0u;
}
bool ddc_getscl(void* ctx) {
    auto* d = static_cast<ParheliaDev*>(ctx);
    return (r32(d->mmio, kRegDdc) & (1u << d->ddc_scl)) != 0u;
}
constexpr i2c::BitBangOps kDdcOps{ddc_set_lines, ddc_getsda, ddc_getscl};

// ---------------------------------------------------------------------------
// Chrontel CH7301 external DVI TMDS transmitter over MISC-IO (0x1C4C) I2C
// ---------------------------------------------------------------------------
void miscio_set_lines(void* ctx, bool sda_hi, bool scl_hi) {
    auto* d = static_cast<ParheliaDev*>(ctx);
    constexpr uint32_t kSdaPin = 0u, kSclPin = 1u;
    const uint32_t mask = (1u << kSdaPin) | (1u << (kSdaPin + 10u)) |
                          (1u << kSclPin) | (1u << (kSclPin + 10u));
    uint32_t v = r32(d->mmio, kRegDdcChannel) & ~mask;
    if (!sda_hi) v |= 1u << (kSdaPin + 10u);
    if (!scl_hi) v |= 1u << (kSclPin + 10u);
    w32(d->mmio, kRegDdcChannel, v);
}
bool miscio_getsda(void* ctx) { return (r32(static_cast<ParheliaDev*>(ctx)->mmio, kRegDdcChannel) & (1u << 0)) != 0u; }
bool miscio_getscl(void* ctx) { return (r32(static_cast<ParheliaDev*>(ctx)->mmio, kRegDdcChannel) & (1u << 1)) != 0u; }
constexpr i2c::BitBangOps kMiscioOps{miscio_set_lines, miscio_getsda, miscio_getscl};

int ch7301_read(ParheliaDev& d, uint8_t reg) {
    uint8_t val = 0;
    if (i2c::read_reg_block(d.miscio_i2c.ad, d.ch7301_addr, reg, &val, 1u) != 1) return -1;
    return val;
}

void ch7301_write(ParheliaDev& d, uint8_t reg, uint8_t val) {
    uint8_t buf[2] = {reg, val};
    i2c::Msg m{d.ch7301_addr, 0u, 2u, buf};
    (void)i2c::transfer(d.miscio_i2c.ad, &m, 1u);
}

void ch7301_probe(ParheliaDev& d) {
    if (d.chip->output_family != OutputFamily::kOriginal) return;
    d.miscio_i2c = i2c::BitBang{};
    i2c::bit_init(d.miscio_i2c, &kMiscioOps, &d, "parhelia-miscio");
    static constexpr uint8_t kAddrs[2] = {0x76u, 0x75u};
    for (uint8_t addr : kAddrs) {
        d.ch7301_addr = addr;
        const int vid = ch7301_read(d, 0x4Au);
        if (vid == 0x80 || vid == 0x85 || vid == 0x95) {
            d.ch7301_present = true;
            d.ch7301_vid = static_cast<uint8_t>(vid);
            return;
        }
    }
    d.ch7301_present = false;
}

void ch7301_enable(ParheliaDev& d, uint32_t clock_khz) {
    if (!d.ch7301_present) return;
    static constexpr uint8_t kDef[7] = {0x00, 0x2D, 0x07, 0x26, 0x30, 0xE0, 0x00};
    static constexpr uint8_t kVerB[3][7] = {
        {0x00, 0x23, 0x08, 0x16, 0x30, 0x10, 0x00},
        {0x00, 0x23, 0x08, 0x16, 0x30, 0x60, 0x00},
        {0x00, 0x2D, 0x06, 0x26, 0x30, 0xA0, 0x00},
    };
    static constexpr uint8_t kVerC[2][7] = {
        {0x00, 0x23, 0x08, 0x16, 0x30, 0x60, 0x00},
        {0x00, 0x2D, 0x06, 0x26, 0x70, 0xA0, 0x00},
    };
    ch7301_write(d, 0x48u, 0x08u);
    ch7301_write(d, 0x48u, 0x18u);
    ch7301_write(d, 0x48u, 0x10u);
    ch7301_write(d, 0x49u, 0x1Eu);
    ch7301_write(d, 0x1Cu, 0x04u);
    ch7301_write(d, 0x1Fu, 0x80u);
    ch7301_write(d, 0x49u, 0xDEu);
    const uint8_t* tpll = kDef;
    if (d.ch7301_vid == 0x85u) {
        tpll = kVerB[clock_khz <= 31999u ? 0u : (clock_khz < 65000u ? 1u : 2u)];
        ch7301_write(d, 0x23u, 0x04u);
    } else if (d.ch7301_vid == 0x80u || d.ch7301_vid == 0x95u) {
        ch7301_write(d, 0x70u, 0xA0u);
        tpll = kVerC[clock_khz > 64999u ? 1u : 0u];
        ch7301_write(d, 0x23u, 0x04u);
    }
    for (uint8_t i = 0; i < 7u; ++i) ch7301_write(d, static_cast<uint8_t>(0x31u + i), tpll[i]);
    ch7301_write(d, 0x48u, 0x18u);
}

void program_output_path(ParheliaDev& d, uint32_t clock_khz, uint32_t head) {
    if (d.chip->output_family == OutputFamily::kOriginal && d.edid_digital) {
        // Original Parhelia DVO1 + CH7301 digital bring-up (parhelia_hslpar_enable_dvo).
        rmw32(d.mmio, kDcmClkCtlA, ~0u, 1u << 12);
        rmw32(d.mmio, kRegDvoPwr, ~0u, 0x3u);
        rmw32(d.mmio, kDcmClkCtlA, 0xF7FF9FFFu, (3u << 13) | (1u << 12));
        w32(d.mmio, kRegDvoFormat2, 0x1Fu);
        const uint32_t byte = 0x14u | ((head & 1u) << 6);
        rmw32(d.mmio, kRegDvoXbar, ~0xFFFFu, byte);
        rmw32(d.mmio, kDcmClkCtlA, ~(1u << 12), 0u);
        rmw32(d.mmio, kRegDvoPwr, ~0x5u, 0x2u);
        udelay(200);
        ch7301_enable(d, clock_khz);
        return;
    }
    if (d.chip->output_family == OutputFamily::kP690 && d.edid_digital) {
        // P690 integrated TMDS DVO2 path (parhelia_program_output).
        rmw32(d.mmio, kRegDac1, ~0u, 0x0000BC00u);
        rmw32(d.mmio, kRegDac2, ~0u, 0x00002800u);
        rmw32(d.mmio, kRegOutputGate, ~(1u << 0), 0u);
        rmw32(d.mmio, kRegDvoPwr, ~0u, 1u << 1);
        uint32_t v = r32(d.mmio, kDcmClkCtlB) | (1u << 14);
        const uint32_t sel = head ? 4u : 3u;
        v = (v & ~(0xFu << 6)) | (sel << 6);
        v = (v & ~(7u << 15)) | (sel << 15) | 0x00030000u;
        w32(d.mmio, kDcmClkCtlB, v);
        const uint32_t pwr = r32(d.mmio, kRegDvoPwr);
        w32(d.mmio, kRegDvoPwr, (0xAAC00000u & ~7u) | (pwr & 7u));
        w32(d.mmio, kRegDvoData, 0x10u);
        const uint32_t fmt = (head ? (1u << 30) : 0u) | (clock_khz > 165000u ? (1u << 25) : 0u);
        w32(d.mmio, kRegDvoFormat2, fmt);
        w32(d.mmio, kRegDvoSync2, (fmt & ~0x28000000u) | (1u << 27) | (1u << 29));
        rmw32(d.mmio, kRegDvoXbar, ~(0x28000000u | 0x00002800u), (1u << 11) | (1u << 13));
        rmw32(d.mmio, kDcmClkCtlB, ~(1u << 14), 0u);
        rmw32(d.mmio, kRegDvoPwr, ~6u, 0u);
        udelay(200);
        return;
    }
    // Analog DAC1 (head 0) / DAC2 (head 1) route (shared across original / LX / P690).
    if (head == 0u) {
        rmw32(d.mmio, kRegDac1, ~((1u << 14) | 0x0000BC00u), 0u);
    } else {
        rmw32(d.mmio, kRegDac2, ~((1u << 14) | 0x00002800u), 1u << 14);
    }
    udelay(200);
}

// ---------------------------------------------------------------------------
// Pixel PLL solvers (HSLPAR and SUN90)
// ---------------------------------------------------------------------------
bool solve_hslpar_clock(uint32_t clock_khz, uint32_t& word_out, uint32_t& actual_out) {
    constexpr uint32_t kRef = 27000u;
    uint32_t best = 0xFFFFFFFFu, out = 0;
    uint32_t nb = 0, pb = 0, xb = 0, b3b = 0;
    if (!clock_khz) return false;

    if (clock_khz > 135000u) {
        for (uint32_t x = 2; x <= 12 && best; ++x) {
            for (uint32_t n = 22; n <= 45; ++n) {
                const uint32_t vco1 = kRef * n;
                if (vco1 < 600000u || vco1 > 1200000u) continue;
                if (vco1 / x == clock_khz) {
                    nb = n; xb = x; pb = 3; b3b = 6; out = clock_khz; best = 0;
                    break;
                }
            }
        }
    }
    for (uint32_t n = 22; n <= 45 && best; ++n) {
        const uint32_t vco1 = kRef * n;
        if (vco1 < 600000u || vco1 > 1200000u) continue;
        const uint32_t tap = vco1 / 3u;
        if (tap < 50000u || tap > 400000u) continue;
        for (uint32_t p = 1; p <= 31; ++p) {
            const uint32_t vco2 = (kRef * n * p) / 3u;
            if (vco2 < 600000u || vco2 > 1200000u) continue;
            for (uint32_t b3 = 2; b3 <= 62; b3 += 2) {
                const uint32_t fout = vco2 / b3;
                const uint32_t err = fout > clock_khz ? fout - clock_khz : clock_khz - fout;
                if (err >= best) continue;
                best = err; nb = n; pb = p; xb = 3; b3b = b3; out = fout;
            }
        }
    }
    if (best == 0xFFFFFFFFu) return false;
    uint32_t w = ((nb - 1u) & 0x20u) | ((0u - nb) & 0x1Fu);
    w |= ((0u - pb) & 0x1Fu) << 6;
    w |= ((0u - xb) & 0x1Fu) << 11;
    w |= ((0u - b3b) & 0x3Fu) << 16;
    word_out = w;
    actual_out = out;
    return true;
}

bool solve_sun90_clock(uint32_t clock_khz, uint32_t& word_out, uint32_t& actual_out) {
    constexpr uint32_t kRef = 27000u;
    if (!clock_khz) return false;
    const uint32_t b0_lo = 800000u / kRef, b0_hi = 1600000u / kRef;
    uint32_t b2_lo = (b0_lo * kRef) / 108000u;
    if (b2_lo < 3u) b2_lo = 3u;
    const uint32_t b2_hi = (b0_hi * kRef) / 54000u;
    uint32_t b1_lo = (1600000u * b2_lo) / (b0_hi * kRef);
    if (b1_lo < 3u) b1_lo = 3u;
    uint32_t b1_hi = (800000u * b2_hi) / (b0_lo * kRef);
    if (b1_hi > 16u) b1_hi = 16u;

    for (uint32_t pass = 0; pass < 2; ++pass) {
        const uint32_t threshold = pass ? 500u : 51u;
        for (uint32_t b0 = b0_lo; b0 <= b0_hi; ++b0)
        for (uint32_t b1 = b1_lo; b1 <= b1_hi; ++b1)
        for (uint32_t b2 = b2_lo; b2 <= b2_hi; ++b2)
        for (uint32_t b3 = 1; b3 <= 16; ++b3) {
            const uint32_t vco1 = kRef * b0;
            const uint32_t tap = vco1 / b2;
            const uint32_t vco2 = (kRef * b0 * b1) / b2;
            const uint32_t actual = vco2 / (2u * b3);
            const uint32_t delta = actual > clock_khz ? actual - clock_khz : clock_khz - actual;
            if (vco1 < 800000u || vco1 > 1600000u || tap < 54000u || tap > 108000u ||
                vco2 < 800000u || vco2 > 1600000u) continue;
            if ((static_cast<uint64_t>(delta) * 10000ULL) / clock_khz >= threshold) continue;
            word_out = ((b0 - 1u) & 0x3Fu) | (((b1 - 1u) & 0x1Fu) << 6) |
                       (((b2 - 1u) & 0x1Fu) << 11) | (((b3 - 1u) & 0x0Fu) << 16);
            actual_out = actual;
            return true;
        }
    }
    return false;
}

void route_dcm(ParheliaDev& d, uint32_t head, uint32_t clksel) {
    const uint32_t reg = head ? kDcmClkCtlB : kDcmClkCtlA;
    uint32_t ctl = (r32(d.mmio, reg) & ~kDcmClkMuxMask) | kDcmClkMuxPll | kDcmClkHold;
    w32(d.mmio, reg, ctl);
    udelay(10);
    ctl &= ~(kDcmClkBit10 | kDcmClkSelMask);
    ctl |= clksel << kDcmClkSelShift;
    w32(d.mmio, reg, ctl);
    w32(d.mmio, reg, ctl & ~kDcmClkHold);
}

bool program_clock(ParheliaDev& d, uint32_t clock_khz, uint32_t head) {
    uint32_t word = 0, actual = 0;
    if (d.chip->clock_family == ClockFamily::kHslpar) {
        if (!solve_hslpar_clock(clock_khz, word, actual)) return false;
        const uint32_t keep = r32(d.mmio, kRegFsHslparPix) & ((1u << 22) | (1u << 23) | (1u << 29));
        w32(d.mmio, kRegFsHslparPix, keep | word | (1u << 31));
        udelay(100);
        w32(d.mmio, kRegFsHslparPix, keep | word);
        udelay(200);
        route_dcm(d, head, 3u);
        if (!head || d.chip->output_family == OutputFamily::kOriginal) {
            w8(d.mmio, kVgaMiscW, 0x68u);
        }
        w32(d.mmio, kDcmClkCtlHead, kDcmModeHires);
        udelay(200);
    } else {
        if (!solve_sun90_clock(clock_khz, word, actual)) return false;
        const uint32_t reg = head ? kRegFsSun90Fs3 : kRegFsSun90Fs2;
        w32(d.mmio, reg, word | (1u << 31) | (1u << 21));
        w32(d.mmio, reg, word);
        udelay(1000);
        for (uint32_t i = 0; i < 100u; ++i) {
            if (r32(d.mmio, reg) & (1u << 24)) break;
            udelay(10);
        }
        route_dcm(d, head, head ? 4u : 3u);
        const uint8_t misc = static_cast<uint8_t>((r8(d.mmio, kVgaMiscR) & ~0x0Cu) | 0x08u);
        w8(d.mmio, kVgaMiscW, misc);
    }

    const uint32_t hctl = r32(d.mmio, kDcmClkCtlHead);
    if ((hctl & kDcmModeHires) == 0u) {
        w32(d.mmio, kDcmClkCtlHead, hctl & ~kDcmModeVga);
        udelay(10);
        w32(d.mmio, kDcmClkCtlHead, (hctl & ~kDcmModeVga) | kDcmModeHires);
    }
    return true;
}

void update_priority_levels(ParheliaDev& d, uint32_t head) {
    constexpr uint32_t kActive = 7u | (1u << 8);
    constexpr uint32_t kIdle   = 1u | (1u << 8);
    rmw32(d.mmio, kDcmPriorityA, ~kDcmPriorityMask, head ? kIdle : kActive);
    rmw32(d.mmio, kDcmPriorityB, ~kDcmPriorityMask, head ? kActive : kIdle);
}

void load_linear_lut(ParheliaDev& d, uint32_t head) {
    const uint32_t dc = kDcBase + head * kDcStride;
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t c10 = (i * 257u) & 0xFFC0u;
        w32(d.mmio, dc + kDcLutIndex, i);
        w32(d.mmio, dc + kDcLutR, c10);
        w32(d.mmio, dc + kDcLutG, c10);
        w32(d.mmio, dc + kDcLutB, c10 | kDcLutLatch);
    }
}

void apply_vid_reset(ParheliaDev& d, uint32_t head) {
    const uint32_t dct = kDctBase + head * kDcStride;
    const uint32_t route_reg = head ? kDcmClkCtlB : kDcmClkCtlA;
    rmw32(d.mmio, kDcmClkCtlA, ~kDcmClkHold, 0u);
    rmw32(d.mmio, kDcmClkCtlB, ~kDcmClkHold, 0u);
    rmw32(d.mmio, dct + kDctMisc, ~0u, kDctReset);
    rmw32(d.mmio, route_reg, ~0u, kDcmClkRstRoute);
    const uint32_t clk = r32(d.mmio, kDcmClkCtlA);
    w32(d.mmio, kDcmClkCtlA, clk & ~kDcmClkRstStrobe);
    udelay(10);
    w32(d.mmio, kDcmClkCtlA, clk | kDcmClkRstStrobe);
    w32(d.mmio, kDcmClkCtlA, clk & ~kDcmClkRstStrobe);
    rmw32(d.mmio, route_reg, ~kDcmClkRstRoute, 0u);
    rmw32(d.mmio, dct + kDctMisc, ~kDctReset, 0u);
}

void wait_vblank_head(ParheliaDev& d, uint32_t head) {
    const uint32_t bit = (head == 0u) ? kIrqVblankHead0 : (kIrqVblankHead0 << 1);
    w32(d.mmio, kMmioIrqAck, bit);
    for (uint32_t i = 0; i < 200000u; ++i) {
        if ((r32(d.mmio, kMmioIrqStatus) & bit) != 0u) break;
    }
    w32(d.mmio, kMmioIrqAck, bit);
}

uint16_t rd_le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t rd_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool pins_valid_at(const uint8_t* rom, size_t size, size_t base) {
    if (base >= size || size - base < 6u) return false;
    if (rd_le16(rom + base) != 0x412Eu) return false; // ".A" PInS signature
    const uint16_t ver = rd_le16(rom + base + 4u);
    if (ver < 0x0600u) return false;
    const size_t len = rd_le16(rom + base + 2u);
    const size_t req = (ver > 0x0609u) ? 0x01B8u : 6u;
    if (len < req || len > size - base) return false;
    if (ver >= 0x0800u) return true; // PInS 8.0+ has no checksum
    uint8_t sum = 0;
    for (size_t i = 0; i < len; ++i) sum = static_cast<uint8_t>(sum + rom[base + i]);
    return sum == 0u;
}

} // namespace

// ---------------------------------------------------------------------------
// VBIOS PInS ROM parser & DDC pin resolver (parhelia_bios.c)
// ---------------------------------------------------------------------------
bool bios_parse(const uint8_t* rom, size_t size, ParheliaBios& out) {
    out = ParheliaBios{};
    if (!rom || size < 0x7FFEu || rom[0] != 0x55u || rom[1] != 0xAAu) return false;

    size_t base = rd_le16(rom + 0x7FFCu);
    if (!pins_valid_at(rom, size, base)) {
        base = 0u;
        for (size_t i = 0; i + 6u <= size; ++i) {
            if (rd_le16(rom + i) == 0x412Eu && pins_valid_at(rom, size, i)) {
                base = i;
                break;
            }
        }
        if (base == 0u) return false;
    }

    const uint16_t ver = rd_le16(rom + base + 4u);
    const size_t len = rd_le16(rom + base + 2u);
    out.pins_valid = true;
    out.pins_version = ver;
    out.pins_offset = static_cast<uint32_t>(base);
    out.pins_len = static_cast<uint32_t>(len < sizeof(out.pins) ? len : sizeof(out.pins));
    for (uint32_t i = 0; i < out.pins_len; ++i) out.pins[i] = rom[base + i];
    if (ver > 0x0609u && base + 0x01B8u <= size) {
        out.ddc_pin_ids = rd_le32(rom + base + 0x01B4u);
        out.ddc_pin_ids_from_rom = true;
    }
    return true;
}

bool bios_ddc_pins(const ParheliaBios& bios, uint32_t line, uint8_t& scl, uint8_t& sda) {
    static constexpr uint8_t kCand[2][4][2] = {
        {{1, 2}, {5, 6}, {0xD, 0xE}, {9, 0xA}},
        {{3, 4}, {7, 8}, {0xD, 0xE}, {0xB, 0xC}},
    };
    if (line >= 2u) return false;
    auto find_pin = [&](uint8_t id) -> int {
        for (int p = 0; p < 4; ++p) {
            if (((bios.ddc_pin_ids >> (8 * p)) & 0xFFu) == id) return p;
        }
        return -1;
    };
    for (uint32_t i = 0; i < 4u; ++i) {
        const int sp = find_pin(kCand[line][i][0]);
        const int dp = find_pin(kCand[line][i][1]);
        if (sp >= 0 && dp >= 0) {
            scl = static_cast<uint8_t>(sp);
            sda = static_cast<uint8_t>(dp);
            return true;
        }
    }
    return false;
}

void display_init(ParheliaDev& d) {
    rmw32(d.mmio, kRegDdc, ~(0xFu << 16), 0u);
    if (d.chip->output_family == OutputFamily::kOriginal) {
        rmw32(d.mmio, kRegDdcChannel, ~0u, kDdcChannelOn);
    }

    // Probe both heads (head 0 = DVI-1, head 1 = DVI-2) using PInS DDC pin wiring.
    bool primary_found = false;
    for (uint32_t h = 0; h < kMaxHeads; ++h) {
        uint8_t scl = static_cast<uint8_t>(h * 2u), sda = static_cast<uint8_t>(h * 2u + 1u);
        (void)bios_ddc_pins(d.bios, h, scl, sda);
        d.heads[h].ddc_scl = scl;
        d.heads[h].ddc_sda = sda;
        d.ddc_scl = scl;
        d.ddc_sda = sda;
        d.heads[h].ddc = i2c::BitBang{};
        i2c::bit_init(d.heads[h].ddc, &kDdcOps, &d, h == 0u ? "parhelia-ddc0" : "parhelia-ddc1");

        EdidModeInfo parsed{};
        if (edid_read(d.heads[h].ddc.ad, &parsed) && parsed.valid) {
            d.heads[h].edid_info = parsed;
            d.heads[h].edid_valid = true;
            d.heads[h].edid_digital = (parsed.raw[20] & 0x80u) != 0u;
            if (!primary_found) {
                d.edid_info = parsed;
                d.edid_digital = d.heads[h].edid_digital;
                d.base.edid_data = d.edid_info.raw;
                d.base.edid_len = sizeof(d.edid_info.raw);
                primary_found = true;
            }
        }
    }
    ch7301_probe(d);
}

bool hw_set_mode_head(ParheliaDev& d, uint32_t head, uint32_t width, uint32_t height, uint32_t depth) {
    if (!d.mmio || head >= kMaxHeads) return false;
    if (width < 320u || height < 200u || width > 2048u || height > 2048u) return false;
    if (depth != 16u && depth != 32u) return false;

    const uint32_t cpp = (depth == 16u) ? 2u : 4u;
    const uint32_t pitch_px = (width + 63u) & ~63u;
    const uint32_t pitch_bytes = pitch_px * cpp;
    if (static_cast<size_t>(pitch_bytes) * height > d.base.vram_bytes) return false;

    const auto& ed = d.heads[head].edid_valid ? d.heads[head].edid_info : d.edid_info;
    const uint32_t hdisplay = width;
    const uint32_t hsync_start = width + width / 16u;
    const uint32_t hsync_end = hsync_start + 96u;
    const uint32_t htotal = (ed.valid && ed.width == width && ed.h_blank)
        ? (width + ed.h_blank) : (hsync_end + width / 8u);
    const uint32_t vdisplay = height;
    const uint32_t vsync_start = height + 3u;
    const uint32_t vsync_end = vsync_start + 6u;
    const uint32_t vtotal = (ed.valid && ed.height == height && ed.v_blank)
        ? (height + ed.v_blank) : (vsync_end + 25u);
    const uint32_t clock_khz = (ed.valid && ed.width == width && ed.height == height && ed.dotclk_khz)
        ? ed.dotclk_khz
        : static_cast<uint32_t>((static_cast<uint64_t>(htotal) * vtotal * 60ULL) / 1000ULL);
    if (clock_khz > d.chip->max_clock_khz) return false;

    const uint32_t dc = kDcBase + head * kDcStride;
    const uint32_t dct = kDctBase + head * kDcStride;

    rmw32(d.mmio, dc + kDcCtrl, ~1u, 0u);
    mb();

    if (!program_clock(d, clock_khz, head)) return false;

    w32(d.mmio, dct + kDctMisc, 0u);
    w32(d.mmio, dct + kDctHtiming,  ((htotal - 2u) << 16) | (hdisplay - 2u));
    w32(d.mmio, dct + kDctHtiming2, ((hdisplay - 2u) << 16) | (htotal - 2u));
    w32(d.mmio, dct + kDctHsync,    ((hsync_end - 2u) << 16) | (hsync_start - 2u));
    w32(d.mmio, dct + kDctVtiming,  ((vtotal - 1u) << 16) | (vdisplay - 1u));
    w32(d.mmio, dct + kDctVtiming2, ((vdisplay - 1u) << 16) | (vtotal - 1u));
    w32(d.mmio, dct + kDctVsync,    ((vsync_end - 1u) << 16) | (vsync_start - 1u));
    w32(d.mmio, dct + kDctVsyncEnd, vsync_end);

    const uint32_t surf_fmt = (depth == 16u) ? (kFmtRgb565 << 24) : (kFmtArgb8888 << 24);
    w32(d.mmio, dc + kDcXpan, 0u);
    w32(d.mmio, dc + kDcYpan, 0u);
    w32(d.mmio, dc + kDcHdisp, (hdisplay - 1u) << 16);
    w32(d.mmio, dc + kDcVdisp, vdisplay - 1u);
    w32(d.mmio, dc + kDcStart, d.heads[head].vram_off);
    w32(d.mmio, dc + kDcFormat, surf_fmt | (pitch_px & 0x3FFFu));

    load_linear_lut(d, head);
    program_output_path(d, clock_khz, head);
    apply_vid_reset(d, head);
    w32(d.mmio, dc + kDcCtrl, 1u);
    update_priority_levels(d, head);

    d.heads[head].enabled = true;
    d.heads[head].width = width;
    d.heads[head].height = height;
    d.heads[head].pitch = pitch_bytes;
    return true;
}

bool hw_set_scanout_head(ParheliaDev& d, uint32_t head, uint32_t vram_off, bool vsync) {
    if (!d.mmio || head >= kMaxHeads || (vram_off & 1023u) != 0u) return false;
    mb();
    d.heads[head].vram_off = vram_off;
    w32(d.mmio, kDcBase + head * kDcStride + kDcStart, vram_off);
    if (vsync) wait_vblank_head(d, head);
    return true;
}

bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!d) return false;
    if (!hw_set_mode_head(*d, d->head, width, height, depth)) return false;
    // Automatically clone secondary head if a second monitor was detected via DDC.
    const uint32_t other = d->head ^ 1u;
    if (d->heads[other].edid_valid) {
        (void)hw_set_mode_head(*d, other, width, height, depth);
    }
    d->base.width = width;
    d->base.height = height;
    d->base.pitch = d->heads[d->head].pitch;
    d->base.set_depth(depth);
    d->base.fb_bytes = static_cast<size_t>(d->base.pitch) * height;
    return true;
}

bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!d || !hw_set_scanout_head(*d, d->head, vram_off, vsync)) return false;
    const uint32_t other = d->head ^ 1u;
    if (d->heads[other].enabled) {
        (void)hw_set_scanout_head(*d, other, vram_off, false);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Hardware 64x64 16-color + 5-bit-alpha planar cursor (parhelia_cursor.c)
// ---------------------------------------------------------------------------
bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!d || !d->mmio || !d->cursor_vram || !argb64x64) return false;
    d->cursor_hot_x = hot_x < 64u ? hot_x : 0u;
    d->cursor_hot_y = hot_y < 64u ? hot_y : 0u;

    uint32_t palette[16]{};
    uint32_t pal_count = 0u;
    auto find_or_add = [&](uint32_t rgb) -> uint32_t {
        for (uint32_t i = 0; i < pal_count; ++i) if (palette[i] == rgb) return i;
        if (pal_count < 16u) { palette[pal_count] = rgb; return pal_count++; }
        uint32_t best = 0u, best_dist = 0xFFFFFFFFu;
        const int r = static_cast<int>((rgb >> 16) & 0xFFu);
        const int g = static_cast<int>((rgb >> 8) & 0xFFu);
        const int b = static_cast<int>(rgb & 0xFFu);
        for (uint32_t i = 0; i < 16u; ++i) {
            const int dr = r - static_cast<int>((palette[i] >> 16) & 0xFFu);
            const int dg = g - static_cast<int>((palette[i] >> 8) & 0xFFu);
            const int db = b - static_cast<int>(palette[i] & 0xFFu);
            const uint32_t dist = static_cast<uint32_t>(dr * dr + dg * dg + db * db);
            if (dist < best_dist) { best_dist = dist; best = i; }
        }
        return best;
    };

    for (uint32_t i = 0; i < 64u * 64u; ++i) {
        if ((argb64x64[i] >> 24) != 0u) (void)find_or_add(argb64x64[i] & 0x00FFFFFFu);
    }
    if (pal_count == 0u) pal_count = 1u;

    volatile uint32_t* dst = d->base.pixels + (d->cursor_vram >> 2);
    for (uint32_t y = 0; y < 64u; ++y) {
        uint32_t row[32]{};
        for (uint32_t x = 0; x < 64u; ++x) {
            const uint32_t px = argb64x64[y * 64u + x];
            const uint32_t a = px >> 24;
            const uint32_t idx = a ? find_or_add(px & 0x00FFFFFFu) : 0u;
            const uint32_t word = x >> 5;
            const uint32_t bit = 1u << (x & 31u);
            for (uint32_t bp = 0; bp < 4u; ++bp) {
                if (idx & (1u << bp)) row[bp * 2u + word] |= bit;
            }
            for (uint32_t bp = 0; bp < 5u; ++bp) {
                if (a & (1u << (bp + 3u))) row[8u + bp * 2u + word] |= bit;
            }
        }
        for (uint32_t w = 0; w < 32u; ++w) dst[y * 32u + w] = abi::cpu_to_le32(row[w]);
    }
    mb();

    const uint32_t cbase = kDcBase + d->head * kDcStride + kCursorOff;
    w32(d->mmio, cbase + kCursorAddr, d->cursor_vram);
    w32(d->mmio, cbase + kCursorCfg, kCursorCfg16Color);
    for (uint32_t i = 0; i < pal_count; ++i) {
        w32(d->mmio, cbase + kCursorCtl, (i << 8) | kCursorCtl16Color);
        w32(d->mmio, cbase + kCursorColor, palette[i]);
    }
    return true;
}

bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!d || !d->mmio || !d->cursor_vram) return false;
    const uint32_t cbase = kDcBase + d->head * kDcStride + kCursorOff;
    if (!visible) {
        w32(d->mmio, cbase + kCursorCtl, 0u);
        return true;
    }
    for (uint32_t i = 0; i < 4000u; ++i) {
        if ((r32(d->mmio, kCursorUpdStatus) & kCursorUpdReady) != 0u) break;
        udelay(5);
    }
    int32_t px = x - static_cast<int32_t>(d->cursor_hot_x);
    int32_t py = y - static_cast<int32_t>(d->cursor_hot_y);
    if (px < -64) px = -64;
    if (py < -64) py = -64;
    w32(d->mmio, cbase + kCursorPos,
        ((static_cast<uint32_t>(px + 64) & 0x7FFFu) << 14) |
        (static_cast<uint32_t>(py + 64) & 0x7FFFu));
    if (d->chip->output_family == OutputFamily::kP690) {
        rmw32(d->mmio, kDcBase + d->head * kDcStride + kDcParams, ~0u, kCursorDcEnable);
    }
    w32(d->mmio, kDcBase + (d->head ^ 1u) * kDcStride + kCursorOff + kCursorCtl, 0u);
    w32(d->mmio, cbase + kCursorCtl, kCursorCtl16Color);
    return true;
}

} // namespace fb::parhelia
