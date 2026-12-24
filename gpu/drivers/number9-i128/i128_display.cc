// Number Nine Imagine 128 boards: CRT controller, SilverHammer and IBM RGB526/528 DAC and PLL, DDC, scanout flips
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/number9-i128/i128_internal.h"

#include "common/klog.h"
#include "drivers/common/edid.h"

namespace fb::i128 {

namespace {

constexpr uint32_t kSgramInit = 0x211bf030u, kSgramGo = 0x80000000u; // T2R4 SGRAM setup of the X driver
constexpr uint32_t kSgramInitT2r = 0x21089030u;                        // T2R SGRAM (i128init.c:515-518)
constexpr uint32_t kWramSplit = 4u << 20; // WRAM boards: rows of the scanout start at 4 MB (i128_driver.c:1070-1074)

uint8_t dac_r(I128Dev* d, uint8_t idx) {
    greg_w(d, kIdxL, idx);
    return static_cast<uint8_t>(greg(d, kDataI));
}
void dac_w(I128Dev* d, uint8_t idx, uint32_t v) {
    greg_w(d, kIdxL, idx);
    greg_w(d, kDataI, v & 0xffu);
}

// DDC lines: the outputs pull low when clear, the inputs read the bus
void ddc_set(void* ctx, bool sda, bool scl) {
    auto* d = static_cast<I128Dev*>(ctx);
    const uint32_t v = (scl ? kDdcSclIn | kDdcSclOut : 0u) | (sda ? kDdcSdaIn | kDdcSdaOut : 0u);
    io_w32(d, kIoDdc, (io_r32(d, kIoDdc) & kDdcMode) | v);
}
bool ddc_sda(void* ctx) { return io_r32(static_cast<I128Dev*>(ctx), kIoDdc) & kDdcSdaIn; }
bool ddc_scl(void* ctx) { return io_r32(static_cast<I128Dev*>(ctx), kIoDdc) & kDdcSclIn; }
constexpr i2c::BitBangOps kDdcOps = {ddc_set, ddc_sda, ddc_scl};

modes::EdidInfo g_edid;

void read_edid(I128Dev* d) {
    io_w32(d, kIoSoftSw, (io_r32(d, kIoSoftSw) & ~3u) | 1u); // the I2C channel
    sleep_ms(d, 1);
    io_w32(d, kIoDdc, (io_r32(d, kIoDdc) & ~kDdcMode) | kDdcMode2);
    sleep_ms(d, 1);
    i2c::BitBang ddc;
    edid_ddc_init(ddc, &kDdcOps, d, "i128 DDC");
    if (!edid_read_all(ddc.ad, d->edid) || !modes::edid_parse(d->edid.data(), d->edid.size(), g_edid) || !g_edid.valid) return;
    d->base.edid_data = d->edid.data(), d->base.edid_len = d->edid.size();
}

// Identity ramp for direct colour, the RGB332 TrueColor ramps at 8 bits per pixel
void load_palette(I128Dev* d, uint32_t depth) {
    greg_w(d, kPelMask, 0xff);
    greg_w(d, kWrAdr, 0);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t c = depth == 8 ? rgb332_palette(i) : i * 0x010101u;
        greg_w(d, kPalDat, c >> 16 & 0xff), greg_w(d, kPalDat, c >> 8 & 0xff), greg_w(d, kPalDat, c & 0xff);
    }
}

// The SilverHammer DAC (memory clock at 95 MHz) or the IBM RGB526/528 as the X driver programs them, pixel clock at PLL 2
// (i128IBMDAC.c:249-450 IBM RGB52x, 452-640 SilverHammer)
bool program_dac(I128Dev* d, const modes::ModeTiming& m, uint32_t depth) {
    const bool sh = d->dac == Dac::kSilverHammer, ibm528 = d->dac == Dac::kIbm528, sgram = d->mem == Mem::kSgram;
    const bool dram = d->mem == Mem::kDram;
    uint32_t pm, pn, df, got;
    if (!pll_values(pll_of(d->dac), m.clock, pm, pn, df, got)) return false;
    const uint32_t ctl = greg(d, kIdxCtl) & 0xffu, hi = greg(d, kIdxH) & 0xffu, lo = greg(d, kIdxL) & 0xffu;
    greg_w(d, kPelMask, 0xff);
    greg_w(d, kIdxH, 0), greg_w(d, kIdxCtl, 0);
    dac_w(d, kDacMiscClock, dac_r(d, kDacMiscClock) | 0x81u);
    // PLL pairs 0 and 1 for the VGA clocks, which no BIOS may have set on a secondary card
    if (sh) dac_w(d, kDacM0, 0x15), dac_w(d, kDacM0 + 1, 0x10), dac_w(d, kDacM0 + 2, 0x2c), dac_w(d, kDacM0 + 3, 0x12);
    dac_w(d, kDacM0 + 4, df << 6 | (pm & 0x3fu));
    dac_w(d, kDacN0 + 4, pn);
    dac_w(d, kDacPllCtrl1, (dac_r(d, kDacPllCtrl1) & 0xf8u) | 3u); // 8 M/N pairs
    dac_w(d, kDacPllCtrl2, (dac_r(d, kDacPllCtrl2) & 0xf0u) | 2u); // clock 2
    dac_w(d, kDacMiscClock, (dac_r(d, kDacMiscClock) & 0xf0u) | 1u);
    dac_w(d, kDacSync, (m.flags & modes::kModePHSync ? 0x10u : 0u) | (m.flags & modes::kModePVSync ? 0x20u : 0u));
    dac_w(d, kDacHsyncPos, 1);
    dac_w(d, kDacPwrMgmt, 0);
    dac_w(d, kDacOp, ibm528 ? 0x02 : 0); // fast slew
    dac_w(d, kDacPalCtrl, 0);
    dac_w(d, kDacSysclk, 1);
    dac_w(d, kDacMisc1, (dac_r(d, kDacMisc1) & 0xbcu) | (sh ? 0u : 0x20u) | (sgram || dram ? 0u : ibm528 ? 3u : 1u));
    // 8 bit DAC; DRAM, and IBM ones with SGRAM, above 16 bpp without 0x40
    dac_w(d, kDacMisc2, (dram || (!sh && sgram)) && depth > 16 ? 0x07 : 0x47);
    dac_w(d, kDacMisc3, 0), dac_w(d, kDacMisc4, 0);
    // memory clock: the X driver leaves the IBM RGB528's to the BIOS
    if (sh) dac_w(d, kDacSysRefDiv, 0x08), dac_w(d, kDacSysVcoDiv, 0x50);
    else if (ibm528) {}
    else if (sgram) dac_w(d, kDacSysRefDiv, 0x09), dac_w(d, kDacSysVcoDiv, 0x83);
    else dac_w(d, kDacSysRefDiv, 0x08), dac_w(d, kDacSysVcoDiv, 0x41); // 52 MHz
    if (!ibm528) sleep_ms(d, 50);
    const uint32_t fmt = dac_r(d, kDacPixFmt) & 0xf8u;
    if (depth == 32) dac_w(d, kDacPixFmt, fmt | 6u), dac_w(d, kDac32bpp, 0x03);
    else if (depth != 8) dac_w(d, kDacPixFmt, fmt | 4u), dac_w(d, kDac16bpp, depth == 15 ? 0xc5 : 0xc7);
    else dac_w(d, kDacPixFmt, fmt | 3u), dac_w(d, kDac8bpp, 0);
    greg_w(d, kIdxCtl, ctl), greg_w(d, kIdxH, hi), greg_w(d, kIdxL, lo);
    return true;
}

// WRAM and VRAM boards above 4 MB: a scanout across 4 MB has a row start there
bool split_ok(const I128Dev* d, uint64_t off, uint64_t bytes, uint32_t pitch) {
    if ((d->mem != Mem::kWram && d->mem != Mem::kVram) || d->vram <= kWramSplit || off >= kWramSplit || off + bytes <= kWramSplit) return true;
    return (kWramSplit - off) % pitch == 0;
}

const char* dac_name(Dac dac) {
    return dac == Dac::kSilverHammer ? "SilverHammer" : dac == Dac::kIbm526 ? "IBM RGB526" : dac == Dac::kIbm528 ? "IBM RGB528" : "TI TVP3025";
}

} // namespace

// The T2R4's DAC is part of the chip, the T2R has an IBM RGB526; series 1 and 2 boards with two memory banks an IBM RGB528,
// the others a TI TVP3025 (series 1) or an IBM RGB526 (series 2) (i128_driver.c:815-836). IBM DACs answer 2 at their id
// index (i128_driver.c:891-957). The X driver has no mode setting for the TVP3025 (I128ProgramTi3025, i128IBMDAC.c:244).
bool dac_detect(I128Dev* d) {
    const uint32_t series = d->chip->series;
    if (series == 4) return d->dac = Dac::kSilverHammer, true;
    const bool banks2 = io_r32(d, kIoId) & kIdBanks2;
    d->dac = series == 3 ? Dac::kIbm526 : banks2 ? Dac::kIbm528 : series == 2 ? Dac::kIbm526 : Dac::kTi3025;
    uint8_t id = 0;
    if (d->dac != Dac::kTi3025) {
        const uint32_t hi = greg(d, kIdxH) & 0xffu, lo = greg(d, kIdxL) & 0xffu;
        greg_w(d, kIdxH, 0);
        id = dac_r(d, kDacId);
        greg_w(d, kIdxL, lo), greg_w(d, kIdxH, hi);
        if (id == kDacIdIbm52x) {
            if (d->ring) usr::KlogLine(*d->ring).s("[i128] ").s(dac_name(d->dac)).s(" DAC, up to ").u(max_clock(d) / 1000).s(" MHz");
            return true;
        }
    }
    greg_w(d, kTiIndex, kTiId);
    const bool ti = (greg(d, kTiData) & 0xffu) == kTiTvp3025;
    if (!d->ring) return false;
    if (d->dac == Dac::kTi3025) usr::KlogLine(*d->ring).s(ti ? "[i128] TI TVP3025 DAC: not supported, no mode setting known" : "[i128] no TI TVP3025 DAC: DAC not supported");
    else usr::KlogLine(*d->ring).s("[i128] no ").s(dac_name(d->dac)).s(" DAC (id ").x(id, 2).s(ti ? "), a TI TVP3025: not supported" : "): DAC not supported");
    return false;
}

uint32_t max_clock(const I128Dev* d) { return d->chip->series == 1 && d->vram == 8u << 20 ? kMaxClockIbm526 : d->chip->max_clock; }

// M, N and the divider of the pixel PLL closest to khz, within 1 %
bool pll_values(const Pll& pll, uint32_t khz, uint32_t& m, uint32_t& n, uint32_t& df, uint32_t& out_khz) {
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

bool i128_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    I128Dev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth))) return false;
    const bool sh = d->dac == Dac::kSilverHammer, sgram = d->mem == Mem::kSgram, dram = d->mem == Mem::kDram;
    const uint32_t cpp = depth_bpp(depth) / 8;
    // series 1-3: pitch in steps of 256 bits, WRAM 1024 bits, 256 to 2048 pixels (i128_driver.c:1029-1036)
    const uint32_t align = sh ? 16u : d->mem == Mem::kWram ? 128u : 32u;
    uint32_t pitch = (width * cpp + align - 1) & ~(align - 1);
    if (!sh) {
        if (width > 2048) return false;
        if (pitch < 256 * cpp) pitch = 256 * cpp;
    }
    modes::ModeTiming m;
    if (!modes::mode_pick(g_edid.valid ? &g_edid : nullptr, width, height, max_clock(d), m) || m.flags & modes::kModeInterlace) return false;
    if (uint64_t{pitch} * height > d->list_off || !split_ok(d, 0, uint64_t{pitch} * height, pitch)) return false;
    // pixels per DAC transfer: 64 bits, the IBM RGB528 128 bits, the IBM RGB526 with SGRAM or DRAM 32 bits (i128init.c:396-406)
    const uint32_t iclock = (d->dac == Dac::kIbm528 ? 128 : !sh && (sgram || dram) ? 32 : 64) / (cpp * 8);
    if (m.hdisplay % iclock) return false; // blanking and sync in whole transfers as the X driver truncates them (i128init.c:413-416)
    i128_wait_idle(self);

    // Configuration as the X driver sets it (i128_driver.c:678-716, i128init.c:384-390)
    const uint32_t sgram_init = sh ? kSgramInit : kSgramInitT2r;
    io_w32(d, kIoConfig1, (io_r32(d, kIoConfig1) & 0xff133706u & 0x3300001fu) | 0x00331f10u);
    io_w32(d, kIoConfig2, (io_r32(d, kIoConfig2) & 0xc1f70fffu & 0xff0fff7fu) | 0x00100000u | (sgram ? 0u : kC2NotSgram));
    if (sgram) io_w32(d, kIoSgram, sgram_init & ~kSgramGo), io_w32(d, kIoSgram, sgram_init | kSgramGo);
    greg_w(d, kIntVcnt, 0), greg_w(d, kIntHcnt, 0);
    greg_w(d, kDbAdr, 0), greg_w(d, kDbPtch, pitch);
    greg_w(d, kCrtHac, m.hdisplay / iclock), greg_w(d, kCrtHbl, (m.htotal - m.hdisplay) / iclock);
    greg_w(d, kCrtHfp, (m.hsync_start - m.hdisplay) / iclock), greg_w(d, kCrtHs, (m.hsync_end - m.hsync_start) / iclock);
    greg_w(d, kCrtVac, m.vdisplay), greg_w(d, kCrtVbl, m.vtotal - m.vdisplay);
    greg_w(d, kCrtVfp, m.vsync_start - m.vdisplay), greg_w(d, kCrtVs, m.vsync_end - m.vsync_start);
    greg_w(d, kCrt1Con, 0x70u | (d->chip->series == 3 ? kCrt1T2r : 0u)); // no flat panel, no sync on green
    // VRAM: split transfers for rows that are no power of two or above 4 KB (i128init.c:433-446)
    uint32_t crt2 = sgram || dram ? 0x20000100u : 0x00040100u;
    if (d->mem == Mem::kVram) {
        const uint32_t row_px = pitch / cpp;
        crt2 |= 1u | (d->vram == 2u << 20 ? 2u : 0u) | ((row_px & (row_px - 1)) || pitch > 4096 ? 0x01000000u : 0u);
    }
    greg_w(d, kCrt2Con, crt2);
    greg_w(d, kCrtZoom, 0);
    const uintptr_t mw = d->regs + kRbaseW;
    uint32_t code = 8; // 2 MB: 9, 4 MB: 0xa, ... (i128init.c:467-492)
    while ((1u << 20 << (code - 8)) < d->vram) ++code;
    w32(mw, kMw0Ctrl, 0), w32(mw, kMw0Sz, code), w32(mw, kMw0Pge, 0), w32(mw, kMw0Org, 0);
    w32(mw, kMw0Msrc, 0), w32(mw, kMw0Wkey, 0), w32(mw, kMw0Kdat, 0), w32(mw, kMw0Mask, ~0u);
    // the graphics core owns memory; series 1 and 2 of revision 0 have no VGA_CTL (i128init.c:502-520)
    if (d->chip->series >= 3 || (io_r32(d, kIoId) & 7u)) io_w32(d, kIoVgaCtl, (io_r32(d, kIoVgaCtl) & 0xff00u) | 0x82u);
    if (sgram) {
        io_w32(d, kIoSgram, sgram_init & ~kSgramGo);
        sleep_ms(d, 5);
        io_w32(d, kIoSgram, sgram_init | kSgramGo);
    }
    if (!program_dac(d, m, depth)) return false;
    load_palette(d, depth);

    d->scan_off = 0;
    self->width = width, self->height = height, self->pitch = pitch;
    self->set_depth(depth);
    self->fb_bytes = size_t{pitch} * height;
    if (d->ring)
        usr::KlogLine(*d->ring).s("[i128] mode ").u(width).s("x").u(height).s(" ").u(depth).s(" bpp, ").u(m.clock).s(" kHz");
    return true;
}

// The CRT controller takes DB_ADR at the next retrace; AS stays set until then
bool i128_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    I128Dev* d = dev_of(self);
    if ((vram_off & 15u) || uint64_t{vram_off} + self->fb_bytes > d->list_off || !split_ok(d, vram_off, self->fb_bytes, self->pitch)) return false;
    greg_w(d, kDbAdr, vram_off);
    d->scan_off = vram_off;
    if (!vsync) return true;
    const uint64_t start = now_us(d);
    while (greg(d, kDbAdr) & kDbAs) {
        if (!d->ring || now_us(d) - start > 100000) break; // no retrace within 100 ms: the display is off
        sleep_ms(d, 1);
    }
    return true;
}

bool i128_display_init(I128Dev* d) {
    if (d->chip->series != 1) read_edid(d); // the Imagine 128 has no DDC (i128_driver.c:770-773)
    modes::ModeTiming pref;
    uint32_t w = 1024, h = 768;
    if (g_edid.valid && modes::mode_preferred(g_edid, max_clock(d), pref)) w = pref.hdisplay, h = pref.vdisplay;
    // 32 bpp where front, back and depth buffer fit (without 3D: front and back), else 16
    static constexpr uint32_t kDepths[] = {32, 16};
    const uint32_t buffers = d->chip->lists ? 3 : 2;
    for (const uint32_t depth : kDepths)
        if (uint64_t{w} * h * depth_bpp(depth) / 8 * buffers <= d->list_off &&
            (i128_hw_set_mode(&d->base, w, h, depth) || i128_hw_set_mode(&d->base, 1024, 768, depth) || i128_hw_set_mode(&d->base, 640, 480, depth)))
            return true;
    return i128_hw_set_mode(&d->base, 640, 480, 16);
}

} // namespace fb::i128
