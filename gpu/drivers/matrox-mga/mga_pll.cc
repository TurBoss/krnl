// matrox-mga: pixel PLL settings of the G200 family, the searches of Linux mgag200 (mgag200_g200*.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/matrox-mga/mga_pll.h"

namespace fb::mga {

namespace {

uint32_t diff(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }
uint64_t diff64(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }
bool close(uint64_t delta, uint64_t target) { return delta * 1000u <= target * 5u; }
bool within(uint32_t v, uint32_t lo, uint32_t hi) { return v >= lo && v <= hi; }
uint8_t u8(uint32_t v) { return static_cast<uint8_t>(v); }

// Reference 27.05 or 14.318 MHz, VCO 50..230 MHz, M 1..6, N 7..127 (register values), P 1, 2, 4, 8 (G200 manual 4.7.8). As in
// Linux and the X driver the closest clock without a limit, from all P instead of the smallest: up to 3.7 % off at 27.05 MHz.
bool g200(uint32_t clock, uint32_t ref, MgaPllRegs& o) {
    if (clock > kMgaG200PclkMax || clock < kMgaG200PclkMin / 8u || !ref) return false;
    uint32_t delta = ~0u, m = 0, n = 0, p = 0;
    for (uint32_t testp = 1; testp <= 8u; testp *= 2u) {
        if (clock * testp < kMgaG200PclkMin || clock * testp > kMgaG200PclkMax) continue;
        for (uint32_t testm = 1; testm <= 6u; ++testm)
            for (uint32_t testn = 7; testn <= 127u; ++testn) {
                const uint32_t vco = ref * (testn + 1u) / (testm + 1u), d = diff(vco / testp, clock);
                if (d < delta && within(vco, kMgaG200PclkMin, kMgaG200PclkMax)) delta = d, m = testm + 1u, n = testn + 1u, p = testp;
            }
    }
    if (!m) return false;
    const uint32_t vco = ref * n / m;
    const uint32_t s = vco < 100000u ? 0u : vco < 140000u ? 1u : vco < 180000u ? 2u : 3u;
    o = {u8(m - 1u), u8(n - 1u), u8(s << 3 | (p - 1u))};
    return true;
}

// Reference 25 MHz, VCO 160..320 MHz
bool se00(uint32_t clock, MgaPllRegs& o) {
    uint32_t delta = ~0u, m = 0, n = 0, p = 0;
    for (uint32_t testp = 8; testp > 0; testp /= 2) {
        if (clock * testp > 320000u || clock * testp < 160000u) continue;
        for (uint32_t testn = 17; testn < 256u; ++testn)
            for (uint32_t testm = 1; testm < 32u; ++testm) {
                const uint32_t d = diff(25000u * testn / (testm * testp), clock);
                if (d < delta && within(25000u * testn / testm, 160000u, 320000u)) delta = d, m = testm, n = testn, p = testp;
            }
    }
    if (!m || !close(delta, clock)) return false;
    o = {u8((m - 1u) | ((n - 1u) & 0x100u) >> 1), u8(n - 1u), u8(p - 1u)};
    return true;
}

// Reference 25 MHz, VCO 800..1600 MHz, a divider by 2 after P
bool se04(uint32_t clock, MgaPllRegs& o) {
    static constexpr uint8_t kP[] = {16, 14, 12, 10, 8, 6, 4, 2, 1};
    const uint32_t fo = (clock < 25000u ? 25000u : clock) * 2u, want = clock * 2u;
    uint32_t delta = ~0u, m = 0, n = 0, p = 0;
    for (const uint32_t testp : kP) {
        if (fo * testp > 1600000u || fo * testp < 800000u) continue;
        for (uint32_t testn = 50; testn <= 256u; ++testn)
            for (uint32_t testm = 1; testm <= 32u; ++testm) {
                const uint32_t d = diff(25000u * testn / (testm * testp), fo);
                if (d < delta && within(25000u * testn / testm, 800000u, 1600000u)) delta = d, m = testm, n = testn, p = testp;
            }
    }
    if (!m || !close(diff(25000u * n / (m * p), want), want)) return false;
    uint32_t fvv = (25000u * n / m - 800000u) / 50000u;
    if (fvv > 15u) fvv = 15u;
    o = {u8(0x80u | (m - 1u)), u8(n - 1u), u8(fvv << 4 | (p - 1u))};
    return true;
}

// Reference 48 MHz, VCO 150..550 MHz
bool wb(uint32_t clock, MgaPllRegs& o) {
    uint32_t delta = ~0u, m = 0, n = 0, p = 0;
    for (uint32_t testp = 1; testp < 9u; ++testp) {
        if (clock * testp > 550000u || clock * testp < 150000u) continue;
        for (uint32_t testm = 1; testm < 17u; ++testm)
            for (uint32_t testn = 1; testn < 151u; ++testn) {
                const uint32_t d = diff(48000u * testn / (testm * testp), clock);
                if (d < delta && within(48000u * testn / testm, 150000u, 550000u)) delta = d, n = testn, m = testm, p = testp;
            }
    }
    if (!m || !close(delta, clock)) return false;
    const uint32_t nr = n - 1u;
    o = {u8((nr & 0x100u) >> 1 | (m - 1u)), u8(nr), u8((nr & 0x600u) >> 3 | (p - 1u))};
    return true;
}

// Reference 25 MHz, VCO 400..800 MHz, two post dividers P1 >= P2; the registers hold the values themselves
bool ew3(uint32_t clock, MgaPllRegs& o) {
    uint32_t delta = ~0u, m = 0, n = 0, p1 = 0, p2 = 0;
    for (uint32_t testp = 1; testp < 8u; ++testp)
        for (uint32_t testp2 = 1; testp2 <= testp; ++testp2) {
            if (clock * testp * testp2 > 800000u || clock * testp * testp2 < 400000u) continue;
            for (uint32_t testm = 1; testm < 26u; ++testm)
                for (uint32_t testn = 32; testn < 2048u; ++testn) {
                    const uint32_t d = diff(25000u * testn / (testm * testp * testp2), clock);
                    if (d < delta && within(25000u * testn / testm, 400000u, 800000u)) delta = d, m = testm, n = testn, p1 = testp, p2 = testp2;
                }
        }
    if (!m || !close(delta, clock)) return false;
    o = {u8((n & 0x100u) >> 1 | m), u8(n), u8((n & 0x600u) >> 3 | p2 << 3 | p1)};
    return true;
}

// Reference 50 MHz, VCO 150..550 MHz
bool ev(uint32_t clock, MgaPllRegs& o) {
    uint32_t delta = ~0u, m = 0, n = 0, p = 0;
    for (uint32_t testp = 16; testp > 0; --testp) {
        if (clock * testp > 550000u || clock * testp < 150000u) continue;
        for (uint32_t testn = 1; testn < 257u; ++testn)
            for (uint32_t testm = 1; testm < 17u; ++testm) {
                const uint32_t d = diff(50000u * testn / (testm * testp), clock);
                if (d < delta && within(50000u * testn / testm, 150000u, 550000u)) delta = d, n = testn, m = testm, p = testp;
            }
    }
    if (!m || !close(delta, clock)) return false;
    o = {u8(m - 1u), u8(n - 1u), u8(p - 1u)};
    return true;
}

// Reference 33.333 MHz, VCO 400..800 MHz
bool eh(uint32_t clock, MgaPllRegs& o) {
    uint32_t delta = ~0u, m = 0, n = 0, p = 0;
    for (uint32_t testp = 16; testp > 0; testp >>= 1) {
        if (clock * testp > 800000u || clock * testp < 400000u) continue;
        for (uint32_t testm = 1; testm < 33u; ++testm)
            for (uint32_t testn = 17; testn < 257u; ++testn) {
                const uint32_t d = diff(33333u * testn / (testm * testp), clock);
                if (d < delta && within(33333u * testn / testm, 400000u, 800000u)) delta = d, n = testn, m = testm, p = testp;
            }
    }
    if (!m || !close(delta, clock)) return false;
    o = {u8(((n - 1u) & 0x100u) >> 1 | (m - 1u)), u8(n - 1u), u8(p - 1u)};
    return true;
}

// Reference 25 MHz, VCO 1.5..3 GHz = reference * N, divided by M
bool eh3(uint32_t clock, MgaPllRegs& o) {
    uint32_t delta = ~0u, m = 0, n = 0;
    for (uint32_t testm = 150; testm >= 6u && delta; --testm) {
        if (clock * testm > 3000000u || clock * testm < 1500000u) continue;
        for (uint32_t testn = 120; testn >= 60u && delta; --testn) {
            const uint32_t d = diff(25000u * testn / testm, clock);
            if (d < delta && within(25000u * testn, 1500000u, 3000000u)) delta = d, n = testn, m = testm;
        }
    }
    if (!m || !close(delta, clock)) return false;
    o = {u8(m), u8(n), 0};
    return true;
}

// Reference 25 MHz, VCO 2.5..10 GHz = reference * M, then 4 * A * B with 1 <= B <= A <= 8; in Hz
bool eh5(uint32_t clock, MgaPllRegs& o) {
    const uint64_t fo = uint64_t{clock} * 1000u;
    uint64_t delta = ~uint64_t{0};
    for (uint32_t test_m = 100; test_m <= 400u && delta; ++test_m)
        for (uint32_t a = 8; a > 0 && delta; --a)
            for (uint32_t b = 1; b <= a && delta; ++b) {
                const uint64_t d = diff64(25000000ull * test_m / (4u * a * b), fo);
                if (d < delta) delta = d, o = {u8(test_m), u8((a - 1u) | (b - 1u) << 4), u8(test_m >> 8 & 1u)};
            }
    return close(delta, fo);
}

// Reference 48 MHz, VCO 1056..1488 MHz = reference * (N + 1) / (R + 1), divided by 1, 2, 4 or 8 (M) and O + 1.
// O stops at 31, its five bits: Linux tries 32 too, which wraps into the M register below 4.2 MHz.
bool er(uint32_t clock, MgaPllRegs& o) {
    static constexpr uint32_t kMDiv[] = {1, 2, 4, 8};
    uint32_t delta = ~0u;
    for (uint32_t testr = 0; testr < 4u && delta; ++testr)
        for (uint32_t testn = 5; testn < 129u && delta; ++testn)
            for (int32_t testm = 3; testm >= 0 && delta; --testm)
                for (uint32_t testo = 5; testo < 32u; ++testo) {
                    const uint32_t vco = 48000u * (testn + 1u) / (testr + 1u);
                    if (vco < 1056000u || vco > 1488000u) continue;
                    const uint32_t d = diff(vco / (kMDiv[testm] * (testo + 1u)), clock);
                    if (d < delta) delta = d, o = {u8(static_cast<uint32_t>(testm) | testo << 3), u8(testn), u8(testr | testr << 3)};
                }
    return close(delta, clock);
}

} // namespace

bool mga_pll_calc(MgaPll pll, uint32_t clock, uint32_t ref_khz, MgaPllRegs& out) {
    if (!clock) return false;
    switch (pll) {
        case MgaPll::kG200: return g200(clock, ref_khz, out);
        case MgaPll::kSe00: return se00(clock, out);
        case MgaPll::kSe04: return se04(clock, out);
        case MgaPll::kWb:   return wb(clock, out);
        case MgaPll::kEw3:  return ew3(clock, out);
        case MgaPll::kEv:   return ev(clock, out);
        case MgaPll::kEh:   return eh(clock, out);
        case MgaPll::kEh3:  return eh3(clock, out);
        case MgaPll::kEh5:  return eh5(clock, out);
        case MgaPll::kEr:   return er(clock, out);
    }
    return false;
}

uint64_t mga_g200_pll_hz(uint32_t ref_khz, uint8_t m, uint8_t n, uint8_t p) {
    return uint64_t{ref_khz} * 1000u * (n + 1u) / ((m + 1u) * ((p & 7u) + 1u));
}

} // namespace fb::mga
