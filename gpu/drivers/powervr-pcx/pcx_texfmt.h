// PowerVR PCX2 texture maps: square power of two 32 .. 256, twiddled, 555 / 4444 / 332 (+ 1555 / 444 on PCX2_003), MIP
// chains at kMapOffset with odd levels in the other bank; images of other shapes and wrap modes placed in the square map
// by replication or edge / border padding (Source/txmops.c, Source/texapi.c layouts)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "drivers/powervr-pcx/pcx_regs.h"

namespace fb::pcx {

enum TexFmt : uint8_t { kTf555, kTf4444, kTf332, kTf1555, kTf444 }; // 332 never MIP-mapped; 1555 / 444 PCX2_003 only

// Colour rewrites approximating blend functions the TSP lacks
enum TexMod : uint8_t {
    kModNone,
    kModAdd,         // (ONE, ONE): opacity max(rgb), colour rgb / max
    kModAddAlpha,    // (SRC_ALPHA, ONE): opacity a * max(rgb)
    kModModulate,    // (DST_COLOR, ZERO): black at opacity 1 - luminance
    kModModulateInv, // (ZERO, ONE_MINUS_SRC_COLOR): black at opacity luminance
    kModUnpremul,    // (ONE, ONE_MINUS_SRC_ALPHA): rgb / a
    kModAtest,       // alpha test: alpha below the reference transparent
    kModAtestOpaque, // alpha test without blending: 0 or 255
};

// How an image fills one direction of the map
enum Place : uint8_t {
    kPlaceRepeat,   // replicated (repeat, hardware mirror)
    kPlaceMirror,   // replicated with mirrored copies
    kPlaceEdge,     // padded with the edge texels (clamp)
    kPlaceBorder,   // padded with the border colour
    kPlaceEdgeHalf, // GL_CLAMP, linear: edge and border colour 50 / 50
};

struct TexPlace {
    uint32_t w, h; // image
    uint32_t n;    // map size
    uint8_t place_s, place_t;
    uint32_t border; // RGBA8 bytes r, g, b, a in memory order
};

// Chain layout in 16 bit words relative to the allocation
struct TexLayout {
    uint32_t log2 = 0;
    bool mipmap = false;
    TexFmt fmt = kTf555;
    uint32_t span = 0; // u16 words per bank
    uint32_t level_off[kMaxTexLog2 + 1]{};
    bool level_bank[kMaxTexLog2 + 1]{}; // in the other bank
};

inline constexpr uint32_t kMipAlignU16 = 170;

void tex_layout(TexLayout& l, uint32_t log2, bool mipmap, TexFmt fmt);
uint32_t tex_control(const TexLayout& l, uint32_t base_u16);
uint32_t twiddle(uint32_t x, uint32_t y);
// One map level (size n) from an RGBA8 image, twiddled in the hardware's 16 bit word order: out[a] is the texel word at
// address a (n * n words, n * n / 2 for 332)
void tex_build_level(const TexPlace& pl, const uint8_t* rgba, uint32_t stride, TexFmt fmt, TexMod mod, uint8_t ref, uint16_t* out);
// An aligned b x b block of a 16 bit format level (b a power of two): the b * b words from its twiddled address on
void tex_build_block(const uint8_t* rgba, uint32_t stride, uint32_t b, TexFmt fmt, TexMod mod, uint8_t ref, bool white, uint16_t* out);
// 16 bit words to little-endian dwords, the even address in the high half
void tex_pack_dwords(const uint16_t* words, uint32_t count, volatile uint32_t* dst);
void tex_resample(const uint8_t* src, uint32_t w, uint32_t h, uint32_t stride, uint8_t* dst, uint32_t dw, uint32_t dh);
void tex_box(const uint8_t* src, uint32_t w, uint32_t h, uint32_t stride, uint8_t* dst);

} // namespace fb::pcx
