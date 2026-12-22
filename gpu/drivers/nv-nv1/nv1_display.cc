// NVIDIA NV1: mode setting by the VBIOS table replay, PLL, palette, scanout start and the 32x32 cursor of the RAMDAC
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-nv1/nv1_internal.h"

#include "abi/cursor.h"
#include "common/klog.h"

namespace fb::nv1 {

namespace {

constexpr uint32_t cfg(bool c6, bool c7, bool c8) { return (c6 ? 0x00020000u : 0x00030000u) | (c7 ? 0x00200000u : 0x00300000u) | (c8 ? 0x01000000u : 0u); }

// The first three are the verified VBIOS replay (§14I) with its PLL and DAC values; the rest are rows of _fbTimingTable
// with a computed PLL that no card ran yet, offered with the switch extra_modes only
constexpr Timing kTimings[] = {
    {640, 16, 96, 48, 480, 10, 2, 33, 25175, 60, 1, 12, 25, 1, 0x08, 0x00330000, true},
    {800, 40, 128, 88, 600, 1, 4, 23, 40000, 60, 2, 10, 33, 1, 0x08, 0x00330000, true},
    {1024, 24, 136, 160, 768, 3, 6, 29, 65000, 60, 3, 10, 53, 1, 0x08, 0x00330000, true},
    {640, 24, 40, 128, 480, 9, 3, 28, 31500, 72, 1, 0, 0, 0, 0x08, cfg(false, false, false), false},
    {640, 16, 64, 120, 480, 1, 3, 16, 31500, 75, 1, 0, 0, 0, 0x08, cfg(false, false, false), false},
    {800, 56, 120, 64, 600, 37, 6, 23, 50000, 72, 2, 0, 0, 0, 0x08, cfg(true, true, false), false},
    {800, 16, 80, 160, 600, 1, 3, 21, 49500, 75, 2, 0, 0, 0, 0x08, cfg(true, true, false), false},
    {1024, 24, 136, 144, 768, 3, 6, 29, 77160, 72, 3, 0, 0, 0, 0x08, cfg(false, false, false), false},
    {1024, 16, 96, 176, 768, 1, 3, 28, 78500, 75, 3, 0, 0, 0, 0x08, cfg(false, false, false), false},
};

// VBIOS rev 0x1a tables 0x199a, 0x19db, 0x1a1c
constexpr Variant kVariants[] = {
    {0x11111100, 0x01900011, 0x00000003, 0x04},
    {0x11111201, 0x00b00011, 0x00000000, 0x08},
    {0x11111202, 0x00b00011, 0x00000000, 0x08},
};

bool g_extra_modes = false;
uint32_t g_hot_x = 0, g_hot_y = 0;

void dac_index(Nv1Dev* d, uint16_t idx) {
    wr(d, kPdacIndexLo, idx & 0xffu);
    wr(d, kPdacIndexHi, idx >> 8);
}
void dac_write(Nv1Dev* d, uint16_t idx, uint8_t v) {
    dac_index(d, idx);
    wr(d, kPdacIndexData, v);
}
uint8_t dac_read(Nv1Dev* d, uint16_t idx) {
    dac_index(d, idx);
    return static_cast<uint8_t>(rd(d, kPdacIndexData));
}
void dac_pll(Nv1Dev* d, uint16_t idx, uint8_t m, uint8_t n, uint8_t c, uint8_t p) {
    const uint8_t v[4] = {m, n, c, p};
    for (uint32_t i = 0; i < 4; ++i) dac_write(d, static_cast<uint16_t>(idx + i), v[i]), sleep_ms(d, 1);
}

// Identity ramps for direct colour, the RGB332 TrueColor ramps at 8 bits per pixel; the R/G/B phase rewound first
void load_palette(Nv1Dev* d, uint32_t depth) {
    dac_write(d, kDacPalState, 0);
    wr(d, kPdacPalMask, 0xff);
    wr(d, kPdacPalIndex, 0);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t c = depth == 8 ? rgb332_palette(i) : i * 0x010101u;
        wr(d, kPdacPalData, c >> 16 & 0xffu), wr(d, kPdacPalData, c >> 8 & 0xffu), wr(d, kPdacPalData, c & 0xffu);
    }
}

// fbstate.c 0x632 strobe: latch a new fetch width
void display_commit(Nv1Dev* d) {
    const uint32_t d40 = rd(d, kPdacDispctl0), d80 = rd(d, kPdacDispctl1);
    wr(d, kPdacDispctl0, d40 & 0xfc0fffffu);
    wr(d, kPdacDispctl1, d80 | kDispctl1Commit);
    sleep_ms(d, 1);
    wr(d, kPdacDispctl1, rd(d, kPdacDispctl1) & ~kDispctl1Commit);
    wr(d, kPdacDispctl0, d40), wr(d, kPdacDispctl1, d80);
}

uint32_t depth_code(uint32_t cpp) { return cpp == 1 ? 1 : cpp == 2 ? 2 : 3; }

// The demo's VBIOS pre, main, variant and post tables with the mode's fields; the mode only locks with the 8 bpp codes,
// the depth follows with the commit strobe
void setmode(Nv1Dev* d, const Timing& t, uint32_t cpp) {
    uint8_t m = t.m, n = t.n, p = t.p;
    if (!m) (void)calc_pll(t.clock, m, n, p);
    const Variant& v = variant_get(d->variant);
    wr(d, kPdmaIntr108, ~0u), wr(d, kPdmaIntr110, ~0u), wr(d, kPdmaIntrEn148, ~0u), wr(d, kPdmaIntrEn150, ~0u);
    pmc_write(d, 0xbbfa9cff);
    pmc_write(d, 0x01011000);
    wr(d, kPdacPixelFormat, static_cast<uint32_t>(t.canvas) << 4 | 0x100u);
    wr(d, kPdacStart, 0);
    wr(d, kPdacHfp, t.hfp), wr(d, kPdacHsw, t.hsw), wr(d, kPdacHbp, t.hbp), wr(d, kPdacHdisp, t.hdisp);
    wr(d, kPdacVfp, t.vfp), wr(d, kPdacVsw, t.vsw), wr(d, kPdacVbp, t.vbp), wr(d, kPdacVdisp, t.vdisp);
    dac_write(d, kDacPixelFormat, 0x39);
    dac_write(d, kDacClockRatio, t.dac5);
    dac_pll(d, kDacVpll, m, n, 1, p);
    dac_write(d, kDacDpms1c, 0);
    wr(d, kPdacConfig, t.config);
    wr(d, kPdisplay1400, 0x00001000), wr(d, kPdisplay1200, 0x00001010);
    wr(d, kGrDebug1, 0x01110100);
    wr(d, kPdacBoot0, v.vram_config), wr(d, kPdacDispctl0, v.dispctl0), wr(d, kPdacIntrEn0, v.dac_intr_en);
    wr(d, kPdacDispctl1, 0x00010000);
    dac_pll(d, kDacMpll, 12, 96, 1, 1);
    dac_write(d, kDacPixelFormat, static_cast<uint8_t>((dac_read(d, kDacPixelFormat) & 0xf3u) | v.dac_width));
    pmc_write(d, (rd(d, kPmcEnable) & 0xfffffff0u) | 1u);
    wr(d, kPrm1f20, (rd(d, kPrm1f20) & 0xfffff000u) | 0x332u);
    wr(d, kPrm1f24, (rd(d, kPrm1f24) & 0xf000f000u) | 0x03330333u);
    wr(d, kPrm1f00, (rd(d, kPrm1f00) & 0xfffffff0u) | 1u);
    if (cpp == 1) return;
    sleep_ms(d, 20);
    wr(d, kPdacPixelFormat, static_cast<uint32_t>(t.canvas) << 4 | depth_code(cpp) << 8);
    dac_write(d, kDacPixelFormat, static_cast<uint8_t>((dac_read(d, kDacPixelFormat) & 0xfcu) | depth_code(cpp)));
    display_commit(d);
}

// The end of a vertical blank by PGRAPH's VBLANK status, 100 ms at most: the display may be off
void wait_vblank(Nv1Dev* d) {
    if (!d->ring) return;
    wr(d, kGrIntr0, kGrIntrVblank);
    const uint64_t start = now_us(d);
    while (!(rd(d, kGrIntr0) & kGrIntrVblank) && now_us(d) - start < 100000) sleep_ms(d, 1);
}

bool set_start(Nv1Dev* d, uint64_t off, bool vsync) {
    if ((off & 7u) || off + d->base.fb_bytes > kStartLimit || off + d->base.fb_bytes > d->inst_lo) return false;
    wr(d, kPdacStart, static_cast<uint32_t>(off & 0x1fffffu) * 2u);
    d->scan_off = static_cast<uint32_t>(off);
    if (vsync) wait_vblank(d);
    return true;
}

void hw_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    for (const Timing& t : kTimings) {
        if (!t.proven && !g_extra_modes) continue;
        abi::DrmModeInfo m{};
        m.width = t.hdisp, m.height = t.vdisp, m.refresh_hz = t.refresh, m.clock_khz = t.clock;
        m.hsync_start = static_cast<uint16_t>(t.hdisp + t.hfp), m.hsync_end = static_cast<uint16_t>(m.hsync_start + t.hsw);
        m.htotal = static_cast<uint16_t>(m.hsync_end + t.hbp);
        m.vsync_start = static_cast<uint16_t>(t.vdisp + t.vfp), m.vsync_end = static_cast<uint16_t>(m.vsync_start + t.vsw);
        m.vtotal = static_cast<uint16_t>(m.vsync_end + t.vbp);
        if (t.hdisp == self->width && t.vdisp == self->height && &t == dev_of(self)->mode) m.flags |= abi::kDrmModeFlagCurrent;
        if (t.hdisp == 1024) m.flags |= abi::kDrmModeFlagPreferred;
        (void)out.push(m);
    }
}

bool hw_set(FbDev*, const char* key, size_t len, uint32_t value) {
    if (len != 11 || __builtin_memcmp(key, "extra_modes", 11)) return false;
    g_extra_modes = value != 0;
    return true;
}

bool hw_cursor_set(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    Nv1Dev* d = dev_of(self);
    if (!argb || hot_x >= kCursorSize || hot_y >= kCursorSize) return false;
    uint8_t shape[128], mask[128], fg[3], bg[3];
    for (uint32_t y = 0; y < 64; ++y) // a larger image than 32x32 is drawn by gpu-srv
        for (uint32_t x = 0; x < 64; ++x)
            if ((x >= kCursorSize || y >= kCursorSize) && abi::cursor::classify_argb(argb[y * 64 + x])) return false;
    cursor_encode(argb, shape, mask, fg, bg);
    dac_index(d, kDacCursorShape);
    for (const uint8_t b : shape) wr(d, kPdacIndexData, b);
    dac_index(d, kDacCursorMask);
    for (const uint8_t b : mask) wr(d, kPdacIndexData, b);
    for (uint16_t i = 0; i < 3; ++i) {
        dac_write(d, static_cast<uint16_t>(kDacCursorColor0 + i), bg[i]);
        dac_write(d, static_cast<uint16_t>(kDacCursorColor1 + i), fg[i]);
        dac_write(d, static_cast<uint16_t>(kDacCursorColor2 + i), bg[i]);
    }
    g_hot_x = hot_x, g_hot_y = hot_y;
    return true;
}

// Index 0x22..0x25 count up: X low, X high, Y low, Y high, of the top left corner
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    Nv1Dev* d = dev_of(self);
    int32_t px = x - static_cast<int32_t>(g_hot_x), py = y - static_cast<int32_t>(g_hot_y);
    px = px < 0 ? 0 : px, py = py < 0 ? 0 : py;
    dac_index(d, kDacCursorX);
    wr(d, kPdacIndexData, static_cast<uint32_t>(px) & 0xffu), wr(d, kPdacIndexData, static_cast<uint32_t>(px) >> 8 & 0xffu);
    wr(d, kPdacIndexData, static_cast<uint32_t>(py) & 0xffu), wr(d, kPdacIndexData, static_cast<uint32_t>(py) >> 8 & 0xffu);
    if (visible != d->cursor_on) dac_write(d, kDacCursorCtrl, visible ? kDacCursorOn : 0), d->cursor_on = visible;
    return true;
}

} // namespace

const Timing* timing_find(uint32_t width, uint32_t height) {
    for (const Timing& t : kTimings)
        if (t.hdisp == width && t.vdisp == height && (t.proven || g_extra_modes)) return &t;
    return nullptr;
}

uint32_t pll_khz(uint32_t m, uint32_t n, uint32_t p) { return m && p ? 12096u * n / (p * m) : 0; }

// f = 12096 kHz * N / (P * M), M 7..12, VCO 64..170 MHz (§9.4)
bool calc_pll(uint32_t khz, uint8_t& mo, uint8_t& no, uint8_t& po) {
    uint32_t best = ~0u;
    for (uint32_t p = 1; p <= 8; p <<= 1) {
        if (khz * p < 64000 || khz * p > 170000) continue;
        for (uint32_t m = 7; m <= 12; ++m) {
            const uint32_t n0 = static_cast<uint32_t>(uint64_t{khz} * p * m / 12096);
            for (uint32_t n = n0; n <= n0 + 1; ++n) {
                const uint32_t f = pll_khz(m, n, p);
                if (!n || n > 255 || f * p < 64000 || f * p > 170000) continue;
                const uint32_t err = f > khz ? f - khz : khz - f;
                if (err < best) best = err, mo = static_cast<uint8_t>(m), no = static_cast<uint8_t>(n), po = static_cast<uint8_t>(p);
            }
        }
    }
    return best != ~0u;
}

const Variant& variant_get(uint32_t v) { return kVariants[v < 3 ? v : 2]; }

uint32_t fmt_index(uint32_t cpp) { return cpp == 1 ? kFmtY8 : cpp == 4 ? kFmtX8R8G8B8 : kFmtX1R5G5B5; }

// 32x32 of the 64x64 image: mask 1 is transparent, shape 1 the bright colour; the first pixel in bit 0
void cursor_encode(const uint32_t* argb, uint8_t* shape, uint8_t* mask, uint8_t* fg, uint8_t* bg) {
    for (uint32_t i = 0; i < 128; ++i) shape[i] = 0, mask[i] = 0xff;
    for (uint32_t y = 0; y < kCursorSize; ++y)
        for (uint32_t x = 0; x < kCursorSize; ++x) {
            const uint8_t k = abi::cursor::classify_argb(argb[y * 64 + x]);
            if (!k) continue;
            mask[y * 4 + x / 8] = static_cast<uint8_t>(mask[y * 4 + x / 8] & ~(1u << (x % 8)));
            if (k == 2) shape[y * 4 + x / 8] = static_cast<uint8_t>(shape[y * 4 + x / 8] | 1u << (x % 8));
        }
    for (uint32_t i = 0; i < 3; ++i) fg[i] = 0xff, bg[i] = 0;
}

bool nv1_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    Nv1Dev* d = dev_of(self);
    const Timing* t = timing_find(width, height);
    if (!t || !(self->depths & depth_bit(depth))) return false;
    const uint32_t cpp = depth_bpp(depth) / 8, pitch = width * cpp, bytes = pitch * height;
    if (bytes > d->inst_lo || bytes > kStartLimit) return false;
    if (!d->dead) (void)drain(d);
    setmode(d, *t, cpp);
    load_palette(d, depth);
    d->mode = t, d->cpp = cpp, d->scan_off = 0;
    self->width = width, self->height = height, self->pitch = pitch;
    self->set_depth(depth);
    if (depth == 32) self->set_format(abi::Fmt2d::kRgbx8888); // the memory word is 0xRRGGBBXX
    self->fb_bytes = bytes;
    engines_up(d); // the pipe configuration follows the depth
    if (d->dead && hw_idle(d)) d->dead = self->hw_lost = false;
    if (d->ring) usr::KlogLine(*d->ring).s("[nv1] mode ").u(width).s("x").u(height).s(" ").u(depth).s(" bpp, ").u(t->clock).s(" kHz");
    return true;
}

bool nv1_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) { return set_start(dev_of(self), vram_off, vsync); }

namespace {

// A colour buffer in canvas lines: its first whole line
bool color_show(FbDev* self, const ColorSurf& s, bool vsync) {
    Nv1Dev* d = dev_of(self);
    if (s.tiling != kTilingCanvas || s.pitch != self->pitch || s.width != self->width || s.height < self->height) return false;
    return set_start(d, canvas_start(d, s.vram_off), vsync);
}

} // namespace

// The largest verified mode at depth 15 with room for a second buffer, the depth of 3D
bool display_init(Nv1Dev* d) {
    static constexpr uint32_t kSizes[][2] = {{1024, 768}, {800, 600}, {640, 480}};
    for (const auto& s : kSizes)
        if (2u * s[0] * 2u * s[1] <= d->inst_lo && nv1_hw_set_mode(&d->base, s[0], s[1], 15)) return true;
    return nv1_hw_set_mode(&d->base, 640, 480, 15) || nv1_hw_set_mode(&d->base, 640, 480, 8);
}

void init_display(FbDev& b) {
    b.depths = kDepth8 | kDepth15 | kDepth32; // no 565 and no packed 24 bit pixels
    b.scanout_align = 4096;
    b.hw_set_mode = nv1_hw_set_mode, b.hw_set_scanout = nv1_hw_set_scanout, b.hw_get_modes = hw_get_modes;
    b.hw_set = hw_set;
    b.hw_cursor = true, b.hw_cursor_set = hw_cursor_set, b.hw_cursor_move = hw_cursor_move;
    b.color_show = color_show;
}

} // namespace fb::nv1
