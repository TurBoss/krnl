// SiS 315 family: queue, packet and 3D register definitions with their field encoders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// From mesa-remeber docs/sis315 (QUEUE-NOTES, 3D-NOTES, TRACE-NOTES, DRIVER-NOTES); marks there say what was
// verified on a 315PRO. Family 0x400 (315PRO) values only: the 310 and 315 have no render path in the vendor ICD.

#pragma once

#include "drivers/sis-common/sis.h"
#include <stdint.h>

namespace fb::sis315 {

// --- MMIO (BAR1) ---
constexpr uint32_t kQBase = 0x85c0, kQWritePtr = 0x85c4, kQReadPtr = 0x85c8, kQStatus = 0x85cc;
constexpr uint32_t kQsIdle = 1u << 31, kQs2dIdle = 1u << 29, kQs2dEmpty = 1u << 26;
constexpr uint32_t kFence = 0x8b70; // written through the queue, read over MMIO

// --- Queue setup (SR / CR behind the relocated I/O ports) ---
constexpr uint8_t kSr06Extended = 0x02; // BAR0 is linear only in an extended mode
constexpr uint8_t kSr20Enable = 0xa1;   // linear, relocated I/O, MMIO
constexpr uint8_t kSr1eEnable = 0xda;   // T&L, 2D, vertex fetch, parser, 3D
constexpr uint8_t kSr27Threshold = 0x1f;
constexpr uint8_t kSr26Reset = 0x01, kSr26Vram = 0x40;
constexpr uint8_t kCr55Keep = 0x33;
constexpr uint32_t kQueueGap = 0x200; // bytes kept free before the read pointer
constexpr uint32_t kQueueMin = 512u << 10, kQueueMax = 4u << 20;
inline uint8_t sr26_size(uint32_t qsize) { // 512 KiB 0, 1 MiB 1, 2 MiB 2, 4 MiB 3 in bits 3:2
    uint32_t n = 0;
    while ((kQueueMin << n) < qsize) ++n;
    return static_cast<uint8_t>(n << 2);
}

// --- Packets: every header on an even dword, published in 16 byte units ---
constexpr uint32_t kHdrMask = 0x1ff00000, kHdrValid = 0x16800000;
constexpr uint32_t kReg2d = 0x16800000, kReg3d = 0x36800000;
constexpr uint32_t kNil2d = 0x168f0000, kNil3d = 0x368f0000;
constexpr uint32_t kVertexData = 0xb68a0000;
constexpr uint32_t pkt_len(uint32_t n) { return 0x62100000u | n; }
constexpr uint32_t kPktLenMax = 0xfffff;

// --- 3D registers ---
constexpr uint32_t k8a84 = 0x8a84, k8a88 = 0x8a88, kVtxMask = 0x8aac, kVtxSlot0 = 0x8ab0, kVtxSlot1 = 0x8ab4;
constexpr uint32_t kVtx8adc = 0x8adc, kVtxStride = 0x8ae0, k8ae4 = 0x8ae4, kPrim = 0x8ae8;
constexpr uint32_t kEnable0 = 0x8b00, kEnable1 = 0x8b04, kZSet = 0x8b08, kZMask = 0x8b0c, kZAddr = 0x8b14;
constexpr uint32_t kAlpha = 0x8b18, kDstSet = 0x8b20, kDstMask = 0x8b24, kDstAddr = 0x8b28, k8b38 = 0x8b38;
constexpr uint32_t kFog = 0x8b3c, kFogP0 = 0x8b40, kFogP1 = 0x8b44, kFogDensity = 0x8b48;
constexpr uint32_t kStencil = 0x8b50, kStencilOp = 0x8b54, kBlend = 0x8b5c, kBlendColor = 0x8b60;
constexpr uint32_t kClipY = 0x8b64, kClipX = 0x8b68, k8b90 = 0x8b90, k8b94 = 0x8b94, k8b98 = 0x8b98;
constexpr uint32_t kTexEnvColor = 0x8d30, kEndList = 0x8d60;
constexpr uint32_t tex_stage(uint32_t s) { return 0x8ba0 + 0x60 * s; }
constexpr uint32_t comb_color(uint32_t s) { return 0x8d34 + 4 * s; }
constexpr uint32_t comb_alpha(uint32_t s) { return 0x8d44 + 4 * s; }

// Texture stage block offsets: 12 level addresses, two 16 bit pitch codes per word (even level high)
constexpr uint32_t kTexCtl = 0x00, kTexFilter = 0x04, kTexSize = 0x08, kTex0c = 0x0c, kTex10 = 0x10, kTexBorder = 0x14;
constexpr uint32_t tex_level(uint32_t l) { return 0x18 + 4 * l; }
constexpr uint32_t tex_pitch(uint32_t l) { return 0x48 + 4 * (l / 2); }
constexpr uint32_t kTexLevels = 12, kTexStages = 2, kMaxTex = 2048;

// 0x8b00
constexpr uint32_t kEn0Base = 0xa0; // bits 5 and 7, always set by the ICD
constexpr uint32_t kEn0Blend = 1u << 1, kEn0Fog = 1u << 3, kEn0TexA = 1u << 9, kEn0TexB = 1u << 10;
constexpr uint32_t kEn0AlphaTest = 1u << 17, kEn0ZTest = 1u << 19, kEn0ZWrite = 1u << 20, kEn0Stencil = 1u << 22;
constexpr uint32_t en0_stages(uint32_t n) { return n << 12; }
// 0x8b04
constexpr uint32_t kEn1Base = 0x02592140; // bit 25: fog factor per vertex
constexpr uint32_t kEn1Clear = 0x00596140;
constexpr uint32_t kEn1ZMask = 1u << 11, kEn1CMask = 1u << 14, kEn1Texture = 1u << 17, kEn1Specular = 1u << 18;
constexpr uint32_t en1_mask_stage(uint32_t s) { return 1u << (28 + s); } // texel alpha 0 removes the fragment
// Cache clear pulses of family 0x400 after each list
constexpr uint32_t kCc8b04 = 0x00208000, kCc8b00 = 0x40200040, kCc8b00Count = 8, kEndListCount = 4;

// 0x8b20 / 0x8b08
using sis::kDstArgb8888;
using sis::kDstRgb565;
using sis::kRopCopy;
constexpr uint32_t kZSetBase = 0xf0000000, kZFmtZ16 = 0x00, kZFmtZ24S8 = 0x0b; // Z24 as unsigned float E7M17 in [23:0]
constexpr uint32_t kZFuncTestOff = 3;
constexpr uint32_t kFogVertex = 0x04u << 24;
constexpr uint32_t kBlendOn = 1u << 20, kBlendOff = 0x00100000;
constexpr uint32_t k8a84Base = 0x04000000;

// Vertex component ids of 0x8ab0 / 0x8ab4
enum : uint32_t { kVcX = 0, kVcY = 1, kVcZ = 2, kVcRhw = 3, kVcDiffuse = 6, kVcSpecular = 7, kVcS0 = 8, kVcT0 = 9 };
// 0x8ae8: Gouraud triangle list, packet mode, the clear's flat list
constexpr uint32_t kPrimTriangles = 0x41b04088, kPrimClear = 0x300000a8;

// Texture formats, stage +0x00 [31:24], as the ICD uses them; no R5G6B5 is traced (0x60 is X1R5G5B5, 0x74 X8R8G8B8)
constexpr uint32_t kTexA1R5G5B5 = 0x62, kTexA4R4G4B4 = 0x63, kTexA8R8G8B8 = 0x73;
constexpr uint32_t kTexDxt1 = 0x19, kTexDxt3 = 0x1a, kTexDxt5 = 0x1b;
// Wrap bits, stage +0x00 [23:16], s in the even bits
constexpr uint32_t kWrapRepeat = 0x01, kWrapMirror = 0x04, kWrapClamp = 0x10, kWrapBorder = 0x44;
// Filters, stage +0x04; LOD bias s4.5 in [14:5]
constexpr uint32_t kFiltMinLinear = 1u << 15, kFiltMipNearest = 1u << 16, kFiltMipLinear = 1u << 17, kFiltMagLinear = 1u << 18;

// Combiner: (A + B) * C + D, or (A - B) * C + D with bit 0; scale in [4:3]; colour [1:0] = 3 dot product
enum : uint32_t { kCsHalf = 0, kCsOne = 1, kCsConst = 2, kCsPrimary = 3, kCsSpecular = 4, kCsPrevious = 5, kCsTexture0 = 6 };
constexpr uint32_t carg(uint32_t src, uint32_t op) { return src << 2 | op; } // op: colour, 1 - colour, alpha, 1 - alpha
constexpr uint32_t aarg(uint32_t src, bool inv) { return src << 1 | (inv ? 1u : 0u); }
constexpr uint32_t kCZero = carg(kCsOne, 1), kCOne = carg(kCsOne, 0), kAZero = aarg(kCsOne, true), kAOne = aarg(kCsOne, false);
constexpr uint32_t comb_cword(uint32_t a, uint32_t b, uint32_t c, uint32_t d, bool sub, uint32_t scale, bool dot3) {
    return a << 26 | b << 20 | c << 14 | d << 8 | scale << 3 | (dot3 ? 3u : sub ? 1u : 0u);
}
constexpr uint32_t comb_aword(uint32_t a, uint32_t b, uint32_t c, uint32_t d, bool sub, uint32_t scale) {
    return a << 27 | b << 22 | c << 17 | d << 12 | scale << 3 | (sub ? 1u : 0u);
}
constexpr uint32_t kDot3RgbaAlpha = 0x1002d1c0; // the ICD's alpha word with DOT3_RGBA (TRACED, fields open)

// Pitch code of a texture level: e = lowest set bit, 9 bit mantissa
inline uint32_t tex_pitch_code(uint32_t pitch) {
    uint32_t e = pitch ? static_cast<uint32_t>(__builtin_ctz(pitch)) : 0;
    if (e > 15) e = 15;
    return e << 9 | ((pitch >> e) & 0x1ff);
}

constexpr uint32_t clip_range(uint32_t lo, uint32_t hi) { return lo << 13 | hi; } // inclusive

// Unsigned float E7M17 of a depth in [0, 1]: what Z24S8 buffers hold in bits 23:0, stencil 31:24 (mesa-remeber
// docs/sis315/3D-NOTES.md:323)
inline uint32_t z_e7m17(float z) {
    if (!(z > 0.0f)) return 0;
    if (z >= 1.0f) return 64u << 17;
    uint32_t b;
    __builtin_memcpy(&b, &z, 4);
    const int32_t e = static_cast<int32_t>(b >> 23 & 0xff) - 127 + 64;
    return e <= 0 ? 0 : static_cast<uint32_t>(e) << 17 | (b & 0x7fffff) >> 6;
}
inline float e7m17_z(uint32_t w) {
    w &= 0xffffff;
    const uint32_t e = w >> 17;
    if (!e) return 0.0f;
    const uint32_t b = (e - 64 + 127) << 23 | (w & 0x1ffff) << 6;
    float z;
    __builtin_memcpy(&z, &b, 4);
    return z;
}

} // namespace fb::sis315
