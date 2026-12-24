// 3Dlabs GLINT MX, 500TX and 300SX video timing and the RAMDACs: IBM RGB640, RGB526/526DB, TI TVP3026/3030 (X driver
// tx_dac.c, IBM.c, TI.c): the values of the Oxygen GMX 2000 behind a Gamma, else those TXInit has for the other boards;
// with two MX the interleaved frame buffer aperture of the Gamma. Never tried on hardware.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/3dlabs-glint/gl_internal.h"
#include "drivers/common/ramdac_ibm52x.h"
#include "drivers/common/ramdac_tvp3026.h"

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

// One RAMDAC, behind the first MX: IBM indexed registers
void rd_index(GlDev* d, uint32_t reg, uint8_t v) {
    mx_wr(d, d->dac_mx, kRdIndexHigh, reg >> 8 & 0xff), mx_wr(d, d->dac_mx, kRdIndexLow, reg & 0xff), mx_wr(d, d->dac_mx, kRdIndexData, v);
}
uint8_t rd_index_read(GlDev* d, uint32_t reg) {
    mx_wr(d, d->dac_mx, kRdIndexLow, reg & 0xff), mx_wr(d, d->dac_mx, kRdIndexHigh, reg >> 8 & 0xff);
    return static_cast<uint8_t>(mx_rd(d, d->dac_mx, kRdIndexData));
}

// TI indexed registers
void ti_w(GlDev* d, uint8_t reg, uint8_t v) { mx_wr(d, d->dac_mx, kRdWriteAddr, reg), mx_wr(d, d->dac_mx, kTiIndexData, v); }
uint8_t ti_r(GlDev* d, uint8_t reg) {
    mx_wr(d, d->dac_mx, kRdWriteAddr, reg);
    return static_cast<uint8_t>(mx_rd(d, d->dac_mx, kTiIndexData));
}
struct TiCtx {
    GlDev* d;
    uint64_t waited; // the clock without a ring (host tests)
};
tvp3026::Io ti_io(TiCtx& c) {
    return {&c, [](void* x, uint8_t i) { return ti_r(static_cast<TiCtx*>(x)->d, i); },
            [](void* x, uint8_t i, uint8_t v) { ti_w(static_cast<TiCtx*>(x)->d, i, v); },
            [](void* x) {
                TiCtx* t = static_cast<TiCtx*>(x);
                return t->d->io ? usr::clock_us(*t->d->io) : t->waited;
            },
            [](void* x, uint32_t us) { static_cast<TiCtx*>(x)->waited += us; }};
}

// TIramdac3026SetBpp / TIramdac3030SetBpp: latch, true colour, multiplex, clock select, palette page, general, misc
void tvp_bpp(bool t3030, uint32_t depth, uint8_t (&r)[7]) {
    const uint8_t b32[7] = {0x06, 0x46, static_cast<uint8_t>(t3030 ? 0x5d : 0x5c), 0x05, 0, 0x10, 0x3c};
    const uint8_t b16[7] = {0x06, static_cast<uint8_t>(depth == 16 ? 0x45 : 0x44), static_cast<uint8_t>(t3030 ? 0x55 : 0x54),
                            static_cast<uint8_t>(t3030 ? 0x85 : 0x05), 0, 0x10, 0x2c};
    const uint8_t b8[7] = {0x06, 0x80, static_cast<uint8_t>(t3030 ? 0x4d : 0x4c), 0x05, 0, 0x10, 0x1c};
    const uint8_t* b = depth == 32 ? b32 : depth == 8 ? b8 : b16;
    for (uint32_t i = 0; i < 7; ++i) r[i] = b[i];
}

void program_rgb640(GlDev* d, const VideoRegs& v) {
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
}

// TXInit's registers in the index order of IBMramdacRestore; the system PLL follows the pixel clock as in the X driver
void program_rgb526(GlDev* d, const VideoRegs& v) {
    namespace ibm = ibm52x;
    rd_index(d, ibm::kMiscClock, 1), rd_index(d, ibm::kSync, 0), rd_index(d, ibm::kHsyncPos, 0), rd_index(d, ibm::kPwrMgmt, 0);
    rd_index(d, ibm::kDacOp, 0), rd_index(d, ibm::kPalCtrl, 0), rd_index(d, ibm::kSysclk, 0x05), rd_index(d, ibm::kPixFmt, v.fmt);
    for (uint8_t r = ibm::k8bpp; r <= ibm::k32bpp; ++r) rd_index(d, r, r == v.fmt_reg ? v.fmt_val : 0);
    rd_index(d, ibm::kPllCtrl1, 0x05), rd_index(d, ibm::kPllCtrl2, 0);
    rd_index(d, ibm::kSysN, v.sys_n), rd_index(d, ibm::kSysM, v.sys_m), rd_index(d, ibm::kSysP, v.sys_p), rd_index(d, ibm::kSysC, v.sys_c);
    rd_index(d, ibm::group(0, 0), v.pll_m), rd_index(d, ibm::group(0, 1), v.pll_n), rd_index(d, ibm::group(0, 2), v.pll_p);
    rd_index(d, ibm::group(0, 3), v.pll_c);
    rd_index(d, ibm::kMisc1, ibm::kSensDisable | ibm::kVram64), rd_index(d, ibm::kMisc2, ibm::kColRes8 | ibm::kPortVram | ibm::kPclkPll);
    rd_index(d, ibm::kMisc3, 0), rd_index(d, ibm::kKeyCtl, 0);
}

// TIramdacRestore: control registers, colour keys, clock control, then the pixel and loop PLL after a reset of each
bool program_tvp(GlDev* d, const VideoRegs& v) {
    namespace ti = tvp3026;
    const uint8_t ctl[7] = {ti::kLatch, ti::kTrueColor, ti::kMux, ti::kClk, ti::kPalPage, ti::kGenCtl, ti::kMisc};
    for (uint32_t i = 0; i < 7; ++i) ti_w(d, ctl[i], v.tvp[i]);
    for (uint8_t i = 0; i < 8; ++i) ti_w(d, static_cast<uint8_t>(ti::kColKey + i), i == 7 ? 0x00 : 0xff);
    ti_w(d, ti::kColKeyCtl, 0x10);
    ti_w(d, ti::kMemPllCtl, 0x30), ti_w(d, ti::kMemPllCtl, 0x38), ti_w(d, ti::kMemPllCtl, static_cast<uint8_t>(v.loop_q | 0x38));
    ti_w(d, ti::kSense, 0), ti_w(d, ti::kCurCtl, 0);
    TiCtx c{d, 0};
    const ti::Io io = ti_io(c);
    ti_w(d, ti::kPllAddr, 0x22), ti_w(d, ti::kPixPll, 0x3c);
    ti::write_pll(io, ti::kPixPll, static_cast<uint8_t>(v.pll_n | 0xc0), v.pll_m, static_cast<uint8_t>(v.pll_p | 0xbc));
    if (!ti::pll_locked(io, ti::kPixPll)) return false;
    ti_w(d, ti::kPllAddr, 0x22), ti_w(d, ti::kLoopPll, 0x70);
    ti::write_pll(io, ti::kLoopPll, v.loop_n, v.loop_m, v.loop_p);
    return ti::pll_locked(io, ti::kLoopPll);
}

// 8 bits: the fixed RGB 3:3:2 palette; deeper pixels: a linear ramp through the palette
void load_palette(GlDev* d, uint32_t depth) {
    mx_wr(d, d->dac_mx, kRdPixelMask, 0xff);
    mx_wr(d, d->dac_mx, kRdWriteAddr, 0);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t c = depth == 8 ? rgb332_palette(i) : i * 0x010101u;
        mx_wr(d, d->dac_mx, kRdData, c >> 16 & 0xff), mx_wr(d, d->dac_mx, kRdData, c >> 8 & 0xff), mx_wr(d, d->dac_mx, kRdData, c & 0xff);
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
            if (vco < kClockMin || vco > kClockMax) continue;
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
uint32_t dac_ref(const GlDev* d) { return d->dac == Dac::kRgb640 ? rgb640_ref(d) : ibm526(d) ? kRgb526RefKhz : kTiRefKhz; }

const char* dac_name(Dac dac) {
    switch (dac) {
    case Dac::kRgb640: return "IBM RGB640";
    case Dac::kRgb526: return "IBM RGB526";
    case Dac::kRgb526db: return "IBM RGB526DB";
    case Dac::kTvp3026: return "TI TVP3026";
    case Dac::kTvp3030: return "TI TVP3030";
    default: return "unknown";
    }
}

bool video_regs(const GlDev* d, const modes::ModeTiming& m, uint32_t depth, uint32_t width_bytes, VideoRegs& v) {
    const uint32_t bpp = depth_bpp(depth), nmx = d->nmx;
    v = VideoRegs{};
    if (!m.clock || m.hdisplay >= m.htotal || m.vdisplay >= m.vtotal || m.hsync_start < m.hdisplay || m.vsync_start < m.vdisplay)
        return false;
    if (d->dac == Dac::kNone) return false;
    // horizontal values count RAMDAC accesses (Shiftbpp, glint_driver.c:3625-3685)
    const uint32_t shift = dac_access(d) - (bpp == 8 ? 0 : bpp == 16 ? 1 : 2);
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
        v.serial_clk = kTxSerialClk, v.mode_ctl = dac_access(d) == kDacAccessWide ? kTxModeCtlWide : kTxModeCtl;
        v.fb_mode_sel = !is_300sx(d) ? kTxFbModeSel : bpp == 8 ? kSxFbModeSel8 : bpp == 16 ? kSxFbModeSel16 : kSxFbModeSel32;
    }
    if (d->dac == Dac::kRgb640) {
        v.clock = rgb640_pll(rgb640_ref(d), m.clock, v.pll_m, v.pll_n, v.pll_p, v.pll_c);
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
    } else if (ibm526(d)) {
        v.clock = ibm52x::direct_pll(kRgb526RefKhz, m.clock, true, 0, kClockMin, kClockMax, v.pll_m, v.pll_n, v.pll_p, v.pll_c);
        if (!ibm52x::direct_pll(kRgb526RefKhz, m.clock, false, 1, kClockMin, kClockMax, v.sys_m, v.sys_n, v.sys_p, v.sys_c)) return false;
        const ibm52x::Format f = ibm52x::pixel_format(depth, 0);
        v.fmt = f.fmt, v.fmt_reg = f.reg, v.fmt_val = f.value;
    } else {
        tvp3026::Pll s;
        if (!tvp3026::pixel_pll(m.clock, s)) return false;
        v.pll_n = s.n, v.pll_m = s.m, v.pll_p = s.p, v.clock = tvp3026::pll_khz(s);
        // loop PLL of the pixel bus: 64 bits on the TVP3026, 128 on the TVP3030 (tx_dac.c:266-285)
        const bool t3030 = d->dac == Dac::kTvp3030;
        tvp3026::Loop l;
        if (!tvp3026::loop_pll_x(v.clock, (t3030 ? 128u : 64u) * 4 / bpp, l)) return false;
        v.loop_n = l.n, v.loop_m = l.m, v.loop_p = l.p, v.loop_q = l.q;
        tvp_bpp(t3030, depth, v.tvp);
    }
    if (!v.clock || (v.clock > m.clock ? v.clock - m.clock : m.clock - v.clock) > m.clock / 50) return false;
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

// The X driver's order: a TI ID through the TI access, then IBM ID and revision (TIramdacProbe, IBMramdacProbe); an RGB52x
// with bits 0-1 of misc1 set is an RGB528, which the X driver of these boards does not take
Dac dac_probe(GlDev* d) {
    const uint8_t ti = ti_r(d, tvp3026::kId);
    if (ti == tvp3026::kId3026) return Dac::kTvp3026;
    if (ti == tvp3026::kId3030) return Dac::kTvp3030;
    const uint8_t id = rd_index_read(d, kRgbId), rev = rd_index_read(d, kRgbRev);
    if (id == kRgb640Id && rev == kRgb640Rev) return Dac::kRgb640;
    if (id != ibm52x::kId52x) return Dac::kNone;
    switch (ibm52x::kind(id, rev, rd_index_read(d, ibm52x::kMisc1))) {
    case ibm52x::Kind::k526: return Dac::kRgb526;
    case ibm52x::Kind::k526db: return Dac::kRgb526db;
    default: return Dac::kNone;
    }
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
    if (!modes::mode_pick(nullptr, w, h, kClockMax, m)) return false;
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
    if (d->dac == Dac::kRgb640) program_rgb640(d, v);
    else if (ibm526(d)) program_rgb526(d, v);
    else if (!program_tvp(d, v) && d->io) usr::KlogLine(*d->io).s("[glint] TVP PLL not locked");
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
