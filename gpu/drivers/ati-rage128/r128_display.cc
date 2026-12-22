// ati-rage128: clocks, CRTC, display FIFO, DAC, hardware cursor and DDC (formulas of xf86-video-r128)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/ati-rage128/r128_internal.h"
#include "common/klog.h"

namespace fb::r128 {

namespace {

constexpr uint32_t kCurLock = 1u << 31, kCurClrBlack = 0, kCurClrWhite = 0xffffffu;
constexpr uint32_t kHSyncPol = 1u << 23, kVSyncPol = 1u << 23, kDacRange = 3, kDacBlanking = 1u << 2;
constexpr uint32_t kDacVgaAdrEn = 1u << 13, kExtDispDis = 7u << 8;
constexpr uint32_t kFpTmdsEn = 1u << 2;
constexpr uint8_t kPostDivSet[8] = {0, 1, 2, 4, 8, 3, 6, 12};
constexpr uint8_t kPostOfCode[8] = {1, 2, 4, 8, 3, 0, 6, 12};
constexpr uint32_t kHSyncFudge[6] = {0x00, 0x12, 0x09, 0x09, 0x06, 0x05};

// The memory specifications of the display FIFO (xf86-video-r128 R128RAM)
struct RamSpec {
    uint8_t ml, mb, trcd, trp, twr, cl, tr2w, rloop;
};
constexpr RamSpec kRam[4] = {
    {4, 4, 3, 3, 1, 3, 1, 16}, // 128-bit SDR SGRAM 1:1
    {4, 8, 3, 3, 1, 3, 1, 17}, // 64-bit SDR SGRAM 1:1
    {4, 4, 1, 2, 1, 2, 1, 16}, // 64-bit SDR SGRAM 2:1
    {4, 4, 3, 3, 2, 3, 1, 16}, // 64-bit DDR SGRAM
};

uint32_t div_round(uint64_t n, uint64_t d) { return d ? static_cast<uint32_t>((n + d / 2u) / d) : 0u; }

uint32_t min_bits(uint32_t v) {
    if (!v) return 1;
    uint32_t bits = 0;
    for (; v; v >>= 1) ++bits;
    return bits;
}

void delay_ms(R128Dev* m, uint32_t ms) {
    if (m->ring) usr::sleep_ms(*m->ring, ms);
    else
        for (uint32_t i = 0; i < ms * 1000u; ++i) (void)r32(m->mmio, kRegCrtcStatus);
}

const RamSpec& ram_spec(const R128Dev* m) {
    switch (m->mem_cntl & 3u) {
    case 0: {
        const uint16_t d = m->device_id;
        const bool wide = d == 0x5446 || d == 0x544c || d == 0x5452 || d == 0x4c45 || d == 0x4c46 || d == 0x4d46 ||
                          d == 0x4d4c || d == 0x5245 || d == 0x5246 || d == 0x5247;
        return kRam[wide ? 0 : 1];
    }
    case 1: return kRam[2];
    case 2: return kRam[3];
    default: return kRam[1];
    }
}

uint32_t depth_of_format(uint32_t f) { return f == 2u ? 8u : f == 3u ? 15u : f == 4u ? 16u : f == 5u ? 24u : f == 6u ? 32u : 0u; }

// The palette as TrueColor ramps at 8 bpp, else gamma identity at the entries the depth indexes
void load_dac(R128Dev* m, uint32_t depth) {
    const uintptr_t mmio = m->mmio;
    const uint32_t dac = r32(mmio, kRegDacCntl);
    w32(mmio, kRegDacCntl, (dac & (kDacRange | kDacBlanking)) | kDacMaskAll | kDacVgaAdrEn | kDac8Bit);
    w8(mmio, kRegPaletteIndex, 0);
    for (uint32_t i = 0; i < 256u; ++i) w32(mmio, kRegPaletteData, dac_ramp(depth, i) & 0xffffffu);
}

// Big-endian hosts: the aperture swaps per pixel size (CONFIG_CNTL APER_0_BIG_ENDIAN_*)
void set_aper_swap(R128Dev* m, uint32_t bpp) {
    if (!abi::is_big_endian()) return;
    const uint32_t sel = bpp == 32u ? 2u : bpp == 16u ? 1u : 0u;
    w32(m->mmio, kRegConfigCntl, (r32(m->mmio, kRegConfigCntl) & ~3u) | sel);
}

// The divider the CRTC uses: PLL_DIV_SEL of CLOCK_CNTL_INDEX
uint32_t boot_vclk10(R128Dev* m) {
    const uint32_t sel = r32(m->mmio, kRegClockCntlIndex) >> kPllDivSelShift & 3u;
    const uint32_t div = pll_r(m->mmio, 4u + sel), post = kPostOfCode[div >> 16 & 7u];
    if (!post || !m->clk.ref_div) return 0;
    return div_round(uint64_t{m->clk.ref_khz / 10u} * (div & kPpllFbMask), uint64_t{m->clk.ref_div} * post);
}

void write_offset(R128Dev* m, uint32_t off) {
    w32(m->mmio, kRegCrtcOffset, off);
    w32(m->mmio, kRegCrtcOffsetCntl, 0);
}

// Present screen size and depth, sets the FbDev fields and the parts that follow from them
void apply_screen(R128Dev* m, uint32_t w, uint32_t h, uint32_t depth, uint32_t pitch_bytes) {
    hw_wait_idle(&m->base);
    (void)m->base.set_depth(depth);
    m->base.width = w, m->base.height = h, m->base.pitch = pitch_bytes;
    m->base.fb_bytes = static_cast<size_t>(pitch_bytes) * h;
    set_aper_swap(m, m->base.bpp);
    load_dac(m, depth);
    init_2d(m);
    m->ctx_valid = false;
}

// R128RestorePLLRegisters: PPLL_DIV_3 through the atomic update, VCLK from the CPU clock meanwhile
void program_ppll(R128Dev* m, uint32_t fb, uint32_t code) {
    const uintptr_t mmio = m->mmio;
    auto wait_update = [&] {
        for (uint32_t i = 0; i < 100000u && (pll_r(mmio, kPllPpllRefDiv) & kPpllAtomicUpdateR); ++i) {
        }
    };
    auto write_update = [&] {
        wait_update();
        pll_w(mmio, kPllPpllRefDiv, pll_r(mmio, kPllPpllRefDiv) | kPpllAtomicUpdateW);
    };
    pll_w(mmio, kPllVclkEcpCntl, pll_r(mmio, kPllVclkEcpCntl) & ~kVclkSrcMask);
    pll_w(mmio, kPllPpllCntl, pll_r(mmio, kPllPpllCntl) | kPpllReset | kPpllAtomicUpdateEn | kPpllVgaAtomicUpdateEn);
    w32(mmio, kRegClockCntlIndex, r32(mmio, kRegClockCntlIndex) | 3u << kPllDivSelShift);
    pll_w(mmio, kPllPpllRefDiv, (pll_r(mmio, kPllPpllRefDiv) & ~kPpllRefDivMask) | m->clk.ref_div);
    pll_w(mmio, kPllPpllDiv3, (pll_r(mmio, kPllPpllDiv3) & ~(kPpllFbMask | kPpllPostMask)) | fb | code << 16);
    write_update();
    wait_update();
    pll_w(mmio, kPllHtotalCntl, 0);
    pll_w(mmio, kPllPpllCntl, pll_r(mmio, kPllPpllCntl) & ~(kPpllReset | 2u | kPpllAtomicUpdateEn | kPpllVgaAtomicUpdateEn));
    delay_ms(m, 5);
    pll_w(mmio, kPllVclkEcpCntl, (pll_r(mmio, kPllVclkEcpCntl) & ~kVclkSrcMask) | kVclkSrcPpll);
}

// Flat panels: FP_GEN_CNTL on the Pro, the LVDS transmitter on the Mobility
bool panel_active(R128Dev* m) {
    if (m->chip == Chip::kMobility) return (r32(m->mmio, kRegLvdsGenCntl) & kLvdsOn) != 0u;
    if (m->chip == Chip::kPro) return (r32(m->mmio, kRegFpGenCntl) & (kFpFpon | kFpTmdsEn)) != 0u;
    return false;
}

uint32_t ddc_read(void* io, uint32_t reg) { return r32(reinterpret_cast<uintptr_t>(io), reg); }
void ddc_write(void* io, uint32_t reg, uint32_t v) { w32(reinterpret_cast<uintptr_t>(io), reg, v); }

} // namespace

uint32_t crtc_format(uint32_t depth) {
    return depth == 8 ? 2u : depth == 15 ? 3u : depth == 16 ? 4u : depth == 24 ? 5u : depth == 32 ? 6u : 0u;
}

// Reference divider and XCLK as the firmware left them (R128GetPLLParameters without a BIOS table)
void clocks_init(R128Dev* m) {
    Clocks& c = m->clk;
    c.ref_div = pll_r(m->mmio, kPllPpllRefDiv) & kPpllRefDivMask;
    if (!c.ref_div) c.ref_div = 65;
    const uint32_t fbdiv = pll_r(m->mmio, kPllXMpllRefFbDiv), post = kPostDivSet[pll_r(m->mmio, kPllXclkCntl) & 7u];
    const uint32_t nx = fbdiv >> 8 & 0xffu, mm = fbdiv & 0xffu;
    c.xclk_khz = nx && mm && post ? div_round(uint64_t{2u} * nx * c.ref_khz, uint64_t{mm} * post) : 103000u;
    if (m->ring) usr::KlogLine(*m->ring).s("[r128] reference divider ").u(c.ref_div).s(", XCLK ").u(c.xclk_khz).s(" kHz");
}

// R128InitCrtcRegisters
bool crtc_regs(const modes::ModeTiming& t, uint32_t depth, uint32_t pitch_px, bool fp, Display& d) {
    const uint32_t format = crtc_format(depth);
    if (!format || !t.htotal || !t.vtotal) return false;
    const uint32_t fudge = fp ? (format == 1u ? 0x12u : format == 2u ? 0x11u : format <= 4u ? 9u : 5u) : kHSyncFudge[format - 1u];
    d.mode = t;
    d.gen_cntl = kCrtcExtDisp | kCrtcEn | format << kCrtcPixShift;
    if (!fp && (t.flags & modes::kModeInterlace)) d.gen_cntl |= kCrtcInterlace;
    d.h_total_disp = ((t.htotal / 8u - 1u) & 0xffffu) | (t.hdisplay / 8u - 1u) << 16;
    uint32_t hw = (t.hsync_end - t.hsync_start) / 8u;
    hw = hw ? (hw > 0x3fu ? 0x3fu : hw) : 1u;
    d.h_sync = ((t.hsync_start - 8u + fudge) & 0xfffu) | hw << 16 | ((t.flags & modes::kModeNHSync) ? kHSyncPol : 0u);
    d.v_total_disp = ((t.vtotal - 1u) & 0xffffu) | (t.vdisplay - 1u) << 16;
    uint32_t vw = t.vsync_end - t.vsync_start;
    vw = vw ? (vw > 0x1fu ? 0x1fu : vw) : 1u;
    d.v_sync = ((t.vsync_start - 1u) & 0xfffu) | vw << 16 | ((t.flags & modes::kModeNVSync) ? kVSyncPol : 0u);
    d.pitch = pitch_px / 8u;
    return true;
}

// R128InitDDARegisters: when the display FIFO asks for memory; false where the memory cannot feed the pixel rate
bool dda_regs(const R128Dev* m, uint32_t vclk10, uint32_t bpp, uint32_t& config, uint32_t& on_off) {
    const RamSpec& r = ram_spec(m);
    const uint32_t xclk10 = m->clk.xclk_khz / 10u;
    if (!vclk10 || !xclk10) return false;
    const uint32_t per = div_round(uint64_t{xclk10} * 128u, uint64_t{vclk10} * bpp);
    const uint32_t prec = min_bits(per) + 1u;
    if (prec > 11u) return false;
    const uint32_t precise = div_round((uint64_t{xclk10} * 128u) << (11u - prec), uint64_t{vclk10} * bpp);
    const uint32_t roff = precise * (32u - 4u);
    const uint32_t trcd = r.trcd > 2u ? r.trcd - 2u : 0u;
    const uint32_t ron = (4u * r.mb + 3u * trcd + 2u * r.trp + r.twr + r.cl + r.tr2w + per) << (11u - prec);
    if (ron + r.rloop >= roff || roff > 0xffffu) return false;
    config = precise | prec << 16 | uint32_t{r.rloop} << 20;
    on_off = ron << 16 | roff;
    return true;
}

bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    if (!(self->depths & depth_bit(depth)) || !width || !height || m->base.hw_lost) return false;
    const uint32_t bpp = depth_bpp(depth), pitch_px = (width + 7u) & ~7u, pitch = pitch_px * bpp / 8u;
    if (static_cast<uint64_t>(pitch) * height > m->base.vram_bytes || pitch_px > kMaxPitch) return false;
    const uintptr_t mmio = m->mmio;
    Display d = m->disp;
    uint32_t vclk10 = 0;
    if (m->panel) {
        // the panel keeps the timing of its boot mode; the depth and the pitch change
        if (!m->disp.valid || width != m->disp.mode.hdisplay || height != m->disp.mode.vdisplay) return false;
        d.gen_cntl = (d.gen_cntl & ~(7u << kCrtcPixShift)) | crtc_format(depth) << kCrtcPixShift;
        d.pitch = pitch_px / 8u;
        vclk10 = boot_vclk10(m);
        if (!dda_regs(m, vclk10, bpp, d.dda_config, d.dda_on_off)) return false;
    } else {
        // the fastest mode whose pixels the memory can feed
        const modes::EdidInfo* e = m->edid_info.valid ? &m->edid_info : nullptr;
        uint32_t max_khz = m->clk.vco_max;
        for (uint32_t tries = 0;; ++tries) {
            modes::ModeTiming t;
            amd_common::LegacyPll p;
            if (tries == 16u || !modes::mode_pick(e, width, height, max_khz, t)) return false;
            if (!crtc_regs(t, depth, pitch_px, false, d)) return false;
            if (!amd_common::legacy_ppll(m->clk.ref_khz, m->clk.ref_div, t.clock, m->clk.vco_min, m->clk.vco_max, 4u, kPpllFbMask, p))
                return false;
            const uint32_t post = kPostOfCode[p.code & 7u];
            vclk10 = div_round(uint64_t{m->clk.ref_khz / 10u} * p.fb, uint64_t{m->clk.ref_div} * post);
            if (dda_regs(m, vclk10, bpp, d.dda_config, d.dda_on_off)) {
                d.ppll_fb = p.fb, d.ppll_code = p.code;
                break;
            }
            if (t.clock <= 1u) return false;
            max_khz = t.clock - 1u;
        }
    }
    hw_wait_idle(self);

    // blank, then the FIFO, the CRTC and the clock (R128RestoreMode order)
    const uint32_t ext = r32(mmio, kRegCrtcExtCntl);
    w32(mmio, kRegCrtcExtCntl, ext | kExtDispDis);
    w32(mmio, kRegDdaConfig, d.dda_config);
    w32(mmio, kRegDdaOnOff, d.dda_on_off);
    const uint32_t keep = r32(mmio, kRegCrtcGenCntl) & kCrtcCurEn;
    w32(mmio, kRegCrtcGenCntl, d.gen_cntl | keep);
    if (!m->panel) {
        w32(mmio, kRegCrtcHTotalDisp, d.h_total_disp);
        w32(mmio, kRegCrtcHSyncStrtWid, d.h_sync);
        w32(mmio, kRegCrtcVTotalDisp, d.v_total_disp);
        w32(mmio, kRegCrtcVSyncStrtWid, d.v_sync);
    }
    write_offset(m, 0);
    w32(mmio, kRegCrtcPitch, d.pitch);
    if (!m->panel) program_ppll(m, d.ppll_fb, d.ppll_code);
    w32(mmio, kRegCrtcExtCntl, ((ext & ~kExtDispDis) | kVgaAtiLinear | kXcrtCntEn | kCrtcCrtOn));

    d.valid = true;
    m->disp = d;
    apply_screen(m, width, height, depth, pitch);
    if (m->cursor_ready) (void)hw_cursor_move(self, 0, 0, false);
    (void)hw_fill_rect(self, 0, pitch_px, 0, 0, width, height, 0);
    hw_wait_idle(self);
    if (m->ring)
        usr::KlogLine(*m->ring).s("[r128] mode ").u(width).s("x").u(height).s(" depth ").u(depth).s(", ").u(vclk10 * 10u).s(" kHz");
    return true;
}

// The CRTC reads 24 bit pixels from multiples of 24 bytes only (R128InitCrtcBase)
bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    const uint32_t align = m->base.bpp == 24u ? 24u : 8u;
    if ((vram_off % align) || vram_off + m->base.fb_bytes > m->base.vram_bytes) return false;
    // CRTC_OFFSET is taken at once: wait for the vertical blank
    if (vsync && m->ring) {
        const uint64_t start = usr::clock_us(*m->ring);
        while (!(r32(m->mmio, kRegCrtcStatus) & kCrtcVblankSave) && usr::clock_us(*m->ring) - start < 50000u) {
        }
        w32(m->mmio, kRegCrtcStatus, kCrtcVblankSave);
    }
    write_offset(m, vram_off);
    return true;
}

bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    uint8_t img[kCursorBytes];
    abi::cursor::encode_2bpp_and_xor_msb(argb64x64, img);
    hw_wait_idle(self);
    vram_bytes(m, m->cursor_off, img, sizeof(img), true);
    w32(m->mmio, kRegCurClr0, kCurClrBlack);
    w32(m->mmio, kRegCurClr1, kCurClrWhite);
    m->cursor_hot_x = hot_x, m->cursor_hot_y = hot_y, m->cursor_ready = true;
    return true;
}

// Off-screen parts start later in the image (r128_crtc_set_cursor_position)
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    const uintptr_t mmio = m->mmio;
    const uint32_t gen = r32(mmio, kRegCrtcGenCntl);
    x -= static_cast<int32_t>(m->cursor_hot_x), y -= static_cast<int32_t>(m->cursor_hot_y);
    const uint32_t xoff = x < 0 ? static_cast<uint32_t>(-x) : 0u, yoff = y < 0 ? static_cast<uint32_t>(-y) : 0u;
    if (!visible || !m->cursor_ready || xoff >= 64u || yoff >= 64u) {
        w32(mmio, kRegCrtcGenCntl, gen & ~kCrtcCurEn);
        return true;
    }
    uint32_t py = y < 0 ? 0u : static_cast<uint32_t>(y);
    if (m->disp.gen_cntl & kCrtcInterlace) py /= 2u;
    else if (m->disp.gen_cntl & kCrtcDblScan) py *= 2u;
    const uint32_t px = x < 0 ? 0u : static_cast<uint32_t>(x);
    w32(mmio, kRegCurHorzVertOff, kCurLock | xoff << 16 | yoff);
    w32(mmio, kRegCurHorzVertPosn, kCurLock | px << 16 | py);
    w32(mmio, kRegCurOffset, m->cursor_off + yoff * 16u);
    w32(mmio, kRegCrtcGenCntl, gen | kCrtcCurEn);
    return true;
}

// GPIO_MONID: the VGA port (clock on pin 2, or 3 with CRTC2), then the DVI port, data on pin 0 and clock on 3
bool read_edid(R128Dev* m) {
    struct Port {
        uint32_t sda, scl;
        const char* name;
    };
    const Port ports[2] = {{1u, m->crtc2 ? 3u : 2u, "r128 VGA DDC"}, {0u, 3u, "r128 DVI DDC"}};
    for (const Port& p : ports) {
        amd_common::GpioPinDdc pins{ddc_read, ddc_write, reinterpret_cast<void*>(m->mmio), kRegGpioMonid, p.sda, p.scl};
        amd_common::gpio_pin_ddc_begin(pins);
        i2c::BitBang bb;
        edid_ddc_init(bb, &amd_common::kGpioPinDdcOps, &pins, p.name);
        const bool ok = edid_read_all(bb.ad, m->edid) && m->edid.size() >= 128u;
        amd_common::gpio_pin_ddc_end(pins);
        if (!ok) {
            m->edid.clear();
            continue;
        }
        m->edid_info.valid = modes::edid_parse(m->edid.data(), m->edid.size(), m->edid_info) && m->edid_info.valid;
        if (m->ring) usr::KlogLine(*m->ring).s("[r128] EDID ").u(static_cast<uint32_t>(m->edid.size())).s(" bytes on ").s(p.name);
        return true;
    }
    if (m->ring) usr::KlogLine(*m->ring).s("[r128] no EDID");
    return false;
}

// The firmware's mode: the screen stays as it is, at scanout offset 0
bool adopt_boot_mode(R128Dev* m) {
    const uintptr_t mmio = m->mmio;
    const uint32_t gen = r32(mmio, kRegCrtcGenCntl);
    const uint32_t depth = depth_of_format(gen >> kCrtcPixShift & 7u);
    abi::FbBootInfo bi{};
    const bool boot = m->ring &&
                      usr::ring_call(*m->ring, usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&bi), sizeof(bi), 6, 111)) == 0 &&
                      bi.present && bi.width && bi.height;
    m->panel = panel_active(m);
    if (m->panel && m->ring) usr::KlogLine(*m->ring).s("[r128] flat panel active, the boot timing stays");
    const bool on = (gen & (kCrtcExtDisp | kCrtcEn)) == (kCrtcExtDisp | kCrtcEn);
    if (!on || !depth || !(m->base.depths & depth_bit(depth))) return false;
    Display& d = m->disp;
    d.h_total_disp = r32(mmio, kRegCrtcHTotalDisp), d.h_sync = r32(mmio, kRegCrtcHSyncStrtWid);
    d.v_total_disp = r32(mmio, kRegCrtcVTotalDisp), d.v_sync = r32(mmio, kRegCrtcVSyncStrtWid);
    d.gen_cntl = gen & ~kCrtcCurEn;
    d.pitch = r32(mmio, kRegCrtcPitch) & 0x3ffu;
    d.dda_config = r32(mmio, kRegDdaConfig), d.dda_on_off = r32(mmio, kRegDdaOnOff);
    d.mode = modes::ModeTiming{};
    d.mode.hdisplay = static_cast<uint16_t>(((d.h_total_disp >> 16 & 0x1ffu) + 1u) * 8u);
    d.mode.vdisplay = static_cast<uint16_t>((d.v_total_disp >> 16 & 0x7ffu) + 1u);
    d.mode.clock = boot_vclk10(m) * 10u;
    d.valid = true;
    const uint32_t bpp = depth_bpp(depth), pitch = d.pitch * 8u * bpp / 8u;
    if (!boot && !m->panel) return false;
    if (boot && (bi.width != d.mode.hdisplay || bi.height != d.mode.vdisplay || bpp != bi.bpp) && !m->panel) return false;
    if (!pitch || static_cast<uint64_t>(pitch) * d.mode.vdisplay > m->base.vram_bytes) return false;
    apply_screen(m, d.mode.hdisplay, d.mode.vdisplay, depth, pitch);
    write_offset(m, 0);
    if (m->ring) usr::KlogLine(*m->ring).s("[r128] boot mode ").u(d.mode.hdisplay).s("x").u(d.mode.vdisplay).s(" depth ").u(depth);
    return true;
}

} // namespace fb::r128
