// NVIDIA RIVA 128 / 128ZX (NV03): registers, instance memory layout, objects and methods
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::riva::nv3 {

// BAR0
constexpr uint32_t kPfbBoot0 = 0x100000, kPfbConfig0 = 0x100200;
constexpr uint32_t kFifoIntr = 0x002100, kFifoIntrEn = 0x002140, kFifoRamht = 0x002210, kFifoRamfc = 0x002214, kFifoRamro = 0x002218;
constexpr uint32_t kRunoutStatus = 0x002400, kRunoutPut = 0x002410, kRunoutGet = 0x002420, kFifoCaches = 0x002500;
constexpr uint32_t kCache0Push0 = 0x003000, kCache0Pull0 = 0x003040;
constexpr uint32_t kCache1Push0 = 0x003200, kCache1Push1 = 0x003204, kCache1Put = 0x003210, kCache1Status = 0x003214;
constexpr uint32_t kCache1DmaPush = 0x003220, kCache1Pull0 = 0x003240, kCache1Pull1 = 0x003250, kCache1Get = 0x003270;
constexpr uint32_t kCache1Ctx = 0x003280; // + 0x10 * subchannel
constexpr uint32_t kCache1Empty = 0x10;

// PGRAPH
constexpr uint32_t kGrDebug0 = 0x400080, kGrDebug1 = 0x400084, kGrDebug2 = 0x400088, kGrDebug3 = 0x40008c;
constexpr uint32_t kGrIntr = 0x400100, kGrIntr1 = 0x400104, kGrIntrEn = 0x400140, kGrIntrEn1 = 0x400144;
constexpr uint32_t kGrCtxSwitch = 0x400180, kGrCtxCtl = 0x400190, kGrCtxUser = 0x400194, kGrCtxCache = 0x4001a0;
constexpr uint32_t kGrSurfOffset = 0x400630, kGrSurfPitch = 0x400650; // + 4 * slot
constexpr uint32_t kGrFifo = 0x4006a4, kGrSurfFormat = 0x4006a8, kGrStatus = 0x4006b0;
constexpr uint32_t kGrVblank = 0x100; // PCRTC interrupt bit, in PGRAPH on NV03

// Channel 0 submission by PIO: one window of 0x2000 bytes per subchannel, the free bytes of the FIFO at +0x10
constexpr uint32_t kUser = 0x800000, kUserFree = 0x10, kSubcStride = 0x2000, kFifoBytes = 0x7c;

// Instance memory: 32 KiB seen in BAR1, kept at the end of video memory; the cursor image is in its last 2 KiB
constexpr uint32_t kPraminBar1 = 0xc00000, kPraminBytes = 0x7800;
constexpr uint32_t kRaminReserve = 64u << 10;
constexpr uint32_t kRamht = 0x0000, kRamhtWays = 2;     // 4 KiB: 256 buckets of two entries
constexpr uint32_t kRamro = 0x1000, kRamfc = 0x1200;
constexpr uint32_t kDmaVram = 0x1400;                   // page table of all video memory; objects follow it
constexpr uint32_t kDmaVramDw0 = 0x00010000;            // target 0: video memory offsets
constexpr uint32_t kDmaPciDw0 = 0x02010000;             // target 2: bus addresses
constexpr uint32_t kPtePresent = 0x3, kPteEnd = 0xffffffff;

// RAMHT context of a PGRAPH object of channel 0
constexpr uint32_t kCtxValid = 0x00800000;
constexpr uint32_t ramht_ctx(uint32_t hwclass, uint32_t unit) { return kCtxValid | hwclass << 16 | unit; }
constexpr uint32_t ramht_bucket(uint32_t handle) {
    const uint32_t h = handle ^ handle >> 8 ^ handle >> 16 ^ handle >> 24;
    return h & 0xff;
}

// Hardware classes
constexpr uint32_t kHwRop = 0x42, kHwClip = 0x45, kHwPattern = 0x46, kHwRect = 0x47, kHwGdi = 0x4c, kHwBlit = 0x50, kHwD3d = 0x57, kHwSurf = 0x5c;

// Objects: handle kHandle + index
enum Obj : uint32_t { kOSurf0, kOSurf1, kOSurf2, kOSurf3, kORop, kOPattern, kOClip, kOGdi, kOBlit, kORect, kOD3d, kObjCount };
constexpr uint32_t kHandle = 0x80000010;

// Context words (instance dword 0): operation [28:24], destination slot one-hot [23:20], source slot [17:16], zeta [12],
// colour format index [3:0]
constexpr uint32_t kCwSurf = 0x10000200, kCw2d = 0x10110200, kCwPattern = 0x10110208, kCwRectZ = 0x17400000, kCwD3d = 0x17401000;
constexpr uint32_t surf_cw(uint32_t slot) { return kCwSurf | 1u << (20 + slot) | slot << 16; }
constexpr uint32_t kFmtX1R5G5B5 = 0, kFmtX8R8G8B8 = 1, kFmtY16 = 4;
// Surface slots: 2D destination and source, 3D colour and zeta
constexpr uint32_t kSlotDst = 0, kSlotSrc = 1, kSlotColor = 2, kSlotZeta = 3;
constexpr uint32_t kSfValid = 0x4, kSf16 = 2, kSf32 = 3; // 0x4006a8 nibble of a slot
constexpr uint32_t kMaxPitch = 0x1ff0;

// Subchannels the objects are bound to
enum Subc : uint32_t { kScSurf, kScRop, kScPattern, kScClip, kScGdi, kScBlit, kScRect, kScD3d };

// Methods
constexpr uint32_t kMthdObject = 0x0000;
constexpr uint32_t kSurfFormat = 0x300, kSurfPitch = 0x308, kSurfOffset = 0x30c; // the pitch is a software method
constexpr uint32_t kSurfX1R5G5B5 = 0x01000000, kSurfY16 = 0x01010001;
constexpr uint32_t kRopRop = 0x300, kRopCopy = 0xcc;
constexpr uint32_t kPatShape = 0x308, kPatColor0 = 0x310, kPatBits0 = 0x318;
constexpr uint32_t kClipPoint = 0x300, kClipSize = 0x304;
constexpr uint32_t kGdiColor1 = 0x3fc, kGdiRect = 0x400;
constexpr uint32_t kBlitPointIn = 0x300, kBlitPointOut = 0x304, kBlitSize = 0x308;
constexpr uint32_t kRectColor = 0x304, kRectPoint = 0x400, kRectSize = 0x404;

// D3D triangle: the texture DMA (0x300) is a software method; state 0x304..0x318, vertex records of 8 words
constexpr uint32_t kD3dTexOffset = 0x304, kD3dTexFormat = 0x308, kD3dFilter = 0x30c, kD3dFogColor = 0x310, kD3dControl = 0x314, kD3dAlpha = 0x318;
constexpr uint32_t kD3dVertex = 0x1000, kD3dVertexWords = 8, kD3dSlots = 16;
constexpr uint32_t d3d_vertex(uint32_t at) { return kD3dVertex + at * 0x20; }
constexpr uint32_t kD3dFilterDefault = 0x00f40000;
// Texture format: largest and smallest level log2 [31:28] and [27:24], texel format [21:20]
constexpr uint32_t kTfA1R5G5B5 = 0, kTfX1R5G5B5 = 1, kTfA4R4G4B4 = 2, kTfR5G6B5 = 3;
constexpr uint32_t kTfFormatShift = 20, kTfMinShift = 24, kTfMaxShift = 28;
constexpr uint32_t kTexMinLog2 = 2, kTexMaxLog2 = 11, kTexAlign = 256;
// Control word: interpolator [3:0], wrap [5:4] [7:6], alpha source [11:10] and [8], culling [14:12], depth function [19:16],
// depth write [22:20] and colour write [26:24] conditions, blend [31:28]
constexpr uint32_t kCtlLinear = 0x2, kCtlWrapURepeat = 0x10, kCtlWrapUClamp = 0x30, kCtlWrapVRepeat = 0x40, kCtlWrapVClamp = 0xc0;
constexpr uint32_t kCtlBase = 0x1000, kCtlBlendOff = 0xc00, kCtlZFuncShift = 16, kCtlNoZ = 0x04081000, kCtlZ = 0x03000000;
constexpr uint32_t kCtlZWrite = 0x00300000, kCtlZWriteAlpha = 0x00200000, kCtlBlendMask = 0xf0000d00;
constexpr uint32_t kWeNever = 0, kWeAlpha = 1, kWeAlphaZ = 2, kWeZ = 3, kWeAlways = 4;
constexpr uint32_t kAlphaFuncShift = 8, kAlphaOff = 0x800;

} // namespace fb::riva::nv3
