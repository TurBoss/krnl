// Trident 3DImage 9750 / 9850: registers of the graphics engine and the VGA extensions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// From mesa-remeber (docs/trident-3d, the vendor Direct3D HAL traced under emulation, the X driver and tridentfb).
// BAR 0 is video memory, BAR 1 the relocated VGA registers (at their port numbers) and the engine at 0x2100.

#pragma once

#include <stdint.h>

namespace fb::trident {

constexpr uint16_t kPciVendTrident = 0x1023, kDev9750 = 0x9750, kDev9850 = 0x9850;
constexpr uint32_t kMmioSize = 0x10000;
constexpr uint32_t kVgaBase = 0x3c0; // vga::Io base in the register BAR

// Engine registers (write only but the status: every engine register reads the status word)
constexpr uint32_t kSrc1 = 0x2100, kSrc2 = 0x2104, kDst1 = 0x2108, kDst2 = 0x210c;
constexpr uint32_t kCmd = 0x2120, kFire = 0x2124, kTexCtrl = 0x2128, kExtent = 0x2130;
constexpr uint32_t kColorFg = 0x2144, kColorBg = 0x2148, kPat0 = 0x2150, kPat1 = 0x2154;
constexpr uint32_t kStatus = 0x2164, kSrcBase = 0x216c, kZBase = 0x2170, kDisplayStart = 0x2178, kDstBase = 0x217c;
constexpr uint32_t kTexBase = 0x2180; // + 4 * level
constexpr uint32_t kSetup = 0x21fc, kSetupData = 0x2100, kConstAlpha = 0x2110;
constexpr uint32_t kVtxMode = 0x21c0, kVtxZ = 0x21c4, kVtxColor = 0x21c8, kVtxUv = 0x21cc, kVtxW = 0x21d0, kVtxXy = 0x21d4;
constexpr uint32_t kEngineFirst = 0x2100, kEngineEnd = 0x2380;

constexpr uint32_t kStatusBusy = 0xf0000000u, kStatusFifo = 0x00800000u, kStatusFlip = 0x00200000u;
constexpr uint32_t kDisplayStartGo = 0x80000000u;

// Opcodes of kCmd
constexpr uint32_t kOpCommit = 0x10000000u; // clip window top left (y << 16 | x), bottom right follows in kExtent
constexpr uint32_t kOpTexMode = 0x20000000u, kTexModeMipmap = 0x04000000u, kTexModePerspective = 0x08000000u;
constexpr uint32_t kOpDstBpp = 0x40000000u, kDstBppDither = 0x8u; // | 0 8, 1 16, 2 32 bpp
constexpr uint32_t kOp3dSetup = 0x50000000u;
constexpr uint32_t kOpPitch = 0x60000000u; // | dst pixels << 16 | src pixels
constexpr uint32_t kOpTexKey = 0x70000000u, kTexKeyOn = 0x03000000u;
constexpr uint32_t kOpState = 0x80000000u;
constexpr uint32_t kOpRop = 0x90000000u, kRopCopy = 0xccu;
constexpr uint32_t kOpZState = 0xa0000000u, kZWriteOff = 0x20u, kZFuncMask = 7u;
constexpr uint32_t kOpPixel = 0xb0800000u, kPixelBlend = 0x02000000u, kPixelAlphaTest = 0x01000000u, kPixelConstAlpha = 0x00400000u;
constexpr uint32_t kOpPixelFog = 0xb6000054u, kOpPixelFogPass = 0xba000045u, kOpPixelAdd = 0xb2000011u;
constexpr uint32_t kOpPixelModulate = 0xb0800008u, kOpPixelPlain = 0xb0800001u;
constexpr uint32_t kOpTexFmt = 0xd0000000u, kTexFmtWrap = 0x01400000u, kTexFmtClamp = 0x02800000u, kTexFmtStrip = 0x01800000u;
constexpr uint32_t kOpTexWidth = 0xe0000000u; // | (w - 1) << 16
constexpr uint32_t kOpInit = 0xf0000000u, kOpInit3d = 0xf00000ffu;

// kFire
constexpr uint32_t kFireFill = 0x80c00600u, kFireCopy = 0x80400480u, kFireReverse = 0x4u;
constexpr uint32_t kFireTri = 0xe0400001u, kFireTex = 0x01000000u, kFireModulate = 0x4000u, kFireBilinear = 0x2000u;
constexpr uint32_t kFireZ = 0x800u, kFireRop = 0x400u, kFire3dInit = 0x20c00000u;

// The 3D state opens with a one pixel line through the setup registers
constexpr uint32_t kSetupPrelude = 0x280a0064u, kSetupPreludeXy = 0x00640064u;

// Edge setup headers in kSetup, the blocks' data from kSetupData
constexpr uint32_t kHdrFirst = 0x68120000u, kHdrNext = 0x60100000u, kHdrKindMask = 0xf8000000u;
constexpr uint32_t kHdrZ = 0x04000000u, kHdrTex = 0x02000000u, kHdrW = 0x01800000u, kHdrColor = 0x00600000u, kHdrColorRgb = 0x00400000u;
constexpr uint32_t kHdrAttrs = 0x07e00000u, kHdrEnd = 0x00080000u, kHdrAlways = 0x00100000u, kHdrRight = 0x00040000u, kHdrMinor = 0x00020000u;
constexpr uint32_t kHdrLastRow = 0xfffu, kSetupClose = 0x000a0000u;
constexpr uint32_t kEdgeBase = 0x08000000u, kEdgeDec = 0x40000000u; // x decreases along the edge

// Vertex setup mode word, then per vertex Z, colour, texture, W and position (12.4) in register order
constexpr uint32_t kVtxClose = 0x30000000u, kVtxFull = 0x8000u, kVtxZOn = 0x1000u, kVtxWOn = 0x0800u, kVtxTexOn = 0x0400u, kVtxColorOn = 0x0300u;
constexpr uint32_t kVtxTieTop = 0x80u, kVtxTieBottom = 0x40u, kVtxCull = 0xc0000000u;
constexpr uint32_t kVtxLimit = 32;     // pixels between the vertices
constexpr uint32_t kVtxRange = 0x4000; // Z and texture word spreads

// Two pass strip: 2^n x 4096 >> n pixels at 16 bpp, read back as a 16 x 256 texture
constexpr uint32_t kStripPixels = 4096, kStripTexLog2W = 4, kStripTexLog2H = 8;

// Limits
constexpr uint32_t kMaxCoord = 2047;  // 12 bit rows and columns of the 2D and 3D engine
constexpr uint32_t kMaxPitchPx = 4096; // kOpPitch in pixels, multiples of 8
constexpr uint32_t kMaxTexLog2 = 8;    // larger textures are addressed wrong
constexpr uint32_t kMaxLevels = 9;    // of a 256 texel chain; the engine draws the first 7 (level = LOD exponent - 1, exponent clamp 7)
constexpr uint32_t kMinTexLog2 = 4;    // smaller textures enlarged as the vendor does

// VGA extensions
constexpr uint8_t kSrOldNew = 0x0b, kSrNewMode2 = 0x0d, kSrNewMode1 = 0x0e, kSrProtection = 0x11, kSrThreshold = 0x12;
constexpr uint8_t kSrClockLow = 0x18, kSrClockHigh = 0x19, kSrSSetup = 0x20, kSrSKey = 0x37, kSrSPKey = 0x57, kSrGamma = 0xb4;
constexpr uint8_t kCrCrtcStartHi = 0x1e, kCrSpr = 0x1f, kCrLinear = 0x21, kCrHiOrd = 0x27, kCrAddCol = 0x29, kCrInterface = 0x2a;
constexpr uint8_t kCrHorizOverflow = 0x2b, kCrPerformance = 0x2f, kCrGraphEng = 0x36, kCrI2c = 0x37, kCrPixelBus = 0x38;
constexpr uint8_t kCrPci = 0x39, kCrDramCtl = 0x3a, kCrPciRetry = 0x55, kCrPreEndCtl = 0x56, kCrPreEndFetch = 0x57, kCrEnhance0 = 0x62;
constexpr uint8_t kGrMiscExt = 0x0f, kGrMiscIntCont = 0x2f;

// CR37 DDC lines (tridentfb, chips with the new clock code)
constexpr uint8_t kDdcSdaIn = 0x01, kDdcSclOut = 0x02, kDdcSdaOut = 0x08, kDdcSclIn = 0x40;

} // namespace fb::trident
