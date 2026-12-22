// 3Dlabs Permedia 2 / 2v / 3 registers and tags beyond the GLINT core (3dlabs-common/glint.h)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::pm {

// Control and memory registers (Permedia 2 PRM chapter 5, PM3 reference guide)
constexpr uint32_t kIntSync = 1u << 1; // IntEnable / IntFlags: a Sync with bit 31 left the pipeline (measured, PM2 and PM3)
constexpr uint32_t kMemControl = 0x1040, kBootAddress = 0x1080, kMemConfig = 0x10c0, kBypassWriteMask = 0x1100,
                   kFbWriteMask = 0x1140, kPmCount = 0x1180;
constexpr uint32_t kPm3MemBypassWriteMask = 0x1008, kPm3LocalMemCaps = 0x1018, kPm3LocalMemRegs = 5,
                   kPm3ByAperture1Mode = 0x0300, kPm3ByAperture2Mode = 0x0328;
constexpr uint32_t kPm3ApertureBytes = 64u << 20;

// Video timing (DDX glint_regs.h; identical offsets on all three chips)
constexpr uint32_t kScreenBase = 0x3000, kScreenStride = 0x3008, kHTotal = 0x3010, kHgEnd = 0x3018, kHbEnd = 0x3020,
                   kHsStart = 0x3028, kHsEnd = 0x3030, kVTotal = 0x3038, kVbEnd = 0x3040, kVsStart = 0x3048,
                   kVsEnd = 0x3050, kVideoControl = 0x3058, kInterruptLine = 0x3060, kDdcData = 0x3068,
                   kLineCount = 0x3070, kFifoControl = 0x3078, kVideoRegsEnd = 0x3080;
constexpr uint32_t kVideoEnable = 1u << 0;
// PMDDCData: inputs read the lines, outputs drive them low when 0
constexpr uint32_t kDdcDataIn = 1u << 0, kDdcClkIn = 1u << 1, kDdcDataOut = 1u << 2, kDdcClkOut = 1u << 3;

// TI TVP4020 RAMDAC of the Permedia 2: palette and indexed registers
constexpr uint32_t kDacWriteAddr = 0x4000, kDacData = 0x4008, kDacReadMask = 0x4010, kDacReadAddr = 0x4018,
                   kDacCursorColorAddr = 0x4020, kDacCursorColorData = 0x4028, kDacIndexData = 0x4050,
                   kDacCursorData = 0x4058, kDacCursorXLsb = 0x4060, kDacCursorXMsb = 0x4068, kDacCursorYLsb = 0x4070,
                   kDacCursorYMsb = 0x4078;
constexpr uint8_t kTvpCursorControl = 0x06, kTvpCmr = 0x18, kTvpMdcr = 0x19, kTvpMcr = 0x1e, kTvpClockAM = 0x20,
                  kTvpClockAN = 0x21, kTvpClockAP = 0x22;
constexpr uint8_t kTvpCmrTrueColor = 0x80, kTvpCmrRgb = 0x20, kTvpCmrGraphics = 0x10, kTvpCmr8888 = 0x08,
                  kTvpCmr565 = 0x06, kTvpCmr5551 = 0x04, kTvpCmrPacked = 0x09, kTvpCmrCi8 = 0x00;
constexpr uint32_t kTvpRefKhz = 14318, kTvpVcoMin = 110000, kTvpVcoMax = 250000;

// RD RAMDAC of the Permedia 2v and 3, indexed through IndexLow / IndexHigh / Data
constexpr uint32_t kRdIndexLow = 0x4020, kRdIndexHigh = 0x4028, kRdData = 0x4030, kRdIndexControl = 0x4038;
constexpr uint32_t kRdMiscControl = 0x000, kRdSyncControl = 0x001, kRdDacControl = 0x002, kRdPixelSize = 0x003,
                   kRdColorFormat = 0x004, kRdCursorMode = 0x005, kRdCursorControl = 0x006, kRdCursorXLow = 0x007,
                   kRdCursorXHigh = 0x008, kRdCursorYLow = 0x009, kRdCursorYHigh = 0x00a, kRdCursorHotX = 0x00b,
                   kRdCursorHotY = 0x00c, kRdClockControl = 0x200, kRdDClk0Pre = 0x201, kRdDClk0Feedback = 0x202,
                   kRdDClk0Post = 0x203, kRdCursorPalette = 0x303, kRdCursorPattern = 0x400;
constexpr uint32_t kRdMisc8BitDac = 1u << 0, kRdMiscDirectColor = 1u << 3, kRdSyncHHigh = 1u << 0,
                   kRdSyncVHigh = 1u << 3, kRdCursorEnable = 1u << 0, kRdCursorTypeX = 1u << 4;

// Graphics core tags of the Permedia family (Linux glint_drv.h, Mesa permedia pm2_regs.h)
enum Tag : uint32_t {
    kPixelSize = 0x018, kSpanColorMask = 0x02d, kDeltaTexS = 0x071, kTextureBaseAddress = 0x0b0,
    kTextureMapFormat = 0x0b1, kTextureDataFormat = 0x0b2, kTextureReadMode = 0x0ce, kTexelLutMode = 0x0cf,
    kRStart = 0x0f0, kFbReadPixel = 0x15a, kYuvMode = 0x1e0, kChromaUpper = 0x1e1, kChromaLower = 0x1e2,
    kV0Float = 0x230, kV1Float = 0x240, kV2Float = 0x250, kDeltaMode = 0x260, kDrawTriangle = 0x261,
    kDrawLine01 = 0x263,
    // Permedia 3
    kTextureCoordMode = 0x070, kLod = 0x07a, kLod1 = 0x089, kTextureLodBiasS = 0x08a, kTextureLodBiasT = 0x08b,
    kTextureCacheControl = 0x092, kTextureBorderColor0 = 0x095, kTextureFilterMode = 0x09c,
    kTextureBorderColor1 = 0x09f, kTextureBaseAddr0 = 0x0a0, kTextureMapWidth0 = 0x0b0,
    kTextureApplicationMode = 0x0d0, kTextureEnvColor = 0x0d1, kChromaTestMode = 0x1e3, kDeltaControl = 0x26a,
    kXBias = 0x290, kYBias = 0x291, kFbDestReadBufferAddr0 = 0x5d0, kFbDestReadBufferOffset0 = 0x5d4,
    kFbDestReadBufferWidth0 = 0x5d8, kFbDestReadMode = 0x5dc, kFbDestReadEnables = 0x5dd, kFbSourceReadMode = 0x5e0,
    kFbSourceReadBufferAddr = 0x5e1, kFbSourceReadBufferOffset = 0x5e2, kFbSourceReadBufferWidth = 0x5e3,
    kAlphaBlendColorMode = 0x5f4, kAlphaBlendAlphaMode = 0x5f5, kFbWriteBufferAddr0 = 0x600,
    kFbWriteBufferOffset0 = 0x604, kFbWriteBufferWidth0 = 0x608, kTextureCompositeMode = 0x660,
    kTextureCompositeColor0 = 0x661, kTextureCompositeAlpha0 = 0x662, kTextureCompositeColor1 = 0x663,
    kTextureCompositeAlpha1 = 0x664, kTextureCompositeFactor0 = 0x665, kTextureCompositeFactor1 = 0x666,
    kTextureIndexMode0 = 0x667, kTextureIndexMode1 = 0x668, kLodRange0 = 0x669, kLodRange1 = 0x66a,
    kTextureCacheReplacementMode = 0x66b, kLutMode = 0x66f, kTextureReadMode0 = 0x680, kTextureReadMode1 = 0x681,
    kTextureMapSize = 0x685, kTextureLayoutMode = 0x686, kLbDestReadMode = 0x6a0, kLbDestReadEnables = 0x6a1,
    kLbDestReadBufferAddr = 0x6a2, kLbDestReadBufferOffset = 0x6a3, kLbSourceReadMode = 0x6a4,
    kLbSourceReadBufferAddr = 0x6a5, kLbSourceReadBufferOffset = 0x6a6, kGidMode = 0x6a7,
    kLbWriteBufferAddr = 0x6a8, kLbWriteBufferOffset = 0x6a9, kRectanglePosition = 0x6c0, kConfig2D = 0x6c3,
    kRender2D = 0x6c8,
};

// Delta unit vertex stores: S, T, Q at 0..2, R, G, B, A, F, X, Y, Z from 5 (PM3: S1, T1, Q1 at -0x30)
constexpr uint32_t kVsS = 0, kVsR = 5, kPm3VsS1Below = 0x30; // S1 in the Fixed store of the vertex, below its Float one

constexpr uint32_t kDeltaDepth15 = 0u << 2, kDeltaDepth16 = 1u << 2, kDeltaDepth24 = 2u << 2, kDeltaFog = 1u << 4,
                   kDeltaTexture = 1u << 5, kDeltaSmooth = 1u << 6, kDeltaDepth = 1u << 7, kDeltaSubPixel = 1u << 10,
                   kDeltaDiamondExit = 1u << 11, kDeltaClamp = 1u << 13, kDeltaTexNormalize = 2u << 14,
                   kDeltaTexture1 = 1u << 26;
constexpr float kPm2StUnit = 1.0f / 2048.0f; // s, t of the Delta unit with normalization: texels / 2048

constexpr uint32_t kCddaEnable = 1u << 0, kCddaGouraud = 1u << 1;
constexpr uint32_t kTamEnable = 1u << 0, kTamPerspective = 1u << 1;
constexpr uint32_t kTcmEnable = 1u << 0, kTcmModulate = 0u << 1, kTcmDecal = 1u << 1, kTcmCopy = 3u << 1;
constexpr uint32_t kTrmEnable = 1u << 0, kTrmSWrapShift = 1, kTrmTWrapShift = 3, kTrmClamp = 0, kTrmRepeat = 1,
                   kTrmMirror = 2, kTrmWidthShift = 9, kTrmHeightShift = 13, kTrmBilinear = 1u << 17;
constexpr uint32_t kTmfSubpatch = 1u << 17, kTmfTexelShift = 19, kTexel16 = 1, kTexel32 = 2;
constexpr uint32_t kTdfNoAlpha = 1u << 4, kTdfRgb = 1u << 5;
constexpr uint32_t tdf_format(uint32_t f) { return (f & 0xfu) | (f & 0x10u) << 2; }
constexpr uint32_t kFmt8888 = 0, kFmt5551 = 1, kFmt4444 = 2, kFmt565 = 16;
constexpr uint32_t kYuvTestAccept = 1u << 1, kYuvTestReject = 2u << 1;
constexpr uint32_t kAbmEnable = 1u << 0, kAbmOpShift = 1, kAbmNoAlpha = 1u << 12, kAbmRgb = 1u << 13, kAbmRamp = 1u << 14;
constexpr uint32_t abm_format(uint32_t f) { return (f & 0xfu) << 8 | (f & 0x10u) << 12; }
constexpr uint32_t kDitherUnit = 1u << 0, kDitherEnable = 1u << 1, kDitherRgb = 1u << 10;
constexpr uint32_t dither_format(uint32_t f) { return (f & 0xfu) << 2 | (f & 0x10u) << 12; }
constexpr uint32_t kFbReadSource = 1u << 9, kFbReadDest = 1u << 10, kFbReadPacked = 1u << 19;
constexpr uint32_t kLbReadDest = 1u << 10;
constexpr uint32_t kLbDepth16 = 0, kLbDepth15Stencil1 = 3u | 3u << 2;
constexpr uint32_t kDepthEnable = 1u << 0, kDepthWrite = 1u << 1, kDepthSourceReg = 2u << 2, kDepthFuncShift = 4;
constexpr uint32_t kStencilEnable = 1u << 0, kStencilPassShift = 1, kStencilZFailShift = 4, kStencilFailShift = 7,
                   kStencilFuncShift = 10;
constexpr uint32_t kRenderLine = 0u << 6;

// Permedia 3 specific fields (Mesa pm2_regs.h, Linux glint_drv.h, measured on an Oxygen VX1)
constexpr uint32_t kPm3PixelSizeAllUnits = 0x15555, kPm3PixelSizeLbShift = 14, kPm3PixelSizeIndividual = 1u << 31;
constexpr uint32_t kPm3FbwmWriteEnable = 1u << 0, kPm3FbwmOpaqueSpan = 1u << 5, kPm3FbwmEnable0 = 1u << 12;
constexpr uint32_t kPm3FbdrmRead = 1u << 0 | 1u << 8;
constexpr uint32_t kPm3FbsrmReadEnable = 1u << 0, kPm3FbsrmBlocking = 1u << 11;
constexpr uint32_t kPm3LbmEnable = 1u << 0, kPm3LbmPacked16 = 1u << 11, kPm3LbmWidthShift = 12,
                   kPm3LbwmByteEnables = 0xfu << 24;
constexpr uint32_t kPm3LbDepth24 = 1u << 0, kPm3LbStencil8 = 8u << 2 | 8u << 6, kPm3StencilWidth8 = 8u << 15;
constexpr uint32_t kPm3AbmEnable = 1u << 0, kPm3AbmSrcShift = 1, kPm3AbmDstShift = 5, kPm3AbcmFormatShift = 12,
                   kPm3AbcmRgb = 1u << 16, kPm3AbcmEqShift = 20, kPm3AbamNoDstAlpha = 1u << 12, kPm3AbamEqShift = 17;
constexpr uint32_t kPm3Fmt8888 = 0, kPm3Fmt565 = 3;
constexpr uint32_t kPm3AtmFuncShift = 1, kPm3AtmRefShift = 4;
constexpr uint32_t kPm3TcmEnable = 1u << 0, kPm3TcmSWrapShift = 1, kPm3TcmTWrapShift = 3, kPm3TcmDefault5 = 1u << 5,
                   kPm3TcmLod = 1u << 7 | 1u << 8, kPm3TcmWidthShift = 9, kPm3TcmHeightShift = 13, kPm3Tcm2D = 1u << 17,
                   kPm3TcmUnit1SWrapShift = 18, kPm3TcmUnit1TWrapShift = 20;
constexpr uint32_t kPm3TfmEnable = 1u << 0, kPm3TfmFormat0Shift = 1, kPm3TfmOrder0 = 1u << 5, kPm3TfmFormat1Shift = 9,
                   kPm3TfmOrder1 = 1u << 13;
constexpr uint32_t kPm3TexL8 = 1, kPm3TexB2G3R3 = 4, kPm3Tex5551 = 6, kPm3Tex565 = 7, kPm3Tex4444 = 8, kPm3TexX888 = 9, kPm3Tex8888 = 0xa;
constexpr uint32_t kPm3TamComposite = 0x00042901, kPm3TamEnable = 1u << 0, kPm3TamCbShift = 3, kPm3TamCiShift = 5,
                   kPm3TamCopShift = 8, kPm3TamAbShift = 13, kPm3TamAiShift = 15, kPm3TamAopShift = 18;
constexpr uint32_t kPm3TamOpA = 0, kPm3TamOpModulate = 3, kPm3TamOpLerp = 4, kPm3TamSelCc = 2, kPm3TamSelAc = 3,
                   kPm3TamICt = 2, kPm3TamIAt = 3;
constexpr uint32_t kPm3TcArg1Shift = 1, kPm3TcInvArg1 = 1u << 5, kPm3TcArg2Shift = 6, kPm3TcInvArg2 = 1u << 10,
                   kPm3TcIShift = 11, kPm3TcInvI = 1u << 14, kPm3TcSelectArg2 = 1u << 15, kPm3TcOpShift = 17,
                   kPm3TcScaleShift = 21, kPm3TcDefault = 1u << 0 | 1u << 16 | 1u << 21;
enum Pm3TcArg : uint32_t {
    kTcPrevColor, kTcPrevAlpha, kTcFragColor, kTcFragAlpha, kTcConstColor, kTcConstAlpha, kTcTex0Color, kTcTex0Alpha,
    kTcTex1Color, kTcTex1Alpha,
};
enum Pm3TcI : uint32_t { kTcIPrevAlpha, kTcIFragAlpha, kTcIConstAlpha, kTcITex0Alpha, kTcITex1Alpha };
enum Pm3TcOp : uint32_t { kTcOpArg, kTcOpAdd, kTcOpAddSigned, kTcOpSubtract, kTcOpModulate, kTcOpLerp };
constexpr uint32_t kPm3TimEnable = 1u << 0, kPm3TimWidthShift = 1, kPm3TimHeightShift = 5, kPm3TimSWrapShift = 10,
                   kPm3TimTWrapShift = 12, kPm3Tim2D = 1u << 14, kPm3TimMagLinear = 1u << 15, kPm3TimMinShift = 16,
                   kPm3TimLod = 1u << 20, kPm3TimDefault21 = 1u << 21;
constexpr uint32_t kPm3TrmEnable = 1u << 0, kPm3TrmWidthShift = 1, kPm3TrmHeightShift = 5, kPm3TrmTexelShift = 9,
                   kPm3TrmBaseShift = 13, kPm3TrmMaxShift = 17;
constexpr uint32_t kPm3TmwPatch2 = 3u << 13, kPm3TccInvalidate = 3, kPm3TcrmDefault = 7, kPm3LutModeDefault = 0x20,
                   kPm3TlmDefault = 0xc71, kPm3LodRangeDefault = 0xc00000;
constexpr uint32_t kPm3Tex1Slot = 12, kPm3TexSlots = 16;
constexpr uint32_t kPm3Config2DForegroundRop = 1u << 6, kPm3Config2DUserScissor = 1u << 2,
                   kPm3Config2DFbWriteEnable = 1u << 17, kPm3Config2DBlocking = 1u << 18;
constexpr uint32_t pm3_config2d_rop(uint32_t r) { return kPm3Config2DForegroundRop | r << 7; }
constexpr uint32_t kPm3Render2DSyncOnHostData = 1u << 12, kPm3Render2DFbSourceRead = 1u << 14,
                   kPm3Render2DSpan = 1u << 15, kPm3Render2DXPositive = 1u << 28, kPm3Render2DYPositive = 1u << 29;
constexpr uint32_t kPm3MaxCoord = 4095, kPm2MaxCoord = 2047, kPm3AddrAlign = 16;
constexpr float kPm3StqMax = 1.875f, kDeltaCoord = 32767.0f;

} // namespace fb::pm
