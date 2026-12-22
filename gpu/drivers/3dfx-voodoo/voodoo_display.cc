// 3dfx Voodoo Banshee, Voodoo3 and VSA-100 display: DDC, pixel clock, CRTC, video processor and cursor
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Mode setting as xf86-video-tdfx TDFXSetMode/TDFXRestore does it: the standard VGA CRTC with the overflow bits in
// CR1A/CR1B, the PLL in pllCtrl0, the desktop surface in the video processor.

#include "drivers/3dfx-voodoo/voodoo_internal.h"
#include "drivers/common/vga_crtc.h"

namespace fb::voodoo {

namespace {

constexpr uint64_t kRefHz = 14318180;
constexpr uint32_t k2xCutoff = 135000;

void ddc_set(void* ctx, bool sda, bool scl) {
    auto* d = static_cast<VoodooDev*>(ctx);
    uint32_t v = r32(d->mmio, kVidSerialParallelPort) | kDdcEnable;
    v = sda ? v | kDdcSdaOut : v & ~kDdcSdaOut;
    v = scl ? v | kDdcSclOut : v & ~kDdcSclOut;
    w32(d->mmio, kVidSerialParallelPort, v);
}
bool ddc_sda(void* ctx) { return r32(static_cast<VoodooDev*>(ctx)->mmio, kVidSerialParallelPort) & kDdcSdaIn; }
bool ddc_scl(void* ctx) { return r32(static_cast<VoodooDev*>(ctx)->mmio, kVidSerialParallelPort) & kDdcSclIn; }

uint32_t vidproc_fmt(uint32_t cpp) { return (cpp - 1u) << kVidProcFmtShift; } // 8 bpp palette, RGB565, RGB24, RGB32

} // namespace

const i2c::BitBangOps kDdcOps = {ddc_set, ddc_sda, ddc_scl};

void read_edid(VoodooDev* d) {
    i2c::BitBang bb;
    edid_ddc_init(bb, &kDdcOps, d, "3dfx DDC");
    gpu::Vec<uint8_t> raw;
    d->edid = modes::EdidInfo{};
    d->base.edid_data = nullptr, d->base.edid_len = 0;
    if (edid_read_all(bb.ad, raw) && modes::edid_parse(raw.data(), raw.size(), d->edid) && d->edid.valid)
        d->base.edid_data = d->edid.raw.data(), d->base.edid_len = d->edid.raw.size();
}

// pllCtrl0 for f = ref * (n + 2) / (m + 2) / 2^k closest to khz (TDFX CalcPLL): m below 57 against jitter
uint32_t pll_value(uint32_t khz, uint32_t* got) {
    uint32_t best = 0, best_err = ~0u, best_f = 0;
    for (uint32_t k = 0; k < 4; ++k)
        for (uint32_t m = 1; m < 57; ++m) {
            const uint64_t num = uint64_t{khz} * 1000u * (m + 2u) << k; // n + 2 = f * (m + 2) * 2^k / ref
            const uint32_t n2 = static_cast<uint32_t>((num + kRefHz / 2) / kRefHz);
            if (n2 < 3 || n2 > 257) continue;
            const uint32_t f = static_cast<uint32_t>((kRefHz * n2 / (m + 2u) >> k) / 1000u);
            const uint32_t err = f > khz ? f - khz : khz - f;
            if (err < best_err) best_err = err, best_f = f, best = (n2 - 2u) << 8 | m << 2 | k;
        }
    if (got) *got = best_f;
    return best;
}

// The desktop formats of the video processor: 8 bpp through the CLUT, RGB565, packed RGB24 and RGB32 (no 1555)
bool vd_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    VoodooDev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth)) || !d->vga.ok()) return false;
    const uint32_t cpp = depth_bpp(depth) / 8u;
    modes::ModeTiming m;
    if (!modes::mode_pick(d->edid.valid ? &d->edid : nullptr, width, height, d->max_clock, m) || m.hdisplay != width || m.vdisplay != height)
        return false;
    const uint32_t pitch = fixed::align_to(width * cpp, 16);
    if (pitch > 0x7fff || uint64_t{pitch} * height > d->base.vram_bytes) return false;
    vd_wait_idle(self);

    // above the cutoff two pixels per clock: the CRTC counts half the horizontal timing
    const bool twice = m.clock > k2xCutoff;
    modes::ModeTiming t = m;
    if (twice) t.hdisplay /= 2, t.hsync_start /= 2, t.hsync_end /= 2, t.htotal /= 2;
    vga::Crtc c;
    if (!vga::crtc_from_mode(t, pitch >> 3, c)) return false;
    const uint32_t hd = c.hdisplay, hss = c.hsync_start, hse = c.hsync_end, ht = c.htotal, hbs = c.hblank_start, hbe = c.hblank_end;
    const uint32_t vd = c.vdisplay, vt = c.vtotal, vbs = c.vblank_start, vbe = c.vblank_end;
    const auto cr1a = static_cast<uint8_t>((ht & 0x100u) >> 8 | (hd & 0x100u) >> 6 | (hbs & 0x100u) >> 4 | (hbe & 0x40u) >> 1 | (hss & 0x100u) >> 2 |
                                           (hse & 0x20u) << 2);
    const auto cr1b = static_cast<uint8_t>((vt & 0x400u) >> 10 | (vd & 0x400u) >> 8 | (vbs & 0x400u) >> 6 | (vbe & 0x400u) >> 4);

    const vga::Io& io = d->vga;
    io.screen_off(true);
    io.seq_reset(true);
    io.misc(static_cast<uint8_t>(c.misc | 0x0cu)); // clock select 3: the PLL
    static constexpr uint8_t kSeq[5] = {0x00, 0x01, 0x0f, 0x00, 0x0e};
    for (uint8_t i = 1; i < 5; ++i) io.sr(i, kSeq[i]);
    io.seq_reset(false);
    io.unlock_crtc();
    for (uint8_t i = 0; i < 25; ++i) io.cr(i, i == 0x11 ? static_cast<uint8_t>(c.r[i] & 0x7fu) : c.r[i]);
    io.cr(0x11, c.r[0x11]);
    io.cr(0x1a, cr1a), io.cr(0x1b, cr1b);
    static constexpr uint8_t kGr[9] = {0, 0, 0, 0, 0, 0x40, 0x05, 0x0f, 0xff};
    for (uint8_t i = 0; i < 9; ++i) io.gr(i, kGr[i]);
    for (uint8_t i = 0; i < 16; ++i) io.attr(i, i);
    io.attr(0x10, 0x41), io.attr(0x11, 0xff), io.attr(0x12, 0x0f), io.attr(0x13, 0), io.attr(0x14, 0);
    io.attr_enable();

    w32(d->mmio, kPllCtrl0, pll_value(m.clock));
    w32(d->mmio, kDacMode, twice ? kDacMode2x : 0u);
    w32(d->mmio, kVidDesktopOverlayStride, (r32(d->mmio, kVidDesktopOverlayStride) & ~0x7fffu) | pitch);
    w32(d->mmio, kHwCurPatAddr, d->cur_off);
    w32(d->mmio, kVidScreenSize, width | height << 12);
    w32(d->mmio, kVidDesktopStartAddr, 0);
    d->vidproc = (d->vidproc & kVidProcCursor) | kVidProcEnable | kVidProcDesktop | kVidProcCursorX11 | vidproc_fmt(cpp) |
                 (cpp > 1 ? kVidProcClutBypass : 0u) | (twice ? kVidProc2x : 0u);
    w32(d->mmio, kVidProcCfg, d->vidproc);
    // 8 bpp: TrueColor with 3 bits of red and green, 2 of blue; the CLUT is bypassed at the other depths
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t v = cpp == 1 ? rgb332_palette(i) : i * 0x010101u;
        for (int tries = 0; tries < 10; ++tries) { // the DAC drops writes while the CRTC reads it (TDFXWriteLUT)
            w32(d->mmio, kDacAddr, i);
            w32(d->mmio, kDacData, v);
            if (r32(d->mmio, kDacAddr) == i && r32(d->mmio, kDacData) == v) break;
        }
    }
    w32(d->mmio, kVgaInit0, kVgaInit0Ext | kVgaInit0Wake3c3 | kVgaInit0Clut8 | kVgaInit0NoFetch);
    io.screen_off(false);

    d->doubled = twice, d->scanout_off = 0, d->shown_tiled = false;
    d->base.width = width, d->base.height = height, d->base.pitch = pitch;
    (void)self->set_depth(depth);
    d->base.fb_bytes = size_t{pitch} * height;
    if (!vd_fill_area(self, {0, pitch, 0, 0}, pitch / cpp, height, cpp, 0)) {
        auto* p = reinterpret_cast<volatile uint8_t*>(d->base.pixels);
        for (size_t i = 0; i < d->base.fb_bytes; ++i) p[i] = 0;
    }
    vd_wait_idle(self);
    return true;
}

namespace {

// The start address is taken at the next frame; with vsync the write waits for the retrace. tiles: 0 for linear rows of
// the screen's pitch, else the tile stride of a page aligned buffer in tiles.
bool scanout(VoodooDev* d, uint32_t off, uint32_t tiles, bool vsync) {
    if (off >= d->base.vram_bytes || off > 0xffffffu || tiles > 0x7fffu || (tiles && (off & (kTilePage - 1u)))) return false;
    if (vsync) {
        vd_wait_idle(&d->base);
        if (d->vga.ok()) d->vga.wait_vretrace();
    } else {
        vd_flush(&d->base);
    }
    if (tiles || d->shown_tiled) {
        w32(d->mmio, kVidDesktopOverlayStride, (r32(d->mmio, kVidDesktopOverlayStride) & ~0x7fffu) | (tiles ? tiles : d->base.pitch));
        d->vidproc = tiles ? d->vidproc | kVidProcDeskTiled : d->vidproc & ~kVidProcDeskTiled;
        w32(d->mmio, kVidProcCfg, d->vidproc);
    }
    w32(d->mmio, kVidDesktopStartAddr, off);
    d->scanout_off = off, d->shown_tiled = tiles != 0;
    return true;
}

} // namespace

bool vd_set_scanout(FbDev* self, uint32_t off, bool vsync) { return scanout(dev_of(self), off, 0, vsync); }
bool show_tiled(VoodooDev* d, uint32_t off, uint32_t tiles, bool vsync) { return tiles && scanout(d, off, tiles, vsync); }

// X11 cursor mode: per 64 pixels 8 bytes of mask, then 8 of the colour select, leftmost pixel in bit 7
bool vd_cursor_set(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    VoodooDev* d = dev_of(self);
    if (!argb) return false;
    auto* p = reinterpret_cast<volatile uint8_t*>(d->base.pixels) + d->cur_off;
    for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t b = 0; b < 8; ++b) {
            uint8_t mask = 0, light = 0;
            for (uint32_t x = 0; x < 8; ++x) {
                const uint8_t k = abi::cursor::classify_argb(argb[y * 64 + b * 8 + x]);
                if (k) mask |= static_cast<uint8_t>(0x80u >> x);
                if (k == 2) light |= static_cast<uint8_t>(0x80u >> x);
            }
            p[y * 16 + b] = mask;
            p[y * 16 + 8 + b] = light;
        }
    vd_mb();
    w32(d->mmio, kHwCurPatAddr, d->cur_off);
    w32(d->mmio, kHwCurC0, 0x000000);
    w32(d->mmio, kHwCurC1, 0xffffff);
    d->cursor_hot_x = hot_x < 64 ? hot_x : 0, d->cursor_hot_y = hot_y < 64 ? hot_y : 0, d->cursor_ready = true;
    return true;
}

bool vd_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    VoodooDev* d = dev_of(self);
    if (!d->cursor_ready) return false;
    int32_t px = x + 64 - static_cast<int32_t>(d->cursor_hot_x), py = y + 64 - static_cast<int32_t>(d->cursor_hot_y);
    px = px < 0 ? 0 : px, py = py < 0 ? 0 : py;
    w32(d->mmio, kHwCurLoc, static_cast<uint32_t>(py) << 16 | static_cast<uint32_t>(px));
    const uint32_t v = visible ? d->vidproc | kVidProcCursor | kVidProcCursorX11 : d->vidproc & ~kVidProcCursor;
    if (v != d->vidproc) w32(d->mmio, kVidProcCfg, d->vidproc = v);
    return true;
}

} // namespace fb::voodoo
