// intel-i810: CRTC, VCLK2, FIFO watermarks, DAC, hardware cursor and DDC (xf86-video-intel legacy i810, Linux i810fb)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-i810/i810_internal.h"

namespace fb::i810 {

namespace {

constexpr vx::Pll kPll{24000, 1, 600000, kMaxDotKhz};

struct Wm {
    uint32_t khz, value;
};
// i810_wmark.c: the 100 and 133 MHz system memory tables hold the same values
constexpr Wm kWm8[] = {{0, 0x22003000},      {25200, 0x22003000},  {28000, 0x22003000},  {31500, 0x22003000},  {36000, 0x22007000},
                       {40000, 0x22007000},  {45000, 0x22007000},  {49500, 0x22008000},  {50000, 0x22008000},  {56300, 0x22008000},
                       {65000, 0x22008000},  {75000, 0x22008000},  {78800, 0x22008000},  {80000, 0x22008000},  {94000, 0x22008000},
                       {96000, 0x22107000},  {99000, 0x22107000},  {108000, 0x22107000}, {121000, 0x22107000}, {128900, 0x22107000},
                       {132000, 0x22109000}, {135000, 0x22109000}, {157500, 0x2210b000}, {162000, 0x2210b000}, {175500, 0x2210b000},
                       {189000, 0x2220e000}, {202500, 0x2220e000}};
constexpr Wm kWm16[] = {{0, 0x22004000},      {25200, 0x22006000},  {28000, 0x22006000},  {31500, 0x22007000},  {36000, 0x22007000},
                        {40000, 0x22007000},  {45000, 0x22007000},  {49500, 0x22009000},  {50000, 0x22009000},  {56300, 0x22108000},
                        {65000, 0x2210e000},  {75000, 0x2210e000},  {78800, 0x2210e000},  {80000, 0x22210000},  {94500, 0x22210000},
                        {96000, 0x22210000},  {99000, 0x22210000},  {108000, 0x22210000}, {121000, 0x22210000}, {128900, 0x22210000},
                        {132000, 0x22314000}, {135000, 0x22314000}, {157500, 0x22415000}, {162000, 0x22416000}, {175500, 0x22416000},
                        {189000, 0x22416000}, {195000, 0x22416000}, {202500, 0x22416000}};
constexpr Wm kWm24[] = {{0, 0x22006000},      {25200, 0x22009000},  {28000, 0x22009000},  {31500, 0x2200a000},  {36000, 0x2210c000},
                        {40000, 0x2210c000},  {45000, 0x2210c000},  {49500, 0x22111000},  {50000, 0x22111000},  {56300, 0x22111000},
                        {65000, 0x22214000},  {75000, 0x22214000},  {78800, 0x22215000},  {80000, 0x22216000},  {94500, 0x22218000},
                        {96000, 0x22418000},  {99000, 0x22418000},  {108000, 0x22418000}, {121000, 0x22418000}, {128900, 0x22419000},
                        {132000, 0x22519000}, {135000, 0x4441d000}, {157500, 0x44419000}, {162000, 0x44419000}, {175500, 0x44419000},
                        {189000, 0x44419000}, {195000, 0x44419000}, {202500, 0x44419000}};

uint8_t vga_in(void* ctx, uintptr_t a) { return r8(static_cast<I810Dev*>(ctx)->mmio, a); }
void vga_out(void* ctx, uintptr_t a, uint8_t v) { w8(static_cast<I810Dev*>(ctx)->mmio, a, v); }

// GPIOA as bit-bang lines (i810fb i810-i2c.c): a released line is an input, a driven one outputs 0
void ddc_set(void* ctx, bool sda, bool scl) {
    const uintptr_t mmio = static_cast<I810Dev*>(ctx)->mmio;
    w32(mmio, kRegGpioA, scl ? kSclDirMask | kSclValMask : kSclDir | kSclDirMask | kSclValMask);
    w32(mmio, kRegGpioA, sda ? kSdaDirMask | kSdaValMask : kSdaDir | kSdaDirMask | kSdaValMask);
}
bool ddc_line(void* ctx, uint32_t dir_mask, uint32_t in) {
    const uintptr_t mmio = static_cast<I810Dev*>(ctx)->mmio;
    w32(mmio, kRegGpioA, dir_mask);
    w32(mmio, kRegGpioA, 0);
    return r32(mmio, kRegGpioA) & in;
}
bool ddc_sda(void* ctx) { return ddc_line(ctx, kSdaDirMask, kSdaIn); }
bool ddc_scl(void* ctx) { return ddc_line(ctx, kSclDirMask, kSclIn); }
const i2c::BitBangOps kDdcOps = {ddc_set, ddc_sda, ddc_scl};


void delay_ms(I810Dev* d, uint32_t ms) {
    if (d->ring) usr::sleep_ms(*d->ring, ms);
}

// The DAC as TrueColor ramps at 8 bpp, else gamma identity at the entries the depth indexes
void load_dac(I810Dev* d, uint32_t depth) {
    uint8_t rgb[256 * 3];
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t c = dac_ramp(depth, i);
        rgb[i * 3] = static_cast<uint8_t>(c >> 16), rgb[i * 3 + 1] = static_cast<uint8_t>(c >> 8), rgb[i * 3 + 2] = static_cast<uint8_t>(c);
    }
    d->vga.wr(vga::kPelMask, 0xff);
    d->vga.dac(0, rgb, 256);
}

void write_start(I810Dev* d, uint32_t off) {
    vx::write_start(d->vga, off);
    d->disp.scanout = off;
}

// A flip on the ring as DRI1 pages flip (i810_dma_dispatch_flip): synchronous to the retrace, the ring waits for it
bool ring_flip(I810Dev* d, uint32_t off, bool wait) {
    if (!d->ring_on || d->base.hw_lost || !ring_begin(d, 6)) return false;
    ring_put(d, kMiFlush), ring_put(d, kMiNoop);
    ring_put(d, kCmdFrontBuffer | (d->disp.pitch >> 3) << 8), ring_put(d, off);
    ring_put(d, wait ? kMiWaitEvent | kWaitPlaneAFlip : kMiNoop), ring_put(d, kMiNoop);
    hw_flush(&d->base);
    d->disp.scanout = off;
    return true;
}

uint8_t color_mode(uint32_t depth) { return depth == 8 ? 2 : depth == 15 ? 4 : depth == 16 ? 5 : 6; }
uint8_t colexp(uint32_t bpp) { return bpp == 8 ? 0x00 : bpp == 16 ? 0x10 : 0x20; }

} // namespace

vga::Io vga_of(I810Dev* d) { return vga::Io{d, kRegVga, vga_in, vga_out}; }

uint32_t vclk_khz(uint32_t m, uint32_t n, uint32_t p) { return vx::vclk_khz(kPll, m, n, p); }

bool calc_vclk(uint32_t khz, uint32_t& m, uint32_t& n, uint32_t& p) { return vx::calc_vclk(kPll, khz, m, n, p); }

uint32_t watermark(uint32_t bpp, uint32_t khz) {
    const Wm* t = bpp == 8 ? kWm8 : bpp == 16 ? kWm16 : kWm24;
    const size_t n = bpp == 8 ? sizeof(kWm8) / sizeof(Wm) : bpp == 16 ? sizeof(kWm16) / sizeof(Wm) : sizeof(kWm24) / sizeof(Wm);
    size_t i = 0;
    while (i < n && t[i].khz < khz) ++i;
    return t[i == n ? n - 1u : i].value;
}

// 16 bpp: a power of two from 512 bytes, which the 3D engine draws to (i810_pitches of the X driver), else 8 bytes
uint32_t screen_pitch(uint32_t width, uint32_t bpp) {
    const uint32_t bytes = width * (bpp / 8u);
    if (bpp == 16 && bytes <= 4096u) {
        uint32_t p = 512;
        while (p < bytes) p <<= 1;
        return p;
    }
    return (bytes + 7u) & ~7u;
}

bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    I810Dev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth)) || !width || !height || self->hw_lost) return false;
    const uint32_t bpp = depth_bpp(depth), pitch = screen_pitch(width, bpp);
    if (pitch > kMaxBltPitch || uint64_t{pitch} * height > self->vram_bytes) return false;
    modes::ModeTiming t;
    const modes::EdidInfo* e = d->edid_info.valid ? &d->edid_info : nullptr;
    if (!modes::mode_pick(e, width, height, kMaxDotKhz, t) || (t.flags & modes::kModeInterlace)) return false;
    vga::Crtc c;
    Display disp;
    if (!vx::crtc_for(t, pitch, c) || !calc_vclk(t.clock, disp.m, disp.n, disp.p)) return false;
    disp.mode = t, disp.pitch = pitch, disp.watermark = watermark(bpp, t.clock);

    hw_wait_idle(self);
    const uintptr_t mmio = d->mmio;
    const vga::Io& v = d->vga;
    v.screen_off(true);
    delay_ms(d, 50);
    // DoRestore: refresh off, VCLK2, 8 bit DAC, VGA, extensions, refresh on, pixel pipe, watermark
    w8(mmio, kRegDramCh, static_cast<uint8_t>((r8(mmio, kRegDramCh) & ~kRefreshMask) | kRefreshOff));
    delay_ms(d, 1);
    w16(mmio, kRegVclk2M, static_cast<uint16_t>((disp.m - 2u) & 0x3ffu));
    w16(mmio, kRegVclk2N, static_cast<uint16_t>((disp.n - 2u) & 0x3ffu));
    w8(mmio, kRegVclk2Div, static_cast<uint8_t>(disp.p << 4));
    w8(mmio, kRegPixConf0, static_cast<uint8_t>((r8(mmio, kRegPixConf0) & 0x7fu) | kDac8Bit));
    vx::write_crtc(v, c);
    v.gr(kGrAddrMap, static_cast<uint8_t>((v.gr(kGrAddrMap) & 0xe0u) | kMapLinear | kMapGtt));
    w32(mmio, kRegOvrAct, (uint32_t{t.hdisplay} - 32u) << 16 | (uint32_t{t.htotal} - 32u));
    w8(mmio, kRegDramCh, static_cast<uint8_t>((r8(mmio, kRegDramCh) & ~kRefreshMask) | kRefresh60Hz));
    w8(mmio, kRegBltCntl, static_cast<uint8_t>((r8(mmio, kRegBltCntl) & ~kColexpMask) | colexp(bpp)));
    w8(mmio, kRegDisplayCntl, static_cast<uint8_t>((r8(mmio, kRegDisplayCntl) & ~(kVgaWrap | kHiresMode)) | kHiresMode));
    w8(mmio, kRegPixConf0, static_cast<uint8_t>((r8(mmio, kRegPixConf0) & 0x64u) | kDac8Bit | (r8(mmio, kRegPixConf0) & kHwCursorEnable)));
    w8(mmio, kRegPixConf2, static_cast<uint8_t>((r8(mmio, kRegPixConf2) & 0xf3u) | (depth == 8 ? 0u : kGammaEnable)));
    w8(mmio, kRegPixConf1, static_cast<uint8_t>((r8(mmio, kRegPixConf1) & ~kColorMode & 0xefu) | color_mode(depth) | kNoCrtBlankDelay));
    w16(mmio, kRegEir, 0);
    w32(mmio, kRegFwBlc, (r32(mmio, kRegFwBlc) & ~kFwBlcMask) | disp.watermark);
    v.lock_crtc();
    v.cr(kCrIoCtl, static_cast<uint8_t>((v.cr(kCrIoCtl) & ~(kIoExtAttr | kIoExtCrtc)) | kIoExtCrtc));

    disp.valid = true;
    d->disp = disp;
    (void)self->set_depth(depth);
    self->width = width, self->height = height, self->pitch = pitch;
    self->fb_bytes = size_t{pitch} * height;
    load_dac(d, depth);
    write_start(d, 0);
    init_2d(d);
    d->ctx_valid = false;
    if (d->cursor_ready) (void)hw_cursor_move(self, 0, 0, false);
    (void)fill(d, 0, pitch, bpp / 8u, 0, 0, width, height, 0);
    (void)ring_flip(d, 0, false); // the base of earlier flips
    hw_wait_idle(self);
    v.screen_off(false);
    if (d->ring)
        usr::KlogLine(*d->ring).s("[i810] mode ").u(width).s("x").u(height).s(" depth ").u(depth).s(", ").u(vclk_khz(disp.m, disp.n, disp.p))
            .s(" kHz, pitch ").u(pitch);
    return true;
}

// Flips on the ring after the work before them; without the ring the CRTC start address at the next frame
bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    I810Dev* d = dev_of(self);
    // 24 bpp starts on 16 pixels, else the watermarks fail (I810AdjustFrame)
    if ((vram_off & 15u) || (self->bpp == 24 && vram_off % 48u) || !mapped(d, vram_off, self->fb_bytes)) return false;
    if (ring_flip(d, vram_off, vsync)) return true;
    if (vsync) d->vga.wait_vretrace();
    write_start(d, vram_off);
    return true;
}

bool hw_cursor_set(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    I810Dev* d = dev_of(self);
    vx::cursor_image(argb, reinterpret_cast<volatile uint8_t*>(d->cursor_cpu));
    i810_mb();
    const uintptr_t mmio = d->mmio;
    const uint8_t pc0 = r8(mmio, kRegPixConf0);
    w8(mmio, kRegPixConf0, pc0 | kExtPalette);
    vx::cursor_colors(d->vga);
    w8(mmio, kRegPixConf0, static_cast<uint8_t>(pc0 & ~kExtPalette));
    w32(mmio, kRegCurBase, static_cast<uint32_t>(d->cursor_pa));
    w8(mmio, kRegCurCntl, static_cast<uint8_t>(kCurOriginDisplay | kCurMode64x3));
    d->cursor_hot_x = hot_x, d->cursor_hot_y = hot_y, d->cursor_ready = true;
    return true;
}

// Sign and magnitude of 11 bits each (I810SetCursorPosition)
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    I810Dev* d = dev_of(self);
    const uintptr_t mmio = d->mmio;
    const uint8_t pc0 = r8(mmio, kRegPixConf0);
    if (!visible || !d->cursor_ready) {
        w8(mmio, kRegPixConf0, static_cast<uint8_t>(pc0 & ~kHwCursorEnable));
        return true;
    }
    x -= static_cast<int32_t>(d->cursor_hot_x), y -= static_cast<int32_t>(d->cursor_hot_y);
    auto pos = [](int32_t v) { return v < 0 ? (static_cast<uint32_t>(-v) & 0x7ffu) | kCurPosSign : static_cast<uint32_t>(v) & 0x7ffu; };
    w32(mmio, kRegCurPos, pos(y) << 16 | pos(x));
    w32(mmio, kRegCurBase, static_cast<uint32_t>(d->cursor_pa));
    w8(mmio, kRegPixConf0, pc0 | kHwCursorEnable);
    return true;
}

// EDID over GPIOA, the CRT DDC lines
bool read_edid(I810Dev* d) {
    i2c::BitBang bb;
    edid_ddc_init(bb, &kDdcOps, d, "i810 DDC");
    if (!edid_read_all(bb.ad, d->edid) || d->edid.size() < 128u) {
        d->edid.clear();
        if (d->ring) usr::KlogLine(*d->ring).s("[i810] no EDID on GPIOA");
        return false;
    }
    d->edid_info.valid = modes::edid_parse(d->edid.data(), d->edid.size(), d->edid_info) && d->edid_info.valid;
    if (d->ring) usr::KlogLine(*d->ring).s("[i810] EDID ").u(static_cast<uint32_t>(d->edid.size())).s(" bytes");
    return true;
}

} // namespace fb::i810
