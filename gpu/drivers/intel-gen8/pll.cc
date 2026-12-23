// Intel Gen8 to Gen11 display PLL dividers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "pll.h"
#include "gen8_tables.h"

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

namespace {

uint32_t wrpll_budget(uint32_t hz) {
    for (const tables::WrpllBudget& b : tables::kWrpllBudgets)
        if (b.hz == hz) return b.ppm;
    return tables::kWrpllBudgetPpm;
}

} // namespace

// Within the budget the largest reference times VCO wins (the most n2 / r2^2), outside it the smallest deviation
bool bdw_wrpll(uint32_t pixel_hz, BdwWrpll& o) {
    using u128 = unsigned __int128;
    using namespace tables;
    o = {};
    const uint64_t lc = uint64_t{kWrpllLcMhz} * 1000000;
    const uint64_t budget = wrpll_budget(pixel_hz);
    if (!pixel_hz) return false;
    if (uint64_t{pixel_hz} * 5 == lc) { // the LCPLL itself, without division
        o.n2 = 2, o.r2 = 2, o.p = 1;
    } else {
        bool best_in = false;
        u128 best_err = 0, best_den = 1; // deviation best_err / best_den of 5 x pixel_hz * p * r2
        for (uint32_t r2 = 1; kWrpllRefMinMhz * r2 <= 2 * kWrpllLcMhz; ++r2) {
            if (kWrpllRefMaxMhz * r2 <= 2 * kWrpllLcMhz) continue;
            for (uint32_t n2 = 1; n2 * kWrpllLcMhz <= kWrpllVcoMaxMhz * r2; ++n2) {
                if (n2 * kWrpllLcMhz <= kWrpllVcoMinMhz * r2) continue;
                for (uint32_t p = kWrpllPMin; p <= kWrpllPMax; p += kWrpllPInc) {
                    const u128 want = u128{pixel_hz} * 5 * p * r2, got = u128{lc} * n2;
                    const u128 err = want > got ? want - got : got - want;
                    const bool in = err * 1000000 <= want * budget;
                    bool take = !o.p;
                    if (!take && in) take = !best_in || u128{n2} * o.r2 * o.r2 > u128{o.n2} * r2 * r2;
                    else if (!take && !best_in) take = err * best_den < best_err * want;
                    if (take) o.n2 = n2, o.r2 = r2, o.p = p, best_in = in, best_err = err, best_den = want;
                }
            }
        }
        if (!o.p) return false;
    }
    const u128 want = u128{pixel_hz} * 5 * o.p * o.r2, got = u128{lc} * o.n2;
    o.ppm = static_cast<uint32_t>((want > got ? want - got : got - want) * 1000000 / want);
    o.ctl = 1u << 31 | 3u << 28 | o.n2 << 16 | o.p << 8 | o.r2; // enabled, LCPLL 2700 reference
    return true;
}

} // namespace fb::gen8

namespace fb::gen8 {

namespace {

// intel_dpll.c:283 intel_limits_chv, kHz; p2 runs 14, 12, 10, 9 ... 1 (intel_dpll.c:946)
constexpr uint32_t kChvRefKhz = 100000, kChvVcoMin = 4800000, kChvVcoMax = 6480000;
constexpr uint32_t kChvDotMin = 25000, kChvDotMax = 540000, kChvM2Min = 24u << 22, kChvM2Max = 175u << 22;
constexpr uint8_t kChvP2[] = {14, 12, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1};

uint64_t div_round(uint64_t a, uint64_t b) { return (a + b / 2) / b; }

} // namespace

uint32_t chv_dpll_clock(ChvDpll& c) {
    const uint32_t p = 5 * c.p1 * c.p2;
    c.vco_khz = c.n ? static_cast<uint32_t>(div_round(uint64_t{kChvRefKhz} * c.m1 * c.m2, uint64_t{c.n} << 22)) : 0;
    c.port_khz = p ? static_cast<uint32_t>(div_round(c.vco_khz, p)) : 0;
    return c.port_khz;
}

// The PHY wants the largest post divider (intel_dpll.c:829); among equal ones the larger p1 comes first.
bool chv_dpll(uint32_t port_khz, ChvDpll& out) {
    out = {};
    uint32_t best_p = 0;
    for (uint32_t p1 = 4; p1 >= 2; --p1)
        for (uint32_t p2 : kChvP2) {
            const uint32_t p = 5 * p1 * p2;
            if (p <= best_p) continue;
            const uint64_t m2 = div_round(uint64_t{port_khz} * p << 22, kChvRefKhz * 2);
            if (m2 < kChvM2Min || m2 > kChvM2Max) continue;
            ChvDpll c{1, 2, p1, p2, static_cast<uint32_t>(m2)};
            (void)chv_dpll_clock(c);
            if (c.vco_khz < kChvVcoMin || c.vco_khz > kChvVcoMax || c.port_khz < kChvDotMin || c.port_khz > kChvDotMax) continue;
            out = c, best_p = p;
        }
    return best_p != 0;
}

} // namespace fb::gen8
