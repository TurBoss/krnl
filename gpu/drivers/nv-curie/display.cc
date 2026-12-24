// NVIDIA GeForce FX (NV30, Rankine) to GeForce 7 (NV40, Curie): head A on the VGA CRTC with the extended registers,
// VPLL, DAC and on-chip TMDS routing from the DCB, EDID, scanout, the 64x64 ARGB cursor
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Register values follow nouveau dispnv04 (crtc.c nv_crtc_mode_set_regs/calc_state_ext, hw.c nv_load_state_ext/ramdac,
// dac.c, dfp.c, cursor.c) and nouveau_bios.c run_tmds_table; register names envytools rnndb.

#include "drivers/nv-curie/curie_internal.h"

#include "common/klog.h"
#include "drivers/common/edid.h"
#include "drivers/common/vga_crtc.h"
#include "drivers/common/vga_io.h"
#include "drivers/nv-common/ddc.h"
#include "drivers/nv-common/init.h"
#include "drivers/nv-common/nv04_vga.h"
#include "drivers/nv-common/pll.h"

namespace fb::curie {

namespace {

uint8_t vga_in(void* ctx, uintptr_t off) { return static_cast<CurieDev*>(ctx)->mmio.rd8(static_cast<uint32_t>(nv04::vga_window(off))); }
void vga_out(void* ctx, uintptr_t off, uint8_t v) { static_cast<CurieDev*>(ctx)->mmio.wr8(static_cast<uint32_t>(nv04::vga_window(off)), v); }

constexpr uint32_t kRamdacDacClk = 0x68052c, kDacClkSel = 1;
constexpr uint32_t kTgOn = kTgDispenPos | kTgHsyncPos | kTgVsyncPos;
constexpr uint32_t kTgOff = 2u << 28 | 2u << 4 | 2u; // DISPEN, HSYNC and VSYNC disabled
constexpr uint8_t kCrLcd = 0x33, kLcdRouteMask = 0x3b;

const nv::DcbOutput& outp(const CurieDev* d) { return d->outs[static_cast<size_t>(d->outp)]; }
bool digital(const CurieDev* d) { return d->outp >= 0 && outp(d).type == nv::kDcbTmds; }

// nv04_dac_output_offset(): DAC registers of OR C are 0x68 further, those of OR B one head further
uint32_t dac_offset(uint8_t or_mask) { return ((or_mask & 0xc) ? 0x68u : 0u) + ((or_mask & 0xa) ? 0x2000u : 0u); }
uint32_t tmds_ramdac(uint8_t or_mask) { return (or_mask & 4u) ? 0x2000u : 0u; }

void tmds_wr(CurieDev* d, uint8_t or_mask, uint32_t link, uint8_t addr, uint8_t v) {
    const uint32_t r = tmds_ramdac(or_mask) + link * 8;
    wr(d, kRamdacFpTmdsData + r, v);
    wr(d, kRamdacFpTmdsCtrl + r, addr);
}

// The scripts of the BIT 'T' table by pixel clock (clkcmptable): the first entry the clock reaches, in 10 kHz steps
uint16_t tmds_script(const CurieDev* d, uint8_t or_mask, uint32_t khz) {
    const nv::Bios& b = d->bios;
    nv::BitEntry e;
    if (!bit_entry(b, 'T', e) || e.length != 2) return 0;
    const uint16_t t = b.rd16(e.offset);
    if (!t || b.rd8(t) != 0x11) return 0;
    const uint16_t cmp = b.rd16(t + (__builtin_ctz(or_mask) ? 13u : 11u));
    if (!cmp) return 0;
    for (uint32_t i = 0; i < 0x4000; i += 4) {
        const uint16_t clk = b.rd16(cmp + i);
        if (khz >= clk * 10u) return b.rd16(cmp + i + 2);
        if (!clk) break;
    }
    return 0;
}

// run_tmds_table(): on-chip TMDS scripts with the head binding of SEL_CLK kept, then nv04_dfp_bind_head()
void run_tmds(CurieDev* d, uint32_t khz) {
    const nv::DcbOutput& o = outp(d);
    const bool dl = khz >= 165000;
    if (const uint16_t script = tmds_script(d, o.or_mask, khz)) {
        const uint32_t bind = rd(d, kRamdacSelClk) & 0x50000u;
        vga_of(d).cr(0x44, 0);
        nv::InitArgs a;
        a.outp = &o, a.or_id = __builtin_ctz(o.or_mask), a.link = o.link, a.head = 0;
        if (!nv::bios_init_run(*d, d->bios, script, a)) d->log("TMDS script aborted");
        wr(d, kRamdacSelClk, (rd(d, kRamdacSelClk) & ~0x50000u) | bind);
    } else {
        d->log("no TMDS script for this clock");
    }
    uint8_t tmds04 = (o.or_mask & 4u) ? 0x88 : 0x80; // head A on RAMDAC 0
    tmds_wr(d, o.or_mask, 0, 0x04, tmds04);
    if (dl) tmds_wr(d, o.or_mask, 1, 0x04, static_cast<uint8_t>(tmds04 ^ 0x08));
}

// Highest pixel clock of the output: the DCB limit of a DAC, single or dual link TMDS
uint32_t max_clock(const CurieDev* d) {
    if (d->outp < 0) return 350000;
    const nv::DcbOutput& o = outp(d);
    if (o.type == nv::kDcbTmds) return o.duallink ? 330000 : 165000;
    return o.crt_maxfreq ? o.crt_maxfreq : 350000;
}

// CalcVClock2Stage() of xf86-video-nv for boards without VBIOS: second stage fixed at x4, VCO 400 to 1000 MHz
uint32_t vpll_fallback(uint32_t khz, uint32_t crystal, uint32_t& pll) {
    uint32_t best = ~0u, out = 0;
    for (uint32_t p = 0; p <= 6; ++p) {
        const uint32_t f = khz << p;
        if (f < 400000 || f > 1000000) continue;
        for (uint32_t m = 1; m <= 13; ++m) {
            const uint32_t n = f * m / (crystal << 2);
            if (n < 5 || n > 255) continue;
            const uint32_t got = (crystal << 2) * n / m >> p, delta = got > khz ? got - khz : khz - got;
            if (delta < best) best = delta, out = got, pll = p << 16 | n << 8 | m;
        }
    }
    return out;
}

// The VPLL of head A: limits and coefficients from the VBIOS, single stage on NV41 and later where VCO1 reaches the
// clock at half its range (nv_crtc_calc_state_ext)
bool set_vpll(CurieDev* d, uint32_t khz) {
    nv::PllLimits l;
    if (!d->bios.data.empty() && nv::pll_limits(d->bios, d->ops->pll_map, 0x680508, d->crystal, l)) {
        if (d->chipset > 0x40 && khz <= l.vco1.max / 2) l.vco2 = nv::PllVco{};
        // C51 can feed VPLL1 from a spread spectrum source (nvbios_pll_parse)
        if (d->bios.chip == 0x51 && (rd(d, kRamdacSelClk) & 0x20u)) l.refclk = vga_of(d).cr(0x27) < 0xa3 ? 200000 : 25000;
        return nv::pll_prog_nv04(*d, d->bios, l, khz);
    }
    uint32_t pll = 0;
    if (!vpll_fallback(khz, d->crystal, pll)) return false;
    wr(d, kRamdac580, rd(d, kRamdac580) & 0xeffffeffu);
    wr(d, kPramdacVpll, pll), wr(d, kRamdacVpllB, 0x80000401);
    return true;
}

void set_vblank_start(vga::Crtc& c, uint32_t v) {
    c.vblank_start = v;
    c.r[0x15] = static_cast<uint8_t>(v);
    c.r[0x07] = static_cast<uint8_t>((c.r[0x07] & ~0x08u) | (v >> 8 & 1u) << 3);
    c.r[0x09] = static_cast<uint8_t>((c.r[0x09] & ~0x20u) | (v >> 9 & 1u) << 5);
}

// nv04_dfp_disable(): the FP timing generator off before the CRTC changes, the CRTC back on the DAC path
void dfp_disable(CurieDev* d, const vga::Io& io) {
    if (rd(d, kRamdacFpTgCtrl) & kTgOn) {
        wr(d, kRamdacFpTgCtrl, kTgOff);
        sleep_ms(d, 50);
    }
    io.cr(kCrLcd, static_cast<uint8_t>(io.cr(kCrLcd) & ~kLcdRouteMask));
}

// DACCLK of the DAC on head A, the other analog outputs on head B (nv04_dac_mode_set)
void route_dac(CurieDev* d) {
    const nv::DcbOutput& o = outp(d);
    for (const nv::DcbOutput& x : d->outs) {
        if (x.type != nv::kDcbAnalog || &x == &o) continue;
        const uint32_t r = kRamdacDacClk + dac_offset(x.or_mask);
        wr(d, r, (rd(d, r) & ~0x100u) | 1u << 8);
    }
    if (o.type == nv::kDcbAnalog) wr(d, kRamdacDacClk + dac_offset(o.or_mask), kDacClkSel);
}

// The FP timing generator of a digital output on the mode itself: the monitor gets the timing it listed
void set_fp(CurieDev* d, const modes::ModeTiming& m) {
    const uint32_t porch = d->min_front_porch;
    const uint32_t crtc = uint32_t{m.hsync_start} - m.hdisplay >= porch ? m.hdisplay : m.hsync_start - porch - 1u;
    const uint32_t h[7] = {m.hdisplay - 1u, m.htotal - 1u, crtc, m.hsync_start - 1u, m.hsync_end - 1u, 0, m.hdisplay - 1u};
    const uint32_t v[7] = {m.vdisplay - 1u, m.vtotal - 1u, m.vtotal - 6u, m.vsync_start - 1u, m.vsync_end - 1u, 0, m.vdisplay - 1u};
    for (uint32_t i = 0; i < 7; ++i) wr(d, kRamdacFpVert + 4 * i, v[i]), wr(d, kRamdacFpHoriz + 4 * i, h[i]);
    uint32_t tg = kTgDispenPos | (rd(d, kRamdacFpTgCtrl) & (1u << 26 | kTgReadProg)) | kTgModeCenter;
    if (m.flags & modes::kModePVSync) tg |= kTgVsyncPos;
    if (m.flags & modes::kModePHSync) tg |= kTgHsyncPos;
    if (rd(d, kPextdevBoot0) & 0x8000u) tg |= kTgWidth12; // STRAP_FP_IFACE_12BIT
    if (m.clock > 165000) tg |= 8u << 28;
    d->fp_control = tg;
    wr(d, kRamdacFpTgCtrl, tg);
    wr(d, kRamdacFpDebug0, kFpDbgYround | kFpDbgXround | kFpDbgYbilinear | kFpDbgXbilinear | kFpDbgTmds | kFpDbgYscale | kFpDbgXscale);
    wr(d, kRamdacFpDebug1, 0), wr(d, kRamdacFpDebug2, 0), wr(d, kRamdacFpMargin, 0);
}

// The cursor registers point at the cursor area; CR31 bit 0 shows it. NV40 latches them with a cursor position write.
void cursor_regs(CurieDev* d, const vga::Io& io) {
    const uint32_t off = d->cursor_off;
    io.cr(0x30, static_cast<uint8_t>(0x80u | (off >> 17 & 0x7fu)));
    io.cr(0x31, static_cast<uint8_t>((off >> 11 & 0x3fu) << 2 | (d->cursor_on ? 1u : 0u)));
    io.cr(0x2f, static_cast<uint8_t>(off >> 24));
    wr(d, kRamdacCursorPos, rd(d, kRamdacCursorPos));
}

bool curie_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    CurieDev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth))) return false;
    const uint32_t cpp = depth_bpp(depth) / 8, pitch = (width * cpp + 63u) & ~63u;
    const bool dig = digital(d);
    modes::ModeTiming m;
    const modes::EdidInfo* edid = d->edid_info.valid ? &d->edid_info : nullptr;
    if (!modes::mode_pick(edid, width, height, max_clock(d), m) || m.flags & modes::kModeInterlace) return false;
    if (uint64_t{pitch} * height > vram_usable(d) || pitch / 8 > 0xfff) return false;
    modes::ModeTiming t = m;
    if (dig) { // the CRTC syncs at the end of the frame, the FP timing generator makes the real ones (nv_crtc_mode_set_vga)
        t.hsync_start = static_cast<uint16_t>(m.htotal - 80u), t.hsync_end = static_cast<uint16_t>(m.htotal - 56u);
        t.vsync_start = static_cast<uint16_t>(m.vtotal - 5u), t.vsync_end = static_cast<uint16_t>(m.vtotal - 4u);
    }
    vga::Crtc c;
    if (!vga::crtc_from_mode(t, pitch / 8, c) || c.vtotal > 0xfff || c.htotal > 0x1ff) return false;
    if (dig) set_vblank_start(c, m.vtotal - 5u);
    curie_wait_idle(self);

    const vga::Io io = vga_of(d);
    nv04::unlock(io, false, true);
    io.cr(0x44, 0); // head A owns the VGA ports
    io.screen_off(true);
    dfp_disable(d, io);
    // NV40 needs SEL_CLK before the VPLL (nv_crtc_mode_set): no PLL bound to a head by it, on-chip TMDS of head A
    wr(d, kRamdacSelClk, rd(d, kRamdacSelClk) & ~0x50000u);
    if (!set_vpll(d, m.clock)) {
        io.screen_off(false);
        return false;
    }
    const nv04::CrtcExt ext = nv04::crtc_ext(c);

    // nv_load_state_ext()
    wr(d, kPcrtcEngineCtrl, kCrtcFselI2c);
    wr(d, kPvideoStop, 1), wr(d, kPvideoIntrEn, 0), wr(d, kPvideoOffset, 0), wr(d, kPvideoOffset + 4, 0);
    wr(d, kPvideoLimit, d->vram - 1), wr(d, kPvideoLimit + 4, d->vram - 1);
    wr(d, kPvideoUvLimit, d->vram - 1), wr(d, kPvideoUvLimit + 4, d->vram - 1);
    wr(d, kPbusPowerCtrl2, 0);
    wr(d, kPcrtcCursor, kCursorCfg);
    wr(d, kPcrtc830, m.vdisplay - 3u), wr(d, kPcrtc834, m.vdisplay - 1u);
    wr(d, kPcrtcGpioExt, rd(d, kPcrtcGpioExt));
    if (is_nv40(d)) wr(d, kPcrtc850, rd(d, kPcrtc850)), wr(d, kRamdac900, rd(d, kRamdac900) | 0x10000u);
    wr(d, kPcrtcConfig, kCrtcCfgStartHsync10);

    nv04::load_std(io, c);
    io.cr(0x19, ext.repaint0);
    io.cr(0x1a, width < 1280 ? 0x04 : 0x00);
    io.cr(0x25, ext.screen);
    io.cr(0x28, static_cast<uint8_t>((cpp == 4 ? 3u : cpp) | (dig ? 0x80u : 0u)));
    uint8_t lcd = static_cast<uint8_t>(io.cr(kCrLcd) & ~kLcdRouteMask);
    if (dig) lcd |= 0x3 | 0x8; // on-chip TMDS on head A
    io.cr(kCrLcd, lcd);
    io.cr(0x2d, ext.horiz);
    io.cr(0x1c, static_cast<uint8_t>(io.cr(0x1c) & ~0x20u));
    // FIFO burst and low water mark: nouveau_calc_arb() nv20_update_arb, C51 by its PCI ID
    const bool c51 = (d->pci_device & 0xfff0u) == 0x0240 || (d->pci_device & 0xfff0u) == 0x03d0;
    const uint32_t burst = c51 ? 128 : 4, lwm = c51 ? 0x480 : (2048 - 512) >> 3;
    io.cr(0x1b, static_cast<uint8_t>(burst)), io.cr(0x20, static_cast<uint8_t>(lwm)), io.cr(0x47, static_cast<uint8_t>(lwm >> 8));
    io.cr(0x9f, 0x01);
    cursor_regs(d, io);
    io.cr(0x39, 0xff);
    io.cr(0x3b, dig ? 0x88 : 0x22);
    io.cr(0x41, ext.extra);
    io.cr(0x4b, static_cast<uint8_t>(io.cr(0x4b) | 0x80u));
    io.cr(0x52, static_cast<uint8_t>(d->cr52_boot + 4u)); // TV out latency of head A
    io.cr(0x42, static_cast<uint8_t>((io.cr(0x42) & ~0x40u) | ((pitch / 8) >> 11 & 1u) << 6));
    io.cr(0x53, 0), io.cr(0x54, 0), io.cr(0x59, 0);
    if (is_nv40(d)) io.cr(0x85, 0xff), io.cr(0x86, 0x01);

    // nv_load_state_ramdac()
    wr(d, kRamdacCursync, 1u << 25);
    uint32_t pllsel = kPllSelVpll1;
    if (is_nv40(d)) pllsel |= kPllSelUseVpll2;
    if (d->chipset < 0x41) pllsel |= kPllSelProgMpll | kPllSelProgNvpll;
    wr(d, kPramdacPllSel, pllsel);
    wr(d, kPramdacGeneral, kGenBpc8 | kGenVgaState | kGenPixmix | (depth == 16 ? kGenAltMode : 0u) | kGenPipeLong);
    wr(d, kRamdac630, 0), wr(d, kRamdacTvSetup, 0);
    if (dig) set_fp(d, m);
    wr(d, kRamdac8c0, 0x100);
    if (is_nv40(d)) wr(d, kRamdacA20, 0), wr(d, kRamdacA24, 0xfffff), wr(d, kRamdacA34, 1);
    wr(d, kPcrtcIntrEn, 0), wr(d, kPcrtcIntr, ~0u);
    wr(d, kPcrtcStart, 0);
    nv04::load_palette(io, depth);

    // the encoder: DAC clock and test control, or the TMDS scripts and the FP timing generator
    if (d->outp >= 0) {
        route_dac(d);
        wr(d, kRamdacTestCtrl + dac_offset(outp(d).or_mask), d->chipset < 0x44 ? 0xf0000000u : 0x00100000u);
        if (dig) {
            run_tmds(d, m.clock);
            // nv04_dfp_update_fp_control(): the scripts may change it, a disabled one gets the computed value
            const uint32_t fpc = rd(d, kRamdacFpTgCtrl);
            wr(d, kRamdacFpTgCtrl, (fpc & (kTgOn | kTgOff)) == kTgOff ? d->fp_control : fpc);
        }
    }
    io.screen_off(false);

    d->scan_off = 0;
    self->width = width, self->height = height, self->pitch = pitch;
    self->set_depth(depth);
    self->fb_bytes = size_t{pitch} * height;
    if (d->ring)
        usr::KlogLine(*d->ring).s("[nv-curie] mode ").u(width).s("x").u(height).s(" depth ").u(depth).s(", ").u(m.clock).s(" kHz on ")
            .s(dig ? "TMDS" : "DAC");
    return true;
}

// The CRTC takes the start address at the next frame; vsync: wait for the retrace in which it latched
bool curie_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    CurieDev* d = dev_of(self);
    if ((vram_off & 31u) || uint64_t{vram_off} + self->fb_bytes > vram_usable(d)) return false;
    wr(d, kPcrtcStart, vram_off);
    d->scan_off = vram_off;
    if (vsync && d->ring) vga_of(d).wait_vretrace();
    return true;
}

// Straight alpha to the premultiplied colours of the hardware; partial alpha one higher, as the cursor stays
// transparent where alpha is not above the colours (nv11_cursor_upload)
bool curie_cursor_set(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    CurieDev* d = dev_of(self);
    volatile uint32_t* dst = d->base.pixels + d->cursor_off / 4;
    for (uint32_t i = 0; i < 64 * 64; ++i) {
        const uint32_t p = argb[i], a = p >> 24;
        auto pm = [a](uint32_t c) { return (c * a + 127u) / 255u; };
        uint32_t q = pm(p >> 16 & 0xff) << 16 | pm(p >> 8 & 0xff) << 8 | pm(p & 0xff);
        q |= (a > 0 && a < 255 ? a + 1 : a) << 24;
        dst[i] = abi::cpu_to_le32(q);
    }
    d->cursor_hot_x = hot_x, d->cursor_hot_y = hot_y, d->cursor_ready = true;
    return true;
}

bool curie_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    CurieDev* d = dev_of(self);
    if (!d->cursor_ready) return false;
    const int32_t cx = x - static_cast<int32_t>(d->cursor_hot_x), cy = y - static_cast<int32_t>(d->cursor_hot_y);
    wr(d, kRamdacCursorPos, static_cast<uint32_t>(cy) << 16 | (static_cast<uint32_t>(cx) & 0xffffu));
    if (visible != d->cursor_on) {
        d->cursor_on = visible;
        const vga::Io io = vga_of(d);
        io.cr(0x31, static_cast<uint8_t>((io.cr(0x31) & ~1u) | (visible ? 1u : 0u)));
        wr(d, kRamdacCursorPos, rd(d, kRamdacCursorPos));
    }
    return true;
}

bool read_edid_on(CurieDev* d, uint8_t i2c_index, gpu::Vec<uint8_t>& out) {
    nv::CcbEntry e;
    return nv::ccb_entry(d->bios, i2c_index, e) && nv::ddc_read_edid(*d, e, out);
}

// The output of head A: the first TMDS or DAC output whose bus has a monitor of its kind, else the first DAC. Without a
// VBIOS (IGP) DAC A with DDC on CR3E/CR3F.
void pick_output(CurieDev* d) {
    const vga::Io io = vga_of(d);
    nv04::unlock(io, false, true);
    io.cr(0x44, 0);
    d->outp = -1;
    if (d->outs.empty()) {
        nv::DcbOutput o;
        o.type = nv::kDcbAnalog, o.or_mask = 1, o.heads = 1;
        (void)d->outs.push(o);
        nv04::DdcPort port{io};
        i2c::BitBang ddc;
        edid_ddc_init(ddc, &nv04::kDdcOps, &port, "nv-curie DDC");
        if (edid_read_all(ddc.ad, d->edid)) (void)modes::edid_parse(d->edid.data(), d->edid.size(), d->edid_info);
        d->outp = 0;
        return;
    }
    for (size_t i = 0; i < d->outs.size() && d->outp < 0; ++i) {
        const nv::DcbOutput& o = d->outs[i];
        const bool tmds = o.type == nv::kDcbTmds && o.location == 0;
        if (o.type != nv::kDcbAnalog && !tmds) continue;
        gpu::Vec<uint8_t> raw;
        modes::EdidInfo info;
        if (!read_edid_on(d, o.i2c_index, raw) || !modes::edid_parse(raw.data(), raw.size(), info) || !info.valid) continue;
        // a DVI-I connector shares its bus between the DAC and the TMDS output: the EDID tells which one it is
        if (info.digital != tmds) continue;
        d->outp = static_cast<int>(i), d->edid = static_cast<gpu::Vec<uint8_t>&&>(raw), d->edid_info = static_cast<modes::EdidInfo&&>(info);
    }
    for (size_t i = 0; i < d->outs.size() && d->outp < 0; ++i)
        if (d->outs[i].type == nv::kDcbAnalog) d->outp = static_cast<int>(i);
}

// nouveau parse_fp_mode_table(): the least FP CRTC to sync start gap from a version 2.0 table, else 0x4b
uint32_t min_front_porch(const CurieDev* d) {
    nv::BitEntry e;
    if (d->bios.data.empty() || !bit_entry(d->bios, 'D', e) || e.length != 4) return 0x4b;
    const uint16_t t = d->bios.rd16(e.offset + 2u);
    return t && d->bios.rd8(t) == 0x20 ? d->bios.rd8(t + 4u) : 0x4b;
}

} // namespace

vga::Io vga_of(CurieDev* d) {
    vga::Io io;
    io.ctx = d, io.in = vga_in, io.out = vga_out;
    return io;
}

bool display_init(CurieDev* d) {
    if (nv::bios_shadow(*d, d->bios)) (void)nv::dcb_parse(d->bios, d->outs);
    else d->bios.data.clear(), d->log("no VBIOS: DAC A, VPLL without VBIOS limits");
    d->min_front_porch = min_front_porch(d);
    pick_output(d);
    d->cr52_boot = vga_of(d).cr(0x52);
    if (d->edid_info.valid) d->base.edid_data = d->edid.data(), d->base.edid_len = d->edid.size();
    FbDev& b = d->base;
    b.hw_set_mode = curie_set_mode, b.hw_set_scanout = curie_set_scanout;
    b.hw_cursor_set = curie_cursor_set, b.hw_cursor_move = curie_cursor_move, b.hw_cursor = true;
    modes::ModeTiming pref;
    uint32_t w = 1024, h = 768;
    if (d->edid_info.valid && modes::mode_preferred(d->edid_info, max_clock(d), pref)) w = pref.hdisplay, h = pref.vdisplay;
    // 32 bpp where front, back and depth buffer fit, else 16
    static constexpr uint32_t kDepths[] = {32, 16};
    for (const uint32_t depth : kDepths)
        if (uint64_t{w} * h * depth_bpp(depth) / 8 * 3 <= vram_usable(d) &&
            (curie_set_mode(&b, w, h, depth) || curie_set_mode(&b, 1024, 768, depth) || curie_set_mode(&b, 640, 480, depth)))
            return true;
    return curie_set_mode(&b, 640, 480, 16);
}

} // namespace fb::curie
