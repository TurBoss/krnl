// NVIDIA Tegra20/30 display: DC head with window A scanout and the HDMI output, independent of the FbDev glue
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// DC registers and sequences documented by Linux drivers/gpu/drm/tegra/dc.c and dc.h (word offsets, here as bytes) and
// U-Boot drivers/video/tegra/dc.c. Window registers are reached through DC_CMD_DISPLAY_WINDOW_HEADER as in U-Boot;
// Linux uses the direct window aliases at 0xa00 + 0x200 * window instead.

#include "drivers/nvidia-tegra/dc.h"
#include "drivers/nvidia-tegra/disp_clk.h"

namespace fb::tegra {
namespace {

constexpr uint32_t reg(uint32_t word) { return word * 4; }

constexpr uint32_t kDisplayCommand = reg(0x032), kPowerControl = reg(0x036), kIntStatus = reg(0x037);
constexpr uint32_t kIntMask = reg(0x038), kIntEnable = reg(0x039), kIntType = reg(0x03a), kIntPolarity = reg(0x03b);
constexpr uint32_t kStateAccess = reg(0x040), kStateControl = reg(0x041), kWindowHeader = reg(0x042);
constexpr uint32_t kSignalOptions0 = reg(0x400), kDispWinOptions = reg(0x402), kMemHighPriority = reg(0x403);
constexpr uint32_t kMemHighPriorityTimer = reg(0x404), kTimingOptions = reg(0x405), kRefToSync = reg(0x406);
constexpr uint32_t kSyncWidth = reg(0x407), kBackPorch = reg(0x408), kActive = reg(0x409), kFrontPorch = reg(0x40a);
constexpr uint32_t kHPulse2Control = reg(0x415), kHPulse2PositionA = reg(0x416), kClockControl = reg(0x42e);
constexpr uint32_t kColorControl = reg(0x430), kBorderColor = reg(0x435);
constexpr uint32_t kWinOptions = reg(0x700), kByteSwap = reg(0x701), kBufferControl = reg(0x702);
constexpr uint32_t kColorDepth = reg(0x703), kPosition = reg(0x704), kSize = reg(0x705), kPrescaled = reg(0x706);
constexpr uint32_t kHInitialDda = reg(0x707), kVInitialDda = reg(0x708), kDdaInc = reg(0x709);
constexpr uint32_t kLineStride = reg(0x70a), kBufStride = reg(0x70b), kUvBufStride = reg(0x70c);
constexpr uint32_t kAddrMode = reg(0x70d), kBlendNokey = reg(0x70f), kBlend1Win = reg(0x710);
constexpr uint32_t kBlend2WinX = reg(0x711), kBlend2WinY = reg(0x712), kBlend3WinXY = reg(0x713);
constexpr uint32_t kStartAddr = reg(0x800), kHOffset = reg(0x806), kVOffset = reg(0x808);

constexpr uint32_t kModeMask = 3u << 5, kModeCDisplay = 1u << 5;
constexpr uint32_t kPowerAll = (1u << 0) | (1u << 2) | (1u << 4) | (1u << 6) | (1u << 8) | (1u << 16) | (1u << 18);
constexpr uint32_t kVblankInt = 1u << 2;
constexpr uint32_t kUfOfInts = (1u << 8) | (1u << 9) | (1u << 10) | (1u << 14) | (1u << 15) | (1u << 16);
constexpr uint32_t kReadMux = 1u << 0;
constexpr uint32_t kGeneralActReq = 1u << 0, kWinAActReq = 1u << 1, kGeneralUpdate = 1u << 8;
constexpr uint32_t kWindowASelect = 1u << 4;
constexpr uint32_t kHdmiEnable = 1u << 30;
constexpr uint32_t kHPulse2Enable = 1u << 12, kPulseQualVactive = 2u << 6, kPulseLastEndA = 1u << 8;
constexpr uint32_t kBaseColor888 = 8;
constexpr uint32_t kWinEnable = 1u << 30, kColorExpand = 1u << 6;
constexpr uint32_t kAddrModeTile = (1u << 0) | (1u << 16);
constexpr uint32_t kBlendOpaque = (255u << 16) | (255u << 8); // weights 255, fixed, no color key
constexpr uint32_t kDdaOne = 0x1000;                         // 1.0 in the 4.12 DDA step
constexpr uint32_t kMaxSize = 4096, kTimeoutSteps = 1000, kStepUs = 100;

uint32_t disp_clk(uint32_t head) { return head ? kClkDisp2 : kClkDisp1; }

uint32_t dr(const Display& d, uint32_t off) { return rd(d.dc + off); }
void dw(const Display& d, uint32_t off, uint32_t v) { wr(d.dc + off, v); }

bool block_up(const Soc& s, uint32_t clk) { return clk::clk_enabled(s, clk) && !clk::rst_asserted(s, clk); }

uint32_t read_active(uintptr_t dc, uint32_t off) {
    wr(dc + kStateAccess, kReadMux);
    const uint32_t v = rd(dc + off);
    wr(dc + kStateAccess, 0);
    return v;
}

bool dc_running(const Soc& s, uintptr_t dc, uint32_t head) {
    return dc && block_up(s, disp_clk(head)) && (read_active(dc, kDisplayCommand) & kModeMask);
}

bool poll_clear(const Display& d, uint32_t off, uint32_t mask) {
    for (uint32_t i = 0; i < kTimeoutSteps; ++i) {
        if (!(dr(d, off) & mask)) return true;
        delay_us(kStepUs);
    }
    return false;
}

// Latches the assembly copies: immediately when stopped, else at the next frame start (Linux tegra_dc_commit).
// ACT_REQ reads back set until latched: U-Boot tegra124/display.c:120-129 polls it; for T20/T30 UNVERIFIED
void commit(const Display& d, uint32_t windows) {
    dw(d, kStateControl, (windows << 8) | kGeneralUpdate);
    (void)dr(d, kStateControl);
    dw(d, kStateControl, windows | kGeneralActReq);
    (void)dr(d, kStateControl);
}

uint32_t bytes_pp(Format f) { return f == Format::kB5G6R5 ? 2 : 4; }

// DC_WIN_COLOR_DEPTH (Linux dc.h WIN_COLOR_DEPTH_*, plane.c DRM format mapping)
uint32_t color_depth(Format f) {
    switch (f) {
    case Format::kR8G8B8A8: return 13;
    case Format::kB5G6R5: return 6;
    default: return 12;
    }
}

void window_disable_all(uintptr_t dc) {
    for (uint32_t w = 0; w < 3; ++w) {
        wr(dc + kWindowHeader, kWindowASelect << w);
        wr(dc + kWinOptions, rd(dc + kWinOptions) & ~kWinEnable);
    }
    const uint32_t all = kWinAActReq | kWinAActReq << 1 | kWinAActReq << 2;
    wr(dc + kStateControl, all << 8 | kGeneralUpdate);
    wr(dc + kStateControl, all | kGeneralActReq);
    for (uint32_t i = 0; i < kTimeoutSteps && (rd(dc + kStateControl) & (all | kGeneralActReq)); ++i) delay_us(kStepUs);
}

void window_program(const Display& d, const Scanout& sc) {
    const uint32_t bpp = bytes_pp(sc.fmt);
    dw(d, kWindowHeader, kWindowASelect);
    dw(d, kColorDepth, color_depth(sc.fmt));
    dw(d, kByteSwap, 0);
    dw(d, kBufferControl, 0);
    dw(d, kPosition, 0);
    dw(d, kSize, sc.h << 16 | sc.w);
    dw(d, kPrescaled, sc.h << 16 | sc.w * bpp);
    dw(d, kDdaInc, kDdaOne << 16 | kDdaOne);
    dw(d, kHInitialDda, 0);
    dw(d, kVInitialDda, 0);
    dw(d, kUvBufStride, 0);
    dw(d, kBufStride, 0);
    dw(d, kStartAddr, sc.iova);
    dw(d, kLineStride, sc.pitch);
    dw(d, kHOffset, 0);
    dw(d, kVOffset, 0);
    dw(d, kAddrMode, sc.tiled ? kAddrModeTile : 0);
    dw(d, kWinOptions, kWinEnable | (bpp < 3 ? kColorExpand : 0));
    // Legacy blending (Linux tegra_plane_setup_blending_legacy) for an opaque single window
    dw(d, kBlendNokey, kBlendOpaque);
    dw(d, kBlend1Win, kBlendOpaque);
    dw(d, kBlend2WinX, 0);
    dw(d, kBlend2WinY, 0);
    dw(d, kBlend3WinXY, 0);
}

bool scanout_fits(const Display& d, const Scanout& sc) { return sc.w <= d.mode.hdisplay && sc.h <= d.mode.vdisplay; }

// Timing inherited from a running head: DC timing registers, pixel clock from its clock source and shift divider
void read_mode(const Display& d, modes::ModeTiming& m) {
    const Soc& s = *d.soc;
    const uint32_t act = dr(d, kActive), fp = dr(d, kFrontPorch), sw = dr(d, kSyncWidth), bp = dr(d, kBackPorch);
    m = modes::ModeTiming{};
    m.hdisplay = static_cast<uint16_t>(act & 0x1fff);
    m.vdisplay = static_cast<uint16_t>((act >> 16) & 0x1fff);
    m.hsync_start = static_cast<uint16_t>(m.hdisplay + (fp & 0x1fff));
    m.vsync_start = static_cast<uint16_t>(m.vdisplay + ((fp >> 16) & 0x1fff));
    m.hsync_end = static_cast<uint16_t>(m.hsync_start + (sw & 0x1fff));
    m.vsync_end = static_cast<uint16_t>(m.vsync_start + ((sw >> 16) & 0x1fff));
    m.htotal = static_cast<uint16_t>(m.hsync_end + (bp & 0x1fff));
    m.vtotal = static_cast<uint16_t>(m.vsync_end + ((bp >> 16) & 0x1fff));
    const uint32_t src = d.head ? clk::kSrcDisp2 : clk::kSrcDisp1;
    const uint32_t parent = clk::parent_hz(s, clk::source_parent(s, src));
    const uint32_t div = dr(d, kClockControl) & 0xff;
    m.clock = static_cast<uint32_t>(uint64_t{parent} * 2 / (div + 2) / 1000);
    // SOR_STATE2 bits 12/13 (Linux hdmi.h SOR_STATE_ASY_HSYNCPOL/VSYNCPOL)
    const uint32_t st2 = rd(d.blk.hdmi + 0x03 * 4);
    m.flags = static_cast<uint16_t>((st2 & (1u << 12) ? modes::kModeNHSync : modes::kModePHSync) |
                                    (st2 & (1u << 13) ? modes::kModeNVSync : modes::kModePVSync));
}

void dc_stop(const Display& d) {
    const Soc& s = *d.soc;
    if (block_up(s, kClkHdmi)) hdmi_disable(d.blk.hdmi);
    if (!block_up(s, disp_clk(d.head))) return;
    dw(d, kDispWinOptions, dr(d, kDispWinOptions) & ~kHdmiEnable);
    commit(d, 0);
    if (read_active(d.dc, kDisplayCommand) & kModeMask) {
        dw(d, kDisplayCommand, dr(d, kDisplayCommand) & ~kModeMask);
        commit(d, 0);
        for (uint32_t i = 0; i < kTimeoutSteps && (read_active(d.dc, kDisplayCommand) & kModeMask); ++i) delay_us(kStepUs);
    }
}

void dc_program(const Display& d, const modes::ModeTiming& m) {
    dw(d, kIntType, kUfOfInts);
    dw(d, kIntPolarity, kUfOfInts);
    dw(d, kMemHighPriority, 0x20u << 16 | 0x20u << 8 | 0x20u);
    dw(d, kMemHighPriorityTimer, 1u << 16 | 1u << 8 | 1u);
    // VBLANK status is polled, INT_MASK 0: ENABLE gating the status and MASK the IRQ line is taken from the Linux
    // usage (dc.c:1887, 2331-2337), UNVERIFIED in documentation
    dw(d, kIntEnable, kVblankInt | kUfOfInts);
    dw(d, kIntMask, 0);
    dw(d, kBorderColor, 0);
    dw(d, kClockControl, 0); // shift clock divider 0, PCD1: pixel clock = DC clock
    dw(d, kTimingOptions, 0);
    dw(d, kRefToSync, 1u << 16 | 1u);
    dw(d, kSyncWidth, uint32_t(m.vsync_end - m.vsync_start) << 16 | uint32_t(m.hsync_end - m.hsync_start));
    dw(d, kBackPorch, uint32_t(m.vtotal - m.vsync_end) << 16 | uint32_t(m.htotal - m.hsync_end));
    dw(d, kFrontPorch, uint32_t(m.vsync_start - m.vdisplay) << 16 | uint32_t(m.hsync_start - m.hdisplay));
    dw(d, kActive, uint32_t(m.vdisplay) << 16 | m.hdisplay);
    dw(d, kDisplayCommand, (dr(d, kDisplayCommand) & ~kModeMask) | kModeCDisplay);
    dw(d, kPowerControl, dr(d, kPowerControl) | kPowerAll);
    commit(d, 0);
}

// DC side of Linux tegra_hdmi_encoder_enable: data island preamble on H_PULSE2, 8 bpc output
void dc_hdmi_signals(const Display& d, const modes::ModeTiming& m) {
    const uint32_t hsw = m.hsync_end - m.hsync_start, hbp = m.htotal - m.hsync_end;
    const uint32_t start = 1 + hsw + hbp - 10;
    dw(d, kTimingOptions, 1); // VSYNC_H_POSITION(1)
    dw(d, kColorControl, kBaseColor888);
    dw(d, kSignalOptions0, kHPulse2Enable);
    dw(d, kHPulse2Control, kPulseQualVactive | kPulseLastEndA);
    dw(d, kHPulse2PositionA, (start & 0xfff) | ((start + 8) & 0xfff) << 16);
}

} // namespace

bool display_probe(const Soc& s, Display& d, const DisplayBlocks& blk) {
    d.soc = &s;
    d.blk = blk;
    d.active = d.took_over = d.hdmi_sink = d.ddc_ok = false;
    d.scan = Scanout{};
    if (!s.car || !blk.hdmi || (!blk.dc[0] && !blk.dc[1])) return false;
    // Registers of a block are touched only while its clock runs and its reset is released
    int32_t boot = -1;
    if (block_up(s, kClkHdmi)) {
        const int32_t h = hdmi_active_head(blk.hdmi);
        if (h >= 0 && dc_running(s, blk.dc[h], static_cast<uint32_t>(h))) boot = h;
    }
    d.head = boot >= 0 ? static_cast<uint32_t>(boot) : blk.dc[0] ? 0 : 1;
    d.dc = blk.dc[d.head];
    if (boot >= 0) {
        read_mode(d, d.mode);
        d.hdmi_sink = rd(blk.hdmi + 0x44 * 4) & (1u << 30); // HDMI_CTRL_ENABLE
        d.active = d.took_over = true;
    }
    // Windows of a running head scan physical addresses: off before SMMU translation starts
    for (uint32_t h = 0; h < 2; ++h)
        if (dc_running(s, blk.dc[h], h)) window_disable_all(blk.dc[h]);
    hpd_init(s, blk.hpd);
    if (blk.i2c) d.ddc_ok = i2c_bus_init(d.ddc, s, blk.i2c, blk.i2c_phys, blk.ddc_hz);
    return true;
}

bool display_connected(Display& d) { return d.soc && hpd_asserted(*d.soc, d.blk.hpd); }

bool display_mode_ok(const Display& d, const modes::ModeTiming& m) {
    if (!d.soc || !m.clock || m.clock > kMaxPixelClockKhz || (m.flags & modes::kModeInterlace)) return false;
    if (!m.hdisplay || !m.vdisplay || m.hdisplay > kMaxSize || m.vdisplay > kMaxSize) return false;
    if (m.hsync_start < m.hdisplay || m.hsync_end < m.hsync_start || m.htotal <= m.hsync_end) return false;
    if (m.vsync_start < m.vdisplay || m.vsync_end < m.vsync_start || m.vtotal <= m.vsync_end) return false;
    // H_PULSE2 starts 10 pixels before the end of the horizontal blanking
    if (uint32_t(m.htotal - m.hsync_start) < 10) return false;
    clk::PllCfg cfg;
    return clk::pll_d_calc(d.soc->chip, clk::ref_hz(*d.soc), 2 * m.clock * 1000, cfg);
}

bool display_modes(Display& d, gpu::Vec<modes::ModeTiming>& out) {
    out.clear();
    d.edid.modes.clear();
    d.edid.valid = false;
    if (!display_connected(d)) return false;
    gpu::Vec<uint8_t> raw;
    if (d.ddc_ok && ddc_read_edid(d.ddc, raw)) (void)modes::edid_parse(raw.data(), raw.size(), d.edid);
    if (d.edid.valid) {
        for (size_t i = 0; i < d.edid.modes.size(); ++i)
            if (display_mode_ok(d, d.edid.modes[i]) && modes::mode_in_range(d.edid, d.edid.modes[i]))
                (void)out.push(d.edid.modes[i]);
    }
    if (!out.size()) {
        // No usable EDID: DMT modes up to 1024x768 as Linux drm_add_modes_noedid, the largest first
        constexpr uint16_t kFallback[][2] = {{1024, 768}, {800, 600}, {640, 480}};
        for (const auto& f : kFallback) {
            modes::ModeTiming m;
            if (modes::mode_dmt(f[0], f[1], 60, false, m) && display_mode_ok(d, m)) (void)out.push(m);
        }
    }
    return out.size() != 0;
}

bool display_set_mode(Display& d, const modes::ModeTiming& m) {
    if (!d.soc || !d.dc || !display_mode_ok(d, m)) return false;
    const Soc& s = *d.soc;
    const uint32_t dclk = disp_clk(d.head);
    // Without EDID an HDMI output the bootloader set up stays HDMI
    const bool hdmi_sink = d.edid.valid ? d.edid.hdmi : d.took_over && d.hdmi_sink;
    dc_stop(d);
    d.active = d.took_over = false;
    rst_assert(s, kClkHdmi, true);
    rst_assert(s, dclk, true);
    const uint32_t hdmi_hz = clk::hdmi_clocks_set(s, d.head, m.clock * 1000);
    if (!hdmi_hz) return false;
    clk_enable(s, dclk, true);
    rst_assert(s, dclk, false);
    d.mode = m;
    dc_program(d, m);
    if (d.scan.on && scanout_fits(d, d.scan)) {
        window_program(d, d.scan);
        commit(d, kWinAActReq);
    } else {
        d.scan.on = false;
    }
    clk_enable(s, kClkHdmi, true);
    delay_us(2000); // Linux tegra_hdmi_runtime_resume: 1-2 ms between clock and reset release
    rst_assert(s, kClkHdmi, false);
    d.hdmi_sink = hdmi_sink;
    dc_hdmi_signals(d, m);
    hdmi_enable(s, d.blk.hdmi, d.head, m, hdmi_hz, d.hdmi_sink);
    dw(d, kDispWinOptions, dr(d, kDispWinOptions) | kHdmiEnable);
    commit(d, 0);
    hdmi_post_enable(d.blk.hdmi, d.hdmi_sink);
    d.active = true;
    // The HDMI signal setup of the running head latches at the next frame start
    return poll_clear(d, kStateControl, kGeneralActReq | kWinAActReq);
}

bool display_scanout(Display& d, uint32_t iova, uint32_t pitch, uint32_t w, uint32_t h, Format fmt, bool tiled, bool wait) {
    if (!d.soc || !d.dc || !block_up(*d.soc, disp_clk(d.head)) || !iova || !w || !h) return false;
    const uint32_t align = tiled ? kTiledPitchAlign : 8;
    if (uint64_t{w} * bytes_pp(fmt) > pitch || pitch % align || iova % (tiled ? kTiledPitchAlign : 4)) return false;
    if (d.active && (w > d.mode.hdisplay || h > d.mode.vdisplay)) return false;
    const Scanout sc{iova, pitch, w, h, fmt, tiled, true};
    if (d.scan.on && d.scan.pitch == pitch && d.scan.w == w && d.scan.h == h && d.scan.fmt == fmt && d.scan.tiled == tiled) {
        dw(d, kWindowHeader, kWindowASelect);
        dw(d, kStartAddr, iova);
    } else {
        window_program(d, sc);
    }
    d.scan = sc;
    commit(d, kWinAActReq);
    return !wait || poll_clear(d, kStateControl, kGeneralActReq | kWinAActReq);
}

bool display_flip_pending(Display& d) {
    return d.dc && block_up(*d.soc, disp_clk(d.head)) && (dr(d, kStateControl) & kWinAActReq);
}

bool display_wait_vblank(Display& d) {
    if (!d.active || !block_up(*d.soc, disp_clk(d.head))) return false;
    dw(d, kIntStatus, kVblankInt);
    for (uint32_t i = 0; i < kTimeoutSteps; ++i) {
        if (dr(d, kIntStatus) & kVblankInt) {
            dw(d, kIntStatus, kVblankInt);
            return true;
        }
        delay_us(kStepUs);
    }
    return false;
}

void display_off(Display& d) {
    if (!d.soc || !d.dc) return;
    dc_stop(d);
    rst_assert(*d.soc, kClkHdmi, true);
    rst_assert(*d.soc, disp_clk(d.head), true);
    d.active = d.took_over = d.scan.on = false;
}

} // namespace fb::tegra
