// Intel Gen8 to Gen11 display PLL dividers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "pll.h"

namespace fb::gen8 {

namespace {

constexpr uint32_t kRefKhz = 24000;
constexpr uint8_t kEven[] = {4, 6, 8, 10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36, 40, 42, 44, 48,
                             52, 54, 56, 60, 64, 66, 68, 70, 72, 76, 78, 80, 84, 88, 90, 92, 96, 98};
constexpr uint8_t kOdd[] = {3, 5, 7, 9, 15, 21, 35};
constexpr uint32_t kCentral[] = {8400, 9000, 9600};

// getMultiplier() of the PRM pseudo-code
void multiplier(uint32_t n, SklWrpll& o) {
    o.p0 = o.p1 = o.p2 = 0;
    if (n % 2 == 0) {
        const uint32_t h = n / 2;
        if (h == 1 || h == 2 || h == 3 || h == 5) o.p0 = 2, o.p1 = 1, o.p2 = h;
        else if (h % 2 == 0) o.p0 = 2, o.p1 = h / 2, o.p2 = 2;
        else if (h % 3 == 0) o.p0 = 3, o.p1 = h / 3, o.p2 = 2;
        else if (h % 7 == 0) o.p0 = 7, o.p1 = h / 7, o.p2 = 2;
    } else if (n == 3 || n == 9) {
        o.p0 = 3, o.p1 = 1, o.p2 = n / 3;
    } else if (n == 5 || n == 7) {
        o.p0 = n, o.p1 = 1, o.p2 = 1;
    } else if (n == 15) {
        o.p0 = 3, o.p1 = 1, o.p2 = 5;
    } else if (n == 21) {
        o.p0 = 7, o.p1 = 1, o.p2 = 3;
    } else if (n == 35) {
        o.p0 = 7, o.p1 = 1, o.p2 = 5;
    }
}

uint32_t kdiv(uint32_t k) { return k == 5 ? 0u : k == 2 ? 1u : k == 3 ? 2u : 3u; }
uint32_t pdiv(uint32_t p) { return p == 1 ? 0u : p == 2 ? 1u : p == 3 ? 2u : 4u; }
uint32_t central(uint32_t mhz) { return mhz == 9600 ? 0u : mhz == 9000 ? 1u : 3u; }

} // namespace

bool skl_wrpll(uint32_t symbol_khz, SklWrpll& o) {
    const uint64_t afe = uint64_t{symbol_khz} * 5;
    // deviations in millionths of the central frequency, below 1% up and 6% down
    uint64_t best_up = 10000, best_down = 60000;
    uint32_t divider = 0;
    for (int parity = 0; parity < 2 && !divider; ++parity) {
        const uint8_t* list = parity ? kOdd : kEven;
        const uint32_t n = parity ? sizeof(kOdd) : sizeof(kEven);
        for (uint32_t c : kCentral)
            for (uint32_t i = 0; i < n; ++i) {
                const uint64_t dco = list[i] * afe, mid = uint64_t{c} * 1000;
                const uint64_t dev = (dco > mid ? dco - mid : mid - dco) * 1000000 / mid;
                uint64_t& best = dco > mid ? best_up : best_down;
                if (dev < best) best = dev, divider = list[i], o.central_mhz = c, o.dco_khz = dco;
            }
    }
    if (!divider) return false;
    multiplier(divider, o);
    if (!o.p0) return false;
    const uint32_t integer = static_cast<uint32_t>(o.dco_khz / kRefKhz);
    const uint32_t fraction = static_cast<uint32_t>((o.dco_khz % kRefKhz << 15) / kRefKhz);
    o.cfgcr1 = 1u << 31 | fraction << 9 | integer;
    o.cfgcr2 = (o.p1 != 1 ? o.p1 << 8 | 1u << 7 : 0u) | kdiv(o.p2) << 5 | pdiv(o.p0) << 2 | central(o.central_mhz);
    return true;
}

} // namespace fb::gen8
