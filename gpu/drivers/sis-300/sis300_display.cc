// sis-300: DDC, mode setting (300 through sis-common, 6326 as SISInit does it), screen depths and scanout flips
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sis-300/sis300.h"

#include "common/klog.h"
#include "common/pci_client.h"
#include "common/ring_client.h"

namespace fb::sis300 {

namespace {

constexpr uint32_t kDepths300 = kDepth8 | kDepth15 | kDepth16 | kDepth32;
constexpr uint32_t kDepths6326 = kDepth8 | kDepth15 | kDepth16 | kDepth24;

void read_edid(SisDev* d) {
    i2c::BitBang ddc;
    edid_ddc_init(ddc, &sis::kDdcOps, const_cast<vga::Io*>(&d->io), "sis DDC");
    if (!edid_read_all(ddc.ad, d->edid) || !modes::edid_parse(d->edid.data(), d->edid.size(), d->edid_info) || !d->edid_info.valid) return;
    d->base.edid_data = d->edid.data(), d->base.edid_len = d->edid.size();
}

// 6326: MCLK from the DRAM type and SR0E (sisOldSetup), 300: the MCLK PLL (SiSMclk)
uint32_t mclk_khz(const SisDev* d) {
    const vga::Io& io = d->io;
    if (is6326(d)) {
        static constexpr uint8_t kIndex[4][8] = {
            {10, 12, 14, 16, 17, 18, 19, 7}, {4, 6, 8, 10, 11, 12, 13, 3}, {9, 11, 12, 13, 15, 16, 5, 7}, {10, 12, 14, 16, 17, 18, 19, 7}};
        static constexpr uint8_t kMhz[20] = {0, 0, 0, 45, 53, 55, 56, 60, 61, 65, 66, 70, 75, 80, 83, 85, 90, 100, 115, 134};
        const uint8_t sr0e = io.sr(0x0e);
        return uint32_t{kMhz[kIndex[sr0e & 3][(sr0e >> 5) & 7]]} * 1000;
    }
    const uint8_t num = io.sr(0x28), den = io.sr(0x29);
    uint32_t k = 14318 * ((num & 0x7fu) + 1) / ((den & 0x1fu) + 1);
    if (num & 0x80) k *= 2;
    return k / ((((den & 0x60u) >> 5) + 1) * (den & 0x80 ? 2 : 1));
}

// Memory bus width in bits (sisOldSetup, sis300Setup)
uint32_t bus_bits(SisDev* d) {
    if (is6326(d)) {
        static constexpr uint8_t kBus[8] = {32, 64, 64, 32, 32, 32, 32, 64};
        const uint8_t cfg = d->io.sr(0x0c);
        return kBus[((cfg & 0x10) >> 2) | ((cfg & 0x06) >> 1)];
    }
    if (d->gen == Gen::k630 && d->ring) {
        uint32_t c60 = 0, c64 = 0;
        if (usr::pci_cfg_read32(*d->ring, 0, 0x60, &c60) && usr::pci_cfg_read32(*d->ring, 0, 0x64, &c64) && (c60 >> 24 & 0x80))
            return (c64 & 0x30) == 0x30 ? 128 : 64;
        return 64;
    }
    static constexpr uint8_t kBus[4] = {32, 64, 128, 32};
    return kBus[d->io.sr(0x14) >> 6];
}

uint32_t refresh_hz(const modes::ModeTiming& m) {
    return m.htotal && m.vtotal ? static_cast<uint32_t>(uint64_t{m.clock} * 1000 / (uint64_t{m.htotal} * m.vtotal)) : 60;
}

// CRT FIFO thresholds of the 6326 (SISInit): factor 30 and two more with one cycle SGRAM/EDO timing (SR33 D0)
void thresholds_6326(SisDev* d, const modes::ModeTiming& m, uint32_t depth, uint8_t& sr08, uint8_t& sr09, uint8_t& sr3f) {
    const vga::Io& io = d->io;
    const uint32_t bpp = depth_bpp(depth);
    const double a = double(m.hdisplay) * m.vdisplay * refresh_hz(m) * 1.40 * 30 * ((bpp + 1) / 8);
    const double b = double(d->mclk / 1000) * 999488.0 * (d->bus / 8);
    uint32_t low = static_cast<uint32_t>((a / b + 1.0) / 2) + 2;
    if (io.sr(0x33) & 0x01) low += 2;
    uint32_t high = low + 3;
    low = fm::min(low, 0x0fu), high = fm::min(high, 0x0fu);
    sr08 = static_cast<uint8_t>((low & 0x0f) << 4 | 0x0f);
    sr09 = static_cast<uint8_t>((io.sr(0x09) & 0xf0) | (high & 0x0f));
    sr3f = static_cast<uint8_t>((io.sr(0x3f) & 0xeb) | (high & 0x10) | ((low & 0x10) >> 2));
}

} // namespace

// Pixel clock the memory feeds at a depth (SiSMemBandWidth), within the VCLK range
uint32_t sis_max_clock(const SisDev* d, uint32_t depth) {
    const uint32_t bpp = depth_bpp(depth);
    uint32_t k;
    if (is6326(d)) {
        k = fm::min(static_cast<uint32_t>(double(d->mclk) * (d->bus / 8) * 0.7 / (bpp / 8)), 175500u);
    } else {
        static constexpr double kDed[4] = {1.2, 1.368421, 2.263158, 1.2}, kInt[4] = {1.441177, 1.441177, 2.588235, 1.441177};
        const double magic = (d->gen == Gen::k300 ? kDed : kInt)[(d->bus / 64) & 3];
        k = fm::min(static_cast<uint32_t>(double(d->mclk) * d->bus / bpp / magic), 540000u / 2);
    }
    return fm::min(k, sis::kVclkMax);
}

// Mode set of the 6326 as SISInit and SiSRestore do it: standard VGA registers, the extended registers and last the VCLK
bool sis_mode_6326(SisDev* d, const modes::ModeTiming& m, uint32_t depth, uint32_t pitch) {
    sis::Crt1 c;
    sis::Vclk clk;
    if (!sis::crt1_compute(Gen::k6326, m, depth, pitch, c) || !sis::vclk_compute(m.clock, clk)) return false;
    const vga::Io& io = d->io;
    uint8_t sr08, sr09, sr3f;
    thresholds_6326(d, m, depth, sr08, sr09, sr3f);

    io.screen_off(true);
    io.seq_reset(true);
    io.sr(0x01, 0x21), io.sr(0x02, 0x0f), io.sr(0x03, 0x00), io.sr(0x04, 0x0e);
    io.unlock_crtc();
    for (uint8_t i = 0; i < 25; ++i)
        if (i != 0x11) io.cr(i, c.cr[i]);
    io.cr(0x11, c.cr[0x11] & 0x7f);
    static constexpr uint8_t kGr[9] = {0, 0, 0, 0, 0, 0x40, 0x05, 0x0f, 0xff};
    for (uint8_t i = 0; i < 9; ++i) io.gr(i, kGr[i]);
    for (uint8_t i = 0; i < 16; ++i) io.attr(i, i);
    io.attr(0x10, 0x41), io.attr(0x11, 0xff), io.attr(0x12, 0x0f), io.attr(0x13, 0), io.attr(0x14, 0);
    io.attr_enable();

    // Extended registers in SiSRestore order, SR13/SR2A/SR2B last
    io.sr_rmw(0x06, 0x01, c.sr06);
    io.sr_rmw(0x07, 0xfd, m.clock > 135000 ? 0x02 : 0);
    io.sr(0x08, sr08), io.sr(0x09, sr09);
    io.sr(0x0a, c.sr0a);
    io.sr_rmw(0x0b, 0xff, 0x60 | 0x0c | (depth == 24 ? 0x90 : 0));
    io.sr_rmw(0x0c, 0xff, 0xa0);
    io.sr_rmw(0x12, 0xe0, c.sr12);
    uint8_t lw = 0x30;
    if (depth != 24) lw = pitch == 1024 ? 0x00 : pitch == 2048 ? 0x10 : pitch == 4096 ? 0x20 : 0x30;
    io.sr_rmw(0x27, 0xcf, lw | 0x40 | 0x80);
    io.sr_rmw(0x34, 0x3f, 0x80);
    io.sr_rmw(0x38, 0xf8, m.vdisplay >= 1024 ? 0x04 : 0);
    static constexpr uint8_t kHighSpeedRevs[] = {0xd0, 0xd1, 0xd2, 0x92};
    for (const uint8_t r : kHighSpeedRevs)
        if (d->rev == r) io.sr_rmw(0x3e, 0xfe, depth_bpp(depth) >= 24 || m.hdisplay >= 1280 ? 0x01 : 0);
    io.sr(0x3f, sr3f);
    io.sr_rmw(0x13, 0xbf, clk.sbit ? 0x40 : 0);
    io.sr(0x2a, sis::vclk_num(clk));
    io.sr(0x2b, sis::vclk_den(clk, false));
    io.misc(c.misc);
    io.seq_reset(true);
    if (d->ring) usr::sleep_ms(*d->ring, 10);
    io.seq_reset(false);
    // BIOS mode sets clear these; the 3D engine needs them
    sis_enable_3d_6326(d);
    sis::dac_load(io, Gen::k6326, depth);
    io.wait_vretrace();
    io.screen_off(false);
    return true;
}

bool sis_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth) {
    SisDev* d = sis(self);
    if (!(self->depths & depth_bit(depth)) || !d->own_mode) return false;
    const uint32_t cpp = depth_bpp(depth) / 8;
    // 6326 2D engine: pitches up to 4095 bytes; both: 8 byte offset units
    const uint32_t pitch = align_to(w * cpp, is6326(d) ? 8u : 16u);
    if (is6326(d) && pitch > k62dMaxPitch) return false;
    modes::ModeTiming m;
    if (!modes::mode_pick(d->edid_info.valid ? &d->edid_info : nullptr, w, h, sis_max_clock(d, depth), m) || (m.flags & modes::kModeInterlace))
        return false;
    if (uint64_t{pitch} * h > d->engine_end) return false;
    sis_wait_engine(d);
    const bool ok = is6326(d) ? sis_mode_6326(d, m, depth, pitch) : sis::crt1_set_mode(d->io, d->gen, m, depth, pitch);
    if (!ok) return false;
    sis::crt1_set_start(d->io, d->gen, 0);
    d->scan_off = 0, d->mode_clock = m.clock;
    self->width = w, self->height = h, self->pitch = pitch;
    self->set_depth(depth);
    self->fb_bytes = size_t{pitch} * h;
    sis_invalidate(d);
    if (d->ring) usr::KlogLine(*d->ring).s("[sis] mode ").u(w).s("x").u(h).s(" ").u(depth).s(" bpp, ").u(m.clock).s(" kHz");
    return true;
}

// The CRTC latches the start address at vertical retrace
bool sis_set_scanout(FbDev* self, uint32_t off, bool vsync) {
    SisDev* d = sis(self);
    if ((off & 7u) || uint64_t{off} + self->fb_bytes > d->engine_end) return false;
    sis::crt1_set_start(d->io, d->gen, off);
    d->scan_off = off;
    if (vsync) d->io.wait_vretrace();
    return true;
}

namespace {

// 540/630/730: the FIFO and bandwidth setup lives in the host bridge, the boot mode stays (docs/SIS.md)
bool adopt_boot_mode(SisDev* d) {
    abi::FbBootInfo bi{};
    if (!d->ring || usr::ring_call(*d->ring, usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&bi), sizeof(bi), 6, 111)) != 0 ||
        !bi.present || !bi.width || !bi.height)
        return false;
    // SR06 D4..D2: the colour mode the BIOS set
    const uint32_t mode = d->io.sr(0x06) >> 2 & 7u;
    const uint32_t depth = mode == 1 ? 15 : mode == 2 ? 16 : mode == 4 ? 32 : bi.bpp == 8 ? 8 : 0;
    if (!depth || depth_bpp(depth) != bi.bpp) return false;
    FbDev& b = d->base;
    b.depths = depth_bit(depth);
    b.width = bi.width, b.height = bi.height, b.pitch = bi.pitch;
    b.set_depth(depth);
    b.fb_bytes = size_t{bi.pitch} * bi.height;
    usr::KlogLine(*d->ring).s("[sis] keeping the boot mode ").u(bi.width).s("x").u(bi.height).s(" ").u(depth).s(" bpp");
    return true;
}

} // namespace

bool sis_display_init(SisDev* d) {
    FbDev& b = d->base;
    d->mclk = mclk_khz(d), d->bus = bus_bits(d);
    b.hw_set_scanout = sis_set_scanout;
    read_edid(d);
    if (d->gen == Gen::k630) return adopt_boot_mode(d);
    d->own_mode = true;
    b.depths = is6326(d) ? kDepths6326 : kDepths300;
    b.hw_set_mode = sis_set_mode;
    modes::ModeTiming pref;
    uint32_t w = 1024, h = 768;
    if (d->edid_info.valid && modes::mode_preferred(d->edid_info, sis_max_clock(d, 16), pref)) w = pref.hdisplay, h = pref.vdisplay;
    // 6326: 16 bpp, the engines render 565 and 8888 but it scans out no 32 bpp; 300: 32 bpp where front, back and
    // depth buffer fit
    static constexpr uint32_t kOrder6326[] = {16}, kOrder300[] = {32, 16};
    const uint32_t* order = is6326(d) ? kOrder6326 : kOrder300;
    const uint32_t n = is6326(d) ? 1 : 2;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t depth = order[i];
        if (uint64_t{w} * h * depth_bpp(depth) / 8 * 3 > d->engine_end) continue;
        if (sis_set_mode(&b, w, h, depth) || sis_set_mode(&b, 1024, 768, depth) || sis_set_mode(&b, 800, 600, depth)) return true;
    }
    return sis_set_mode(&b, 640, 480, 16);
}

} // namespace fb::sis300
