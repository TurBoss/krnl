// Shared Intel i915-family display, CRTC, plane, DPLL, LVDS, GPIO DDC, and HW cursor helpers
// Shared by Intel Gen3 (i915/i945/G33/Pineview) and Intel GMA 500 (Poulsbo US15W) drivers.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"
#include <stddef.h>
#include <stdint.h>

namespace fb::intel_disp {

enum class Pipe : uint8_t {
    kA = 0,
    kB = 1,
};

inline void mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline uint32_t disp_r32(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void disp_w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    mmio_w32(mmio, off, v);
    mb();
}

// --- GTT Control ---
constexpr uintptr_t kRegPgetblCtl  = 0x02020;
constexpr uint32_t  kPgetblEnabled = 1u << 0;
constexpr uint32_t  kGttPteValid   = 1u << 0;

// --- GPIO DDC I2C Bit-Bang Registers ---
constexpr uintptr_t kRegGpioA = 0x05010; // CRT / VGA DDC
constexpr uintptr_t kRegGpioB = 0x05014; // LVDS / DVI DDC
constexpr uintptr_t kRegGpioC = 0x05018;
constexpr uintptr_t kRegGpioD = 0x0501C;
constexpr uintptr_t kRegGpioE = 0x05020;
constexpr uintptr_t kRegGpioF = 0x05024;

constexpr uint32_t kGpioClkDirMask  = 1u << 0;
constexpr uint32_t kGpioClkDirOut   = 1u << 1;
constexpr uint32_t kGpioClkValMask  = 1u << 2;
constexpr uint32_t kGpioClkValIn    = 1u << 4;
constexpr uint32_t kGpioDataDirMask = 1u << 8;
constexpr uint32_t kGpioDataDirOut  = 1u << 9;
constexpr uint32_t kGpioDataValMask = 1u << 10;
constexpr uint32_t kGpioDataValIn   = 1u << 12;

// --- Display PLLs & Palettes ---
constexpr uintptr_t kRegDpllA    = 0x06014;
constexpr uintptr_t kRegDpllB    = 0x06018;
constexpr uintptr_t kRegDpllAMd  = 0x0601C;
constexpr uintptr_t kRegDpllBMd  = 0x06020;
constexpr uintptr_t kRegFpa0     = 0x06040;
constexpr uintptr_t kRegFpa1     = 0x06044;
constexpr uintptr_t kRegFpb0     = 0x06048;
constexpr uintptr_t kRegFpb1     = 0x0604C;
constexpr uintptr_t kRegPaletteA = 0x0A000;
constexpr uintptr_t kRegPaletteB = 0x0A800;

// --- Pipe A/B Timing & Output Registers ---
constexpr uintptr_t kRegHTotalA   = 0x60000;
constexpr uintptr_t kRegHBlankA   = 0x60004;
constexpr uintptr_t kRegHSyncA    = 0x60008;
constexpr uintptr_t kRegVTotalA   = 0x6000C;
constexpr uintptr_t kRegVBlankA   = 0x60010;
constexpr uintptr_t kRegVSyncA    = 0x60014;
constexpr uintptr_t kRegPipeASrc  = 0x6001C;

constexpr uintptr_t kRegHTotalB   = 0x61000;
constexpr uintptr_t kRegHBlankB   = 0x61004;
constexpr uintptr_t kRegHSyncB    = 0x61008;
constexpr uintptr_t kRegVTotalB   = 0x6100C;
constexpr uintptr_t kRegVBlankB   = 0x61010;
constexpr uintptr_t kRegVSyncB    = 0x61014;
constexpr uintptr_t kRegPipeBSrc  = 0x6101C;

constexpr uintptr_t kRegAdpa      = 0x61100;
constexpr uintptr_t kRegSdvob     = 0x61140;
constexpr uintptr_t kRegSdvoc     = 0x61160;
constexpr uintptr_t kRegLvds      = 0x61180;
constexpr uintptr_t kRegPpStatus  = 0x61200;
constexpr uintptr_t kRegPpControl = 0x61204;
constexpr uintptr_t kRegPfitCtrl  = 0x61230;

// --- Pipe A/B Config, Status, Cursor, Plane & VGA ---
constexpr uintptr_t kRegPipeAConf  = 0x70008;
constexpr uintptr_t kRegPipeAStat  = 0x70024;
constexpr uintptr_t kRegDspArb     = 0x70030;
constexpr uintptr_t kRegCurACntr   = 0x70080;
constexpr uintptr_t kRegCurABase   = 0x70084;
constexpr uintptr_t kRegCurAPos    = 0x70088;
constexpr uintptr_t kRegDspACntr   = 0x70180;
constexpr uintptr_t kRegDspAAddr   = 0x70184; // Also DSPABASE / DSPALINOFF
constexpr uintptr_t kRegDspAStride = 0x70188;
constexpr uintptr_t kRegDspAPos    = 0x7018C;
constexpr uintptr_t kRegDspASize   = 0x70190;
constexpr uintptr_t kRegDspASurf   = 0x7019C;

constexpr uintptr_t kRegPipeBConf  = 0x71008;
constexpr uintptr_t kRegPipeBStat  = 0x71024;
constexpr uintptr_t kRegCurBCntr   = 0x700C0;
constexpr uintptr_t kRegCurBBase   = 0x700C4;
constexpr uintptr_t kRegCurBPos    = 0x700C8;
constexpr uintptr_t kRegDspBCntr   = 0x71180;
constexpr uintptr_t kRegDspBAddr   = 0x71184; // Also DSPBBASE / DSPBLINOFF
constexpr uintptr_t kRegDspBStride = 0x71188;
constexpr uintptr_t kRegDspBPos    = 0x7118C;
constexpr uintptr_t kRegDspBSize   = 0x71190;
constexpr uintptr_t kRegDspBSurf   = 0x7119C;

constexpr uintptr_t kRegVgaCntrl   = 0x71400;

// --- Pipe-Indexed Register Accessors ---
constexpr uintptr_t dpll_reg(Pipe p)       { return p == Pipe::kB ? kRegDpllB      : kRegDpllA; }
constexpr uintptr_t dpll_md_reg(Pipe p)    { return p == Pipe::kB ? kRegDpllBMd    : kRegDpllAMd; }
constexpr uintptr_t fp0_reg(Pipe p)        { return p == Pipe::kB ? kRegFpb0       : kRegFpa0; }
constexpr uintptr_t fp1_reg(Pipe p)        { return p == Pipe::kB ? kRegFpb1       : kRegFpa1; }
constexpr uintptr_t palette_reg(Pipe p)    { return p == Pipe::kB ? kRegPaletteB   : kRegPaletteA; }
constexpr uintptr_t htotal_reg(Pipe p)     { return p == Pipe::kB ? kRegHTotalB    : kRegHTotalA; }
constexpr uintptr_t hblank_reg(Pipe p)     { return p == Pipe::kB ? kRegHBlankB    : kRegHBlankA; }
constexpr uintptr_t hsync_reg(Pipe p)      { return p == Pipe::kB ? kRegHSyncB     : kRegHSyncA; }
constexpr uintptr_t vtotal_reg(Pipe p)     { return p == Pipe::kB ? kRegVTotalB    : kRegVTotalA; }
constexpr uintptr_t vblank_reg(Pipe p)     { return p == Pipe::kB ? kRegVBlankB    : kRegVBlankA; }
constexpr uintptr_t vsync_reg(Pipe p)      { return p == Pipe::kB ? kRegVSyncB     : kRegVSyncA; }
constexpr uintptr_t pipe_src_reg(Pipe p)   { return p == Pipe::kB ? kRegPipeBSrc   : kRegPipeASrc; }
constexpr uintptr_t pipe_conf_reg(Pipe p)  { return p == Pipe::kB ? kRegPipeBConf  : kRegPipeAConf; }
constexpr uintptr_t pipe_stat_reg(Pipe p)  { return p == Pipe::kB ? kRegPipeBStat  : kRegPipeAStat; }
constexpr uintptr_t cur_cntr_reg(Pipe p)   { return p == Pipe::kB ? kRegCurBCntr   : kRegCurACntr; }
constexpr uintptr_t cur_base_reg(Pipe p)   { return p == Pipe::kB ? kRegCurBBase   : kRegCurABase; }
constexpr uintptr_t cur_pos_reg(Pipe p)    { return p == Pipe::kB ? kRegCurBPos    : kRegCurAPos; }
constexpr uintptr_t dsp_cntr_reg(Pipe p)   { return p == Pipe::kB ? kRegDspBCntr   : kRegDspACntr; }
constexpr uintptr_t dsp_addr_reg(Pipe p)   { return p == Pipe::kB ? kRegDspBAddr   : kRegDspAAddr; }
constexpr uintptr_t dsp_stride_reg(Pipe p) { return p == Pipe::kB ? kRegDspBStride : kRegDspAStride; }
constexpr uintptr_t dsp_pos_reg(Pipe p)    { return p == Pipe::kB ? kRegDspBPos    : kRegDspAPos; }
constexpr uintptr_t dsp_size_reg(Pipe p)   { return p == Pipe::kB ? kRegDspBSize   : kRegDspASize; }
constexpr uintptr_t dsp_surf_reg(Pipe p)   { return p == Pipe::kB ? kRegDspBSurf   : kRegDspASurf; }

// --- Display Bitfields ---
constexpr uint32_t kVgaDispDisable    = 1u << 31;
constexpr uint32_t kDpllVcoEnable     = 1u << 31;
constexpr uint32_t kDpllDvoHighSpeed  = 1u << 30;
constexpr uint32_t kDpllVgaModeDis    = 1u << 28;
constexpr uint32_t kDpllModeDacSerial = 1u << 26;
constexpr uint32_t kDpllModeLvds      = 2u << 26;
constexpr uint32_t kAdpaDacEnable     = 1u << 31;
constexpr uint32_t kAdpaVsyncHigh     = 1u << 4;
constexpr uint32_t kAdpaHsyncHigh     = 1u << 3;
constexpr uint32_t kSdvoEnable        = 1u << 31;
constexpr uint32_t kSdvoPipeSelMask   = 1u << 30;
constexpr uint32_t kSdvoVsyncHigh     = 1u << 4;
constexpr uint32_t kSdvoHsyncHigh     = 1u << 3;
constexpr uint32_t kSdvoDetected      = 1u << 2;
constexpr uint32_t kLvdsPortEn        = 1u << 31;
constexpr uint32_t kLvdsPipeSelMask   = 1u << 30;
constexpr uint32_t kLvdsPipeBSel      = 1u << 30;
constexpr uint32_t kPpStatusOn        = 1u << 31;
constexpr uint32_t kPpControlPowerOn  = 1u << 0;
constexpr uint32_t kPpControlUnlock   = 0xABCD0000u;
constexpr uint32_t kPfitEnable        = 1u << 31;
constexpr uint32_t kPipeConfEnable    = 1u << 31;
constexpr uint32_t kPipeConfState     = 1u << 30;
constexpr uint32_t kPipeStatVblank    = 1u << 1;
constexpr uint32_t kDspPlaneEnable    = 1u << 31;
constexpr uint32_t kDspPlaneGammaEn   = 1u << 30;
constexpr uint32_t kDspPlanePixMask   = 0xFu << 26;
constexpr uint32_t kDspPlaneBgrx888   = 6u << 26;
constexpr uint32_t kDspPlaneBgra888   = 7u << 26;
constexpr uint32_t kDspPlanePipeBSel  = 1u << 24;
constexpr uint32_t kCurModeArgb64x64  = 0x27u;
constexpr uint32_t kCurPipeBSel       = 1u << 28;

// --- VESA Mode Timing Table (RefClk = 96 MHz, P2 = 10) ---
struct ModeTiming {
    uint32_t width, height;
    uint32_t htotal, hsync_start, hsync_end;
    uint32_t vtotal, vsync_start, vsync_end;
    bool     hsync_pos, vsync_pos;
    // Gen3 / Poulsbo DPLL dividers: m = 5*(m1+2) + (m2+2), vco = 96*m/(n+2), dot = vco/(p1*10)
    uint32_t n, m1, m2, p1;
    // Pineview DPLL dividers: m = m2+2, vco = 96*m/pnv_n, dot = vco/(p1*10)
    uint32_t pnv_n, pnv_m2;
};

inline constexpr ModeTiming kI915Modes[] = {
    // 640x480@60Hz (25.175 MHz -> 25.143 MHz: n=4, m1=18, m2=8 -> m=110, vco=1760 MHz, p1=7)
    { 640,  480,  800,  656,  752,  525,  490,  492, false, false, 4, 18,  8, 7, 6, 108},
    // 800x600@60Hz (40.000 MHz -> 40.000 MHz: n=4, m1=16, m2=8 -> m=100, vco=1600 MHz, p1=4)
    { 800,  600, 1056,  840,  968,  628,  601,  605, true,  true,  4, 16,  8, 4, 6,  98},
    // 1024x768@60Hz (65.000 MHz -> 65.067 MHz: n=4, m1=20, m2=10 -> m=122, vco=1952 MHz, p1=3)
    {1024,  768, 1344, 1048, 1184,  806,  771,  777, false, false, 4, 20, 10, 3, 6, 120},
    // 1280x1024@60Hz (108.000 MHz -> 108.000 MHz: n=2, m1=14, m2=8 -> m=90, vco=2160 MHz, p1=2)
    {1280, 1024, 1688, 1328, 1440, 1066, 1025, 1028, true,  true,  2, 14,  8, 2, 4,  88},
};

inline const ModeTiming* find_mode(uint32_t width, uint32_t height) {
    for (const auto& cand : kI915Modes) {
        if (cand.width == width && cand.height == height) return &cand;
    }
    return nullptr;
}

// --- Intel GPIO I2C DDC Bit-Bang Adapter ---
struct GpioI2cCtx {
    uintptr_t mmio;
    uintptr_t reg;
};

inline void gpio_set_lines(void* ctx, bool sda_hi, bool scl_hi) {
    const auto* c = reinterpret_cast<const GpioI2cCtx*>(ctx);
    uint32_t v = kGpioClkDirMask | kGpioClkValMask | kGpioDataDirMask | kGpioDataValMask;
    if (!scl_hi) v |= kGpioClkDirOut;
    if (!sda_hi) v |= kGpioDataDirOut;
    disp_w32(c->mmio, c->reg, v);
    (void)disp_r32(c->mmio, c->reg);
}

inline bool gpio_get_sda(void* ctx) {
    const auto* c = reinterpret_cast<const GpioI2cCtx*>(ctx);
    return (disp_r32(c->mmio, c->reg) & kGpioDataValIn) != 0u;
}

inline bool gpio_get_scl(void* ctx) {
    const auto* c = reinterpret_cast<const GpioI2cCtx*>(ctx);
    return (disp_r32(c->mmio, c->reg) & kGpioClkValIn) != 0u;
}

inline constexpr i2c::BitBangOps kGpioI2cOps = {gpio_set_lines, gpio_get_sda, gpio_get_scl};

inline bool probe_edid_gpio(uintptr_t mmio, uintptr_t gpio_reg, EdidModeInfo* out) {
    GpioI2cCtx ctx{mmio, gpio_reg};
    i2c::BitBang ddc;
    edid_ddc_init(ddc, &kGpioI2cOps, &ctx, "intel GPIO DDC");
    return edid_read(ddc.ad, out);
}

// --- GTT Helpers ---
inline uint32_t count_valid_gtt_pages(uintptr_t gtt_va, uint32_t gtt_max_entries, uint32_t max_pages) {
    if (gtt_va == 0 || gtt_max_entries == 0u) return 0u;
    const uint32_t limit = (max_pages < gtt_max_entries) ? max_pages : gtt_max_entries;
    uint32_t valid = 0u;
    uint32_t prev_phys = 0u;
    for (uint32_t p = 0; p < limit; ++p) {
        const uint32_t pte = mmio_r32(gtt_va, static_cast<uintptr_t>(p) * 4u);
        if ((pte & kGttPteValid) == 0u) break;
        const uint32_t phys = pte & 0xFFFFF000u;
        // BIOS fills unused GTT slots above stolen RAM with a repeated scratch page.
        if (p > 0u && phys == prev_phys) return valid - 1u;
        prev_phys = phys;
        ++valid;
    }
    return valid;
}

// --- Shared Display Operations ---
inline void wait_vblank(uintptr_t mmio, Pipe pipe) {
    if ((disp_r32(mmio, pipe_conf_reg(pipe)) & kPipeConfEnable) == 0u) return;
    const uintptr_t stat_reg = pipe_stat_reg(pipe);
    const uint32_t st = disp_r32(mmio, stat_reg);
    disp_w32(mmio, stat_reg, (st & 0xFFFF0000u) | kPipeStatVblank);
    for (uint32_t i = 0; i < 400000u; ++i) {
        if ((disp_r32(mmio, stat_reg) & kPipeStatVblank) != 0u) break;
    }
}

inline uint32_t set_plane_scanout(uintptr_t mmio, Pipe pipe, uint32_t vram_off, bool vsync, bool write_surf) {
    const uint32_t aligned = vram_off & ~0x3Fu;
    disp_w32(mmio, dsp_addr_reg(pipe), aligned);
    (void)disp_r32(mmio, dsp_addr_reg(pipe));
    if (write_surf) {
        disp_w32(mmio, dsp_surf_reg(pipe), aligned);
        (void)disp_r32(mmio, dsp_surf_reg(pipe));
    }
    // Wait for vblank AFTER programming the new base so the CRTC has latched the new buffer
    // and finished scanning out the previous buffer before the caller reuses it (prevents flicker).
    if (vsync) wait_vblank(mmio, pipe);
    return aligned;
}

inline void program_linear_palette(uintptr_t mmio, Pipe pipe) {
    const uintptr_t pal = palette_reg(pipe);
    for (uint32_t i = 0; i < 256u; ++i) {
        disp_w32(mmio, pal + i * 4u, (i << 16) | (i << 8) | i);
    }
}

inline void program_pipe_timings(uintptr_t mmio, Pipe pipe, const ModeTiming& m, bool write_dsp_size_pos) {
    disp_w32(mmio, htotal_reg(pipe),   ((m.htotal - 1u) << 16) | (m.width - 1u));
    disp_w32(mmio, hblank_reg(pipe),   ((m.htotal - 1u) << 16) | (m.width - 1u));
    disp_w32(mmio, hsync_reg(pipe),    ((m.hsync_end - 1u) << 16) | (m.hsync_start - 1u));
    disp_w32(mmio, vtotal_reg(pipe),   ((m.vtotal - 1u) << 16) | (m.height - 1u));
    disp_w32(mmio, vblank_reg(pipe),   ((m.vtotal - 1u) << 16) | (m.height - 1u));
    disp_w32(mmio, vsync_reg(pipe),    ((m.vsync_end - 1u) << 16) | (m.vsync_start - 1u));
    if (write_dsp_size_pos) {
        disp_w32(mmio, dsp_size_reg(pipe), ((m.height - 1u) << 16) | (m.width - 1u));
        disp_w32(mmio, dsp_pos_reg(pipe),  0u);
    }
    disp_w32(mmio, pipe_src_reg(pipe), ((m.width - 1u) << 16) | (m.height - 1u));
}

inline void ensure_lvds_panel_power(uintptr_t mmio, bool wait_on) {
    const uint32_t pp = disp_r32(mmio, kRegPpControl);
    disp_w32(mmio, kRegPpControl, (pp & 0x0000FFFFu) | kPpControlUnlock | kPpControlPowerOn);
    if (wait_on) {
        for (uint32_t i = 0; i < 40000u; ++i) {
            if ((disp_r32(mmio, kRegPpStatus) & kPpStatusOn) != 0u) break;
        }
    }
}

struct ActivePipeInfo {
    bool     enabled = false;
    bool     plane_enabled = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t surf_off = 0;
    uint32_t bpp = 32;
};

inline ActivePipeInfo read_active_pipe(uintptr_t mmio, Pipe pipe) {
    ActivePipeInfo info{};
    const uint32_t conf = disp_r32(mmio, pipe_conf_reg(pipe));
    if ((conf & kPipeConfEnable) == 0u) return info;
    info.enabled = true;

    const uint32_t src = disp_r32(mmio, pipe_src_reg(pipe));
    info.width  = ((src >> 16) & 0x0FFFu) + 1u;
    info.height = (src & 0x0FFFu) + 1u;

    const uint32_t cntr = disp_r32(mmio, dsp_cntr_reg(pipe));
    info.plane_enabled = (cntr & kDspPlaneEnable) != 0u;
    info.stride        = disp_r32(mmio, dsp_stride_reg(pipe));
    info.surf_off      = disp_r32(mmio, dsp_addr_reg(pipe)) & ~0x3Fu;

    const uint32_t pfmt = cntr & kDspPlanePixMask;
    if (pfmt == (0x2u << 26)) info.bpp = 8u;
    else if (pfmt == (0x4u << 26) || pfmt == (0x5u << 26)) info.bpp = 16u;
    else info.bpp = 32u;
    return info;
}

// --- Shared 64x64 ARGB8888 Hardware Cursor Helpers ---
inline uint32_t encode_cursor_pos(int32_t x, int32_t y, uint32_t hot_x, uint32_t hot_y) {
    const int32_t px = x - static_cast<int32_t>(hot_x);
    const int32_t py = y - static_cast<int32_t>(hot_y);
    uint32_t pos = 0u;
    if (px < 0) {
        const uint32_t ax = static_cast<uint32_t>(-px);
        pos |= (1u << 15) | ((ax < 4096u ? ax : 4095u) & 0xFFFu);
    } else {
        const uint32_t ax = static_cast<uint32_t>(px);
        pos |= (ax < 4096u ? ax : 4095u) & 0xFFFu;
    }
    if (py < 0) {
        const uint32_t ay = static_cast<uint32_t>(-py);
        pos |= (1u << 31) | (((ay < 4096u ? ay : 4095u) & 0xFFFu) << 16);
    } else {
        const uint32_t ay = static_cast<uint32_t>(py);
        pos |= ((ay < 4096u ? ay : 4095u) & 0xFFFu) << 16;
    }
    return pos;
}

inline uint32_t cursor_cntr_val(Pipe pipe, bool visible) {
    if (!visible) return 0u;
    return kCurModeArgb64x64 | (pipe == Pipe::kB ? kCurPipeBSel : 0u);
}

inline void set_cursor_hw(uintptr_t mmio, Pipe pipe, bool visible, uint32_t hw_base, uint32_t pos) {
    disp_w32(mmio, cur_cntr_reg(pipe), cursor_cntr_val(pipe, visible));
    disp_w32(mmio, cur_pos_reg(pipe), pos);
    disp_w32(mmio, cur_base_reg(pipe), hw_base);
}

} // namespace fb::intel_disp
