// Matrox Parhelia (Parhelia-512, Parhelia8x, Parhelia-LX, P690): registers, chip table, DMA CS
// Ported from René Rebe's Linux DRM & Mesa Parhelia drivers (git-parhelia).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/pci.h"
#include "drivers/common/edid.h"
#include "drivers/common/gpu_util.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"

namespace fb::parhelia {

enum class ClockFamily : uint8_t { kHslpar, kSun90 };
enum class OutputFamily : uint8_t { kOriginal, kLx, kP690 };

struct ChipInfo {
    uint16_t     device;
    const char*  name;
    uint8_t      tex_units;
    ClockFamily  clock_family;
    OutputFamily output_family;
    uint32_t     max_clock_khz;
};

constexpr ChipInfo kChips[] = {
    {abi::kPciDevMatroxParhelia512, "matrox-parhelia-512", 4, ClockFamily::kHslpar, OutputFamily::kOriginal, 400000u},
    {abi::kPciDevMatroxParhelia8x,  "matrox-parhelia-8x",  4, ClockFamily::kHslpar, OutputFamily::kOriginal, 400000u},
    {abi::kPciDevMatroxParheliaLx,  "matrox-parhelia-lx",  2, ClockFamily::kHslpar, OutputFamily::kLx,       400000u},
    {abi::kPciDevMatroxParheliaLx2, "matrox-parhelia-lx2", 2, ClockFamily::kSun90,  OutputFamily::kLx,       400000u},
    {abi::kPciDevMatroxP690,        "matrox-p690",         2, ClockFamily::kSun90,  OutputFamily::kP690,     400000u},
};

// ---------------------------------------------------------------------------
// MMIO registers
// ---------------------------------------------------------------------------
constexpr uint32_t kMmioWriteback    = 0x0400u;
constexpr uint32_t kMmioRingStart    = 0x0404u;
constexpr uint32_t kMmioRingEnd      = 0x0408u; // end | 3
constexpr uint32_t kMmioFenceDone    = 0x041Cu;
constexpr uint32_t kMmioBmStatus     = 0x08F0u;
constexpr uint32_t kMmioIrqStatus    = 0x08F4u;
constexpr uint32_t kMmioIrqAck       = 0x08F8u;
constexpr uint32_t kMmioIrqMask      = 0x08FCu;
constexpr uint32_t kIrqVblankHead0   = 1u << 1;
constexpr uint32_t kIrqEngine        = 1u << 16;

// Pixel synthesisers
constexpr uint32_t kRegFsHslparPix   = 0x0E18u;
constexpr uint32_t kRegFsSun90Fs2    = 0x0E38u; // Head 0
constexpr uint32_t kRegFsSun90Fs3    = 0x0E3Cu; // Head 1

// Display controllers (head 0 = 0x1800 / 0x1900, head 1 = 0x1A00 / 0x1B00)
constexpr uint32_t kDcBase           = 0x1800u;
constexpr uint32_t kDctBase          = 0x1900u;
constexpr uint32_t kDcStride         = 0x0200u;

constexpr uint32_t kDcCtrl           = 0x000u;
constexpr uint32_t kDcXpan           = 0x004u;
constexpr uint32_t kDcHdisp          = 0x008u;
constexpr uint32_t kDcStart          = 0x024u;
constexpr uint32_t kDcFormat         = 0x034u;
constexpr uint32_t kDcLutIndex       = 0x038u;
constexpr uint32_t kDcLutR           = 0x03Cu;
constexpr uint32_t kDcLutG           = 0x040u;
constexpr uint32_t kDcLutB           = 0x044u;
constexpr uint32_t kDcYpan           = 0x048u;
constexpr uint32_t kDcVdisp          = 0x04Cu;
constexpr uint32_t kDcParams         = 0x088u;
constexpr uint32_t kDcLutLatch       = 1u << 31;

// Parhelia 64x64 16-color + 5-bit-alpha planar hardware cursor (DC + 0xC0)
constexpr uint32_t kCursorOff        = 0x00C0u;
constexpr uint32_t kCursorColor      = 0x0000u;
constexpr uint32_t kCursorCtl        = 0x0004u;
constexpr uint32_t kCursorPos        = 0x0008u;
constexpr uint32_t kCursorAddr       = 0x000Cu;
constexpr uint32_t kCursorCfg        = 0x0010u;
constexpr uint32_t kCursorCfg16Color = 0x04000000u;
constexpr uint32_t kCursorCtl16Color = 0x00000004u;
constexpr uint32_t kCursorDcEnable   = 0x00000016u;
constexpr uint32_t kCursorUpdStatus  = 0x0450u;
constexpr uint32_t kCursorUpdReady   = 1u << 22;
constexpr uint32_t kCursorBytes      = 128u * 64u; // 8 KiB planar 64x64

// Native tile layouts (p3d_tile.c)
enum class TileLayout : uint8_t { k64x32_8k = 0, k64x16_4k = 1 };

inline uint32_t tile_offset_32bpp(uint32_t x, uint32_t y, uint32_t pitch_px, TileLayout layout) {
    const uint32_t tpr = pitch_px / 64u;
    const uint32_t tcol = x / 64u;
    const uint32_t ix = x % 64u;
    if (layout == TileLayout::k64x32_8k) {
        const uint32_t trow = y / 32u, iy = y % 32u;
        const uint32_t x5 = ((ix >> 5) & 1u) ^ (trow & 1u);
        const uint32_t i = (ix & 1u) | (((ix >> 1) & 1u) << 1) | (((ix >> 2) & 1u) << 2) |
                           (((iy >> 1) & 1u) << 3) | (((ix >> 3) & 1u) << 4) | (((ix >> 4) & 1u) << 5) |
                           ((iy & 1u) << 6) | (x5 << 7) | (((iy >> 2) & 1u) << 8) |
                           (((iy >> 3) & 1u) << 9) | (((iy >> 4) & 1u) << 10);
        return (trow * tpr + tcol) * 8192u + i * 4u;
    }
    const uint32_t trow = y / 16u, iy = y % 16u;
    const uint32_t x5 = ((ix >> 5) & 1u) ^ (trow & 1u);
    const uint32_t i = (ix & 1u) | (((ix >> 1) & 1u) << 1) | (((ix >> 2) & 1u) << 2) |
                       ((iy & 1u) << 3) | (((ix >> 3) & 1u) << 4) | (((ix >> 4) & 1u) << 5) |
                       (((iy >> 1) & 1u) << 6) | (x5 << 7) | (((iy >> 2) & 1u) << 8) |
                       (((iy >> 3) & 1u) << 9);
    return (trow * tpr + tcol) * 4096u + i * 4u;
}

inline uint32_t tile_offset_16bpp(uint32_t x, uint32_t y, uint32_t pitch_px, TileLayout layout) {
    if (layout == TileLayout::k64x32_8k) {
        const uint32_t tpr = pitch_px / 64u, tcol = x / 64u, trow = y / 32u;
        const uint32_t ix = x % 64u, iy = y % 32u;
        const uint32_t x5 = ((ix >> 5) & 1u) ^ (trow & 1u);
        return (trow * tpr + tcol) * 4096u |
               ((ix & 1u) << 1) | (((ix >> 1) & 1u) << 2) | (((ix >> 2) & 1u) << 3) |
               (((ix >> 3) & 1u) << 4) | (((iy >> 1) & 1u) << 5) | (((ix >> 4) & 1u) << 6) |
               (((iy >> 2) & 1u) << 7) | ((iy & 1u) << 8) | (x5 << 9) |
               (((iy >> 3) & 1u) << 10) | (((iy >> 4) & 1u) << 11);
    }
    const uint32_t tpr = pitch_px / 128u, tcol = x / 128u, trow = y / 16u;
    const uint32_t ix = x % 128u, iy = y % 16u;
    const uint32_t x5 = ((ix >> 5) & 1u) ^ (trow & 1u);
    return (trow * tpr + tcol) * 4096u |
           ((ix & 1u) << 1) | (((ix >> 1) & 1u) << 2) | (((ix >> 2) & 1u) << 3) |
           (((ix >> 3) & 1u) << 4) | ((iy & 1u) << 5) | (((ix >> 4) & 1u) << 6) |
           (((iy >> 1) & 1u) << 7) | (((iy >> 2) & 1u) << 8) | (x5 << 9) |
           (((iy >> 3) & 1u) << 10) | (((ix >> 6) & 1u) << 11);
}

// Native texture tile swizzles (p3d_tile.c: 32x16 block for original, 64x16 for P690)
inline uint32_t tex_tile_offset_32x16(uint32_t x, uint32_t y, uint32_t pitch_px, uint32_t cpp) {
    const uint32_t block = ((y >> 4) * pitch_px + x) >> 5;
    if (cpp == 4u) {
        const uint32_t in_b = ((y & 0xCu) << 7) | ((y & 3u) << 2) | ((x & 0x1Fu) << 4);
        return block * 2048u + in_b;
    }
    if (cpp == 2u) {
        const uint32_t in_b = ((y & 0xCu) << 6) | ((y & 3u) << 2) | ((x & 1u) << 1) | ((x & 0x1Eu) << 3);
        return block * 1024u + in_b;
    }
    const uint32_t in_b = ((y & 0xCu) << 5) | ((y & 3u) << 2) | (x & 3u) | ((x & 0x1Cu) << 2);
    return block * 512u + in_b;
}

inline uint32_t tex_tile_offset_p690_64x16(uint32_t x, uint32_t y, uint32_t pitch_px) {
    const uint32_t trow = y / 16u;
    const uint32_t tile = (trow * pitch_px + x) / 64u;
    const uint32_t ix = x % 64u, iy = y % 16u;
    const uint32_t x5 = ((ix >> 5) & 1u) ^ (trow & 1u);
    const uint32_t i = (ix & 1u) | (((ix >> 1) & 1u) << 1) | (((ix >> 2) & 1u) << 2) |
                       (((iy >> 1) & 1u) << 3) | (((ix >> 3) & 1u) << 4) | (((ix >> 4) & 1u) << 5) |
                       ((iy & 1u) << 6) | (x5 << 7) | (((iy >> 2) & 1u) << 8) |
                       (((iy >> 3) & 1u) << 9);
    return tile * 4096u + i * 4u;
}

constexpr uint32_t kDctMisc          = 0x000u;
constexpr uint32_t kDctHtiming       = 0x008u;
constexpr uint32_t kDctHtiming2      = 0x010u;
constexpr uint32_t kDctHsync         = 0x014u;
constexpr uint32_t kDctVtiming       = 0x020u;
constexpr uint32_t kDctVtiming2      = 0x02Cu;
constexpr uint32_t kDctVsync         = 0x030u;
constexpr uint32_t kDctVsyncEnd      = 0x05Cu;
constexpr uint32_t kDctReset         = 0x00030000u;

// DCM clock routing, priority, output gates, DAC/DVO, DDC, VGA MISC
constexpr uint32_t kDcmClkCtlA       = 0x1C00u;
constexpr uint32_t kDcmClkCtlB       = 0x1C04u;
constexpr uint32_t kDcmClkCtlHead    = 0x1C08u;
constexpr uint32_t kDcmPriorityA     = 0x1C14u;
constexpr uint32_t kDcmPriorityB     = 0x1C18u;
constexpr uint32_t kRegDac1          = 0x1C18u; // upper bits on original/LX/P690
constexpr uint32_t kRegDac2          = 0x1C1Cu;
constexpr uint32_t kRegDvoXbar       = 0x1C20u;
constexpr uint32_t kRegDvoPwr        = 0x1C24u;
constexpr uint32_t kRegDvoData       = 0x1C2Cu;
constexpr uint32_t kRegDvoFormat2    = 0x1C34u;
constexpr uint32_t kRegDvoSync2      = 0x1C3Cu;
constexpr uint32_t kRegOutputGate    = 0x1C44u;
constexpr uint32_t kRegDdc           = 0x1C48u;
constexpr uint32_t kRegDdcChannel    = 0x1C4Cu;
constexpr uint32_t kVgaMiscW         = 0x1FC2u;
constexpr uint32_t kVgaMiscR         = 0x1FCCu;

constexpr uint32_t kDcmClkMuxMask    = 0x00000003u;
constexpr uint32_t kDcmClkMuxPll     = 0x00000002u;
constexpr uint32_t kDcmClkHold       = 0x00000020u;
constexpr uint32_t kDcmClkRstRoute   = 0x00000010u;
constexpr uint32_t kDcmClkRstStrobe  = 1u << 24;
constexpr uint32_t kDcmClkBit10      = 1u << 10;
constexpr uint32_t kDcmClkSelShift   = 6u;
constexpr uint32_t kDcmClkSelMask    = 0xFu << 6;
constexpr uint32_t kDcmModeVga       = 1u << 0;
constexpr uint32_t kDcmModeHires     = 1u << 1;
constexpr uint32_t kDcmPriorityMask  = 0x00000707u;
constexpr uint32_t kDdcChannelOn     = 1u << 8;

// ---------------------------------------------------------------------------
// 3D / 2D indexed engine registers (reg = 0x1000 + index * 4)
// ---------------------------------------------------------------------------
constexpr uint32_t kP3dRegBase       = 0x1000u;
constexpr uint32_t kP3dBreak         = 0xFFFFFFFFu;
constexpr uint32_t kP3dCallHdr       = 0x20292820u;

constexpr uint32_t kRStream0         = 0x1000u;
constexpr uint32_t kRLineStipple     = 0x1028u;
constexpr uint32_t kRStride0         = 0x1040u;
constexpr uint32_t kRVtxCap          = 0x1060u;
constexpr uint32_t kRVtxCapHi        = 0x1064u;
constexpr uint32_t kRPrimWord        = 0x10B0u;
constexpr uint32_t kRDescIndex       = 0x10B4u;
constexpr uint32_t kRDesc            = 0x10B8u;
constexpr uint32_t kRStage0          = 0x10C0u;
constexpr uint32_t kRWarpMode        = 0x10F0u;
constexpr uint32_t kRWarpPage        = 0x10F8u;
constexpr uint32_t kRTexUnk10Fc      = 0x10FCu;
constexpr uint32_t kRWarpEntry       = 0x1100u;
constexpr uint32_t kRWarpEntry2      = 0x1104u;
constexpr uint32_t kRAttrPresent     = 0x1110u;
constexpr uint32_t kRAttrMap0        = 0x1114u;
constexpr uint32_t kRAttrMap1        = 0x1118u;
constexpr uint32_t kRPipeCtl         = 0x1130u;
constexpr uint32_t kRTexFilter       = 0x11C0u;
constexpr uint32_t kRTexWrap         = 0x11C4u;
constexpr uint32_t kRTexBorder       = 0x11C8u;
constexpr uint32_t kRTexSurfBase     = 0x11DCu;
constexpr uint32_t kRTexSurfW        = 0x11E0u;
constexpr uint32_t kRTexSurfH        = 0x11E4u;
constexpr uint32_t kRTexCache        = 0x11E8u;
constexpr uint32_t kRDepthState      = 0x11F4u;
constexpr uint32_t kRTexEnable       = 0x1200u;
constexpr uint32_t kRSurf0Base       = 0x1220u;
constexpr uint32_t kRSurf1Base       = 0x1228u;
constexpr uint32_t kRSurf2Base       = 0x1230u;
constexpr uint32_t kRCombAlpha       = 0x1260u;
constexpr uint32_t kRCombRgb         = 0x1264u;
constexpr uint32_t kRCombAlpha1      = 0x1268u;
constexpr uint32_t kRCombRgb1        = 0x126Cu;
constexpr uint32_t kRWatermark       = 0x12B0u;
constexpr uint32_t kRZInit           = 0x12B4u;
constexpr uint32_t kREobTag          = 0x12B8u;
constexpr uint32_t kRFence           = 0x12BCu;
constexpr uint32_t kRPlanemaskHi     = 0x12C0u;
constexpr uint32_t kRZFunc           = 0x12C8u;
constexpr uint32_t kRStencilRef      = 0x12CCu;
constexpr uint32_t kRZWrite          = 0x12D0u;
constexpr uint32_t kRFog             = 0x12D4u;
constexpr uint32_t kRFogStart        = 0x12D8u;
constexpr uint32_t kRFogEnd          = 0x12DCu;
constexpr uint32_t kRAlphaTest       = 0x12E4u;
constexpr uint32_t kRBlend           = 0x12E8u;
constexpr uint32_t kRBlendConstRg    = 0x12ECu;
constexpr uint32_t kRBlendConstBa    = 0x12F0u;
constexpr uint32_t kRGuardband       = 0x12F4u;
constexpr uint32_t kRThresholdAa     = 0x12F8u;
constexpr uint32_t kRRasterMode      = 0x12FCu;
constexpr uint32_t kRDwgCtl          = 0x1300u;
constexpr uint32_t kRSrcXy           = 0x1304u;
constexpr uint32_t kRDstXy           = 0x1308u;
constexpr uint32_t kRFcol            = 0x1314u;
constexpr uint32_t kRColMask         = 0x1324u;
constexpr uint32_t kRScissorMin      = 0x1328u;
constexpr uint32_t kRScissorMax      = 0x132Cu;
constexpr uint32_t kRTexUnk1330      = 0x1330u;
constexpr uint32_t kRTexUnk1334      = 0x1334u;
constexpr uint32_t kRStrobe          = 0x1374u;
constexpr uint32_t kRLen             = 0x138Cu;

// Surface format codes (Parhelia 3D & DC_FORMAT)
constexpr uint32_t kFmtRgb565        = 0x28u;
constexpr uint32_t kFmtD16           = 0x2Au;
constexpr uint32_t kFmtArgb8888      = 0x32u;
constexpr uint32_t kFmtArgb2101010   = 0x34u;
constexpr uint32_t kFmtS8Z24         = 0x36u;

// DWGCTL modes
constexpr uint32_t kDwgCtlIdle       = 0x00000000u;
constexpr uint32_t kDwgCtlSolid      = 0x000000C0u;
constexpr uint32_t kDwgCtlBitblt2To0 = 0x000002C2u;
constexpr uint32_t kDwgCtlBottomUp   = 1u << 13;
constexpr uint32_t kDwgCtlTri3d      = 0x000000C3u;
constexpr uint32_t kDwgCtlSync       = 0x00000307u;

// Z-tracking / Z-init one-shot DWGCTL words (parhelia3d.h)
constexpr uint32_t kZTrackOff        = 0x0000000Au;
constexpr uint32_t kZTrackOn         = 0x0000020Au;
constexpr uint32_t kZInitLoad        = 0x00000208u;
constexpr uint32_t kZInitReset       = 0x00000308u;
constexpr uint32_t kZInitLoadOrig    = 0x00000008u;
constexpr uint32_t kZInitResetOrig   = 0x00000108u;

// FAA (Fragment Anti-Aliasing) constants (parhelia3d.h)
constexpr uint32_t kFaaSlot2Cfg      = 0x10000020u;
constexpr uint32_t kFaaMemlevels     = (0x3FFF8842u & ~0x18000u) | 0x000E0000u;
constexpr uint32_t kFaaResolveDwgCtl = 0x002000C4u;
constexpr uint32_t kFaaResolve       = 0x00000009u;
constexpr uint32_t kFaaResolveGuard  = 0x41F80000u; // 31.0f
constexpr uint32_t kFaaDrawGuard     = 0x41700000u; // 15.0f

// WARP instruction store addresses (3 dwords / 96 bits per instruction)
constexpr uint32_t kWarpAddrConstLoader = 0x000u;
constexpr uint32_t kWarpAddrPassthrough = 0x020u;
constexpr uint32_t kWarpAddrTextured    = 0x030u;
constexpr uint32_t kWarpAddrMultitex    = 0x040u;
constexpr uint32_t kWarpAddrShader      = 0x080u;
constexpr uint32_t kWarpModeTri         = 0x20000002u;
constexpr uint32_t kWarpModeLoader      = 0x20000028u;

// Parhelia fragment combiner ISA structs (shared by fixed-function & FS compiler)
constexpr uint32_t kCombMaxInst = 10u;
constexpr uint32_t kCombQuantum = 5u;

struct CombSrc {
    uint8_t reg = 0; // 0..3 = t0..t3, 4 = r0, 5 = r1, 14 = c0, 15 = c1, 16 = v0, 17 = v1
    uint8_t mod = 0; // 0 none, 1 neg, 2 bias, 3 bias+neg, 4 bx2, 5 bx2+neg, 6 inv (1-x)
    uint8_t rep = 0; // 0 none, 1 alpha, 3 red, 4 green, 5 blue
};

struct CombHalf {
    uint8_t used = 0;
    uint8_t op = 0;    // 0 MUL, 2 MOV, 4 MAD, 5 LRP, 6 ADD, 7 SUB, 8 DP3, 9 DP4, ...
    uint8_t dst = 4;   // 0..3 = t0..t3, 4 = r0, 5 = r1
    uint8_t scale = 0; // 0 = x1, 1 = x2, 2 = x4, 3 = /2
    uint8_t sat = 0;
    CombSrc src[3]{};
};

struct CombInst {
    CombHalf rgb{};
    CombHalf alpha{};
    uint8_t  has_const[2]{};
    uint8_t  const_is_cb[2]{}; // 1 = live uniform from cb[1][0][cb_idx]
    uint16_t const_cb_idx[2]{};
    float    constant[2][4]{};
};

struct CombProgram {
    uint32_t count = 0;
    uint32_t tex_mask = 0;
    CombInst inst[kCombMaxInst]{};
};

// ---------------------------------------------------------------------------
// MMIO accessors
// ---------------------------------------------------------------------------
inline void mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

#ifdef PARHELIA_HOST_SIM
uint32_t sim_r32(uintptr_t mmio, uint32_t reg);
void sim_w32(uintptr_t mmio, uint32_t reg, uint32_t val);
uint8_t sim_r8(uintptr_t mmio, uint32_t reg);
void sim_w8(uintptr_t mmio, uint32_t reg, uint8_t val);
inline uint32_t r32(uintptr_t mmio, uint32_t reg) { return sim_r32(mmio, reg); }
inline void w32(uintptr_t mmio, uint32_t reg, uint32_t val) { sim_w32(mmio, reg, val); }
inline uint8_t r8(uintptr_t mmio, uint32_t reg) { return sim_r8(mmio, reg); }
inline void w8(uintptr_t mmio, uint32_t reg, uint8_t val) { sim_w8(mmio, reg, val); }
#else
inline uint32_t r32(uintptr_t mmio, uint32_t reg) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(mmio + reg));
}
inline void w32(uintptr_t mmio, uint32_t reg, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(mmio + reg) = abi::cpu_to_le32(val);
}
inline uint8_t r8(uintptr_t mmio, uint32_t reg) {
    return *reinterpret_cast<const volatile uint8_t*>(mmio + reg);
}
inline void w8(uintptr_t mmio, uint32_t reg, uint8_t val) {
    *reinterpret_cast<volatile uint8_t*>(mmio + reg) = val;
}
#endif
inline void rmw32(uintptr_t mmio, uint32_t reg, uint32_t and_mask, uint32_t or_mask) {
    w32(mmio, reg, (r32(mmio, reg) & and_mask) | or_mask);
}
inline void udelay(uint32_t us) {
    for (uint32_t i = 0; i < us * 20u; ++i) asm volatile("" ::: "memory");
}

struct Rw { uint32_t reg, val; };

inline uint32_t surf_cfg(uint32_t pitch_px, uint32_t fmt_code, uint32_t type = 0u) {
    return (pitch_px & 0x3FFFu) | ((type & 7u) << 16) | ((fmt_code & 0x3Fu) << 24);
}

// DMA buffer sizes (32-bit DMA addresses required by Parhelia ring/writeback)
constexpr uint32_t kRingBytes   = 16u * 1024u;  // Primary ring (CALLs)
constexpr uint32_t kSecBytes    = 128u * 1024u; // Secondary packet buffer
constexpr uint32_t kVtxBytes    = 256u * 1024u; // DMA vertex buffer for 3D draws
constexpr uint32_t kWbBytes     = 4096u;        // Writeback fence page

constexpr uint32_t kMaxHeads = 2u;

struct ParheliaBios {
    bool     pins_valid = false;
    bool     ddc_pin_ids_from_rom = false;
    uint16_t pins_version = 0;
    uint32_t pins_offset = 0;
    uint32_t ddc_pin_ids = 0x05070608u;
    uint8_t  pins[512]{};
    uint32_t pins_len = 0;

    uint16_t u16(uint32_t off) const {
        if (!pins_valid || off + 2u > pins_len) return 0u;
        return static_cast<uint16_t>(pins[off] | (static_cast<uint16_t>(pins[off + 1u]) << 8));
    }
    uint32_t u32(uint32_t off) const {
        if (!pins_valid || off + 4u > pins_len) return 0u;
        return static_cast<uint32_t>(pins[off]) |
               (static_cast<uint32_t>(pins[off + 1u]) << 8) |
               (static_cast<uint32_t>(pins[off + 2u]) << 16) |
               (static_cast<uint32_t>(pins[off + 3u]) << 24);
    }
};

struct ParheliaHead {
    bool         enabled = false;
    bool         edid_valid = false;
    bool         edid_digital = false;
    uint32_t     width = 0;
    uint32_t     height = 0;
    uint32_t     pitch = 0;
    uint32_t     vram_off = 0;
    uint8_t      ddc_scl = 0;
    uint8_t      ddc_sda = 1;
    EdidModeInfo edid_info{};
    i2c::BitBang ddc{};
};

struct ParheliaDev {
    FbDev            base{};
    abi::IoRing*     ring = nullptr;
    const ChipInfo*  chip = nullptr;
    uint8_t          pci_rev = 0;
    uintptr_t        mmio = 0;
    uint32_t         head = 0;
    bool             engine_ok = false;
    bool             warp_ok = false;
    bool             hung = false;
    bool             edid_digital = false;

    ParheliaBios     bios{};
    ParheliaHead     heads[kMaxHeads]{};

    // DMA buffers (primary ring, secondary command buffer, vertex buffer, writeback page)
    uint32_t*        primary_cpu = nullptr;
    uint32_t         primary_bus = 0;
    uint32_t         primary_len = 0; // dwords queued in current submission

    uint32_t*        sec_cpu = nullptr;
    uint32_t         sec_bus = 0;
    uint32_t         sec_len = 0; // dwords used in current submission

    uint32_t*        vtx_cpu = nullptr;
    uint32_t         vtx_bus = 0;
    uint32_t         vtx_len = 0; // dwords used in current submission

    volatile uint32_t* wb_cpu = nullptr;
    uint32_t         wb_bus = 0;

    uint32_t         fence_seq = 0x10u; // steps by 8
    uint32_t         fence_done = 0u;
    uint64_t         token_seq = 0u;
    uint64_t         token_done = 0u;

    uint32_t         cursor_vram = 0;
    uint32_t         cursor_hot_x = 0;
    uint32_t         cursor_hot_y = 0;
    bool             ch7301_present = false;
    uint8_t          ch7301_addr = 0;
    uint8_t          ch7301_vid = 0;
    i2c::BitBang     miscio_i2c{};

    EdidModeInfo     edid_info{};
    i2c::BitBang     ddc{};
    uint8_t          ddc_scl = 0;
    uint8_t          ddc_sda = 1;
};

extern ParheliaDev g_parhelia;

// Command stream builders (parhelia_2d.cc)
bool cs_begin(ParheliaDev& d);
bool cs_reglist(ParheliaDev& d, const Rw* rw, size_t n);
bool cs_bindpacket(ParheliaDev& d, uint32_t mode, const Rw* rw, size_t n, bool strobe_alone);
bool cs_blockload(ParheliaDev& d, uint32_t first_vec4, const uint32_t* vec4s, size_t nvec);
bool cs_raw(ParheliaDev& d, const uint32_t* dw, size_t n);
bool cs_draw_vtx(ParheliaDev& d, uint32_t dw_per_vtx, uint32_t vtx_start_bus, uint32_t vtx_end_bus);
bool cs_index_u16(ParheliaDev& d, uint32_t idx_start_bus, uint32_t idx_end_bus);
bool cs_index_u32(ParheliaDev& d, uint32_t idx_start_bus, uint32_t idx_end_bus);
bool cs_submit(ParheliaDev& d, bool wait);
bool engine_init(ParheliaDev& d);
bool engine_wait_idle(ParheliaDev& d);

// Display / KMS / VBIOS PInS / Dual-Head (parhelia_display.cc)
bool bios_parse(const uint8_t* rom, size_t size, ParheliaBios& out);
bool bios_ddc_pins(const ParheliaBios& bios, uint32_t line, uint8_t& scl, uint8_t& sda);
void display_init(ParheliaDev& d);
bool hw_set_mode_head(ParheliaDev& d, uint32_t head, uint32_t width, uint32_t height, uint32_t depth);
bool hw_set_scanout_head(ParheliaDev& d, uint32_t head, uint32_t vram_off, bool vsync);
bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);

// 2D accel (parhelia_2d.cc)
bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                  uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel);
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes);
void hw_flush(FbDev* self);
void hw_wait_idle(FbDev* self);
uint64_t hw_fence(FbDev* self);
bool hw_fence_passed(FbDev* self, uint64_t token);

// 3D accel & WARP (parhelia_3d.cc)
bool warp_init(ParheliaDev& d);
void upload_warp_prog(ParheliaDev& d, uint32_t addr, const uint32_t* words, size_t count);
bool emit_3d_state(ParheliaDev& d, const gpu::pipe::State& st, uint32_t units, bool faa);
bool emit_depth_control(ParheliaDev& d, uint32_t z_base, uint32_t z_pitch_px,
                        uint32_t control, bool load, uint32_t value, uint32_t resume);
bool emit_faa_resolve(ParheliaDev& d, uint32_t color_base, uint32_t color_pitch_px, uint32_t color_fmt);
bool emit_comb_program(ParheliaDev& d, const CombProgram& prog, uint32_t first_slot);
bool emit_comb_pad(ParheliaDev& d, uint32_t slot);
bool hw_upload_tex(FbDev* self, uint32_t tex_vram_off, uint32_t tex_w, uint32_t tex_h,
                   uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint32_t* pixels);
void pipe_caps(FbDev* self, abi::PipeCaps& caps);
bool pipe_clear(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Clear& clear);
bool draw_tris(FbDev* self, const gpu::pipe::State& st, const tnl::Batch& batch);

// Programmable VS (WARP) & FS (Combiner) shaders (parhelia_shader.cc)
gpu::pipe::Shader* pipe_shader_create(FbDev* self, const gpu::shader::Module& ir);
void pipe_shader_destroy(FbDev* self, gpu::pipe::Shader* sh);
bool pipe_draw_supported(FbDev* self, const gpu::pipe::State& st, const gpu::pipe::Draw& draw);
bool pipe_draw(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Draw& draw);

} // namespace fb::parhelia
