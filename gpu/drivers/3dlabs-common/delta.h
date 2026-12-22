// 3Dlabs GLINT Delta setup unit of the Permedia 2 / 3 and the Gamma: vertex stores, DeltaMode, triangle emission
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/3dlabs-common/glint.h"

namespace fb::glint {

// Tags of the Delta unit (Permedia 2 PRM appendix A, Gamma register database)
enum DeltaTag : uint32_t {
    kV0Float = 0x230, kV1Float = 0x240, kV2Float = 0x250, kDeltaMode = 0x260, kDrawTriangle = 0x261, kDrawLine01 = 0x263,
};

// Vertex stores: S, T, Q at 0..2, R, G, B, A, F, X, Y, Z from 5
constexpr uint32_t kVsS = 0, kVsR = 5;

// DeltaMode (Permedia 2 PRM p.200, the same bits in the Gamma's DeltaMode)
constexpr uint32_t kDeltaDepth15 = 0u << 2, kDeltaDepth16 = 1u << 2, kDeltaDepth24 = 2u << 2, kDeltaFog = 1u << 4,
                   kDeltaTexture = 1u << 5, kDeltaSmooth = 1u << 6, kDeltaDepth = 1u << 7, kDeltaSubPixel = 1u << 10,
                   kDeltaDiamondExit = 1u << 11, kDeltaClamp = 1u << 13, kDeltaTexNormalize = 2u << 14;

// Payload of a vertex: R, G, B, A, F, X, Y, Z, then S, T, Q per texture unit (at most two)
constexpr uint32_t kDeltaMaxWords = 8 + 2 * 3;

// What the three vertex stores hold, so shared vertices of the next triangle are not sent again
struct DeltaStores {
    uint32_t w[3][kDeltaMaxWords] = {};
    uint32_t n[3] = {};
    void forget() { n[0] = n[1] = n[2] = 0; }
};

// Ring words of one triangle at most
constexpr uint32_t kDeltaTriWords = 3 * (kDeltaMaxWords + 3) + 2;

// Loads store s; the second unit's S, T, Q are s1_below tags below the store (Permedia 3)
inline void delta_store(Ring& r, DeltaStores& st, uint32_t s, const uint32_t* w, uint32_t n, uint32_t s1_below) {
    const uint32_t store = kV0Float + s * (kV1Float - kV0Float);
    ring_put(r, increment(store + kVsR, 8));
    ring_words(r, w, 8);
    if (n > 8) ring_put(r, increment(store + kVsS, 3)), ring_words(r, w + 8, 3);
    if (n > 11) ring_put(r, increment(store - s1_below + kVsS, 3)), ring_words(r, w + 11, 3);
    for (uint32_t k = 0; k < n; ++k) st.w[s][k] = w[k];
    st.n[s] = n;
}

// A triangle of three vertex payloads: vertices already in a store stay there, the others take the free ones
inline void delta_triangle(Ring& r, DeltaStores& st, const uint32_t (*w)[kDeltaMaxWords], const uint32_t* n, uint32_t render,
                           uint32_t s1_below = 0) {
    uint32_t slot[3] = {~0u, ~0u, ~0u}, used = 0;
    for (uint32_t k = 0; k < 3; ++k)
        for (uint32_t s = 0; s < 3; ++s)
            if (!(used & 1u << s) && st.n[s] == n[k] && !__builtin_memcmp(st.w[s], w[k], n[k] * 4)) {
                used |= 1u << s, slot[k] = s;
                break;
            }
    for (uint32_t k = 0; k < 3; ++k) {
        if (slot[k] != ~0u) continue;
        uint32_t s = 0;
        while (used & 1u << s) ++s;
        used |= 1u << s;
        delta_store(r, st, s, w[k], n[k], s1_below);
    }
    ring_reg(r, kDrawTriangle, render);
}

} // namespace fb::glint
