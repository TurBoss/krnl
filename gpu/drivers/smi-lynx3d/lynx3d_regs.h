// Silicon Motion Lynx3D (SM820) and Lynx3DM / Lynx3DM+ (SM720) registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Names and fields as docs/lynx3d of mesa-remeber collected them from the SM722 databook, the vendor's D3D HAL and
// xf86-video-siliconmotion. Offsets are from the drawing engine registers (DPR); the 3D registers live there, too.

#pragma once

#include <stdint.h>

namespace fb::lynx3d {

constexpr uint16_t kVendorSmi = 0x126f, kDev3dm = 0x0720, kDev3d = 0x0820;

// --- drawing engine (2D), DPR ---
constexpr uintptr_t kDprSrc = 0x00, kDprDst = 0x04, kDprDim = 0x08, kDprCmd = 0x0c, kDpr0e = 0x0e, kDprPitch = 0x10;
constexpr uintptr_t kDprFg = 0x14, kDprBg = 0x18, kDprFmt = 0x1c, kDprCmpMask = 0x24, kDprPlane = 0x28;
constexpr uintptr_t kDprClipTl = 0x2c, kDprClipBr = 0x30, kDprPatLo = 0x34, kDprPatHi = 0x38, kDprWidth = 0x3c;
constexpr uintptr_t kDprSrcBase = 0x40, kDprDstBase = 0x44;
constexpr uint32_t kCmdQuick = 0x10000000u, kCmdRtl = 0x08000000u, kRopCopy = 0xcc, kRopPat = 0xf0;
constexpr uint32_t kFmt8 = 0, kFmt16 = 0x100000u, kFmt32 = 0x200000u, kFmt24 = 0x300000u, kFmtPatOrigin = 0x40000000u;
constexpr uint32_t kMax2d = 0xffff; // coordinates, sizes and pitches

// --- 3D engine ---
constexpr uintptr_t kZInit = 0x94, kAlphaRef = 0x9c, kKeyMask = 0xa8, kClipTl = 0xac, kClipBr = 0xb0, kTexBlend = 0xc8;
constexpr uintptr_t kTexBase = 0xcc, kZBase = 0xd0, kFbBase = 0xd4, kStrides = 0xd8, kCmd0 = 0xdc, kCmd1 = 0xe0, kCmd2 = 0xe4;
constexpr uintptr_t kKey = 0xe8, kFogColor = 0xec;
constexpr uint32_t kMaxStride = 0xfff; // DPRD8 fields

// CMD0 (DPRDC)
constexpr uint32_t kC0ZUpdate = 1u << 27, kC0ZEnable = 1u << 26, kC0Mipmap = 1u << 25, kC0Texture = 1u << 24;
inline constexpr uint32_t c0_zfunc(uint32_t f) { return f << 28; }
inline constexpr uint32_t c0_wrap(uint32_t w) { return w << 14; }
inline constexpr uint32_t c0_filter(uint32_t f) { return f << 11; }
inline constexpr uint32_t c0_texfmt(uint32_t f) { return f << 8; }
inline constexpr uint32_t c0_log2(uint32_t w, uint32_t h) { return w << 4 | h; }
enum : uint32_t { kWrapBorder, kWrapRepeat, kWrapClamp, kWrapMirror };
enum : uint32_t { kFiltNearest, kFiltLinear, kFiltMipNearest, kFiltLinearMipNearest, kFiltMipLinear, kFiltTrilinear };
enum : uint32_t { kTex8888, kTex4444, kTex1555, kTex565 };
// 0820 texture combine, CMD0 bits 21:17
constexpr uint32_t kC0820Decal = 0x000000u, kC0820Modulate = 0x020000u, kC0820DecalAlpha = 0x140000u;
constexpr uint32_t kC0820ModulateAlpha = 0x260000u, kC0820Untextured = 0x100000u, kC0820Mask = 0x3e0000u;
constexpr uint32_t kMinTexLog2 = 3, kMaxTexLog2 = 8;

// CMD1 (DPRE0)
constexpr uint32_t kC1Specular = 1u << 26, kC1Dither = 1u << 25, kC1FogVertex = 2u << 15, kC1Blend = 1u << 4;
inline constexpr uint32_t c1_fbfmt(uint32_t f) { return f << 21; }
inline constexpr uint32_t c1_blend(uint32_t src, uint32_t dst) { return dst << 9 | src << 5; }
enum : uint32_t { kFb565, kFb1555, kFb8888 };
// blend factor codes, of the source and of the destination
enum : uint32_t { kSrcZero, kSrcOne, kSrcDstColor, kSrcInvDstColor, kSrcSrcAlpha, kSrcInvSrcAlpha, kSrcDstAlpha, kSrcInvDstAlpha,
                  kSrcAlphaSat, kSrcSrcColor, kSrcInvSrcColor };
enum : uint32_t { kDstZero, kDstOne, kDstSrcColor, kDstInvSrcColor, kDstSrcAlpha, kDstInvSrcAlpha, kDstDstAlpha, kDstInvDstAlpha,
                  kDstDstColor, kDstInvDstColor };

// CMD2 (DPRE4, 0720)
constexpr uint32_t kC2ZInit = 1u << 29, kC2LodClamp = 1u << 4;
inline constexpr uint32_t c2_alpha(uint32_t f) { return f << 16; }

// DPRC8 texture blend (0720): ops and arguments of colour and alpha
enum : uint32_t { kTopSelect1, kTopSelect2, kTopModulate, kTopModulate2x, kTopModulate4x, kTopAdd, kTopAddSigned,
                  kTopBlendDiffuse, kTopBlendTexture, kTopBlendFactor };
enum : uint32_t { kArgDiffuse = 0, kArgSpecular = 4, kArgTexture = 8, kArgFactor = 12, kArgComplement = 2, kArgReplicate = 1 };
inline constexpr uint32_t tex_blend(uint32_t cop, uint32_t c1, uint32_t c2, uint32_t aop, uint32_t a1, uint32_t a2) {
    return aop << 26 | a1 << 21 | a2 << 16 | cop << 10 | c1 << 5 | c2;
}

// Vertex sets: three of them, the Go register of the last one written draws
constexpr uintptr_t kVtx = 0x100, kVtxStride = 0x24;
enum : uintptr_t { kVx = 0x00, kVy = 0x04, kVz = 0x08, kVrhw = 0x0c, kVdiffuse = 0x10, kVspecular = 0x14, kVs = 0x18, kVt = 0x1c, kVgo = 0x20 };
inline constexpr uintptr_t vtx(uint32_t set, uintptr_t reg) { return kVtx + kVtxStride * set + reg; }
constexpr uint32_t kGoAll = 1u << 1, kGoFlat = 1u << 4, kGoPerspOff = 1u << 7;
constexpr float kAffineW = 16.0f; // 1/W of triangles without perspective

// --- video processor, VPR ---
constexpr uintptr_t kVpr = 0x800, kVprFmt = kVpr + 0x00, kVprBase = kVpr + 0x0c, kVprPitch = kVpr + 0x10;
constexpr uint32_t kVpr8 = 0, kVpr16 = 0x20000u, kVpr32 = 0x30000u, kVpr24 = 0x40000u;

// --- sequencer extensions ---
constexpr uint8_t kSrReset = 0x15, kSrStatus = 0x16, kSrBurst = 0x17, kSrLinear = 0x18, kSrPower = 0x20, kSrDisable = 0x21;
constexpr uint8_t kSrDpms = 0x22, kSrDisplay = 0x31, kSrExpand = 0x32, kSrPanel = 0x34, kSr3d = 0x66, kSrClkSel = 0x68;
constexpr uint8_t kSrMclkNum = 0x6a, kSrMclkDen = 0x6b, kSrVclkNum = 0x6c, kSrVclkDen = 0x6d, kSrMemSize = 0x71, kSrDdc = 0x72;
constexpr uint8_t kSrMclkSel = 0x83, kSrPanelVideo = 0xa0;
constexpr uint8_t kSr16FifoEmpty = 0x10, kSr16Busy2d = 0x08, kSr16Busy3d = 0x04, kSr15Abort = 0x40, kSr15Reset2d = 0x30;
constexpr uint8_t kSr17Burst = 0x20, kSr18Linear = 0x01, kSr21Regs = 0x03, kSr21Dac = 0x88, kSr663dOff = 0x01;
// SR72: outputs SCL bit 0 and SDA bit 1 (with their enables 5:4), inputs SCL bit 2 and SDA bit 3
constexpr uint8_t kDdcOut = 0x30, kDdcSclOut = 0x01, kDdcSdaOut = 0x02, kDdcSclIn = 0x04, kDdcSdaIn = 0x08;

} // namespace fb::lynx3d
