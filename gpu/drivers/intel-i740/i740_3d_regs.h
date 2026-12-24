// Intel i740 3D instructions, fences and texture tiling
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// No Intel document gives the 3D instruction set. These are facts recorded from Intel's Direct3D HAL of the Win9x driver
// (gfxdd32.dll, PV 3.2, December 1998) run in an emulator: it was driven with chosen render states, textures and vertices,
// and the dwords it sent to the FIFO and into its batch buffers were recorded and compared (docs/I740.md, "3D from the
// Win9x HAL"). TRACED: a sweep changed the field as named. CODE: read in the HAL's disassembly, not exercised. UNVERIFIED:
// inferred, a hardware run decides. No code of the HAL is used.

#pragma once

#include <stdint.h>

namespace fb::i740 {

// --- Instruction clients, bits 31:29 (TRACED) ---
constexpr uint32_t kClientShift = 29;
constexpr uint32_t kCmdPrim = 0u << kClientShift, kCmdState = 1u << kClientShift, kCmdStipple = 2u << kClientShift;
constexpr uint32_t kCmdControl = 4u << kClientShift, kCmdNoop = 5u << kClientShift;

// Primitive: type << 16 | vertex dwords, then primitives - 1, then the vertices (TRACED)
constexpr uint32_t kPrimTriList = 0u << 16, kPrimLineList = 1u << 16;
constexpr uint32_t kVertexDwords = 8; // x, y, z, 1/w float; diffuse, specular A8R8G8B8 (fog in the specular alpha); u, v float
constexpr uint32_t kPrimMaxDwords = 0xffff;

// Control (TRACED): store a dword to an address, start a batch of (qwords - 1) at an address
constexpr uint32_t kCtlStore = kCmdControl | 0x00000001u, kCtlBatch = kCmdControl | 0x00020000u;
constexpr uint32_t kCtlFlush = kCmdControl | 0x00080000u; // before texture, target and flip changes; a flush: UNVERIFIED

// Stipple row and palette (TRACED): 0x40000000 | op << 16 | n, then n + 1 dwords
constexpr uint32_t kOpStippleRow = kCmdStipple | 0u << 16 | 1u;   // row 0..31, pattern (bit 31 the left pixel: UNVERIFIED)
constexpr uint32_t kOpPalette = kCmdStipple | 1u << 16 | 0x100u;  // first entry 0, 256 R5G6B5 entries
constexpr uint32_t kPaletteEntries = 256;

// --- State words: 0x20000000 | op << 16 | value; op bit 7: value is the count of dwords after the first - 1 (TRACED) ---
constexpr uint32_t state(uint32_t op, uint32_t v) { return kCmdState | op << 16 | (v & 0xffffu); }
enum StateOp : uint32_t {
    kSDither = 0x00,      // 0xf on, 4 off
    kSEdgeAa = 0x01,      // edge antialiasing pass
    kSMono = 0x02,        // D3D MONOENABLE: 3 on
    kSZEnable = 0x03,     // 0 off, 1 Z, 2 W
    kSZWrite = 0x04,      // bit 0 depth write; bit 1 always set (meaning UNVERIFIED)
    kSAlphaTest = 0x05,
    kSBlend = 0x06,
    kSFog = 0x07,
    kSSpecular = 0x08,
    kSStipple = 0x09,
    kSLodDither = 0x0a,   // 4; 0 when the HAL turns D3D LINEARMIP* into ops 10 = 3/4 (SDM state 101h "LOD dither weight")
    kSTexture = 0x0d,     // texture enable
    kSWrapU = 0x0e,       // kWrap*
    kSWrapV = 0x0f,
    kSMinFilter = 0x10,   // kMin*
    kSMagFilter = 0x11,   // kMag*
    kSTexBlend = 0x12,    // kTexBlend*
    kSLodBias = 0x13,     // bias * 16 - 16, 16-bit two's complement
    kSSrcBlend = 0x15,    // kBlend*
    kSDstBlend = 0x16,
    kSCull = 0x17,        // kCull*
    kSZFunc = 0x18,       // kCmp*
    kSAlphaRef = 0x19,    // 8 bits, low 3 cleared
    kSAlphaFunc = 0x1a,   // kCmp*
    kSFill = 0x1b,        // 3 solid (2 with edge antialiasing)
    kSShade = 0x1c,       // 0 Gouraud, 0xf flat
    kSZBias = 0x1d,
    kSAaMode = 0x1e,      // 2; 4 with edge antialiasing
    kSColorKey = 0x22,    // kKey*
    kSKeyHigh = 0x23,     // R5G6B5
    kSKeyLow = 0x24,
    kSKeyIndex = 0x26,
    // Sent as these values in the context, no sweep changed them (meaning UNVERIFIED)
    kSUnk0b = 0x0b, kSUnk0c = 0x0c, kSUnk14 = 0x14, kSUnk1f = 0x1f, kSUnk20 = 0x20, kSUnk21 = 0x21, kSUnk25 = 0x25,
};
constexpr uint32_t kDitherOn = 0xf, kDitherOff = 4, kLodDitherDefault = 4, kZWriteOn = 1, kZWriteKeep = 2;
constexpr uint32_t kZOff = 0, kZOn = 1;
constexpr uint32_t kFillSolid = 3, kShadeGouraud = 0, kShadeFlat = 0xf, kAaModeDefault = 2, kUnk20Default = 2;
constexpr uint32_t kLodBiasOne = 16, kLodBiasOffset = 16; // value = bias * 16 - 16
constexpr uint32_t kAlphaRefMask = 0xf8;
enum : uint32_t { kWrapRepeat = 1, kWrapMirror = 2, kWrapClamp = 3, kWrapCylinder = 5 }; // no border mode
enum : uint32_t { kMinNearest = 1, kMinLinear = 2, kMinMipNearest = 3, kMinMipLinear = 4 };
enum : uint32_t { kMagNearest = 1, kMagLinear = 2 };
enum : uint32_t { kTexBlendDecal = 0, kTexBlendModulate = 1, kTexBlendDecalAlpha = 2, kTexBlendModulateAlpha = 3 };
// D3DBLEND numbers
enum : uint32_t {
    kBlendZero = 1, kBlendOne, kBlendSrcColor, kBlendInvSrcColor, kBlendSrcAlpha, kBlendInvSrcAlpha, kBlendDstAlpha,
    kBlendInvDstAlpha, kBlendDstColor, kBlendInvDstColor, kBlendSrcAlphaSat, kBlendBothSrcAlpha, kBlendBothInvSrcAlpha,
};
enum : uint32_t { kCullNone = 1, kCullCw = 2, kCullCcw = 3 }; // clockwise in window coordinates, y down
// D3DCMP numbers
enum : uint32_t { kCmpNever = 1, kCmpLess, kCmpEqual, kCmpLessEqual, kCmpGreater, kCmpNotEqual, kCmpGreaterEqual, kCmpAlways };
enum : uint32_t { kKeyOff = 0, kKeyRange = 1, kKeyIndex = 2 };

// Multi-dword states (TRACED)
constexpr uint32_t kOpMap = 0x80;   // n + 2: n, format, log2 h << 16 | log2 w, n level addresses
constexpr uint32_t kOpColor = 0x81; // 1: address, kColorInfo
constexpr uint32_t kOpFlip = 0x82;  // 0: display base (the HAL's Flip)
constexpr uint32_t kOpDepth = 0x83; // 1: address, pitch / 8
constexpr uint32_t kOpFog = 0x84;   // 0: R8G8B8
constexpr uint32_t kMapMaxLevels = 11, kMapMaxLog2 = 10;
// 1 << 26 (meaning UNVERIFIED, also for a 555 target) | pitch / 8 << 17 | (h + 3) / 4 - 1 << 9 | (w + 3) / 4 - 1
constexpr uint32_t color_info(uint32_t pitch, uint32_t w, uint32_t h) {
    return 1u << 26 | (pitch + 7u) / 8u << 17 | ((h + 3u) / 4u - 1u) << 9 | ((w + 3u) / 4u - 1u);
}
constexpr uint32_t kColorMaxPitch = 511u * 8u, kTargetMax = 2048u;

// Map format word: log2 of the tile height in 25:23 (0 linear), bit 8 always set, texel format in 21:16
constexpr uint32_t kMapTileShift = 23, kMapBase = 0x100;
constexpr uint32_t kMapArgb1555 = 0x04u << 16, kMapRgb565 = 0x0cu << 16, kMapArgb4444 = 0x14u << 16; // TRACED
constexpr uint32_t kMapPal8 = 0x0bu << 16;                                                            // TRACED
constexpr uint32_t kMapPal4 = 0x0au << 16, kMapUyvy = 0x1cu << 16;                                    // CODE

// --- Fences: tiled local memory (TRACED) ---
// Seven registers; pitch / 128 in 28:24 (0: free), end / 2 KiB (exclusive) in 23:12, start / 2 KiB in 11:0
constexpr uint32_t kRegFence = 0x3000, kFences = 7, kFenceGrain = 2048, kFencePitchGrain = 128;
constexpr uint32_t kFencePitchMax = 31u * kFencePitchGrain;
constexpr uint32_t fence_word(uint32_t start, uint32_t end, uint32_t pitch) {
    return pitch / kFencePitchGrain << 24 | end / kFenceGrain << 12 | start / kFenceGrain;
}

// --- Textures: tiles of the HAL's CPU writes (TRACED) ---
// Texel (x, y) at y / th * th * row + x * bpp / 64 * th * 8 + y % th * 8 + x * bpp / 8 % 8: qword columns th rows high side
// by side over the row (at least one qword), th = min(max(h, 2), 32 at 16 bits or 64 at 8 bits)
constexpr uint32_t tile_rows(uint32_t h, uint32_t bpp) {
    const uint32_t max = bpp == 8u ? 64u : 32u;
    return h < 2u ? 2u : h > max ? max : h;
}
constexpr uint64_t tile_row_bytes(uint32_t w, uint32_t bpp) { return (uint64_t{w} * bpp / 8u + 7u) & ~uint64_t{7}; }
constexpr uint64_t tiled_offset(uint32_t x, uint32_t y, uint32_t w, uint32_t th, uint32_t bpp) {
    const uint64_t row = tile_row_bytes(w, bpp), bx = uint64_t{x} * bpp / 8u;
    return uint64_t{y / th} * th * row + bx / 8u * th * 8u + uint64_t{y % th} * 8u + bx % 8u;
}
// Bytes of a level: whole tile rows (the HAL's blocks of the 64x64 RGB565 chain: 0x2000, 0x800, 0x200, 0x80, 0x20, 0x10, 0x10)
constexpr uint64_t tiled_bytes(uint32_t w, uint32_t h, uint32_t bpp) {
    const uint32_t th = tile_rows(h, bpp);
    return uint64_t{(h + th - 1u) / th} * th * tile_row_bytes(w, bpp);
}

} // namespace fb::i740
