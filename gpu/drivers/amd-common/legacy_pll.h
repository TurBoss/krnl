// Pixel PLL dividers of the pre-AVIVO ATI chips (Rage 128, Radeon to R4xx)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::amd_common {

// PPLL_DIV_n: feedback divider in bits 0-10, post divider code in bits 16-18 (code 5 unused, as in xf86-video-r128)
struct LegacyPll {
    uint32_t fb = 0, post = 1, code = 0, khz = 0;
};

// Output = ref_khz * fb / (ref_div * post) with the VCO (ref_khz * fb / ref_div) within [vco_min, vco_max] kHz:
// the closest to khz, the first post divider of the list on a tie; false if none fits
inline bool legacy_ppll(uint32_t ref_khz, uint32_t ref_div, uint32_t khz, uint32_t vco_min, uint32_t vco_max, uint32_t fb_min,
                        uint32_t fb_max, LegacyPll& out) {
    static constexpr uint8_t kPost[7] = {1, 2, 4, 8, 3, 6, 12}, kCode[7] = {0, 1, 2, 3, 4, 6, 7};
    uint32_t best = ~0u;
    for (uint32_t i = 0; i < 7u && ref_khz && ref_div; ++i) {
        const uint64_t vco = uint64_t{khz} * kPost[i];
        if (vco < vco_min || vco > vco_max) continue;
        const uint64_t fb = (vco * ref_div + ref_khz / 2u) / ref_khz;
        if (fb < fb_min || fb > fb_max) continue;
        const auto clk = static_cast<uint32_t>(uint64_t{ref_khz} * fb / (uint64_t{ref_div} * kPost[i]));
        const uint32_t err = clk > khz ? clk - khz : khz - clk;
        if (err < best) best = err, out = {static_cast<uint32_t>(fb), kPost[i], kCode[i], clk};
    }
    return best != ~0u;
}

} // namespace fb::amd_common
