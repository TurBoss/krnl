// Registers and command FIFO packets of 3dfx Voodoo Banshee, Voodoo3 and VSA-100
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// From the Voodoo Banshee and Voodoo3 specifications (sections 7 and 8); VSA-100 extensions as Glide 3 and the
// mesa-remeber tdfx kernel driver use them.

#pragma once

#include <stdint.h>

namespace fb::voodoo {

// --- I/O registers, BAR0 + 0 (also BAR2 in I/O space) ---
inline constexpr uint32_t kStatus = 0x000, kPciInit0 = 0x004, kLfbMemoryConfig = 0x00c, kMiscInit0 = 0x010, kMiscInit1 = 0x014;
inline constexpr uint32_t kDramInit0 = 0x018, kDramInit1 = 0x01c, kVgaInit0 = 0x028, kVgaInit1 = 0x02c, kPllCtrl0 = 0x040;
inline constexpr uint32_t kDacMode = 0x04c, kDacAddr = 0x050, kDacData = 0x054, kVidProcCfg = 0x05c, kHwCurPatAddr = 0x060;
inline constexpr uint32_t kHwCurLoc = 0x064, kHwCurC0 = 0x068, kHwCurC1 = 0x06c, kVidSerialParallelPort = 0x078;
inline constexpr uint32_t kVidScreenSize = 0x098, kVidDesktopStartAddr = 0x0e4, kVidDesktopOverlayStride = 0x0e8;
inline constexpr uint32_t kVgaPorts = 0x0b0; // 0x3b0 to 0x3df, only in I/O space

inline constexpr uint32_t kStatusFifo = 0x3f, kStatusBusy = 1u << 9, kStatusSwapsPending = 7u << 28;
inline constexpr uint32_t kMisc0GrxReset = 1u << 0, kMisc0FbiFifoReset = 1u << 1, kMisc0TwoDReset = 1u << 5;
inline constexpr uint32_t kMisc0ByteSwizzle = 1u << 30, kMisc0WordSwizzle = 1u << 31;
inline constexpr uint32_t kMisc1CmdStreamReset = 1u << 19;
inline constexpr uint32_t kDramInit0SgramChips = 1u << 26, kDramInit1Sdram = 1u << 30;
inline constexpr uint32_t kLfbTileBegin = 0x1fff, kLfbTileBeginHiShift = 23;

inline constexpr uint32_t kVgaInit0Ext = 1u << 6, kVgaInit0Wake3c3 = 1u << 8, kVgaInit0Clut8 = 1u << 2, kVgaInit0NoFetch = 1u << 12;
inline constexpr uint32_t kVgaInit0LegacyOff = 1u << 9;
inline constexpr uint32_t kDacMode2x = 1u << 0;
inline constexpr uint32_t kVidProcEnable = 1u << 0, kVidProcCursorX11 = 1u << 1, kVidProcInterlace = 1u << 3, kVidProcHalf = 1u << 4;
inline constexpr uint32_t kVidProcDesktop = 1u << 7, kVidProcClutBypass = 1u << 10, kVidProcFmtShift = 18, kVidProcDeskTiled = 1u << 24;
inline constexpr uint32_t kVidProc2x = 1u << 26, kVidProcCursor = 1u << 27;
inline constexpr uint32_t kDdcSdaIn = 1u << 22, kDdcSclIn = 1u << 21, kDdcSdaOut = 1u << 20, kDdcSclOut = 1u << 19, kDdcEnable = 1u << 18;

// --- command FIFO 0 ---
inline constexpr uint32_t kCmdFifo0 = 0x080020;
inline constexpr uint32_t kFifoBaseAddr = 0x00, kFifoBaseSize = 0x04, kFifoBump = 0x08, kFifoRdPtrL = 0x0c, kFifoRdPtrH = 0x10;
inline constexpr uint32_t kFifoAMin = 0x14, kFifoAMax = 0x1c, kFifoDepth = 0x24, kFifoHoleCount = 0x28;
inline constexpr uint32_t kCmdFifoThresh = 0x080080;
inline constexpr uint32_t kFifoEnable = 1u << 8, kFifoDisableHoles = 1u << 10, kFifoBumpMax = 0xffff;

// --- packets ---
inline constexpr uint32_t kPkt0JmpLocal = 3u << 3;
inline constexpr uint32_t kPkt1 = 1, kPkt2 = 2, kPkt3 = 3, kPkt4 = 4;
inline constexpr uint32_t kPkt1Inc = 1u << 15, kPkt2d = 1u << 14;
inline constexpr uint32_t kChipFbi = 1, kChipTmu0 = 2, kChipTmu1 = 4; // packet chip field, 0: all of them
inline constexpr uint32_t kPkt3Independent = 0u << 3, kPkt3PackedColor = 1u << 28, kPkt3PingPongOff = 8u << 22;
inline constexpr uint32_t kPkt3MaxVerts = 15;
inline constexpr uint32_t kSetupRgb = 1u << 0, kSetupA = 1u << 1, kSetupZ = 1u << 2, kSetupWfbi = 1u << 3, kSetupW0 = 1u << 4;
inline constexpr uint32_t kSetupSt0 = 1u << 5, kSetupW1 = 1u << 6, kSetupSt1 = 1u << 7;

constexpr uint32_t pkt1(uint32_t reg, uint32_t n, uint32_t chip = 0) { return kPkt1 | reg << 3 | chip << 11 | n << 16 | (n > 1 ? kPkt1Inc : 0u); }
constexpr uint32_t pkt2(uint32_t mask) { return kPkt2 | mask << 3; }
constexpr uint32_t pkt4(uint32_t reg, uint32_t mask, uint32_t chip = 0) { return kPkt4 | reg << 3 | chip << 11 | mask << 15; }

// --- 2D engine, BAR0 + 0x100000; packet 2 mask bit k writes the register at 0x08 + 4k ---
inline constexpr uint32_t k2dClip0Min = 1u << 0, k2dClip0Max = 1u << 1, k2dDstBase = 1u << 2, k2dDstFormat = 1u << 3;
inline constexpr uint32_t k2dRop = 1u << 10, k2dSrcBase = 1u << 11, k2dCmdExtra = 1u << 12, k2dSrcFormat = 1u << 19;
inline constexpr uint32_t k2dSrcSize = 1u << 20, k2dSrcXY = 1u << 21, k2dColorBack = 1u << 22, k2dColorFore = 1u << 23;
inline constexpr uint32_t k2dDstSize = 1u << 24, k2dDstXY = 1u << 25, k2dCommand = 1u << 26;
inline constexpr uint32_t k2dCmdNop = 0, k2dCmdBlt = 1, k2dCmdFill = 5, k2dCmdGo = 1u << 8, k2dCmdXrl = 1u << 14, k2dCmdYbt = 1u << 15;
inline constexpr uint32_t k2dRopShift = 24, k2dRopCopy = 0xcc, k2dFmtShift = 16;
inline constexpr uint32_t k2dMaxStride = 0x3fff, k2dMaxXY = 0x1fff, k2dMaxAddr = 0xffffff, k2dBaseTiled = 1u << 31;
constexpr uint32_t fmt_2d(uint32_t cpp) { return (cpp == 1 ? 1u : cpp + 1u) << k2dFmtShift; }

// --- 3D registers, by dword index (BAR0 + 0x200000) ---
inline constexpr uint32_t kFbzColorPath = 0x41, kFogMode = 0x42, kAlphaMode = 0x43, kFbzMode = 0x44, kLfbMode = 0x45;
inline constexpr uint32_t kClipLeftRight = 0x46, kClipBottomTop = 0x47, kNopCmd = 0x48, kFastfillCmd = 0x49, kSwapbufferCmd = 0x4a;
inline constexpr uint32_t kFogColor = 0x4b, kZaColor = 0x4c, kChromaKey = 0x4d, kChromaRange = 0x4e, kUserIntrCmd = 0x4f;
inline constexpr uint32_t kStipple = 0x50, kColor0 = 0x51, kColor1 = 0x52, kFogTable = 0x58, kFogTableRegs = 32;
inline constexpr uint32_t kRenderMode = 0x78, kStencilMode = 0x79, kStencilOp = 0x7a, kColBufferAddr = 0x7b, kColBufferStride = 0x7c;
inline constexpr uint32_t kAuxBufferAddr = 0x7d, kAuxBufferStride = 0x7e, kClipLeftRight1 = 0x80, kClipTopBottom1 = 0x81;
inline constexpr uint32_t kCombineMode = 0x82, kLeftOverlayBuf = 0x94, kSSetupMode = 0x98;
inline constexpr uint32_t kTextureMode = 0xc0, kTLod = 0xc1, kTDetail = 0xc2, kTexBaseAddr = 0xc3;
inline constexpr uint32_t kRegs3d = 0x100;

// fbzColorPath
inline constexpr uint32_t kCpRgbIter = 0, kCpRgbTex = 1, kCpRgbColor1 = 2, kCpASelShift = 2;
inline constexpr uint32_t kCpLocalColor0 = 1u << 4, kCpALocalColor0 = 1u << 5, kCpCcShift = 8, kCpCcaShift = 17;
inline constexpr uint32_t kCpParamAdjust = 1u << 26, kCpTexture = 1u << 27;
// fogMode
inline constexpr uint32_t kFogEnable = 1u << 0, kFogAdd = 1u << 1, kFogMult = 1u << 2, kFogDither = 1u << 6, kFogZones = 1u << 7;
// alphaMode, factors of the blend; kBlendSame and kBlendOmSame (destination colour as source factor) on VSA-100
inline constexpr uint32_t kAlphaFunc = 1u << 0, kAlphaBlend = 1u << 4;
inline constexpr uint32_t kBlendZero = 0, kBlendSrcA = 1, kBlendColor = 2, kBlendDstA = 3, kBlendOne = 4, kBlendOmSrcA = 5;
inline constexpr uint32_t kBlendOmColor = 6, kBlendOmDstA = 7, kBlendSame = 8, kBlendOmSame = 9, kBlendSaturate = 15;
// fbzMode
inline constexpr uint32_t kFbzClip = 1u << 0, kFbzChroma = 1u << 1, kFbzStipple = 1u << 2, kFbzWBuffer = 1u << 3;
inline constexpr uint32_t kFbzDepth = 1u << 4, kFbzDepthShift = 5, kFbzDither = 1u << 8, kFbzRgbMask = 1u << 9, kFbzAuxMask = 1u << 10;
inline constexpr uint32_t kFbzStipplePattern = 1u << 12, kFbzAlphaMask = 1u << 13, kFbzDepthBias = 1u << 16, kFbzYOrigin = 1u << 17;
inline constexpr uint32_t kFbzAlphaPlanes = 1u << 18;
// renderMode
inline constexpr uint32_t kRm32bpp = 2, kRmMaskR = 1u << 17, kRmMaskG = 1u << 18, kRmMaskB = 1u << 19, kRmMaskA = 1u << 20;
inline constexpr uint32_t kRmMasks = kRmMaskR | kRmMaskG | kRmMaskB | kRmMaskA;
// stencilMode, stencilOp
inline constexpr uint32_t kStencilMaskShift = 8, kStencilWMaskShift = 16, kStencilEnable = 1u << 24, kStencilFuncShift = 25;
inline constexpr uint32_t kStencilZFailShift = 4, kStencilZPassShift = 8;
// fogMode bits 8 to 11 on VSA-100: the blend equations of colour and alpha
inline constexpr uint32_t kFogRgbReverse = 1u << 8, kFogRgbSub = 1u << 9, kFogAReverse = 1u << 10, kFogASub = 1u << 11;
// swapbufferCMD
inline constexpr uint32_t kSwapVsync = 1u << 0;
// fastfillCMD
inline constexpr uint32_t kFastfillNoDither = 1u << 0;

// textureMode
inline constexpr uint32_t kTmPersp = 1u << 0, kTmMinLinear = 1u << 1, kTmMagLinear = 1u << 2, kTmClampW = 1u << 3;
inline constexpr uint32_t kTmClampS = 1u << 6, kTmClampT = 1u << 7, kTmFmtShift = 8, kTmTcShift = 12, kTmTcaShift = 21, kTmTrilinear = 1u << 30;
inline constexpr uint32_t kTexRgb332 = 0, kTexA8 = 2, kTexI8 = 3, kTexAI44 = 4, kTexRgb565 = 10, kTexArgb1555 = 11, kTexArgb4444 = 12, kTexAI88 = 13;
inline constexpr uint32_t kTexArgb8888 = 15; // VSA-100
inline constexpr uint32_t kTexNone = ~0u;      // no tformat
// tLOD
inline constexpr uint32_t kLodMaxShift = 6, kLodBiasShift = 12, kLodOdd = 1u << 18, kLodTsplit = 1u << 19, kLodSWider = 1u << 20;
inline constexpr uint32_t kLodAspectShift = 21, kLodMirrorS = 1u << 28, kLodMirrorT = 1u << 29, kLodTBig = 1u << 30;
inline constexpr uint32_t kBufferAddrMask = 0x3ffffff, kBufferStrideMask = 0x3fff, kTexBaseMask = 0xfffff0;
inline constexpr uint32_t kBufferTiled = 1u << 15; // colBufferStride, auxBufferStride: [6:0] in tiles

// --- tiled space (spec 17.3): 128 byte x 32 line tiles of one 4 KiB page; strides in tiles, at most 127 ---
inline constexpr uint32_t kTileX = 128, kTileY = 32, kTilePage = 4096, kMaxTileStride = 0x7f;

// Combine units (fbzColorPath cc/cca, textureMode tc/tca): 9 bits each
inline constexpr uint32_t kCuZeroOther = 1u << 0, kCuSubLocal = 1u << 1, kCuMselShift = 2, kCuReverse = 1u << 5;
inline constexpr uint32_t kCuAddLocal = 1u << 6, kCuAddALocal = 1u << 7, kCuInvert = 1u << 8;
inline constexpr uint32_t kMselZero = 0, kMselLocal = 1, kMselAOther = 2, kMselALocal = 3, kMselTexA = 4, kMselTexRgb = 5;
constexpr uint32_t cu_msel(uint32_t m) { return m << kCuMselShift; }

} // namespace fb::voodoo
