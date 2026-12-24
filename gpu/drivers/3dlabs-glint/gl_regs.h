// 3Dlabs GLINT Gamma + GLINT MX (Oxygen GMX 2000): Gamma control, MX memory, video timing, IBM RGB640 and the MX
// graphics core fields that differ from the Permedia family. None of it was tried on hardware: sources are the Linux
// glint DRM driver, Mesa gamma_regs.h and the X driver (tx_dac.c, IBM.c), the Gamma PRM text does not extract.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/3dlabs-common/delta.h"

namespace fb::gl {

// Gamma control registers in BAR0, beside the GLINT ones of 3dlabs-common/glint.h
constexpr uint32_t kGDmaControl = 0x0060, kGIntEnable = 0x0808, kGIntFlags = 0x0810, kGChipConfig = 0x0870,
                   kGCsrAperture = 0x0878, kGPageTableAddr = 0x0c00, kGPageTableLength = 0x0c08, kGDelayTimer = 0x0c38,
                   kGCommandMode = 0x0c40, kGCommandIntEnable = 0x0c48, kGCommandIntFlags = 0x0c50,
                   kGCommandStatus = 0x0c60, kGMultGlintAperture = 0x0d08, kGMultGlint1 = 0x0d10, kGMultGlint2 = 0x0d18;
constexpr uint32_t kGIntMask = 0x2001, kCsrSecondary = 1u << 0, kMultiApShift = 19, kMultiApMask = 3u << 19;
constexpr uint32_t kCommandMode = 4, kAbortOutput = 1u << 3, kAbortInput = 1u << 6, kCommandReady = 4;
constexpr uint32_t kCommandInt = 1u << 2 | 1u << 3, kDelayTimer = 0x40;
// Logical DMA addresses: 4 KiB pages, entries address | 7, length in 1024 entries (DRI1 setup)
constexpr uint32_t kPageShift = 12, kPteFlags = 7, kPageTableEntries = 2048, kPageTableLength = 2;

// GLINT MX register file n at BAR0 + n * kMxStride; the second needs kCsrSecondary
constexpr uint32_t kMxStride = 0x10000, kMaxMx = 2;
constexpr uint32_t kLbMemoryCtl = 0x1000, kLbMemoryEdo = 0x1008, kFbMemoryCtl = 0x1800, kFbModeSel = 0x1808,
                   kDFifoDis = 0x0868; // Delta FIFO control, written on every board as the X driver does
constexpr uint32_t kLbTwoBanks = 1u << 0, kLbEdoEnabled = 1u << 0, kLbEdoBankShift = 1, kLbEdoBankMask = 7u << 1;
// LBMemoryCtl strapping of a 500TX (HRM 3.2.1): visible region of 1 MiB << n (7: none), width (3-6: 32 to 48 bits,
// 7: other), 32-bit bypass steps
constexpr uint32_t kLbVisibleShift = 24, kLbWidthShift = 27, kLbPacking32 = 1u << 30, kLbWidth32 = 3, kLbWidthOther = 7;
// Video timing generator of each MX (X driver TXInit, GMX 2000 values)
constexpr uint32_t kVtgHLimit = 0x3000, kVtgHSyncStart = 0x3008, kVtgHSyncEnd = 0x3010, kVtgHBlankEnd = 0x3018,
                   kVtgVLimit = 0x3020, kVtgVSyncStart = 0x3028, kVtgVSyncEnd = 0x3030, kVtgVBlankEnd = 0x3038,
                   kVtgHGateStart = 0x3040, kVtgHGateEnd = 0x3048, kVtgVGateStart = 0x3050, kVtgVGateEnd = 0x3058,
                   kVtgPolarity = 0x3060, kVtgFrameRowAddr = 0x3068, kVtgVLineNumber = 0x3070, kVtgSerialClk = 0x3078,
                   kVtgModeCtl = 0x3080;
constexpr uint32_t kGmxPolarity = 0xba, kGmxSerialClk = 2, kGmxModeCtl = 4, kGmxFbModeSel = 0x907, kGmxFbMemoryCtl = 0x800;
// Other boards (TXInit): polarity 0xb0 with the sync bits of the mode, FBModeSel of the 300SX by pixel size
constexpr uint32_t kTxPolarity = 0xb0, kTxSerialClk = 5, kTxFbModeSel = 0x0a07, kTxModeCtl = 0x44, kTxModeCtlWide = 0x04;
constexpr uint32_t kSxFbModeSel8 = 0x905, kSxFbModeSel16 = 0x903, kSxFbModeSel32 = 0x901;
constexpr uint32_t kDacAccessWide = 4, kDacAccess = 3; // log2 of the bytes per RAMDAC access: RGB640 and TVP3030, others (Shiftbpp)

// IBM RGB640 behind the MX (IBMramdac.c), indexed registers (IBM.h)
constexpr uint32_t kRdWriteAddr = 0x4000, kRdData = 0x4008, kRdPixelMask = 0x4010, kRdReadAddr = 0x4018,
                   kRdIndexLow = 0x4020, kRdIndexHigh = 0x4028, kRdIndexData = 0x4030;
enum Rgb640 : uint16_t {
    kRgbRev = 0x00, kRgbId = 0x01, kRgbSer0700 = 0x02, kRgbSer1508 = 0x03, kRgbSer2316 = 0x04, kRgbSer3124 = 0x05,
    kRgbSerWid0300 = 0x06, kRgbSerWid0704 = 0x07, kRgbSerMode = 0x08, kRgbPixelInterleave = 0x09, kRgbMiscConf = 0x0a,
    kRgbVgaControl = 0x0b, kRgbDacControl = 0x0d, kRgbOutputControl = 0x0e, kRgbSyncControl = 0x0f, kRgbPllN = 0x10,
    kRgbPllM = 0x11, kRgbPllP = 0x12, kRgbPllCtl = 0x13, kRgbAuxPllCtl = 0x17, kRgbChromaKey0 = 0x20,
    kRgbChromaMask0 = 0x21, kRgbCursorControl = 0x4b, kRgbVramMask0 = 0xf0, kRgbVramMask1 = 0xf1, kRgbVramMask2 = 0xf2,
    kRgbDiags = 0xfa, kRgbFbWat = 0x100, kRgbOverlayWat = 0x200,
};
constexpr uint8_t kRgb640Id = 0x12, kRgb640Rev = 0x1c;
constexpr uint8_t kSer16to1 = 3, kSer8to1 = 2, kSer4to1 = 1, kPclk8 = 0xc0, kRdbk = 4, kPsize8 = 2, kVramPort = 1,
                  kDacEnable = 4, kShunt = 2, kRdai = 4, kWatCtl = 1, kPllEnable = 4;
constexpr uint32_t kRgb640RefDeltaKhz = 40000; // behind a Delta (glint_driver.c:1690-1693)
constexpr uint32_t kRgb640RefKhz = 28322, kRgb640VcoHigh = 128000;
constexpr uint32_t kClockMin = 16250, kClockMax = 220000; // MinClock and MaxClock of the X driver, the VCO range of the IBM PLLs

// IBM RGB526/526DB at 40 MHz (glint_driver.c:1631-1633), TI TVP3026/3030 at 14.318 MHz with the index in kRdWriteAddr and
// the data at kTiIndexData (TIramdac.c)
constexpr uint32_t kRgb526RefKhz = 40000, kTiRefKhz = 14318, kTiIndexData = 0x4050;
constexpr uint32_t kSubsysGmx2000 = 0x01063d3d; // PCI subsystem device << 16 | vendor of the Oxygen GMX 2000 (glint_regs.h:46)

// MX graphics core tags beyond 3dlabs-common/glint.h (Mesa gamma_client.h)
enum MxTag : uint32_t {
    kScanlineOwnership = 0x016, kPixelSize = 0x018, kTextureFormat = 0x091, kTextureCacheControl = 0x092,
    kBorderColor = 0x095, kTextureFilterMode = 0x09c, kTxBaseAddr0 = 0x0a0, kTextureEnvColor = 0x0d1, kKsStart = 0x0d9,
    kKdStart = 0x0dc, kLbWindowOffset = 0x11f, kPatternRamMode = 0x15f, kChromaTestMode = 0x1e3, kBroadcastMask = 0x26f,
    kCommandInterrupt = 0x532,
};
// Mode registers of the Gamma's own pipeline: zero for the Delta compatible use (Gamma PRM chapter 11)
enum GammaTag : uint32_t {
    kPointMode = 0x292, kLineMode = 0x295, kTriangleMode = 0x299, kRectangleMode = 0x29a, kRectangle2DMode = 0x29d,
    kRectangle2DControl = 0x29e, kVertexMachineMode = 0x2a0, kTransformMode = 0x2a1, kGeometryMode = 0x2a2,
    kNormalizeMode = 0x2a3, kLightingMode = 0x2a4, kColorMaterialMode = 0x2a5, kMaterialMode = 0x2a6,
};
constexpr uint32_t kGammaModes[] = {kPointMode, kLineMode, kTriangleMode, kRectangleMode, kRectangle2DMode,
                                    kRectangle2DControl, kVertexMachineMode, kTransformMode, kGeometryMode,
                                    kNormalizeMode, kLightingMode, kColorMaterialMode, kMaterialMode};
constexpr uint32_t kTxBaseAddrs = 13, kLbPixelBytes = 8, kTxBaseShift = 5;
constexpr uint32_t kFilterSyncTag = 0x400; // FilterMode: only the Sync tag reaches the output FIFOs
constexpr uint32_t kDeltaTargetMx = 1u << 0;
constexpr uint32_t kRmMultiGlint = 1u << 17;
constexpr uint32_t kRenderSpan = 1u << 18;

// FBReadMode / LBReadMode fields of the MX
constexpr uint32_t kFbReadSrc = 1u << 9, kFbReadDst = 1u << 10, kFbScanline2 = 1u << 23;
constexpr uint32_t kLbReadSrc = 1u << 9, kLbReadDst = 1u << 10, kLbScanline2 = 1u << 20;
// LBReadFormat / LBWriteFormat
constexpr uint32_t kLbfDepth16 = 0, kLbfDepth24 = 1, kLbfStencil8 = 2u << 2, kLbfStencilPos24 = 2u << 4;
constexpr uint32_t kLbWriteEnable = 1u;
// AlphaBlendMode, DitherMode
constexpr uint32_t kAbEnable = 1u << 0, kAbSrcShift = 1, kAbDstShift = 5, kAbNoAlpha = 1u << 12, kAbRgb = 1u << 13;
constexpr uint32_t kDitherUnit = 1u << 0, kDitherOn = 1u << 1, kDitherRgb = 1u << 10;
constexpr uint32_t kAlphaTestEnable = 1u, kAlphaFuncShift = 1, kAlphaRefShift = 4;
constexpr uint32_t kDepthEnable = 1u << 0, kDepthWrite = 1u << 1, kDepthFuncShift = 4;
// StencilMode: the Permedia 3 layout, which is the GLINT one (unverified on the MX)
constexpr uint32_t kStencilEnable = 1u << 0, kStencilPassShift = 1, kStencilZFailShift = 4, kStencilFailShift = 7,
                   kStencilFuncShift = 10, kStencilWidth8 = 8u << 15;
constexpr uint32_t kCddaEnable = 1u << 0, kCddaGouraud = 1u << 1;
constexpr uint32_t kFogEnable = 1u;
// Texture units
constexpr uint32_t kTamEnable = 1u << 0, kTamSWrapShift = 1, kTamTWrapShift = 3, kTam3D = 1u << 5, kTamLod = 1u << 7,
                   kTamDy = 1u << 8, kTamWidthShift = 9, kTamHeightShift = 13, kTam2D = 1u << 17;
constexpr uint32_t kTrmEnable = 1u << 0, kTrmWidthShift = 1, kTrmHeightShift = 5, kTrmDepth32 = 5u << 9,
                   kTrmMagLinear = 1u << 14, kTrmMinShift = 15, kTrmUWrapShift = 18, kTrmVWrapShift = 20,
                   kTrm2D = 1u << 22, kTrmMipmap = 1u << 23, kTrmCache = 1u << 24, kTrmBorderClamp = 1u << 27;
constexpr uint32_t kWrapClamp = 0, kWrapRepeat = 1, kWrapMirror = 2;
constexpr uint32_t kTcmEnable = 1u << 0, kTcmModulate = 0u << 1, kTcmDecal = 1u << 1, kTcmBlend = 2u << 1,
                   kTcmReplace = 3u << 1, kTcmRgb = 4u << 7, kTcmRgba = 5u << 7;
constexpr uint32_t kTexFormatRgba = 4u | 3u << 3;            // little-endian, RGB order, 4 components, texel output
constexpr uint32_t kTfmEnable = 1u, kTccInvalidate = 1u, kTccEnable = 2u;

// Partial products of the MX (X driver partprodPermedia for GLINT, Linux glint_partprod): index width / 32, -1 none
inline constexpr int16_t kMxPp[] = {
    -1, 1,   2,   10,  3,   11,  19,  83,  4,  12,  20,  84,  28,  92,  156, -1, 5,   13,  21,  85,  29,  93,
    157, -1, 37,  101, 165, 229, -1,  -1,  -1, -1,  6,   14,  22,  86,  30,  94,  158, -1,  38,  102, 166, -1,
    230, -1, -1,  -1,  46,  110, 174, -1,  238, -1, -1,  -1,  302, -1,  -1,  -1,  -1,  -1,  -1,  -1,  7,   -1,
    23,  87, 31,  95,  159, -1,  39,  103, 167, -1, 231, -1,  -1,  -1,  47,  111, 175, -1,  239, -1,  -1,  -1,
    303, -1, -1,  -1,  -1,  -1,  -1,  -1,  55, 119, 183, -1,  247, -1,  -1,  -1,  311, -1,  -1,  -1,  -1,  -1,
    -1,  -1, 375, -1,  -1,  -1,  -1,  -1,  -1, -1,  -1,  -1,  -1,  -1,  -1,  -1,  -1,  -1,  63,
};
inline bool mx_pp(uint32_t width, uint32_t& code) {
    if (!width || width % 32 || width / 32 >= sizeof(kMxPp) / sizeof(kMxPp[0]) || kMxPp[width / 32] < 0) return false;
    return code = static_cast<uint32_t>(kMxPp[width / 32]), true;
}
inline uint32_t mx_pp_width(uint32_t w) {
    uint32_t code;
    for (uint32_t p = (w + 31) & ~31u; p / 32 < sizeof(kMxPp) / sizeof(kMxPp[0]); p += 32)
        if (mx_pp(p, code)) return p;
    return 0;
}
constexpr uint32_t kMxMaxCoord = 4095; // rasterizer and window coordinates

} // namespace fb::gl
