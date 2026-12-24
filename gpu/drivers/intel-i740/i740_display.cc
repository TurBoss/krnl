// intel-i740: CRTC, VCLK2, FIFO watermarks, DAC, hardware cursor and DDC (xf86-video-i740 1.4.0, Linux i740fb)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-i740/i740.h"

namespace fb::i740 {

namespace {

// The 66.6667 MHz reference (datasheet Table 2-9), VCO at most 450 MHz (I740CalcVCLK), the 203 MHz pixel pipeline
constexpr uint32_t kMaxDotKhz = 203000;
constexpr vx::Pll kPll{200000, 3, 450000, kMaxDotKhz};

// The largest modes of datasheet Table 4-6 and SDM Table 2-8 per depth: 1600x1200 at 75 Hz only at 8 bpp, 1280x1024
// at 75 Hz at 16 bpp, 1024x768 at 85 Hz at 24 bpp; their VESA dot clocks bound the refresh
struct Limit {
    uint32_t width, height, khz;
};
constexpr Limit kLimit8{1600, 1200, kMaxDotKhz}, kLimit16{1280, 1024, 135000}, kLimit24{1024, 768, 94500};
const Limit& limit(uint32_t depth) { return depth == 8 ? kLimit8 : depth <= 16 ? kLimit16 : kLimit24; }

// I740CalcFIFO (xf86-video-i740 i740_driver.c:1108-1176): above mhz the value, the last entry below all
struct Wm {
    uint32_t mhz, value;
};
constexpr Wm kWm8[] = {{200, 0x18120000}, {175, 0x16110000}, {135, 0x120e0000}, {0, 0x100d0000}};
constexpr Wm kWm16Sg[] = {{140, 0x2c1d0000}, {120, 0x2c180000}, {100, 0x24160000}, {90, 0x18120000},
                          {50, 0x16110000},  {32, 0x13100000},  {0, 0x120e0000}};
constexpr Wm kWm16Sd[] = {{160, 0x28200000}, {140, 0x2a1e0000}, {130, 0x2b1a0000}, {120, 0x2c180000}, {100, 0x24180000},
                          {90, 0x18120000},  {50, 0x16110000},  {32, 0x13100000},  {0, 0x120e0000}};
constexpr Wm kWm24Sg[] = {{130, 0x31200000}, {120, 0x2e200000}, {100, 0x2c1d0000}, {80, 0x25180000},
                          {64, 0x24160000},  {49, 0x18120000},  {32, 0x16110000},  {0, 0x13100000}};
constexpr Wm kWm24Sd[] = {{120, 0x311f0000}, {100, 0x2c1d0000}, {80, 0x25180000}, {64, 0x24160000},
                          {49, 0x18120000},  {32, 0x16110000},  {0, 0x13100000}};

template <size_t N> uint32_t wm_of(const Wm (&t)[N], uint32_t khz) {
    for (const Wm& w : t)
        if (khz > w.mhz * 1000u) return w.value;
    return t[N - 1].value;
}

// i740fb DDC: XR62 drives a line, XR63 holds the level to drive or reads the line back once released; bits 3 and 2
// as the datasheet's DDC pins GPIO3 (clock) and GPIO2 (data), Table 2-6; GPIO1/0 are the TV/decoder I2C bus
void ddc_set(void* ctx, bool sda, bool scl) {
    const I740Dev* d = static_cast<I740Dev*>(ctx);
    xr_rmw(d, kXrDdcDrive, static_cast<uint8_t>(~(kDdcScl | kDdcSda)), kDdcScl | kDdcSda);
    xr_rmw(d, kXrDdcState, static_cast<uint8_t>(~(kDdcScl | kDdcSda)), static_cast<uint8_t>((scl ? kDdcScl : 0u) | (sda ? kDdcSda : 0u)));
}
bool ddc_line(void* ctx, uint8_t bit) {
    const I740Dev* d = static_cast<I740Dev*>(ctx);
    xr_rmw(d, kXrDdcDrive, static_cast<uint8_t>(~bit), 0);
    return xr(d, kXrDdcState) & bit;
}
bool ddc_sda(void* ctx) { return ddc_line(ctx, kDdcSda); }
bool ddc_scl(void* ctx) { return ddc_line(ctx, kDdcScl); }
const i2c::BitBangOps kDdcOps = {ddc_set, ddc_sda, ddc_scl};

void delay_ms(I740Dev* d, uint32_t ms) {
    if (d->ring) usr::sleep_ms(*d->ring, ms);
}

void load_dac(I740Dev* d, uint32_t depth) {
    uint8_t rgb[256 * 3];
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t c = dac_ramp(depth, i);
        rgb[i * 3] = static_cast<uint8_t>(c >> 16), rgb[i * 3 + 1] = static_cast<uint8_t>(c >> 8), rgb[i * 3 + 2] = static_cast<uint8_t>(c);
    }
    d->vga.wr(vga::kPelMask, 0xff);
    d->vga.dac(0, rgb, 256);
}

uint8_t color_mode(uint32_t depth) { return depth == 8 ? 2 : depth == 15 ? 4 : depth == 16 ? 5 : 6; }
uint8_t colexp(uint32_t bpp) { return bpp == 8 ? 0x00 : bpp == 16 ? 0x10 : 0x20; }

// Memory the screen may take: below the cursor
uint64_t screen_room(const I740Dev* d) { return d->base.vram_low_end ? d->base.vram_low_end : d->base.vram_bytes; }

} // namespace

uint32_t max_khz(uint32_t depth) { return limit(depth).khz; }

uint32_t vclk_khz(uint32_t m, uint32_t n, uint32_t p) { return vx::vclk_khz(kPll, m, n, p); }
bool calc_vclk(uint32_t khz, uint32_t& m, uint32_t& n, uint32_t& p) { return vx::calc_vclk(kPll, khz, m, n, p); }

uint32_t watermark(uint32_t bpp, bool sgram, uint32_t khz) {
    if (bpp == 8) return wm_of(kWm8, khz);
    if (bpp == 16) return sgram ? wm_of(kWm16Sg, khz) : wm_of(kWm16Sd, khz);
    return sgram ? wm_of(kWm24Sg, khz) : wm_of(kWm24Sd, khz);
}

// Rows of whole 8 pixel groups, as the X driver's display width: 8 byte CRTC units and whole pixels at 24 bpp
uint32_t screen_pitch(uint32_t width, uint32_t bpp) { return ((width + 7u) & ~7u) * (bpp / 8u); }

bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    I740Dev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth)) || !width || !height || self->hw_lost) return false;
    const uint32_t bpp = depth_bpp(depth), pitch = screen_pitch(width, bpp);
    const Limit& lim = limit(depth);
    if (width > lim.width || height > lim.height || pitch > kMaxBlt || uint64_t{pitch} * height > screen_room(d)) return false;
    modes::ModeTiming t;
    const modes::EdidInfo* e = d->edid_info.valid ? &d->edid_info : nullptr;
    // no interlaced monitors (specification update 290622-002, specification change 4)
    if (!modes::mode_pick(e, width, height, max_khz(depth), t) || (t.flags & modes::kModeInterlace)) return false;
    vga::Crtc c;
    Display disp;
    if (!vx::crtc_for(t, pitch, c) || !calc_vclk(t.clock, disp.m, disp.n, disp.p)) return false;
    disp.mode = t, disp.pitch = pitch, disp.khz = vclk_khz(disp.m, disp.n, disp.p), disp.watermark = watermark(bpp, d->sgram, t.clock);

    hw_wait_idle(self);
    const vga::Io& v = d->vga;
    v.screen_off(true);
    mr(d, kMrColKey1, static_cast<uint8_t>(mr(d, kMrColKey1) | kBlankOverlay));
    delay_ms(d, 50);
    // DoRestore: refresh off, VCLK2, 8 bit DAC, VGA, extensions, pixel pipe, watermark, refresh on; the memory clock
    // stays as the BIOS found it working (datasheet 4.8.3), the X drivers' forced 100 MHz would overclock slower boards
    xr_rmw(d, kXrDramExtCntl, static_cast<uint8_t>(~kRefreshMask), kRefreshOff);
    delay_ms(d, 1);
    const uint32_t m = disp.m - 2u, n = disp.n - 2u;
    xr(d, kXrVclkM, static_cast<uint8_t>(m)), xr(d, kXrVclkN, static_cast<uint8_t>(n));
    xr(d, kXrVclkMsbs, static_cast<uint8_t>((n >> 4 & kVcoNMsbs) | (m >> 8 & kVcoMMsbs)));
    xr(d, kXrVclkDiv, static_cast<uint8_t>(disp.p << 4 | kRefDiv1));
    xr_rmw(d, kXrPixPipe0, 0x7f, vx::kDac8Bit);
    vx::write_crtc(v, c);
    xr_rmw(d, kXrAddrMap, 0xe0, kMapLinear | kMapPage);
    xr_rmw(d, kXrBltCntl, static_cast<uint8_t>(~kColexpMask), colexp(bpp));
    xr_rmw(d, kXrDisplayCntl, static_cast<uint8_t>(~(kVgaWrap | kHiresMode)), kHiresMode);
    xr_rmw(d, kXrPixPipe0, 0x64, vx::kDac8Bit);
    xr_rmw(d, kXrPixPipe2, 0xf3, kGammaDisplay);
    xr_rmw(d, kXrPixPipe1, static_cast<uint8_t>(~kColorMode), color_mode(depth));
    w32(d->mmio, kRegFwBlc, (r32(d->mmio, kRegFwBlc) & ~kFwLmiMask) | disp.watermark);
    xr_rmw(d, kXrDramExtCntl, static_cast<uint8_t>(~kRefreshMask), kRefresh60Hz);
    mr(d, kMrColKey1, static_cast<uint8_t>(mr(d, kMrColKey1) & ~kBlankOverlay));
    xr_rmw(d, kXrIoCtl, static_cast<uint8_t>(~(kIoExtAttr | kIoExtCrtc)), kIoExtCrtc);

    disp.valid = true;
    d->disp = disp;
    d->ecpp = bpp / 8u;
    (void)self->set_depth(depth);
    self->width = width, self->height = height, self->pitch = pitch;
    self->fb_bytes = size_t{pitch} * height;
    load_dac(d, depth);
    vx::write_start(v, 0);
    d->disp.scanout = 0;
    if (d->cursor_ready) (void)hw_cursor_move(self, 0, 0, false);
    (void)fill(d, 0, pitch, bpp / 8u, 0, 0, width, height, 0);
    hw_wait_idle(self);
    v.screen_off(false);
    if (d->ring)
        usr::KlogLine(*d->ring).s("[i740] mode ").u(width).s("x").u(height).s(" depth ").u(depth).s(", ").u(disp.khz).s(" kHz, pitch ").u(pitch);
    return true;
}

// The CRTC start at the next frame; it takes dwords, 24 bpp ignores the lowest bit (I740AdjustFrame)
bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    I740Dev* d = dev_of(self);
    if ((vram_off & 7u) || uint64_t{vram_off} + self->fb_bytes > screen_room(d) || !d->disp.valid) return false;
    if (vsync) d->vga.wait_vretrace();
    vx::write_start(d->vga, vram_off);
    d->disp.scanout = vram_off;
    return true;
}

bool hw_cursor_set(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    I740Dev* d = dev_of(self);
    vx::cursor_image(argb, reinterpret_cast<volatile uint8_t*>(self->pixels) + d->cursor_off);
    i740_mb();
    const uint8_t pc0 = xr(d, kXrPixPipe0);
    xr(d, kXrPixPipe0, pc0 | vx::kExtPalette);
    vx::cursor_colors(d->vga);
    xr(d, kXrPixPipe0, static_cast<uint8_t>(pc0 & ~vx::kExtPalette));
    xr(d, kXrCurBaseLo, static_cast<uint8_t>((d->cursor_off & 0xf000u) >> 8));
    xr(d, kXrCurBaseHi, static_cast<uint8_t>((d->cursor_off & 0x3f0000u) >> 16));
    xr(d, kXrCurCntl, kCurOriginDisplay | kCurMode64x3);
    d->cursor_hot_x = hot_x, d->cursor_hot_y = hot_y, d->cursor_ready = true;
    return true;
}

// Sign and magnitude of 11 bits each (I740SetCursorPosition)
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    I740Dev* d = dev_of(self);
    if (!visible || !d->cursor_ready) {
        xr_rmw(d, kXrPixPipe0, static_cast<uint8_t>(~vx::kHwCursorEnable), 0);
        return true;
    }
    x -= static_cast<int32_t>(d->cursor_hot_x), y -= static_cast<int32_t>(d->cursor_hot_y);
    auto put = [&](uint8_t lo, int32_t v) {
        const uint32_t a = v < 0 ? static_cast<uint32_t>(-v) : static_cast<uint32_t>(v);
        xr(d, lo, static_cast<uint8_t>(a));
        xr(d, static_cast<uint8_t>(lo + 1u), static_cast<uint8_t>((a >> 8 & 7u) | (v < 0 ? kCurNeg : 0u)));
    };
    put(kXrCurXLo, x), put(kXrCurYLo, y);
    xr_rmw(d, kXrPixPipe0, 0xff, vx::kHwCursorEnable);
    return true;
}

bool read_edid(I740Dev* d) {
    i2c::BitBang bb;
    edid_ddc_init(bb, &kDdcOps, d, "i740 DDC");
    if (!edid_read_all(bb.ad, d->edid) || d->edid.size() < 128u) {
        d->edid.clear();
        if (d->ring) usr::KlogLine(*d->ring).s("[i740] no EDID on DDC");
        return false;
    }
    d->edid_info.valid = modes::edid_parse(d->edid.data(), d->edid.size(), d->edid_info) && d->edid_info.valid;
    if (d->ring) usr::KlogLine(*d->ring).s("[i740] EDID ").u(static_cast<uint32_t>(d->edid.size())).s(" bytes");
    return true;
}

} // namespace fb::i740
