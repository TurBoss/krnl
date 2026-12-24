// 3Dlabs GLINT MX, 500TX and 300SX video timing and the IBM RGB640 RAMDAC (X driver tx_dac.c, IBM.c): the values of
// the Oxygen GMX 2000 behind a Gamma, else those TXInit has for the other boards; with two MX the interleaved frame
// buffer aperture of the Gamma. Never tried on hardware.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/3dlabs-glint/gl_internal.h"

namespace fb::gl {

namespace {

// GMultGLINTAperture product fields of a row: bytes / 8 = odd * 2^post, odd below 32 and not x2 with x16 (X driver)
bool multi_product(uint32_t width_bytes, uint32_t& code) {
    uint32_t v = width_bytes >> 3, post = 0;
    if (!v || width_bytes & 7) return false;
    while (post < 5 && !(v & 1)) ++post, v >>= 1;
    if (v & ~0x1fu || (v & 0x12) == 0x12) return false;
    code = post << 7 | (v & 0x10 ? ((v & 0xf) | 0x2) << 3 | 1u << 2 : (v & 0xf) << 3);
    return true;
}

uint32_t stride_code(uint32_t width_bytes, uint32_t& stride) {
    uint32_t code = 0;
    for (stride = 1024; stride < width_bytes && code < 3; stride <<= 1) ++code;
    return code;
}

// One RAMDAC, behind the first MX
void rd_index(GlDev* d, uint32_t reg, uint8_t v) {
    mx_wr(d, 0, kRdIndexHigh, reg >> 8 & 0xff), mx_wr(d, 0, kRdIndexLow, reg & 0xff), mx_wr(d, 0, kRdIndexData, v);
}
uint8_t rd_index_read(GlDev* d, uint32_t reg) {
    mx_wr(d, 0, kRdIndexLow, reg & 0xff), mx_wr(d, 0, kRdIndexHigh, reg >> 8 & 0xff);
    return static_cast<uint8_t>(mx_rd(d, 0, kRdIndexData));
}

// 8 bits: the fixed RGB 3:3:2 palette; deeper pixels: a linear ramp through the palette
void load_palette(GlDev* d, uint32_t depth) {
    mx_wr(d, 0, kRdPixelMask, 0xff);
    mx_wr(d, 0, kRdWriteAddr, 0);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t c = depth == 8 ? rgb332_palette(i) : i * 0x010101u;
        mx_wr(d, 0, kRdData, c >> 16 & 0xff), mx_wr(d, 0, kRdData, c >> 8 & 0xff), mx_wr(d, 0, kRdData, c & 0xff);
    }
}

} // namespace

// IBM RGB640 pixel PLL, rounded up so that the monitor sees at least the clock (IBMramdac640CalculateMNPCForClock in
// its 100 Hz units: reference after N at least 1 MHz; the X driver passed kHz, which left N at 0 or 1)
uint32_t rgb640_pll(uint32_t ref, uint32_t khz, uint8_t& m, uint8_t& n, uint8_t& p, uint8_t& c) {
    uint32_t best = 0, err = ~0u;
    for (uint32_t nn = 0; nn <= 63 && ref / (nn + 1) >= 1000; ++nn)
        for (uint32_t mm = 2; mm <= 127; ++mm) {
            const uint32_t vco = ref / (nn + 1) * (mm + 1);
            if (vco < kRgb640VcoMin || vco > kRgb640VcoMax) continue;
            for (uint32_t pp = 0; pp <= 4; ++pp) {
                const uint32_t clock = ref * (mm + 1) / ((nn + 1) * (pp ? 2 * pp : 1));
                if (clock < khz || clock - khz >= err) continue;
                err = clock - khz, best = clock;
                m = static_cast<uint8_t>(mm), n = static_cast<uint8_t>(nn), p = static_cast<uint8_t>(pp), c = vco <= kRgb640VcoHigh ? 1 : 2;
                if (!err) return best;
            }
        }
    return best;
}

// CPU bytes of a screen row; engine_px: engine pixels of a row (with two MX not the same as the CPU row)
uint32_t screen_pitch(uint32_t nmx, uint32_t w, uint32_t bpp, uint32_t* engine_px) {
    const uint32_t cpp = bpp / 8;
    for (uint32_t px = mx_pp_width(w); px && px <= 2 * kMxMaxCoord; px = mx_pp_width(px + 1)) {
        uint32_t code, stride;
        if (nmx == 2 && (!multi_product(px * cpp, code) || (stride_code(px * cpp, stride), stride < px * cpp))) continue;
        if (engine_px) *engine_px = px;
        if (nmx != 2) return px * cpp;
        (void)stride_code(px * cpp, stride);
        return stride;
    }
    return 0;
}

// The RGB640's reference: 40 MHz behind a Delta, else 28.322 MHz (glint_driver.c:1631-1633, 1690-1693)
uint32_t rgb640_ref(const GlDev* d) { return d->front == Front::kDelta ? kRgb640RefDeltaKhz : kRgb640RefKhz; }

bool video_regs(const GlDev* d, const modes::ModeTiming& m, uint32_t depth, uint32_t width_bytes, VideoRegs& v) {
    const uint32_t bpp = depth_bpp(depth), nmx = d->nmx;
    v = VideoRegs{};
    if (!m.clock || m.hdisplay >= m.htotal || m.vdisplay >= m.vtotal || m.hsync_start < m.hdisplay || m.vsync_start < m.vdisplay)
        return false;
    // horizontal values count RAMDAC accesses (Shiftbpp, glint_driver.c:3643-3664)
    const uint32_t shift = bpp == 8 ? kRgb640Access : bpp == 16 ? kRgb640Access - 1 : kRgb640Access - 2;
    auto sh = [shift](uint32_t x) { return x >> shift; };
    v.h_limit = sh(m.htotal), v.hs_start = sh(m.hsync_start - m.hdisplay), v.hs_end = sh(m.hsync_end - m.hdisplay);
    v.hb_end = sh(m.htotal - m.hdisplay);
    v.v_limit = m.vtotal, v.vs_start = m.vsync_start - m.vdisplay, v.vs_end = m.vsync_end - m.vdisplay;
    v.vb_end = m.vtotal - m.vdisplay, v.vg_start = m.vtotal - m.vdisplay - 1, v.vg_end = m.vtotal - m.vdisplay;
    if (gamma(d)) {
        v.hg_start = sh(m.htotal - m.hdisplay - 1), v.hg_end = sh(m.htotal) - 1;
        v.polarity = kGmxPolarity, v.serial_clk = kGmxSerialClk, v.fb_mode_sel = kGmxFbModeSel, v.mode_ctl = kGmxModeCtl;
    } else {
        if (sh(m.htotal - m.hdisplay) < 2) return false;
        v.hg_start = sh(m.htotal - m.hdisplay) - 2, v.hg_end = sh(m.htotal) - 2;
        v.polarity = kTxPolarity | (m.flags & modes::kModePHSync ? 0u : 2u << 2) | (m.flags & modes::kModePVSync ? 0u : 2u);
        v.serial_clk = kTxSerialClk, v.mode_ctl = kTxModeCtlWide; // the RGB640's value of TXInit
        v.fb_mode_sel = !is_300sx(d) ? kTxFbModeSel : bpp == 8 ? kSxFbModeSel8 : bpp == 16 ? kSxFbModeSel16 : kSxFbModeSel32;
    }
    v.clock = rgb640_pll(rgb640_ref(d), m.clock, v.pll_m, v.pll_n, v.pll_p, v.pll_c);
    if (!v.clock || v.clock > m.clock + m.clock / 50) return false;
    // serializer and window attributes of the depth (IBMramdac640SetBpp)
    switch (bpp) {
    case 8: v.ser_mode = kSer16to1, v.wat = 0x03; break;
    case 16:
        v.ser[0] = 0x10, v.ser[1] = 0x11, v.ser_mode = kSer8to1, v.wat = depth == 15 ? 0x0e : 0x05;
        break;
    default:
        v.ser[0] = 0x30, v.ser[1] = 0x31, v.ser[2] = 0x32, v.ser[3] = 0x33, v.ser_mode = kSer4to1, v.wat = 0x09;
        break;
    }
    if (nmx == 2) {
        uint32_t product;
        if (!multi_product(width_bytes, product)) return false;
        const uint32_t xspan = stride_code(width_bytes, v.stride);
        if (v.stride < width_bytes) return false;
        const uint64_t fb_bytes = d->fb_bytes;
        const uint32_t ap = fb_bytes >= (32u << 20) ? 3 : fb_bytes >= (16u << 20) ? 2 : fb_bytes >= (8u << 20) ? 1 : 0;
        v.multi_ap = ap << 10 | product | xspan;
    }
    return true;
}

// ID and revision of an RGB640 that keep their values (IBMramdacProbe)
bool rgb640_probe(GlDev* d) {
    return rd_index_read(d, kRgbId) == kRgb640Id && rd_index_read(d, kRgbRev) == kRgb640Rev;
}

bool gl_hw_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth) {
    GlDev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth))) return false;
    const uint32_t bpp = depth_bpp(depth), cpp = bpp / 8;
    uint32_t px = 0;
    const uint32_t pitch = screen_pitch(d->nmx, w, bpp, &px), rows = dual(d) ? (h + 1) & ~1u : h;
    modes::ModeTiming m;
    VideoRegs v;
    if (!pitch || h > max_coord(d) + 1 || uint64_t{pitch} * rows > self->vram_bytes) return false;
    if (!modes::mode_pick(nullptr, w, h, kRgb640VcoMax, m)) return false;
    if (!video_regs(d, m, depth, px * cpp, v)) return false;
    gl_wait_idle(self);

    if (dual(d)) {
        glint::w32(d->mmio, kGMultGlintAperture, v.multi_ap);
        glint::w32(d->mmio, kGMultGlint1, d->mx_bar2[0] & 0xff800000u);
        glint::w32(d->mmio, kGMultGlint2, d->mx_bar2[1] & 0xff800000u);
    }
    // the same timing on every MX (needs hw test whether the second one takes it alone); a 300SX alone has no
    // FIFODis and VTGModeCtl (TXRestore)
    const bool sx_alone = is_300sx(d) && d->front == Front::kNone;
    for (uint32_t n = 0; n < d->nmx; ++n) {
        mx_wr(d, n, glint::kAperture0, 0), mx_wr(d, n, glint::kAperture1, 0);
        mx_wr(d, n, kDFifoDis, mx_rd(d, n, kDFifoDis) & ~1u);
        if (!sx_alone) mx_wr(d, n, glint::kFifoDiscon, mx_rd(d, n, glint::kFifoDiscon) | 1u);
        mx_wr(d, n, kVtgHLimit, v.h_limit), mx_wr(d, n, kVtgHSyncEnd, v.hs_end), mx_wr(d, n, kVtgHSyncStart, v.hs_start);
        mx_wr(d, n, kVtgHBlankEnd, v.hb_end), mx_wr(d, n, kVtgVLimit, v.v_limit), mx_wr(d, n, kVtgVSyncEnd, v.vs_end);
        mx_wr(d, n, kVtgVSyncStart, v.vs_start), mx_wr(d, n, kVtgVBlankEnd, v.vb_end), mx_wr(d, n, kVtgPolarity, v.polarity);
        mx_wr(d, n, glint::kVClkCtl, 0), mx_wr(d, n, kVtgVGateStart, v.vg_start), mx_wr(d, n, kVtgVGateEnd, v.vg_end);
        mx_wr(d, n, kVtgSerialClk, v.serial_clk), mx_wr(d, n, kVtgHGateStart, v.hg_start), mx_wr(d, n, kVtgHGateEnd, v.hg_end);
        mx_wr(d, n, kFbModeSel, v.fb_mode_sel), mx_wr(d, n, kVtgFrameRowAddr, 0);
        if (!sx_alone) mx_wr(d, n, kVtgModeCtl, v.mode_ctl);
    }
    rd_index(d, kRgbPllN, v.pll_n), rd_index(d, kRgbPllM, v.pll_m), rd_index(d, kRgbPllP, static_cast<uint8_t>(v.pll_p << 1));
    rd_index(d, kRgbPllCtl, v.pll_c | kPllEnable), rd_index(d, kRgbAuxPllCtl, 0);
    rd_index(d, kRgbPixelInterleave, 0), rd_index(d, kRgbVgaControl, kRdbk | kVramPort | kPsize8);
    rd_index(d, kRgbDacControl, kDacEnable | kShunt), rd_index(d, kRgbOutputControl, kRdai | kWatCtl);
    rd_index(d, kRgbSyncControl, 0), rd_index(d, kRgbVramMask0, 0xff), rd_index(d, kRgbVramMask1, 0xff);
    rd_index(d, kRgbVramMask2, 0x0f), rd_index(d, kRgbSerWid0300, 0), rd_index(d, kRgbSerWid0704, 0), rd_index(d, kRgbDiags, 7);
    rd_index(d, kRgbSer0700, v.ser[0]), rd_index(d, kRgbSer1508, v.ser[1]), rd_index(d, kRgbSer2316, v.ser[2]);
    rd_index(d, kRgbSer3124, v.ser[3]), rd_index(d, kRgbSerMode, v.ser_mode), rd_index(d, kRgbMiscConf, kPclk8);
    rd_index(d, kRgbCursorControl, 0);
    for (uint32_t i = 0; i < 0x40; i += 4) {
        rd_index(d, kRgbFbWat + i, v.wat), rd_index(d, kRgbFbWat + i + 1, 0), rd_index(d, kRgbFbWat + i + 2, 0), rd_index(d, kRgbFbWat + i + 3, 0);
        rd_index(d, kRgbOverlayWat + i, 0), rd_index(d, kRgbOverlayWat + i + 1, 0), rd_index(d, kRgbOverlayWat + i + 2, 0);
        rd_index(d, kRgbOverlayWat + i + 3, 0x44);
    }
    load_palette(d, depth);

    self->width = w, self->height = h, self->pitch = pitch, self->fb_bytes = size_t{pitch} * rows;
    (void)self->set_depth(depth);
    self->vram_heap_start = 0;
    d->stride = dual(d) ? v.stride : 0, d->eng_pitch = dual(d) ? px : 0;
    if (is_300sx(d)) d->sx_cpp = cpp;
    d->mode = m, d->engine_dirty = true;
    Target t;
    if (fb_target(d, 0, pitch, cpp, w, rows, t)) (void)fill(d, t, pipe::Rect{0, 0, w, rows}, 0, ~0u);
    gl_wait_idle(self);
    if (d->io) usr::KlogLine(*d->io).s("[glint] mode ").u(w).s("x").u(h).s(" depth ").u(depth).s(", clock ").u(v.clock).s(" kHz");
    return true;
}

} // namespace fb::gl
