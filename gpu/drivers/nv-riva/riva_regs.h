// NVIDIA RIVA TNT to GeForce4 (NV04-NV2x): registers, instance memory layout, object classes and methods
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::riva {

// BAR0 units
constexpr uint32_t kPmcBoot0 = 0x000000, kPmcIntrEn = 0x000140, kPmcEnable = 0x000200;
constexpr uint32_t kPtimerNum = 0x009200, kPtimerDen = 0x009210, kPtimerIntr = 0x009100, kPtimerIntrEn = 0x009140;
constexpr uint32_t kPfbBoot0 = 0x100000, kPfbCfg0 = 0x100200, kPfbCfg1 = 0x100204, kPfbSize = 0x10020c, kPfbTile = 0x100240;
// Tile regions (nouveau fb nv10/nv20, gr nv10/nv20): 16 bytes apart, Z compression 4 apart
constexpr uint32_t kPfbTileLimit = 0x100244, kPfbTileSize = 0x100248, kPfbZcomp = 0x100300;
constexpr uint32_t kGrTile10 = 0x400b00, kGrTileLimit10 = 0x400b04, kGrTileSize10 = 0x400b08;
constexpr uint32_t kGrTile20 = 0x400900, kGrTileLimit20 = 0x400904, kGrTileSize20 = 0x400908, kGrZcomp20 = 0x400980;
constexpr uint32_t kGrRdiIndex = 0x400750, kGrRdiData = 0x400754;
constexpr uint32_t kRdiTile = 0x00ea0010, kRdiTileLimit = 0x00ea0030, kRdiTileSize = 0x00ea0050, kRdiZcomp = 0x00ea0090;
constexpr uint32_t kTileValid10 = 0x80000000u, kTileValid20 = 1, kTileComp20 = 2, kTileRegions = 8;
constexpr uint32_t kPfbZcompTags = 0x100320; // the last tag of Z compression (nouveau nv20_fb_tags)
// Z compression word: NV20 enable, Z24S8 and the first tag; NV25 Z16 or Z24S8 and the first tag
constexpr uint32_t kZcompEnable20 = 0x80000000u, kZcompZ24s8_20 = 0x04000000, kZcompZ16_25 = 0x00100000, kZcompZ24s8_25 = 0x00200000;
constexpr uint32_t kZetaZ16 = 1, kZetaZ24s8 = 2; // tile_touch of depth buffers, as nouveau's tile flags 16BPP and 32BPP
constexpr uint32_t kTilingRegion = 1; // ColorSurf::tiling of buffers that take a tile region
constexpr uint32_t kPextdevBoot0 = 0x101000;
constexpr uint32_t kPcrtcIntr = 0x600100, kPcrtcIntrEn = 0x600140, kPcrtcStart = 0x600800, kPcrtcCursor = 0x600810;
constexpr uint32_t kPramdacNvpll = 0x680500, kPramdacMpll = 0x680504, kPramdacVpll = 0x680508, kPramdacPllSel = 0x68050c;
constexpr uint32_t kPramdacGeneral = 0x680600;
constexpr uint32_t kPrmvio = 0x0c0000, kPrmcio = 0x601000, kPrmdio = 0x681000; // VGA windows: 0x3c0 + offset
constexpr uint32_t kPramin = 0x700000;  // instance memory window
constexpr uint32_t kUser = 0x800000;    // channel 0 submission area
constexpr uint32_t kUserPut = 0x40, kUserGet = 0x44;

// PFIFO
constexpr uint32_t kFifoDelay = 0x002040, kFifoIntr = 0x002100, kFifoIntrEn = 0x002140;
constexpr uint32_t kFifoRamht = 0x002210, kFifoRamfc = 0x002214, kFifoRamro = 0x002218;
constexpr uint32_t kFifoCaches = 0x002500, kFifoMode = 0x002504, kFifoSize = 0x00250c;
constexpr uint32_t kCache0Push0 = 0x003000, kCache0Pull0 = 0x003050, kCache0Pull1 = 0x003054;
constexpr uint32_t kCache1Push0 = 0x003200, kCache1Push1 = 0x003204, kCache1DmaPush = 0x003220, kCache1DmaFetch = 0x003224;
constexpr uint32_t kCache1DmaInstance = 0x00322c, kCache1DmaCtl = 0x003230, kCache1DmaPut = 0x003240, kCache1DmaGet = 0x003244;
constexpr uint32_t kCache1Pull0 = 0x003250, kCache1Hash = 0x003258, kCache1Engine = 0x003280;
constexpr uint32_t kPush1Dma = 0x100;
constexpr uint32_t kFetch32 = 0x00010018; // 32 byte fetches, one at a time: longer ones read ahead of PUT

// PGRAPH
constexpr uint32_t kGrDebug0 = 0x400080, kGrDebug1 = 0x400084, kGrDebug2 = 0x400088, kGrDebug3 = 0x40008c;
constexpr uint32_t kGrIntr = 0x400100, kGrIntrEn = 0x400140, kGrCtxCtl04 = 0x400170, kGrCtxCtl10 = 0x400144;
constexpr uint32_t kGrClipMinX = 0x40053c, kGrClipMinY = 0x400540, kGrClipMaxX = 0x400544, kGrClipMaxY = 0x400548;
constexpr uint32_t kGrStatus = 0x400700, kGrFifo = 0x400720;

// Instance memory (offsets into the window), as the X driver lays it out
constexpr uint32_t kRamht = 0x10000, kRamhtBits = 9; // 512 entries of 8 bytes
constexpr uint32_t kRamhtReg = 0x03000100, kRamfcReg = 0x110, kRamroReg = 0x112;
constexpr uint32_t kObjBase = 0x12000;         // 16 byte objects; the instance unit is the address / 16
constexpr uint32_t kRaminReserve = 512u << 10; // the window maps the end of video memory

// Objects: handle kHandle + index, at kObjBase + 16 * index
enum Obj : uint32_t { kObjVram, kObjSurf2d, kObjRop, kObjPattern, kObjClip, kObjBlit, kObjGdi, kObjSurf3d, kObjTri, kObjKelvin, kObjPush, kObjCount };
constexpr uint32_t kHandle = 0x80000010;
constexpr uint32_t kCtxValid = 0x80000000, kCtxGraph = 0x00010000; // RAMHT context word
constexpr uint32_t kObjFlags2d = 0x01008000;                      // valid, operation ROP_AND
constexpr uint32_t kDmaDw0 = 0x00003000, kDmaRw = 0x2;            // DMA object in video memory, linear, read/write

// Classes
constexpr uint32_t kClsClip = 0x19, kClsRop = 0x43, kClsPattern = 0x44, kClsGdi = 0x4a, kClsBlit04 = 0x5f, kClsBlit10 = 0x9f;
constexpr uint32_t kClsSurf2d04 = 0x42, kClsSurf2d10 = 0x62, kClsSurf3d04 = 0x53, kClsSurf3d10 = 0x93, kClsTri04 = 0x55, kClsTri10 = 0x95;

// Subchannels the driver binds once
enum Subc : uint32_t { kScSurf2d, kScRop, kScPattern, kScClip, kScSurf3d, kScBlit, kScGdi, kScTri };
constexpr uint32_t kScKelvin = kScTri; // NV2x: the 3D class instead of the triangle

// Push buffer words
constexpr uint32_t kPushJump = 0x20000000;
constexpr uint32_t push_hdr(uint32_t subc, uint32_t mthd, uint32_t n) { return n << 18 | subc << 13 | mthd; }
constexpr uint32_t kMthdObject = 0x0000;

// 2D methods
constexpr uint32_t kS2Format = 0x300, kS2Pitch = 0x304, kS2OffSrc = 0x308, kS2OffDst = 0x30c;
constexpr uint32_t kS2Y8 = 0x01, kS2R5G6B5 = 0x04, kS2Y32 = 0x0b;
constexpr uint32_t kRopRop = 0x300;
constexpr uint32_t kPatColorFmt = 0x300, kPatMonoFmt = 0x304, kPatShape = 0x308, kPatSelect = 0x30c, kPatColor0 = 0x310;
constexpr uint32_t kColorA16R5G6B5 = 1, kColorA8R8G8B8 = 3;
constexpr uint32_t kClipPoint = 0x300, kClipSize = 0x304;
constexpr uint32_t kBlitPointIn = 0x300, kBlitPointOut = 0x304, kBlitSize = 0x308;
constexpr uint32_t kGdiColorFmt = 0x300, kGdiMonoFmt = 0x304, kGdiColor1 = 0x3fc, kGdiRect = 0x400;
constexpr uint32_t kRopMasked = 0xca; // pattern selects source or destination: the plane mask

// 3D surface
constexpr uint32_t kS3DmaColor = 0x184, kS3DmaZeta = 0x188, kS3Format = 0x300, kS3Pitch = 0x308, kS3OffColor = 0x30c, kS3OffZeta = 0x310;
constexpr uint32_t kS3TypePitch = 0x100, kS3TypeSwizzle = 0x200;
constexpr uint32_t kS3X1R5G5B5 = 2, kS3R5G6B5 = 3, kS3X8R8G8B8 = 5, kS3A8R8G8B8 = 8;

// Multitexture triangle (DX6)
constexpr uint32_t kTriDmaA = 0x184, kTriDmaB = 0x188, kTriSurfaces = 0x18c;
constexpr uint32_t tri_offset(uint32_t u) { return 0x308 + 4 * u; }
constexpr uint32_t tri_format(uint32_t u) { return 0x310 + 4 * u; }
constexpr uint32_t tri_filter(uint32_t u) { return 0x318 + 4 * u; }
constexpr uint32_t tri_combine_a(uint32_t u) { return 0x320 + 12 * u; }
constexpr uint32_t tri_combine_c(uint32_t u) { return 0x324 + 12 * u; }
constexpr uint32_t kTriFactor = 0x334, kTriBlend = 0x338, kTriCtrl0 = 0x33c, kTriCtrl1 = 0x340, kTriCtrl2 = 0x344, kTriFog = 0x348;
constexpr uint32_t kTriVertex = 0x400, kTriVertexWords = 10, kTriSlots = 8, kTriDraw = 0x540;
constexpr uint32_t tri_vertex(uint32_t slot) { return kTriVertex + slot * kTriVertexWords * 4; }

// Texture format word
constexpr uint32_t kTfDmaA = 0x1, kTfOriginCorner = 0xa0; // zero and first order hold at texel corners
constexpr uint32_t kTfY8 = 0x100, kTfA1R5G5B5 = 0x200, kTfX1R5G5B5 = 0x300, kTfA4R4G4B4 = 0x400, kTfR5G6B5 = 0x500, kTfA8R8G8B8 = 0x600, kTfX8R8G8B8 = 0x700;
constexpr uint32_t kTfLevelsShift = 12, kTfLog2UShift = 16, kTfLog2VShift = 20, kTfWrapUShift = 24, kTfWrapVShift = 28;
constexpr uint32_t kWrapRepeat = 1, kWrapMirror = 2, kWrapClamp = 3;
// Filter word: kernel size bits, LOD bias in 1/8 (signed), minification and magnification filters
constexpr uint32_t kTfiBase = 0x1010, kTfiBiasShift = 16, kTfiMinShift = 24, kTfiMagShift = 28;
constexpr uint32_t kFilterNearest = 1, kFilterLinear = 2; // +2 nearest mip, +4 linear mip (min only)

// Combiners: out = map(in0 * in1 + in2 * in3), each input 8 bits: inverse, alpha replicate (colour), source << 2
constexpr uint32_t kCbInverse = 0x1, kCbAlpha = 0x2;
constexpr uint32_t kCbZero = 1, kCbConstant = 2, kCbPrimary = 3, kCbPrevious = 4, kCbTexture0 = 5, kCbTexture1 = 6;
constexpr uint32_t kCbMapIdentity = 0x20000000, kCbMapScale2 = 0x40000000, kCbMapScale4 = 0x60000000, kCbMapBias = 0x80000000, kCbMapBiasScale2 = 0xe0000000;

// Blend word
constexpr uint32_t kBlMaskMsb = 0x20, kBlGouraud = 0x80, kBlPerspective = 0x100, kBlSpecular = 0x1000, kBlFog = 0x10000, kBlEnable = 0x100000;
constexpr uint32_t kBlSrcShift = 24, kBlDstShift = 28;

// Control words
constexpr uint32_t kC0AlphaFuncShift = 8, kC0AlphaEnable = 0x1000, kC0OriginCorner = 0x2000, kC0ZEnable = 0x4000, kC0ZFuncShift = 16;
constexpr uint32_t kC0CullNone = 0x100000, kC0Dither = 0x400000, kC0ZWrite = 0x1000000, kC0StencilWrite = 0x2000000;
constexpr uint32_t kC0AlphaWrite = 0x4000000, kC0RedWrite = 0x8000000, kC0GreenWrite = 0x10000000, kC0BlueWrite = 0x20000000, kC0ZFixed = 0x40000000;
constexpr uint32_t kC1StencilEnable = 0x1;

// Limits
constexpr uint32_t kMaxTexLog2 = 11, kMaxLevels = 12, kTexAlign = 128, kMaxCoord = 4095;
constexpr uint32_t kPushBytes = 32u << 10, kPushSkips = 8; // put never lands on a jump target: noops after it

constexpr uint32_t kScratchBytes = 4096, kCursorBytes = 16u << 10;

} // namespace fb::riva
