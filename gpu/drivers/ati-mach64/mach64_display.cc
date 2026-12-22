// ati-mach64: clocks, CRTC, DAC, hardware cursor and DDC (formulas of Linux atyfb and xf86-video-mach64)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/ati-mach64/mach64_internal.h"
#include "common/klog.h"

namespace fb::mach64 {

namespace {

// PLL registers behind CLOCK_CNTL
constexpr uint32_t kPllRefDiv = 0x02, kPllMclkFbDiv = 0x04, kPllVclkCntl = 0x05, kPllVclkPostDiv = 0x06;
constexpr uint32_t kPllVclk0FbDiv = 0x07, kPllExtCntl = 0x0b, kPllDllCntl = 0x0c, kPllVfcCntl = 0x0d;
constexpr uint8_t kPllWrEn = 0x02, kClockStrobe = 0x40, kPllVclkRst = 0x04, kPllMfbTimes4 = 0x08;
constexpr uint32_t kClockSel = 3; // VCLK3, the one atyfb and the X driver program without a BIOS table
constexpr uint32_t kLcdGenCntl = 0x01, kLcdOn = 0x02;
constexpr uint32_t kDspPrecisionMax = 7;
constexpr uint8_t kPostDividers[8] = {1, 2, 4, 8, 3, 5, 6, 12};
constexpr uint32_t kCurClrBlack = 0, kCurClrWhite = 0xffffff00u;

uint8_t pll_r(uintptr_t mmio, uint32_t idx) {
    w8(mmio, kRegClockCntl + 1, static_cast<uint8_t>(idx << 2));
    return r8(mmio, kRegClockCntl + 2);
}

void pll_w(uintptr_t mmio, uint32_t idx, uint8_t v) {
    w8(mmio, kRegClockCntl + 1, static_cast<uint8_t>(idx << 2 | kPllWrEn));
    w8(mmio, kRegClockCntl + 2, v);
    w8(mmio, kRegClockCntl + 1, static_cast<uint8_t>(idx << 2));
}

uint32_t lcd_r(uintptr_t mmio, uint32_t idx) {
    w32(mmio, kRegLcdIndex, (r32(mmio, kRegLcdIndex) & ~0x3fu) | idx);
    return r32(mmio, kRegLcdData);
}

void delay_ms(Mach64Dev* m, uint32_t ms) {
    if (m->ring) usr::sleep_ms(*m->ring, ms);
    else
        for (uint32_t i = 0; i < ms * 1000u; ++i) (void)r32(m->mmio, kRegCrtcGenCntl);
}

uint32_t pix_width_of(uint32_t depth) {
    return depth == 8 ? 2u : depth == 15 ? 3u : depth == 16 ? 4u : depth == 24 ? 5u : 6u;
}

uint32_t depth_of_pix_width(uint32_t pw) {
    return pw == 2u ? 8u : pw == 3u ? 15u : pw == 4u ? 16u : pw == 5u ? 24u : pw == 6u ? 32u : 0u;
}

uint32_t expand(uint32_t v, uint32_t bits) {
    v <<= 8u - bits;
    return v | v >> bits;
}

// The DAC as TrueColor ramps at 8 bpp, else gamma identity at the entries the depth indexes
void load_dac(Mach64Dev* m, uint32_t depth) {
    const uintptr_t mmio = m->mmio;
    w32(mmio, kRegDacCntl, (r32(mmio, kRegDacCntl) & ~3u) | kDac8Bit | 2u); // palette 0, extra brightness off
    w8(mmio, kRegDacRegs + 2, 0xff);
    w8(mmio, kRegDacRegs + 0, 0);
    for (uint32_t i = 0; i < 256u; ++i) {
        uint32_t r = i, g = i, b = i;
        if (depth == 8) {
            const uint32_t c = rgb332_palette(i);
            r = c >> 16 & 0xffu, g = c >> 8 & 0xffu, b = c & 0xffu;
        } else if (depth == 15) {
            r = g = b = expand(i >> 3, 5);
        } else if (depth == 16) {
            r = b = expand(i >> 3, 5), g = expand(i >> 2, 6);
        }
        w8(mmio, kRegDacRegs + 1, static_cast<uint8_t>(r));
        w8(mmio, kRegDacRegs + 1, static_cast<uint8_t>(g));
        w8(mmio, kRegDacRegs + 1, static_cast<uint8_t>(b));
    }
}

uint32_t max_dot_clock(const Mach64Dev* m, uint32_t bpp) {
    uint32_t khz = (m->chip == Chip::kRageLtPro ? 200u : 230u) * 1000u;
    // xf86-video-mach64: the memory delivers 64 bits per XCLK
    const Pll& p = m->pll;
    if (p.pll_ref_div && p.mclk_fb_div) {
        const uint64_t xclk = (2ull * p.ref_khz * p.mclk_fb_div / (p.pll_ref_div * p.xclk_ref_div)) >> p.xclk_post_div;
        const uint64_t bw = xclk * 64u / bpp;
        if (bw < khz) khz = static_cast<uint32_t>(bw);
    }
    return khz;
}

// I2C_CNTL_0 byte 1 as bit-bang lines (xf86-video-mach64 atimach64i2c.c)
void ddc_set(void* ctx, bool sda, bool scl) {
    w8(reinterpret_cast<uintptr_t>(ctx), kRegI2cCntl0 + 1, static_cast<uint8_t>((sda ? kI2cSda : 0u) | (scl ? kI2cScl : 0u)));
}
bool ddc_sda(void* ctx) { return r8(reinterpret_cast<uintptr_t>(ctx), kRegI2cCntl0 + 1) & kI2cSda; }
bool ddc_scl(void* ctx) { return r8(reinterpret_cast<uintptr_t>(ctx), kRegI2cCntl0 + 1) & kI2cScl; }
const i2c::BitBangOps kDdcOps = {ddc_set, ddc_sda, ddc_scl};

void write_off_pitch(Mach64Dev* m, uint32_t off) {
    const uint32_t pitch_px = m->base.pitch * 8u / m->base.bpp;
    m->disp.off_pitch = (pitch_px / 8u) << 22 | off >> 3;
    m->disp.scanout = off;
    w32(m->mmio, kRegCrtcOffPitch, m->disp.off_pitch);
}

} // namespace

// Reference clock and the memory clock settings the BIOS left (atyfb aty_init_pll_ct, its mclk_per == 0 path)
void clocks_init(Mach64Dev* m) {
    const uintptr_t mmio = m->mmio;
    Pll& p = m->pll;
    p.pll_ref_div = pll_r(mmio, kPllRefDiv);
    p.ref_khz = 14318;
    if (p.pll_ref_div) {
        const int32_t lim = static_cast<int32_t>(m->limits.pll);
        int32_t d14 = 510 * 14 / static_cast<int32_t>(p.pll_ref_div) - lim, d29 = 510 * 29 / static_cast<int32_t>(p.pll_ref_div) - lim;
        if ((d29 < 0 ? -d29 : d29) < (d14 < 0 ? -d14 : d14)) p.ref_khz = 29499;
    }
    const uint8_t ext = pll_r(mmio, kPllExtCntl);
    p.xclk_post_div = ext & 7u, p.xclk_ref_div = 1;
    if (p.xclk_post_div == 4u) p.xclk_ref_div = 3, p.xclk_post_div = 0;
    else if (p.xclk_post_div > 4u) p.xclk_post_div = 0;
    p.mclk_fb_mult = 2, p.mclk_fb_div = pll_r(mmio, kPllMclkFbDiv);
    if (ext & kPllMfbTimes4) {
        p.mclk_fb_mult = 4, p.mclk_fb_div <<= 1;
        if (p.xclk_post_div) --p.xclk_post_div;
    }
    const uint32_t mc = r32(mmio, kRegMemCntl), trp = (mc & 0x300u) >> 8;
    p.page_size = ((mc & 0xc00u) >> 10) + ((mc & 0x1000u) >> 12) + trp + 2u; // xclkpagefaultdelay
    p.ras = ((mc & 0x70000u) >> 16) + trp + 2u;                               // xclkmaxrasdelay
    p.fifo_size = 32;
    const bool big = m->base.vram_bytes > (1u << 20);
    switch (m->ram_type) {
    case 1: p.dsp_loop_latency = big ? 8u : 10u, p.page_size += big ? 2u : 0u; break;       // DRAM
    case 2: case 3: p.dsp_loop_latency = big ? 8u : 9u, p.page_size += big ? 1u : 0u; break; // EDO
    case 4: p.dsp_loop_latency = big ? 10u : 11u, p.page_size += big ? 1u : 0u; break;      // SDRAM
    case 5: p.dsp_loop_latency = 8u, p.page_size += 3u; break;                              // SGRAM
    default: p.dsp_loop_latency = 11u, p.page_size += 3u; break;
    }
    if (p.ras <= p.page_size) p.ras = p.page_size + 1u;
    const uint32_t dsp = r32(mmio, kRegDspConfig);
    if (dsp) p.dsp_loop_latency = (dsp >> 16) & 0xfu;
    if (m->ring)
        usr::KlogLine(*m->ring).s("[mach64] reference ").u(p.ref_khz).s(" kHz, PLL_REF_DIV ").u(p.pll_ref_div).s(", MCLK_FB_DIV ")
            .u(p.mclk_fb_div).s(", memory type ").u(m->ram_type);
}

// VCLK = 2 * ref * fb / (ref_div * post), post 1, 2, 4 or 8 (atyfb aty_valid_pll_ct)
bool pll_vclk(const Mach64Dev* m, uint32_t khz, uint32_t& post, uint32_t& fb) {
    const uint32_t r = m->pll.pll_ref_div;
    if (!r || !khz) return false;
    const uint64_t q = 4ull * r * khz * 1000u / (m->pll.ref_khz * 1000ull);
    if (q < 16u * 8u || q > 255u * 8u) return false;
    post = (q < 128u * 8u) + (q < 64u * 8u) + (q < 32u * 8u);
    fb = static_cast<uint32_t>((uint64_t{r} * khz * kPostDividers[post] + m->pll.ref_khz) / (2ull * m->pll.ref_khz));
    return fb >= 16u && fb <= 255u;
}

// Display FIFO request timing (atyfb aty_dsp_gt)
bool dsp_regs(const Mach64Dev* m, uint32_t vclk_post, uint32_t vclk_fb, uint32_t bpp, uint32_t& config, uint32_t& on_off) {
    const Pll& p = m->pll;
    uint32_t mul = p.mclk_fb_div * kPostDividers[vclk_post], div = vclk_fb * p.xclk_ref_div;
    if (!mul || !div) return false;
    if (bpp >= 8u) div *= bpp >> 2;
    int32_t vshift = 4 - static_cast<int32_t>(p.xclk_post_div);
    while (!((mul | div) & 1u)) mul >>= 1, div >>= 1;
    uint32_t tmp = ((mul * p.fifo_size) << vshift) / div;
    int32_t prec = -5;
    for (; tmp; ++prec) tmp >>= 1;
    if (prec < 0) prec = 0;
    if (prec > static_cast<int32_t>(kDspPrecisionMax)) prec = kDspPrecisionMax;
    const int32_t xshift = 6 - prec;
    vshift += xshift;
    if (vshift < 0 || vshift > 24) return false;
    const uint32_t off = ((mul * (p.fifo_size - 1u)) << vshift) / div - (1u << (vshift - xshift));
    uint32_t on = ((mul << vshift) + div) / div;
    tmp = (p.ras << xshift) + 1u;
    if (on < tmp) on = tmp;
    on = on + tmp * 2u + (p.page_size << xshift);
    tmp = ((1u << (kDspPrecisionMax - prec)) - 1u) >> 1;
    on = (on + tmp) / (tmp + 1u) * (tmp + 1u);
    if (on >= off / (tmp + 1u) * (tmp + 1u)) {
        on = off - (mul << vshift) / div;
        on = on / (tmp + 1u) * (tmp + 1u);
    }
    const uint32_t xclks = ((mul << (vshift + 5)) + div) / div;
    on_off = (on & 0x7ffu) << 16 | (off & 0x7ffu);
    config = static_cast<uint32_t>(prec) << 20 | p.dsp_loop_latency << 16 | (xclks & 0x3fffu);
    return true;
}

// CRTC registers (atyfb aty_var_to_crtc)
bool crtc_regs(const modes::ModeTiming& t, uint32_t depth, uint32_t pitch_px, Display& d) {
    const uint32_t xres = (t.hdisplay + 7u) & ~7u;
    const uint32_t right = t.hsync_start - t.hdisplay, left = t.htotal - t.hsync_end;
    const uint32_t hss = xres + right, hse = hss + (t.hsync_end - t.hsync_start), dly = right & 7u;
    uint32_t h_total = ((hse + dly + left) >> 3) - 1u, h_disp = (xres >> 3) - 1u, h_ss = (hss >> 3) - 1u, h_sw = ((hse >> 3) - 1u) - h_ss;
    if (h_disp > 0xffu || h_ss > 0x1ffu || h_total > 0x1ffu) return false;
    if (h_sw > 0x1fu) h_sw = 0x1f;
    const uint32_t v_disp = t.vdisplay - 1u, v_ss = t.vsync_start - 1u, v_total = t.vtotal - 1u;
    uint32_t v_sw = t.vsync_end - t.vsync_start;
    if (v_disp > 0x7ffu || v_ss > 0x7ffu || v_total > 0x7ffu || pitch_px / 8u > 0x3ffu) return false;
    if (v_sw > 0x1fu) v_sw = 0x1f;
    const uint32_t hpol = (t.flags & modes::kModeNHSync) ? 1u : 0u, vpol = (t.flags & modes::kModeNVSync) ? 1u : 0u;
    d.h_total_disp = h_total | h_disp << 16;
    d.h_sync = (h_ss & 0xffu) | dly << 8 | (h_ss & 0x100u) << 4 | h_sw << 16 | hpol << 21;
    d.v_total_disp = v_total | v_disp << 16;
    d.v_sync = v_ss | v_sw << 16 | vpol << 21;
    d.gen_cntl = kCrtcExtDisp | kCrtcEn | kCrtcVgaLinear | pix_width_of(depth) << kCrtcPixShift;
    if (t.flags & modes::kModeInterlace) d.gen_cntl |= kCrtcInterlace;
    d.mode = t;
    return true;
}

// Byte order of the big-endian (upper) aperture per scanout depth (atyfb: MEM_CNTL bits 26-27)
uint32_t aper_swap_for(uint32_t bpp) { return bpp == 32u ? 4u : bpp == 16u ? 2u : 0u; }

void set_aper_swap(Mach64Dev* m, uint32_t bpp) {
    const uint32_t sel = bpp == 32u ? 2u : bpp == 16u ? 1u : 0u;
    w32(m->mmio, kRegMemCntl, (r32(m->mmio, kRegMemCntl) & ~kAperEndianMask) | sel << kUpperAperShift);
    m->aper_swap = abi::is_big_endian() ? aper_swap_for(bpp) : 0u;
}

// Present screen size and depth, sets the FbDev fields and the parts that follow from them
void apply_screen(Mach64Dev* m, uint32_t w, uint32_t h, uint32_t depth, uint32_t pitch_bytes) {
    hw_wait_idle(&m->base);
    (void)m->base.set_depth(depth);
    m->base.width = w, m->base.height = h, m->base.pitch = pitch_bytes;
    m->base.fb_bytes = static_cast<size_t>(pitch_bytes) * h;
    set_aper_swap(m, m->base.bpp);
    load_dac(m, depth);
    init_2d(m);
    m->ctx_valid = false;
}

bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    if (!(self->depths & depth_bit(depth)) || !width || !height || m->base.hw_lost) return false;
    const uint32_t bpp = depth_bpp(depth), pitch_px = (width + 7u) & ~7u, pitch = pitch_px * bpp / 8u;
    if (static_cast<uint64_t>(pitch) * height > m->base.vram_bytes - 4096u || pitch_px > kMaxPitch) return false;
    const uintptr_t mmio = m->mmio;
    Display d = m->disp;
    if (m->panel) {
        // the panel keeps the timing of its boot mode; the depth and the pitch change
        if (!m->disp.valid || width != m->disp.mode.hdisplay || height != m->disp.mode.vdisplay) return false;
        d.gen_cntl = (d.gen_cntl & ~(7u << kCrtcPixShift)) | pix_width_of(depth) << kCrtcPixShift;
    } else {
        modes::ModeTiming t;
        const modes::EdidInfo* e = m->edid_info.valid ? &m->edid_info : nullptr;
        if (!modes::mode_pick(e, width, height, max_dot_clock(m, bpp), t)) return false;
        if (!crtc_regs(t, depth, pitch_px, d) || !pll_vclk(m, t.clock, d.vclk_post, d.vclk_fb)) return false;
    }
    if (!dsp_regs(m, d.vclk_post, d.vclk_fb, bpp, d.dsp_config, d.dsp_on_off)) return false;
    hw_wait_idle(self);

    const uint32_t keep = r32(mmio, kRegCrtcGenCntl) & (kCrtcLockRegs | kCrtcVsyncIntEn);
    if (!m->panel) {
        w32(mmio, kRegCrtcGenCntl, (d.gen_cntl | keep) & ~kCrtcEn);
        w32(mmio, kRegCrtcHTotalDisp, d.h_total_disp);
        w32(mmio, kRegCrtcHSyncStrtWid, d.h_sync);
        w32(mmio, kRegCrtcVTotalDisp, d.v_total_disp);
        w32(mmio, kRegCrtcVSyncStrtWid, d.v_sync);
        w32(mmio, kRegCrtcVlineCrntVline, 0);
        w32(mmio, kRegCrtcOffPitch, (pitch_px / 8u) << 22);
        // xf86-video-mach64 ATIClockSet, internal PLL
        w8(mmio, kRegClockCntl, static_cast<uint8_t>(kClockSel | kClockStrobe));
        const uint8_t vclk = pll_r(mmio, kPllVclkCntl);
        pll_w(mmio, kPllVclkCntl, static_cast<uint8_t>((vclk & ~3u) | 3u | kPllVclkRst));
        const uint8_t post = pll_r(mmio, kPllVclkPostDiv);
        pll_w(mmio, kPllVclkPostDiv, static_cast<uint8_t>((post & ~(3u << (kClockSel * 2u))) | (d.vclk_post & 3u) << (kClockSel * 2u)));
        const uint8_t ext = pll_r(mmio, kPllExtCntl);
        pll_w(mmio, kPllExtCntl, static_cast<uint8_t>((ext & ~(0x10u << kClockSel)) | (d.vclk_post >> 2) << (4u + kClockSel)));
        pll_w(mmio, kPllVclk0FbDiv + kClockSel, static_cast<uint8_t>(d.vclk_fb));
        pll_w(mmio, kPllVclkCntl, static_cast<uint8_t>(((vclk & ~3u) | 3u) & ~kPllVclkRst));
        delay_ms(m, 5);
    }
    // atyfb aty_set_pll_ct: DSP and memory DLL for the new pixel rate
    const uint8_t dll = (m->chip == Chip::kRageXl || m->chip == Chip::kRageMobility) ? 0x80u : m->ram_type >= 4u ? 0xa6u : 0xa0u;
    pll_w(mmio, kPllDllCntl, dll);
    pll_w(mmio, kPllVfcCntl, 0x1b);
    w32(mmio, kRegDspConfig, d.dsp_config);
    w32(mmio, kRegDspOnOff, d.dsp_on_off);
    delay_ms(m, 10);
    pll_w(mmio, kPllDllCntl, dll);
    delay_ms(m, 10);
    pll_w(mmio, kPllDllCntl, static_cast<uint8_t>(dll | 0x40u));
    delay_ms(m, 10);
    pll_w(mmio, kPllDllCntl, static_cast<uint8_t>(dll & ~0x40u));

    d.gen_cntl |= keep;
    w32(mmio, kRegCrtcGenCntl, d.gen_cntl);
    d.valid = true;
    m->disp = d;
    apply_screen(m, width, height, depth, pitch);
    write_off_pitch(m, 0);
    if (m->cursor_ready) (void)hw_cursor_move(self, 0, 0, false);
    (void)hw_fill_rect(self, 0, pitch_px, 0, 0, width, height, 0);
    hw_wait_idle(self);
    if (m->ring)
        usr::KlogLine(*m->ring).s("[mach64] mode ").u(width).s("x").u(height).s(" depth ").u(depth).s(", ").u(d.mode.clock).s(" kHz");
    return true;
}

bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    if ((vram_off & 7u) || vram_off + m->base.fb_bytes > m->base.vram_bytes) return false;
    // the CRTC takes CRTC_OFF_PITCH at once: wait for the vertical blank
    if (vsync && m->ring) {
        const uint64_t start = usr::clock_us(*m->ring);
        while (!(r32(m->mmio, kRegCrtcIntCntl) & kCrtcVblank) && usr::clock_us(*m->ring) - start < 50000u) {
        }
    }
    write_off_pitch(m, vram_off);
    return true;
}

bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    uint8_t img[1024];
    abi::cursor::encode_2bpp_packed_lsb(argb64x64, img);
    hw_wait_idle(self);
    vram_bytes(m, m->cursor_off, img, sizeof(img), true);
    w32(m->mmio, kRegCurClr0, kCurClrBlack);
    w32(m->mmio, kRegCurClr1, kCurClrWhite);
    m->cursor_hot_x = hot_x, m->cursor_hot_y = hot_y, m->cursor_ready = true;
    return true;
}

// Off-screen parts start later in the image (atyfb atyfb_cursor)
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    const uintptr_t mmio = m->mmio;
    const uint32_t gen = r32(mmio, kRegGenTestCntl);
    if (!visible || !m->cursor_ready) {
        w32(mmio, kRegGenTestCntl, gen & ~kHwCursorEnable);
        return true;
    }
    x -= static_cast<int32_t>(m->cursor_hot_x), y -= static_cast<int32_t>(m->cursor_hot_y);
    const uint32_t xoff = x < 0 ? static_cast<uint32_t>(-x) : 0u, yoff = y < 0 ? static_cast<uint32_t>(-y) : 0u;
    if (xoff >= 64u || yoff >= 64u) {
        w32(mmio, kRegGenTestCntl, gen & ~kHwCursorEnable);
        return true;
    }
    const uint32_t px = x < 0 ? 0u : static_cast<uint32_t>(x), py = y < 0 ? 0u : static_cast<uint32_t>(y);
    w32(mmio, kRegCurOffset, (m->cursor_off >> 3) + (yoff << 1));
    w32(mmio, kRegCurHorzVertOff, yoff << 16 | xoff);
    w32(mmio, kRegCurHorzVertPosn, py << 16 | px);
    w32(mmio, kRegGenTestCntl, gen | kHwCursorEnable);
    return true;
}

// EDID over the I2C port of the Rage Pro family; boards may have DDC on other lines, then the header check fails
bool read_edid(Mach64Dev* m) {
    const uintptr_t mmio = m->mmio;
    w8(mmio, kRegI2cCntl1 + 2, 0x40);   // I2C_SEL
    w8(mmio, kRegI2cCntl0 + 0, 0x2f);   // I2C_CNTL_STAT | I2C_CNTL_HPTR_RST
    i2c::BitBang bb;
    edid_ddc_init(bb, &kDdcOps, reinterpret_cast<void*>(mmio), "mach64 DDC");
    if (!edid_read_all(bb.ad, m->edid) || m->edid.size() < 128u) {
        m->edid.clear();
        if (m->ring) usr::KlogLine(*m->ring).s("[mach64] no EDID on the I2C port");
        return false;
    }
    m->edid_info.valid = modes::edid_parse(m->edid.data(), m->edid.size(), m->edid_info) && m->edid_info.valid;
    if (m->ring) usr::KlogLine(*m->ring).s("[mach64] EDID ").u(static_cast<uint32_t>(m->edid.size())).s(" bytes");
    return true;
}

// The firmware's mode: the screen stays as it is, at scanout offset 0
bool adopt_boot_mode(Mach64Dev* m) {
    const uintptr_t mmio = m->mmio;
    const uint32_t gen = r32(mmio, kRegCrtcGenCntl);
    uint32_t depth = depth_of_pix_width((gen >> kCrtcPixShift) & 7u);
    abi::FbBootInfo bi{};
    const bool boot = m->ring &&
                      usr::ring_call(*m->ring, usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&bi), sizeof(bi), 6, 111)) == 0 &&
                      bi.present && bi.width && bi.height;
    const bool ext = (gen & (kCrtcExtDisp | kCrtcEn)) == (kCrtcExtDisp | kCrtcEn);
    if (m->panel && m->ring) {
        const uint32_t lcd = lcd_r(mmio, kLcdGenCntl);
        m->panel = (lcd & kLcdOn) != 0;
        usr::KlogLine(*m->ring).s(m->panel ? "[mach64] LCD panel active, the boot timing stays" : "[mach64] no active LCD panel");
    }
    if (!ext || !depth || !(m->base.depths & depth_bit(depth))) return false;
    // the timing the CRTC runs, the mode the panel keeps
    Display& d = m->disp;
    d.h_total_disp = r32(mmio, kRegCrtcHTotalDisp), d.h_sync = r32(mmio, kRegCrtcHSyncStrtWid);
    d.v_total_disp = r32(mmio, kRegCrtcVTotalDisp), d.v_sync = r32(mmio, kRegCrtcVSyncStrtWid);
    d.gen_cntl = gen;
    d.mode = modes::ModeTiming{};
    d.mode.hdisplay = static_cast<uint16_t>(((d.h_total_disp >> 16 & 0xffu) + 1u) * 8u);
    d.mode.vdisplay = static_cast<uint16_t>((d.v_total_disp >> 16 & 0x7ffu) + 1u);
    const uint32_t sel = r8(mmio, kRegClockCntl) & 3u;
    d.vclk_post = (pll_r(mmio, kPllVclkPostDiv) >> (sel * 2u) & 3u) | (pll_r(mmio, kPllExtCntl) >> (4u + sel) & 1u) << 2;
    d.vclk_fb = pll_r(mmio, kPllVclk0FbDiv + sel);
    if (m->pll.pll_ref_div)
        d.mode.clock = static_cast<uint32_t>(2ull * m->pll.ref_khz * d.vclk_fb / (m->pll.pll_ref_div * kPostDividers[d.vclk_post]));
    d.valid = true;
    const uint32_t bpp = depth_bpp(depth), off_pitch = r32(mmio, kRegCrtcOffPitch);
    const uint32_t pitch = (off_pitch >> 22) * 8u * bpp / 8u;
    if (!boot && !m->panel) return false;
    if (boot && (bi.width != d.mode.hdisplay || bi.height != d.mode.vdisplay || depth_bpp(depth) != bi.bpp)) {
        if (!m->panel) return false;
    }
    if (static_cast<uint64_t>(pitch) * d.mode.vdisplay > m->base.vram_bytes - 4096u || !pitch) return false;
    apply_screen(m, d.mode.hdisplay, d.mode.vdisplay, depth, pitch);
    write_off_pitch(m, 0);
    if (m->ring)
        usr::KlogLine(*m->ring).s("[mach64] boot mode ").u(d.mode.hdisplay).s("x").u(d.mode.vdisplay).s(" depth ").u(depth);
    return true;
}

} // namespace fb::mach64
