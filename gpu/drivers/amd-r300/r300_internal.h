// AMD Radeon R300 / R400 / R500 (9500-9800, X300-X850, X1300-X1950) KMS, 2D & CP PM4 driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/drm.h"
#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"
#include "drivers/common/pm4.h"
#include "drivers/fb_drv.h"
#include "drivers/amd-r300/mmio.h"
#include "drivers/amd-r300/r300_regs.h"

// Native AMD R300 / R400 / R500 (R300, R350, R360, RV350, RV360, RV370, RV380,
// R420, R423, R430, R480, RV410, RS480, RS482, RV515, RV516, R520, RV530, RV560, RV570, R580) driver:
// - Display / KMS: Legacy CRTC1 + PPLL + DDC2B (R300/R400) & AVIVO D1CRTC/D1GRPH/D1CUR + P1PLL + DDC1 (R500)
// - 64x64 ARGB8888 Hardware Cursor (Legacy CRTC1 24+8 alpha on R300/R400, AVIVO D1CUR on R500)
// - 32 KiB CP PM4 Ring Buffer in reserved VRAM tail + GEN_INT SW IRQ fence + RBBM_SOFT_RESET recovery
// - Hardware 2D Blitter (fill, blit, 1bpp mono HOST_DATA expansion)
//
// BAR0 = linear VRAM aperture (mapped write-combining, driver uses up to 32 MiB).
// BAR2 = 64 KiB MMIO register aperture (0x0000..0xFFFF).


#pragma once

namespace fb::r300 {


// --- Chipset Generation ---
enum class R300Gen : uint8_t {
    kR300 = 0, // R300 / R350 / R360 / RV350 / RV360 / RV370 / RV380
    kR400 = 1, // R420 / R423 / R430 / R480 / RV410 / RS480 / RS482
    kR500 = 2, // RV515 / RV516 / R520 / RV530 / RV560 / RV570 / R580 (AVIVO + R500 US)
};

// Families (Linux include/drm/drm_pciids.h), in the order of the chip table
enum class R300Family : uint8_t {
    kR300, kR350, kRV350, kRV380, kRS480, kR420, kR423, kRV410, kRV515, kR520, kRV530, kRV560, kRV570, kR580,
};
struct R300Chip {
    const char* name;
    R300Family family;
    R300Gen gen;
    uint8_t vert_fpus; // vertex shader engines, 0: none (IGP)
    uint16_t hiz_ram, zmask_ram; // dwords of the HiZ and zmask RAM of a pipe, 0: none (Mesa r300_chipset.c:44-122)
    const char* fw;    // CP microcode radeon/<fw>_cp.bin
};

// --- MMIO Register Offsets (BAR2) ---
// Common / Legacy Clock, IRQ, Reset, MC
constexpr uintptr_t kRegClockCntlIndex      = 0x0008;
constexpr uintptr_t kRegClockCntlData       = 0x000C;
constexpr uintptr_t kRegGenIntCntl          = 0x0040;
constexpr uintptr_t kRegGenIntStatus        = 0x0044;
constexpr uintptr_t kRegCrtcGenCntl         = 0x0050;
constexpr uintptr_t kRegCrtcExtCntl         = 0x0054;
constexpr uintptr_t kRegDacCntl             = 0x0058;
constexpr uintptr_t kRegCrtcStatus          = 0x005C;
constexpr uintptr_t kRegGpioVgaDdc          = 0x0060;
constexpr uintptr_t kRegMcIndIndex          = 0x0070;
constexpr uintptr_t kRegMcIndData           = 0x0074;
constexpr uintptr_t kRegPaletteIndex        = 0x00B0;
constexpr uintptr_t kRegPaletteData         = 0x00B4;
constexpr uintptr_t kRegRbbmSoftReset       = 0x00F0;
constexpr uintptr_t kRegMcFbLocation        = 0x0148;

// Legacy CRTC1 & HW Cursor (R300 / R400)
constexpr uintptr_t kRegCrtcHTotalDisp      = 0x0200;
constexpr uintptr_t kRegCrtcHSyncStrtWid    = 0x0204;
constexpr uintptr_t kRegCrtcVTotalDisp      = 0x0208;
constexpr uintptr_t kRegCrtcVSyncStrtWid    = 0x020C;
constexpr uintptr_t kRegCrtcVlineCrnt       = 0x0210;
constexpr uintptr_t kRegCrtcOffset          = 0x0224;
constexpr uintptr_t kRegCrtcOffsetCntl      = 0x0228;
constexpr uintptr_t kRegCrtcPitch           = 0x022C;
constexpr uintptr_t kRegOvrClr              = 0x0230;
constexpr uintptr_t kRegOvrWidLeftRight     = 0x0234;
constexpr uintptr_t kRegOvrWidTopBottom     = 0x0238;
constexpr uintptr_t kRegDisplayBaseAddr     = 0x023C;
constexpr uintptr_t kRegCurOffset           = 0x0260;
constexpr uintptr_t kRegCurHorzVertPosn     = 0x0264;
constexpr uintptr_t kRegCurHorzVertOff      = 0x0268;
constexpr uintptr_t kRegSurfaceCntl         = 0x0B00;

// AVIVO Display, PLL & DDC1 (R500)
constexpr uintptr_t kRegVgaRenderControl    = 0x0300;
constexpr uintptr_t kRegD1VgaControl        = 0x0330;
constexpr uintptr_t kRegP1PllCntl           = 0x0400;
constexpr uintptr_t kRegP1PllFbDiv          = 0x0418;
constexpr uintptr_t kRegP1PllRefDiv         = 0x041C;
constexpr uintptr_t kRegP1PllPostDiv        = 0x0420;
constexpr uintptr_t kRegD1CrtcHTotal        = 0x6000;
constexpr uintptr_t kRegD1CrtcHBlankStartEnd = 0x6004;
constexpr uintptr_t kRegD1CrtcHSyncA        = 0x6008;
constexpr uintptr_t kRegD1CrtcHSyncACntl    = 0x600C;
constexpr uintptr_t kRegD1CrtcVTotal        = 0x6020;
constexpr uintptr_t kRegD1CrtcVBlankStartEnd = 0x6024;
constexpr uintptr_t kRegD1CrtcVSyncA        = 0x6028;
constexpr uintptr_t kRegD1CrtcVSyncACntl    = 0x602C;
constexpr uintptr_t kRegD1CrtcControl       = 0x6080;
constexpr uintptr_t kRegD1CrtcBlankControl  = 0x6084;
constexpr uintptr_t kRegD1CrtcInterlaceCntl = 0x6088;
constexpr uintptr_t kRegD1CrtcUpdateLock    = 0x60E0;
constexpr uintptr_t kRegD1GrphEnable        = 0x6100;
constexpr uintptr_t kRegD1GrphControl       = 0x6104;
constexpr uintptr_t kRegD1GrphPrimaryAddr   = 0x6110;
constexpr uintptr_t kRegD1GrphSecondaryAddr = 0x6118;
constexpr uintptr_t kRegD1GrphPitch         = 0x6120;
constexpr uintptr_t kRegD1GrphSurfOffX      = 0x6124;
constexpr uintptr_t kRegD1GrphSurfOffY      = 0x6128;
constexpr uintptr_t kRegD1GrphXStart        = 0x612C;
constexpr uintptr_t kRegD1GrphYStart        = 0x6130;
constexpr uintptr_t kRegD1GrphXEnd          = 0x6134;
constexpr uintptr_t kRegD1GrphYEnd          = 0x6138;
constexpr uintptr_t kRegD1GrphUpdate        = 0x6144;
constexpr uintptr_t kRegD1GrphFlipControl   = 0x6148;
constexpr uintptr_t kRegD1CurControl        = 0x6400;
constexpr uintptr_t kRegD1CurSurfaceAddr    = 0x6408;
constexpr uintptr_t kRegD1CurSize           = 0x6410;
constexpr uintptr_t kRegD1CurPosition       = 0x6414;
constexpr uintptr_t kRegD1CurHotSpot        = 0x6418;
constexpr uintptr_t kRegD1CurUpdate         = 0x6424;
constexpr uintptr_t kRegD1ModeDesktopSize   = 0x6530;
constexpr uintptr_t kRegD1ModeViewportStart = 0x6580;
constexpr uintptr_t kRegD1ModeViewportSize  = 0x6584;
constexpr uintptr_t kRegDcGpioDdc1Mask      = 0x7E40;
constexpr uintptr_t kRegDcGpioDdc1A         = 0x7E44;
constexpr uintptr_t kRegDcGpioDdc1En        = 0x7E48;
constexpr uintptr_t kRegDcGpioDdc1Y         = 0x7E4C;

// Command Processor (CP) & RBBM
constexpr uintptr_t kRegCpRbBase            = 0x0700;
constexpr uintptr_t kRegCpRbCntl            = 0x0704;
constexpr uintptr_t kRegCpRbRptrAddr        = 0x070C;
constexpr uintptr_t kRegCpRbRptr            = 0x0710;
constexpr uintptr_t kRegCpRbWptr            = 0x0714;
constexpr uintptr_t kRegCpCsqCntl           = 0x0740;
constexpr uintptr_t kRegRbbmStatus          = 0x0E40;

// 2D GUI Engine & Synchronization
constexpr uintptr_t kRegSrcPitchOffset      = 0x1428;
constexpr uintptr_t kRegDstPitchOffset      = 0x142C;
constexpr uintptr_t kRegSrcYX               = 0x1434;
constexpr uintptr_t kRegDstYX               = 0x1438;
constexpr uintptr_t kRegDstHeightWidth      = 0x143C;
constexpr uintptr_t kRegDpGuiMasterCntl     = 0x146C;
constexpr uintptr_t kRegDpBrushFrgdClr      = 0x147C;
constexpr uintptr_t kRegDpSrcFrgdClr        = 0x15D8;
constexpr uintptr_t kRegDpSrcBkgdClr        = 0x15DC;
constexpr uintptr_t kRegDpCntl              = 0x16C0;
constexpr uintptr_t kRegDpDatatype          = 0x16C4;
constexpr uintptr_t kRegDpWriteMask         = 0x16CC;
constexpr uintptr_t kRegDefaultScBottomR    = 0x16E8;
constexpr uintptr_t kRegScTopLeft           = 0x16EC;
constexpr uintptr_t kRegScBottomRight       = 0x16F0;
constexpr uintptr_t kRegWaitUntil           = 0x1720;
constexpr uintptr_t kRegIsyncCntl           = 0x1724;
constexpr uintptr_t kRegHostData0           = 0x17C0;
constexpr uintptr_t kRegHostDataLast        = 0x17E0;
constexpr uintptr_t kRegRb2dDstCacheCtl     = 0x342C;

// Indirect Legacy PLL Register Indices
constexpr uint8_t kPllPpllCntl              = 0x02;
constexpr uint8_t kPllPpllRefDiv            = 0x03;
constexpr uint8_t kPllPpllDiv3              = 0x07;
constexpr uint8_t kPllVclkEcpCntl           = 0x08;
constexpr uint8_t kPllHTotalCntl            = 0x09;

// Bitfields
constexpr uint32_t kPllWrEn                 = 1u << 7;
constexpr uint32_t kPllDivSel3              = 3u << 8;
constexpr uint32_t kPpllReset               = 1u << 0;
constexpr uint32_t kPpllSleep               = 1u << 1;
constexpr uint32_t kPpllAtomicUpdateEn      = 1u << 14;
constexpr uint32_t kPpllVgaAtomicUpdateEn   = 1u << 15;

constexpr uint32_t kCrtcPixWidth32          = 6u << 8;
constexpr uint32_t kCrtcCurEn               = 1u << 16;
constexpr uint32_t kCrtcCurModeArgb         = 2u << 20; // 24-bit color + 8-bit pre-mult alpha
constexpr uint32_t kCrtcCurModeMask         = 3u << 20;
constexpr uint32_t kCrtcExtDispEn           = 1u << 24;
constexpr uint32_t kCrtcEn                  = 1u << 25;

constexpr uint32_t kCrtcVgaAtiLinear        = 1u << 3;
constexpr uint32_t kCrtcXcrtCntEn           = 1u << 4;
constexpr uint32_t kCrtcCrtOn               = 1u << 15;

constexpr uint32_t kDac8BitEn               = 1u << 0;
constexpr uint32_t kDacVgaAdrEn             = 1u << 8;
constexpr uint32_t kDacMaskAll              = 0xFF000000u;

constexpr uint32_t kGenIntSwEn              = 1u << 25;
constexpr uint32_t kGenIntSwTest            = 1u << 25;
constexpr uint32_t kGenIntSwFire            = 1u << 26;

constexpr uint32_t kRbbmFifoMask            = 0x7Fu;
constexpr uint32_t kRbbmGuiActive           = 1u << 31;
constexpr uint32_t kSoftResetEngineMask     = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) |
                                              (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7);

constexpr uint32_t kDstCacheFlushAll        = 0x0Fu;
constexpr uint32_t kDstCacheBusy            = 1u << 31;
constexpr uint32_t kZCacheFlushAll          = 0x03u;

// 2D DP_GUI_MASTER_CNTL flags
constexpr uint32_t kGmcSrcPitchOffCntl      = 1u << 0;
constexpr uint32_t kGmcDstPitchOffCntl      = 1u << 1;
constexpr uint32_t kGmcBrushSolidColor      = 13u << 4;
constexpr uint32_t kGmcBrushNone            = 15u << 4;
constexpr uint32_t kGmcDst16Bpp             = 4u << 8;
constexpr uint32_t kGmcDst32Bpp             = 6u << 8;
constexpr uint32_t kGmcSrcDatatypeMonoFgBg  = 0u << 12;
constexpr uint32_t kGmcSrcDatatypeColor     = 3u << 12;
constexpr uint32_t kGmcRop3SrcCopy          = 0xCCu << 16;
constexpr uint32_t kGmcRop3PatCopy          = 0xF0u << 16;
constexpr uint32_t kGmcDpSrcSourceMem       = 2u << 24;
constexpr uint32_t kGmcDpSrcSourceHost      = 3u << 24;
constexpr uint32_t kGmcClrCmpCntlDis        = 1u << 28;
constexpr uint32_t kGmcAuxClipDis           = 1u << 29;
constexpr uint32_t kDpBytePixOrder          = 1u << 24;

// --- Reserved VRAM Tail Layout (top 64 KiB of mapped VRAM) ---
// [tail + 0x0000 .. +0x8000): 32 KiB CP PM4 Ring Buffer (8192 dwords)
// [tail + 0x8000 .. +0xC000): 16 KiB 64x64 ARGB8888 HW Cursor Surface
constexpr uint32_t kTailReserveBytes        = 64u * 1024u;
constexpr uint32_t kRingOffRel              = 0x0000u;
constexpr uint32_t kRingBytes               = 32u * 1024u;
constexpr uint32_t kRingDwords              = kRingBytes >> 2;
constexpr uint32_t kRingMaskDw              = kRingDwords - 1u;
constexpr uint32_t kCursorOffRel            = 0x8000u;
// [tail + 0xC000 .. +0xF000): 12 KiB of constant vertex attributes for the vertex fetcher
// [tail + 0xF000 .. +0xFC00): the stipple patterns as R8 textures, polygon 32x32 at +0xF000, line 16x1 at +0xF800
// [tail + 0xFC00 .. +0x10000): occlusion counts the pipes write, one dword each, until the CPU adds them up
constexpr uint32_t kAttrOffRel              = 0xC000u, kAttrBytes = 0x3000u;
constexpr uint32_t kPolyStippleOffRel       = 0xF000u, kLineStippleOffRel = 0xF800u;
constexpr uint32_t kZpassOffRel             = 0xFC00u, kZpassSlots = 0x100u;

struct R300Pipe;

struct R300Dev {
    FbDev          base{};
    abi::IoRing*   ring = nullptr;
    uintptr_t      mmio = 0;
    uint16_t       device_id = 0;
    uint32_t       irq = 0;
    bool           irq_claimed = false;
    bool           cp_ucode_loaded = false;
    const R300Chip* chip = nullptr;
    R300Gen        gen = R300Gen::kR300;
    bool           is_r500 = false;
    uint32_t       gb_pipes = 1;
    uint32_t       z_pipes = 1;    // pipes of the HiZ and zmask RAM
    uint32_t       tile_config = 0;

    uint32_t       mc_fb_base = 0;
    uint32_t       scanout_vram_off = 0;
    uint32_t       ring_vram_off = 0;
    uintptr_t      ring_va = 0;
    uint32_t       cursor_vram_off = 0;
    uintptr_t      cursor_va = 0;

    // CP Ring state
    bool           cp_enabled = false;
    bool           cp_3d_dirty = false;
    bool           cp_2d_dirty = false;
    uint32_t       cp_csq_cntl = 0;
    uint32_t       cp_wptr = 0;
    uint32_t       cp_pending = 0;
    uint32_t       cp_reset_count = 0;

    // Cursor state
    int32_t        cur_x = 0;
    int32_t        cur_y = 0;
    uint32_t       cur_hot_x = 0;
    uint32_t       cur_hot_y = 0;
    bool           cur_ready = false;
    bool           cur_visible = false;

    // EDID preferred mode
    EdidModeInfo   edid{};

    // 3D: what the card has of the draw state, and the fragment program it runs
    R300Pipe*      pipe = nullptr;
};

extern R300Dev g_r300;

const R300Chip& r300_chip(uint16_t dev_id);
const R300Chip& r300_chip_of(R300Family f);
bool r300_cp_load(R300Dev* d, const uint8_t* fw, size_t len);
void r300_gpu_init(R300Dev* d);
void r300_ring_start(R300Dev* d);
bool r300_init_pipe(R300Dev* d);
bool r300_probe_edid(R300Dev* d);
void r300_wait_fifo(R300Dev* d, uint32_t entries);
void r300_flush_caches_mmio(R300Dev* d);
bool r300_cp_flush(R300Dev* d);
void r300_cp_reserve(R300Dev* d, uint32_t dwords);
void r300_emit_reg(R300Dev* d, uintptr_t reg, uint32_t val);
void r300_emit_reg_seq(R300Dev* d, uintptr_t reg, const uint32_t* vals, uint32_t count);
void r300_cp_init(R300Dev* d);
void r300_engine_reset(R300Dev* d);
void r300_wait_idle_mmio(R300Dev* d);
void r300_sync_3d_to_2d(R300Dev* d);
void r300_sync_2d_to_3d(R300Dev* d);
void r300_hw_wait_idle(FbDev* self);
void r300_set_legacy_pll(R300Dev* d, uint32_t dotclk_khz);
void r500_set_avivo_pll(R300Dev* d, uint32_t dotclk_khz);
bool r300_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t bpp);
bool r300_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool r300_hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool r300_hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);
void r300_init_2d(R300Dev* d);
bool r300_hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                       uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
bool r300_hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                     uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
bool r300_hw_blit_mono1bpp(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                           uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           uint32_t fg_rgb, uint32_t bg_rgb,
                           const uint8_t* bits, size_t bits_len);


inline uint32_t r32(const R300Dev* d, uintptr_t reg) { return mmio_rd(d->mmio, reg); }
inline void     w32(const R300Dev* d, uintptr_t reg, uint32_t v) { mmio_wr(d->mmio, reg, v); }

inline void r300_cp_push(R300Dev* d, uint32_t dw) {
    auto* rb = reinterpret_cast<volatile uint32_t*>(d->ring_va);
    rb[d->cp_wptr] = abi::cpu_to_le32(dw);
    d->cp_wptr = (d->cp_wptr + 1u) & kRingMaskDw;
    ++d->cp_pending;
}

// --- Legacy Indirect PLL (R300 / R400) ---
inline uint32_t r_pll(const R300Dev* d, uint8_t idx) {
    w32(d, kRegClockCntlIndex, (r32(d, kRegClockCntlIndex) & ~0xBFu) | static_cast<uint32_t>(idx & 0x3Fu));
    return r32(d, kRegClockCntlData);
}

inline void w_pll(const R300Dev* d, uint8_t idx, uint32_t val) {
    w32(d, kRegClockCntlIndex, (r32(d, kRegClockCntlIndex) & ~0xBFu) |
        static_cast<uint32_t>(idx & 0x3Fu) | kPllWrEn);
    w32(d, kRegClockCntlData, val);
}

// --- Hardware 2D Blitter ---
inline uint64_t r300_hw_pitch_bytes(uint32_t pitch_px, uint32_t bpp_bytes) {
    return (static_cast<uint64_t>(pitch_px) * bpp_bytes + 63u) & ~uint64_t(63u);
}

// Pitch in units of 64 bytes and address in units of 1 KiB; what the address has below that is added to x
inline uint32_t r300_pitch_offset_bpp(uint32_t mc_base, uint32_t vram_off, uint32_t pitch_px, uint32_t bpp_bytes, uint32_t& x) {
    const uint32_t pitch_64b = ((pitch_px * bpp_bytes) + 63u) >> 6, at = mc_base + vram_off;
    x += (at & 1023u) / bpp_bytes;
    return (pitch_64b << 22) | (at >> 10 & 0x3FFFFFu);
}

} // namespace fb::r300
