// Trident 3DImage 9750 / 9850: DDC, mode setting as the X driver's TridentInit and TridentRestore, depths, scanout flips
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/trident-3dimage/trident.h"

#include "common/klog.h"
#include "drivers/common/edid.h"
#include "drivers/common/vga_crtc.h"

namespace fb::trident {

namespace {

constexpr uint32_t kRefKhz = 14318; // NTSC crystal; the X driver reads CR C0 bit 7 for 17.73 MHz only on TV chips
constexpr uint32_t kMinClock = 12000;
constexpr uint64_t kFlipTimeoutUs = 100000;

// CR37 lines: SCL driven high or released by its output bit, SDA pulled low by its output bit (tridentfb)
void ddc_set(void* ctx, bool sda, bool scl) {
    const vga::Io& io = static_cast<TrDev*>(ctx)->io;
    io.cr(kCrI2c, static_cast<uint8_t>((scl ? kDdcSclOut : 0) | (sda ? 0 : kDdcSdaOut)));
}
bool ddc_sda(void* ctx) { return static_cast<TrDev*>(ctx)->io.cr(kCrI2c) & kDdcSdaIn; }
bool ddc_scl(void* ctx) { return static_cast<TrDev*>(ctx)->io.cr(kCrI2c) & kDdcSclIn; }
constexpr i2c::BitBangOps kDdcOps = {ddc_set, ddc_sda, ddc_scl};

void read_edid(TrDev* d) {
    i2c::BitBang ddc;
    edid_ddc_init(ddc, &kDdcOps, d, "trident DDC");
    if (!edid_read_all(ddc.ad, d->edid) || !modes::edid_parse(d->edid.data(), d->edid.size(), d->edid_info) || !d->edid_info.valid) return;
    d->base.edid_data = d->edid.data(), d->base.edid_len = d->edid.size();
}

// The RGB332 TrueColor ramps at 8 bits per pixel, else identity; 6 bit DAC
void load_palette(const vga::Io& io, uint32_t depth) {
    io.wr(vga::kPelMask, 0xff);
    io.wr(vga::kDacWIdx, 0);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t c = depth == 8 ? rgb332_palette(i) : i * 0x010101u;
        io.wr(vga::kDacData, static_cast<uint8_t>(c >> 18 & 0x3f));
        io.wr(vga::kDacData, static_cast<uint8_t>(c >> 10 & 0x3f));
        io.wr(vga::kDacData, static_cast<uint8_t>(c >> 2 & 0x3f));
    }
}

// The DAC's hidden pixel format register: four reads of the mask register open it
void hidden_dac(const vga::Io& io, uint8_t v) {
    (void)io.rd(vga::kDacWIdx);
    for (int i = 0; i < 4; ++i) (void)io.rd(vga::kPelMask);
    io.wr(vga::kPelMask, v);
    (void)io.rd(vga::kDacWIdx);
}

struct DepthRegs {
    uint8_t pixel_bus, dac;
};
DepthRegs depth_regs(uint32_t depth) {
    switch (depth) {
    case 15: return {0x05, 0x10};
    case 16: return {0x05, 0x30};
    case 24: return {0x29, 0xd0};
    case 32: return {0x09, 0xd0};
    default: return {0x00, 0x00};
    }
}

// CRTC start in dwords: CR0C, CR0D, CR1E bit 5, CR27 bits 2..0 (AdjustFrame)
void crtc_start(const vga::Io& io, uint32_t off) {
    const uint32_t base = off >> 2;
    io.cr(0x0c, static_cast<uint8_t>(base >> 8)), io.cr(0x0d, static_cast<uint8_t>(base));
    io.cr(kCrCrtcStartHi, static_cast<uint8_t>((io.cr(kCrCrtcStartHi) & 0xdf) | (base >> 11 & 0x20)));
    io.cr(kCrHiOrd, static_cast<uint8_t>((io.cr(kCrHiOrd) & 0xf8) | (base >> 17 & 0x07)));
}

bool program(TrDev* d, const modes::ModeTiming& m, uint32_t depth, uint32_t pitch) {
    vga::Crtc c;
    const uint32_t offset = pitch / 8;
    uint32_t n, pm, k, got;
    if (!vga::crtc_from_mode(m, offset, c) || offset > 0x3ff) return false;
    if (!pll_values(depth == 32 ? m.clock * 2 : m.clock, n, pm, k, got)) return false; // 32 bpp: the clock divided by 2
    const vga::Io& io = d->io;
    const DepthRegs dr = depth_regs(depth);

    const uint8_t protect = io.sr(kSrProtection);
    io.sr(kSrProtection, 0x92);
    (void)io.sr(kSrOldNew); // new register mode
    io.sr(kSrNewMode1, 0xc0 ^ 0x02);
    io.screen_off(true);
    io.seq_reset(true);
    io.sr(0x01, 0x21), io.sr(0x02, 0x0f), io.sr(0x03, 0x00), io.sr(0x04, 0x0e);
    io.unlock_crtc();
    for (uint8_t i = 0; i < 25; ++i)
        if (i != 0x11) io.cr(i, c.r[i]);
    io.cr(0x11, c.r[0x11] & 0x7f);
    static constexpr uint8_t kGr[9] = {0, 0, 0, 0, 0, 0x40, 0x05, 0x0f, 0xff};
    for (uint8_t i = 0; i < 9; ++i) io.gr(i, kGr[i]);
    for (uint8_t i = 0; i < 16; ++i) io.attr(i, i);
    io.attr(0x10, 0x41), io.attr(0x11, 0x00), io.attr(0x12, 0x0f), io.attr(0x13, 0), io.attr(0x14, 0);
    io.attr_enable();

    // TridentRestore order
    hidden_dac(io, dr.dac);
    io.cr(kCrCrtcStartHi, 0x80);
    io.cr(kCrLinear, 0x20);
    io.sr(kSrNewMode2, 0x20);
    io.cr(kCrHiOrd, static_cast<uint8_t>((c.vblank_end & 0x400) >> 4 | (c.vtotal & 0x400) >> 3 | (c.vsync_start & 0x400) >> 5 |
                                         (c.vdisplay & 0x400) >> 6 | 0x08));
    io.cr(kCrHorizOverflow, static_cast<uint8_t>((m.htotal & 0x800u) >> 11 | (m.hdisplay & 0x800u) >> 7)); // in pixels, as the X driver
    io.cr(kCrAddCol, static_cast<uint8_t>((io.cr(kCrAddCol) & 0xcf) | (offset & 0x100) >> 4 | (offset & 0x200) >> 4));
    io.cr(kCrGraphEng, 0x80); // engine at the PCI MMIO window
    io.cr(kCrPerformance, io.cr(kCrPerformance) | 0x10);
    io.cr(kCrInterface, io.cr(kCrInterface) | 0x40);
    io.cr(kCrDramCtl, io.cr(kCrDramCtl) | 0x10);
    io.cr(kCrPixelBus, dr.pixel_bus);
    io.cr(kCrPci, static_cast<uint8_t>((io.cr(kCrPci) & 0xf9) | 0x06)); // PCI burst, the MMIO enable kept
    io.cr(kCrPciRetry, 0x1f);
    io.gr(kGrMiscIntCont, io.gr(kGrMiscIntCont) | 0x04);
    io.gr(kGrMiscExt, static_cast<uint8_t>((io.gr(kGrMiscExt) & 0xf0) | 0x10 | 0x02 | (depth == 32 ? 0x08 : 0)));
    io.cr(0x13, static_cast<uint8_t>(offset));
    const uint8_t thr = io.sr(kSrThreshold);
    io.sr(kSrThreshold, depth_bpp(depth) > 16 ? static_cast<uint8_t>((thr & 0xf0) | 0x02) : thr);
    io.sr(kSrSSetup, io.sr(kSrSSetup) | 0x04);
    io.sr(kSrSKey, 0x00), io.sr(kSrSPKey, 0xc0);
    if (!io.cr(kCrPreEndCtl)) io.cr(kCrPreEndCtl, 0x01);
    if (!io.cr(kCrPreEndFetch)) io.cr(kCrPreEndFetch, 0xff);
    io.sr(kSrGamma, io.sr(kSrGamma) & 0x7f); // gamma correction off
    io.cr(kCrEnhance0, 0x40);
    io.sr(kSrClockLow, static_cast<uint8_t>(n));
    io.sr(kSrClockHigh, static_cast<uint8_t>((pm & 0x3f) | k << 6));
    io.misc(static_cast<uint8_t>((c.misc & 0xf3) | 0x08)); // programmable clock
    io.sr(kSrProtection, protect);
    io.sr(kSrNewMode1, 0xc0 ^ 0x02);
    crtc_start(io, 0);
    io.seq_reset(true);
    sleep_ms(d, 10);
    io.seq_reset(false);
    load_palette(io, depth);
    io.wait_vretrace();
    io.screen_off(false);
    d->mode_clock = m.clock;
    return true;
}

bool tr_queue_scanout(FbDev* self, uint32_t off) {
    TrDev* d = dev_of(self);
    if ((off & 3u) || uint64_t{off} + self->fb_bytes > d->vram || d->dead) return false;
    out(d, kDisplayStart, off >> 2 | kDisplayStartGo); // in command order, latched at the retrace
    d->scan_off = off, d->flip_pending = true;
    return true;
}

// Pending until the engine executed the write and status bit 21 cleared at the retrace
bool tr_scanout_pending(FbDev* self) {
    TrDev* d = dev_of(self);
    if (!d->flip_pending) return false;
    if (d->dead) return d->flip_pending = false;
    if ((status(d) & (kStatusBusy | kStatusFlip)) != 0) return true;
    d->flip_pending = false;
    return false;
}

} // namespace

// N, M and K of the pixel PLL as TGUISetClock with the new clock code: f = (n + 8) * ref / ((m + 2) * 2^k), within 750 kHz
bool pll_values(uint32_t khz, uint32_t& n, uint32_t& m, uint32_t& k, uint32_t& out_khz) {
    const uint32_t startk = khz >= 100000 ? 0 : khz >= 50000 ? 1 : 2;
    int32_t diff = 750;
    out_khz = 0;
    for (uint32_t tk = startk; tk <= 2; ++tk)
        for (uint32_t tn = 0; tn <= 255; ++tn)
            for (uint32_t tm = 1; tm <= 63; ++tm) {
                const int32_t f = static_cast<int32_t>((tn + 8) * kRefKhz / ((tm + 2) << tk));
                const int32_t dd = f > static_cast<int32_t>(khz) ? f - static_cast<int32_t>(khz) : static_cast<int32_t>(khz) - f;
                if (dd < diff) diff = dd, n = tn, m = tm, k = tk, out_khz = static_cast<uint32_t>(f);
            }
    return out_khz != 0;
}

// The X driver's limits of the IMAGE975 and IMAGE985
uint32_t max_clock(uint32_t depth) { return depth_bpp(depth) > 16 ? 115000 : 230000; }

bool tr_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth) {
    TrDev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth)) || !w || !h || w > kMaxCoord + 1 || h > kMaxCoord + 1) return false;
    const uint32_t cpp = depth_bpp(depth) / 8;
    const uint32_t pitch = fixed::align_to(w, 8) * cpp; // the engine's pitch in pixels drops its low 3 bits
    modes::ModeTiming m;
    if (!modes::mode_pick(d->edid_info.valid ? &d->edid_info : nullptr, w, h, max_clock(depth), m) || (m.flags & modes::kModeInterlace) ||
        m.clock < kMinClock)
        return false;
    if (uint64_t{pitch} * h > self->vram_bytes) return false;
    wait_idle(d);
    if (!program(d, m, depth, pitch)) return false;
    d->scan_off = 0, d->flip_pending = false;
    self->width = w, self->height = h, self->pitch = pitch;
    self->set_depth(depth);
    self->fb_bytes = size_t{pitch} * h;
    if (d->ring) usr::KlogLine(*d->ring).s("[trident] mode ").u(w).s("x").u(h).s(" ").u(depth).s(" bpp, ").u(m.clock).s(" kHz");
    return true;
}

bool tr_set_scanout(FbDev* self, uint32_t off, bool vsync) {
    TrDev* d = dev_of(self);
    if (!tr_queue_scanout(self, off)) return false;
    if (!vsync) return true;
    const uint64_t start = now_us(d);
    while (tr_scanout_pending(self)) {
        if (!d->ring || now_us(d) - start > kFlipTimeoutUs) break; // no retrace within 100 ms: the display is off
        sleep_ms(d, 1);
    }
    d->flip_pending = false;
    return true;
}

void init_display(FbDev& b) {
    b.hw_set_mode = tr_set_mode, b.hw_set_scanout = tr_set_scanout;
    b.hw_queue_scanout = tr_queue_scanout, b.hw_scanout_pending = tr_scanout_pending;
    b.scanout_align = 4096;
    b.depths = kDepth8 | kDepth15 | kDepth16 | kDepth24 | kDepth32;
}

// The preferred mode at 32 bpp where front, back and a 16 bit depth buffer leave a quarter of video memory, else 16
bool display_init(TrDev* d) {
    read_edid(d);
    modes::ModeTiming pref;
    uint32_t w = 1024, h = 768;
    if (d->edid_info.valid && modes::mode_preferred(d->edid_info, max_clock(16), pref)) w = pref.hdisplay, h = pref.vdisplay;
    const uint64_t px = uint64_t{fixed::align_to(w, 8)} * h;
    const uint32_t first = px * 10 <= d->base.vram_bytes * 3 / 4 ? 32 : 16;
    const uint32_t depths[2] = {first, 16u};
    for (const uint32_t depth : depths)
        if (tr_set_mode(&d->base, w, h, depth) || tr_set_mode(&d->base, 1024, 768, depth) || tr_set_mode(&d->base, 800, 600, depth) ||
            tr_set_mode(&d->base, 640, 480, depth))
            return true;
    return tr_set_mode(&d->base, 640, 480, 8);
}

} // namespace fb::trident
