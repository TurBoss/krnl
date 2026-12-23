// NVIDIA Tegra20/30 display clocks: PLL_D/PLL_D2, DC and HDMI clock sources, I2C module clock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Register layout and sequences documented by Linux drivers/clk/tegra/clk-pll.c, clk-tegra20.c, clk-tegra30.c and
// clk-tegra-periph.c; the PLL_D frequency tables are copied as data.

#include "drivers/nvidia-tegra/disp_clk.h"

namespace fb::tegra::clk {
namespace {

struct FreqRow {
    uint32_t in, out;
    uint16_t n;
    uint8_t m, p, cpcon;
};

// Linux clk-tegra20.c:198-211
constexpr FreqRow kPlldT20[] = {
    {12000000, 216000000, 216, 12, 1, 4},   {13000000, 216000000, 216, 13, 1, 4},
    {19200000, 216000000, 135, 12, 1, 3},   {26000000, 216000000, 216, 26, 1, 4},
    {12000000, 594000000, 594, 12, 1, 8},   {13000000, 594000000, 594, 13, 1, 8},
    {19200000, 594000000, 495, 16, 1, 8},   {26000000, 594000000, 594, 26, 1, 8},
    {12000000, 1000000000, 1000, 12, 1, 12}, {13000000, 1000000000, 1000, 13, 1, 12},
    {19200000, 1000000000, 625, 12, 1, 8},  {26000000, 1000000000, 1000, 26, 1, 12},
};
// Linux clk-tegra30.c:255-270 (PLL_D and PLL_D2)
constexpr FreqRow kPlldT30[] = {
    {12000000, 216000000, 216, 12, 1, 4},   {13000000, 216000000, 216, 13, 1, 4},
    {16800000, 216000000, 180, 14, 1, 4},   {19200000, 216000000, 180, 16, 1, 4},
    {26000000, 216000000, 216, 26, 1, 4},   {12000000, 594000000, 594, 12, 1, 8},
    {13000000, 594000000, 594, 13, 1, 8},   {16800000, 594000000, 495, 14, 1, 8},
    {19200000, 594000000, 495, 16, 1, 8},   {26000000, 594000000, 594, 26, 1, 8},
    {12000000, 1000000000, 1000, 12, 1, 12}, {13000000, 1000000000, 1000, 13, 1, 12},
    {19200000, 1000000000, 625, 12, 1, 8},  {26000000, 1000000000, 1000, 26, 1, 12},
};

constexpr uint32_t kVcoMax = 1000000000u, kDivmMax = 31, kDivnMax = 1023, kDivpMax = 7;
constexpr uint32_t kOutOfTableCpcon = 8, kLfconSetDivn = 600;
constexpr uint32_t kSafeHz = 216000000u; // started for a stopped PLL that still feeds a mux

constexpr uint32_t kEnbReg[] = {0x010, 0x014, 0x018, 0x360, 0x364};
constexpr uint32_t kRstReg[] = {0x004, 0x008, 0x00c, 0x358, 0x35c};

uint32_t log2_u32(uint32_t v) {
    uint32_t r = 0;
    while (v >>= 1) ++r;
    return r;
}

// Mux field: Tegra30 bits 31:29 (MUX8), Tegra20 bits 31:30 with pll_p, pll_d_out0, pll_c, clk_m
uint32_t mux_shift(const Soc& s) { return s.t30() ? 29 : 30; }
uint32_t mux_mask(const Soc& s) { return s.t30() ? 7u : 3u; }

bool mux_encode(const Soc& s, Parent p, uint32_t& v) {
    if (s.t30()) {
        if (p == Parent::kUnknown) return false;
        v = static_cast<uint32_t>(p);
        return true;
    }
    switch (p) {
    case Parent::kPllP: v = 0; return true;
    case Parent::kPllD: v = 1; return true;
    case Parent::kPllC: v = 2; return true;
    case Parent::kClkM: v = 3; return true;
    default: return false;
    }
}

Parent mux_decode(const Soc& s, uint32_t v) {
    if (s.t30()) return v <= 6 ? static_cast<Parent>(v) : Parent::kUnknown;
    constexpr Parent t20[4] = {Parent::kPllP, Parent::kPllD, Parent::kPllC, Parent::kClkM};
    return t20[v & 3];
}

bool pll_wait_lock(const Soc& s, uint32_t base) {
    if (!s.t30()) {
        delay_us(1000); // Tegra20 PLL_D has no TEGRA_PLL_USE_LOCK: fixed lock_delay
        return true;
    }
    for (uint32_t i = 0; i < 1000; ++i) {
        if (rd(s.car + base) & kPllLock) {
            delay_us(50);
            return true;
        }
        delay_us(2);
    }
    return false;
}

void pll_enable(const Soc& s, uint32_t base) {
    if (s.t30()) wr(s.car + base + 0xc, rd(s.car + base + 0xc) | kPllMiscLockEnable);
    wr(s.car + base, (rd(s.car + base) & ~kPllBypass) | kPllEnable);
}

// A display PLL selected by a mux must run before the mux may switch away from it
bool ensure_running(const Soc& s, Parent p) {
    if (p != Parent::kPllD && p != Parent::kPllD2) return true;
    const uint32_t base = pll_base(p);
    const uint32_t v = rd(s.car + base);
    if (v & kPllEnable) return true;
    if (!(v & 0x1f) || !((v >> 8) & 0x3ff)) {
        PllCfg cfg;
        return pll_d_calc(s.chip, ref_hz(s), kSafeHz, cfg) && pll_set(s, p, cfg);
    }
    pll_enable(s, base);
    return pll_wait_lock(s, base);
}

} // namespace

bool clk_enabled(const Soc& s, uint32_t clk) {
    return clk / 32 < 5 && (rd(s.car + kEnbReg[clk / 32]) & (1u << (clk % 32)));
}

bool rst_asserted(const Soc& s, uint32_t clk) {
    return clk / 32 >= 5 || (rd(s.car + kRstReg[clk / 32]) & (1u << (clk % 32)));
}

uint32_t ref_hz(const Soc& s) {
    const uint32_t v = rd(s.car + kOscCtrl);
    uint32_t osc = 0, div = 0;
    if (s.t30()) {
        // Linux clk-tegra30.c:23-36: frequency in bits 31:28, PLL_REF_DIV in bits 27:26
        switch (v >> 28) {
        case 0: osc = 13000000u; break;
        case 1: osc = 16800000u; break;
        case 4: osc = 19200000u; break;
        case 5: osc = 38400000u; break;
        case 8: osc = 12000000u; break;
        case 9: osc = 48000000u; break;
        case 12: osc = 26000000u; break;
        default: return 0;
        }
        div = (v >> 26) & 3;
    } else {
        // Linux clk-tegra20.c:22-33: frequency in bits 31:30, PLL_REF_DIV in bits 29:28
        constexpr uint32_t t20[4] = {13000000u, 19200000u, 12000000u, 26000000u};
        osc = t20[v >> 30];
        div = (v >> 28) & 3;
    }
    return div == 3 ? 0 : osc >> div;
}

uint32_t pll_p_hz(const Soc& s) {
    const uint32_t v = rd(s.car + kPllpBase), ref = ref_hz(s);
    if (v & kPllBypass) return ref;
    const uint32_t m = v & 0x1f, n = (v >> 8) & 0x3ff, p = (v >> 20) & 7;
    if (!m || !n) return 0;
    return static_cast<uint32_t>(uint64_t{ref} * n / m >> p);
}

bool pll_d_calc(Chip chip, uint32_t ref, uint32_t hz, PllCfg& out) {
    out = PllCfg{};
    if (!ref || !hz) return false;
    const FreqRow* rows = chip == Chip::kTegra30 ? kPlldT30 : kPlldT20;
    const size_t n_rows = chip == Chip::kTegra30 ? sizeof(kPlldT30) / sizeof(kPlldT30[0])
                                                 : sizeof(kPlldT20) / sizeof(kPlldT20[0]);
    for (size_t i = 0; i < n_rows; ++i) {
        if (rows[i].in != ref || rows[i].out != hz) continue;
        out = PllCfg{rows[i].m, rows[i].n, log2_u32(rows[i].p), rows[i].cpcon, hz};
        return true;
    }
    uint32_t cfreq = 0;
    switch (ref) {
    case 12000000u:
    case 26000000u: cfreq = hz <= kVcoMax ? 1000000u : 2000000u; break;
    case 13000000u: cfreq = hz <= kVcoMax ? 1000000u : 2600000u; break;
    case 16800000u:
    case 19200000u: cfreq = hz <= 1200000000u ? 1200000u : 2400000u; break;
    case 9600000u:
    case 28800000u: cfreq = ref / (ref / 1000000u); break;
    default: return false;
    }
    uint64_t vco = hz;
    uint32_t p = 0;
    for (; vco < 200ull * cfreq; vco <<= 1) ++p;
    const uint32_t m = ref / cfreq;
    const uint64_t n = vco / cfreq;
    if (!m || m > kDivmMax || n > kDivnMax || p > kDivpMax || vco > kVcoMax) return false;
    out.m = m, out.n = static_cast<uint32_t>(n), out.p = p, out.cpcon = kOutOfTableCpcon;
    out.hz = static_cast<uint32_t>((n * ((ref + m - 1) / m)) >> p);
    return true;
}

Parent hdmi_pll(const Soc& s) { return s.t30() ? Parent::kPllD2 : Parent::kPllD; }

uint32_t pll_base(Parent p) { return p == Parent::kPllD2 ? kPlld2Base : kPlldBase; }

bool pll_set(const Soc& s, Parent pll, const PllCfg& cfg) {
    const uint32_t base = pll_base(pll), misc = base + 0xc;
    uint32_t v = rd(s.car + base);
    if (v & kPllEnable) wr(s.car + base, v &= ~kPllEnable);
    v &= ~(0x1fu | (0x3ffu << 8) | (7u << 20));
    wr(s.car + base, v | cfg.m | (cfg.n << 8) | (cfg.p << 20));
    uint32_t m = rd(s.car + misc) & ~(0xfu << 8);
    m |= cfg.cpcon << 8;
    // TEGRA_PLL_SET_LFCON only on Tegra30 (Linux clk-tegra30.c:439-470)
    if (s.t30()) m = (m & ~(0xfu << 4)) | (cfg.n >= kLfconSetDivn ? 1u << 4 : 0u);
    wr(s.car + misc, m);
    pll_enable(s, base);
    return pll_wait_lock(s, base);
}

Parent source_parent(const Soc& s, uint32_t src_reg) {
    return mux_decode(s, (rd(s.car + src_reg) >> mux_shift(s)) & mux_mask(s));
}

uint32_t parent_hz(const Soc& s, Parent p) {
    switch (p) {
    case Parent::kPllP: return pll_p_hz(s);
    case Parent::kClkM: {
        const uint32_t div = s.t30() ? (rd(s.car + kOscCtrl) >> 26) & 3 : (rd(s.car + kOscCtrl) >> 28) & 3;
        return ref_hz(s) << div;
    }
    case Parent::kPllD:
    case Parent::kPllD2: {
        const uint32_t v = rd(s.car + pll_base(p)), m = v & 0x1f, n = (v >> 8) & 0x3ff, pd = (v >> 20) & 7;
        if (!(v & kPllEnable) || !m) return 0;
        if (v & kPllBypass) return ref_hz(s) / 2;
        return static_cast<uint32_t>(uint64_t{ref_hz(s)} * n / m >> pd) / 2;
    }
    default: return 0;
    }
}

bool source_set(const Soc& s, uint32_t src_reg, Parent p, uint32_t div_x2, bool has_div) {
    uint32_t sel = 0;
    if (!mux_encode(s, p, sel)) return false;
    const uint32_t old = rd(s.car + src_reg);
    const Parent cur = mux_decode(s, (old >> mux_shift(s)) & mux_mask(s));
    if (cur != p && !ensure_running(s, cur)) return false;
    uint32_t v = (old & ~(mux_mask(s) << mux_shift(s))) | (sel << mux_shift(s));
    if (has_div) v = (v & ~0xffu) | (div_x2 & 0xffu);
    wr(s.car + src_reg, v);
    return true;
}

uint32_t hdmi_clocks_set(const Soc& s, uint32_t head, uint32_t pclk_hz) {
    const Parent pll = hdmi_pll(s);
    PllCfg cfg;
    if (!pll_d_calc(s.chip, ref_hz(s), 2 * pclk_hz, cfg) || !pll_set(s, pll, cfg)) return 0;
    const uint32_t out0 = cfg.hz / 2;
    if (!source_set(s, head ? kSrcDisp2 : kSrcDisp1, pll, 0, false)) return 0;
    // TEGRA_DIVIDER_ROUND_UP: divisor = div_x2 / 2 + 1 never below the requested rate's
    uint32_t div_x2 = static_cast<uint32_t>((uint64_t{out0} * 2 + pclk_hz - 1) / pclk_hz);
    div_x2 = div_x2 > 2 ? div_x2 - 2 : 0;
    if (div_x2 > 0xff) div_x2 = 0xff;
    if (!source_set(s, kSrcHdmi, pll, div_x2, true)) return 0;
    return static_cast<uint32_t>(uint64_t{out0} * 2 / (div_x2 + 2));
}

bool i2c_clk_set(const Soc& s, uint32_t src_reg, uint32_t hz) {
    const uint32_t parent = pll_p_hz(s);
    if (!parent || !hz) return false;
    uint32_t div = (parent + hz - 1) / hz;
    div = div ? div - 1 : 0;
    if (div > 0xffff) div = 0xffff;
    // I2C mux: pll_p is index 0 on both chips (Linux clk-tegra-periph.c:309-314)
    wr(s.car + src_reg, div);
    return true;
}

} // namespace fb::tegra::clk
