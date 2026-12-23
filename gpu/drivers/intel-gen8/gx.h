// Intel Gen8 to Gen11 command and state packers: field helpers and the commands all three share
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Written from the PRMs: BDW vol 2b/2d, SKL vol 2a/2d, ICL vol 2a/2d. A packer is a template on the generation
// (80, 90, 110) with the field names the shared intel-common templates use, kLength, kBias and pack().

#pragma once

#include <stdint.h>

namespace fb::gen8::gx {

namespace pk {

constexpr uint64_t mask(uint32_t lo, uint32_t hi) { return (hi - lo >= 63 ? ~uint64_t{0} : (uint64_t{1} << (hi - lo + 1)) - 1) << lo; }
// Integers shift into their field; addresses and offsets keep their position, the field keeps its bits.
constexpr uint64_t u(uint64_t v, uint32_t lo, uint32_t hi) { return (v << lo) & mask(lo, hi); }
constexpr uint64_t s(int64_t v, uint32_t lo, uint32_t hi) { return u(static_cast<uint64_t>(v), lo, hi); }
constexpr uint64_t a(uint64_t v, uint32_t lo, uint32_t hi) { return v & mask(lo, hi); }
inline uint64_t f(float v, uint32_t lo) {
    uint32_t b;
    __builtin_memcpy(&b, &v, sizeof b);
    return uint64_t{b} << lo;
}
// Fixed point with frac fraction bits, rounded to nearest; unsigned fields clamp at 0 and their top
inline uint64_t uf(float v, uint32_t lo, uint32_t hi, uint32_t frac) {
    const float x = v * static_cast<float>(1u << frac), top = static_cast<float>(mask(0, hi - lo));
    if (!(x > 0.0f)) return 0;
    return u(x >= top ? mask(0, hi - lo) : static_cast<uint64_t>(x + 0.5f), lo, hi);
}
inline uint64_t sf(float v, uint32_t lo, uint32_t hi, uint32_t frac) {
    const float x = v * static_cast<float>(1u << frac);
    return s(static_cast<int64_t>(x < 0.0f ? x - 0.5f : x + 0.5f), lo, hi);
}
inline void put64(uint32_t* dw, uint64_t v) { dw[0] = static_cast<uint32_t>(v), dw[1] = static_cast<uint32_t>(v >> 32); }

// vol 2a/2b command header: type 3 (GFXPIPE), subtype, opcode, sub-opcode and the length less the bias
constexpr uint32_t gfxpipe(uint32_t sub, uint32_t op, uint32_t subop, uint32_t len) {
    return 3u << 29 | sub << 27 | op << 24 | subop << 16 | len;
}
constexpr uint32_t mi(uint32_t op, uint32_t len) { return op << 23 | len; }

} // namespace pk

template <uint32_t G> constexpr bool kGen = G == 80 || G == 90 || G == 110;

// SKL vol 2a, BDW vol 2b 3DSTATE_CLIP; ICL keeps the layout in 3DSTATE_CLIP_BODY (vol 2d)
template <uint32_t G> struct T3DSTATE_CLIP {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4, kBias = 2;
    static constexpr uint32_t APIMODE_OGL = 0, APIMODE_D3D = 1;
    static constexpr uint32_t CLIPMODE_NORMAL = 0, CLIPMODE_REJECT_ALL = 3, CLIPMODE_ACCEPT_ALL = 4;
    static constexpr uint32_t Vertex_8Bit = 0, Vertex_4Bit = 1;
    uint32_t DWordLength = kLength - kBias;
    bool ForceUserClipDistanceCullTestEnableBitmask = false;
    uint32_t VertexSubPixelPrecisionSelect = 0;
    bool EarlyCullEnable = false;
    bool ForceUserClipDistanceClipTestEnableBitmask = false;
    bool ForceClipMode = false;
    bool StatisticsEnable = false;
    uint32_t UserClipDistanceCullTestEnableBitmask = 0;
    bool ClipEnable = false;
    uint32_t APIMode = APIMODE_OGL;
    bool ViewportXYClipTestEnable = false;
    bool ViewportZClipTestEnable = false; // has no bit before Gen12: SF/RASTER hold Z clipping
    bool GuardbandClipTestEnable = false;
    uint32_t UserClipDistanceClipTestEnableBitmask = 0;
    uint32_t ClipMode = CLIPMODE_NORMAL;
    bool PerspectiveDivideDisable = false;
    bool NonPerspectiveBarycentricEnable = false;
    uint32_t TriangleStripListProvokingVertexSelect = 0;
    uint32_t LineStripListProvokingVertexSelect = 0;
    uint32_t TriangleFanProvokingVertexSelect = 0;
    float MinimumPointWidth = 0.0f, MaximumPointWidth = 0.0f; // U8.3
    bool ForceZeroRTAIndexEnable = false;
    uint32_t MaximumVPIndex = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x12, DWordLength);
        dw[1] = static_cast<uint32_t>(u(ForceUserClipDistanceCullTestEnableBitmask, 20, 20) | u(VertexSubPixelPrecisionSelect, 19, 19) |
                                      u(EarlyCullEnable, 18, 18) | u(ForceUserClipDistanceClipTestEnableBitmask, 17, 17) |
                                      u(ForceClipMode, 16, 16) | u(StatisticsEnable, 10, 10) |
                                      u(UserClipDistanceCullTestEnableBitmask, 0, 7));
        dw[2] = static_cast<uint32_t>(u(ClipEnable, 31, 31) | u(APIMode, 30, 30) | u(ViewportXYClipTestEnable, 28, 28) |
                                      u(GuardbandClipTestEnable, 26, 26) | u(UserClipDistanceClipTestEnableBitmask, 16, 23) |
                                      u(ClipMode, 13, 15) | u(PerspectiveDivideDisable, 9, 9) | u(NonPerspectiveBarycentricEnable, 8, 8) |
                                      u(TriangleStripListProvokingVertexSelect, 4, 5) | u(LineStripListProvokingVertexSelect, 2, 3) |
                                      u(TriangleFanProvokingVertexSelect, 0, 1));
        dw[3] = static_cast<uint32_t>(uf(MinimumPointWidth, 17, 27, 3) | uf(MaximumPointWidth, 6, 16, 3) |
                                      u(ForceZeroRTAIndexEnable, 5, 5) | u(MaximumVPIndex, 0, 3));
    }
};

} // namespace fb::gen8::gx
