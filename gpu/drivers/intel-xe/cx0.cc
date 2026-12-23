// Intel Xe display version 14 (Meteor Lake) CX0 PHYs: message bus, C10 and C20 PLL states from the tables or the
// HDMI TMDS computation, lane reset and power states, PLL enable and disable, signal levels
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "display.h"
#include "xe_tables.h"

namespace fb::xe {

namespace {

using namespace reg;

constexpr uint8_t kLane0 = 1, kLane1 = 2, kBothLanes = 3;
constexpr uint32_t kMsgbusTimeoutUs = 1000; // XELPDP_MSGBUS_TIMEOUT_MS

// ---- message bus (intel_cx0_phy.c:88-423) ----

void bus_reset(Device& d, uint32_t port, uint32_t lane) {
    d.wr(m2p_msgbus_ctl(port, lane), kM2pReset);
    if (!d.wait(m2p_msgbus_ctl(port, lane), kM2pReset, 0, kMsgbusTimeoutUs)) {
        d.log("cx0: PHY bus not idle, port ", port);
        return;
    }
    d.rmw(p2m_msgbus_status(port, lane), 0, kP2mReady | kP2mError);
}

bool wait_ack(Device& d, uint32_t port, uint32_t lane, uint32_t type, uint32_t& val) {
    const uint32_t st = p2m_msgbus_status(port, lane);
    const bool ready = d.wait(st, kP2mReady, kP2mReady, kMsgbusTimeoutUs);
    val = d.rd(st);
    if (!ready || (val & kP2mError) || (val >> 27 & 0xf) != type) {
        bus_reset(d, port, lane);
        return false;
    }
    return true;
}

// The bus is reset after every transaction below display version 30 to settle it.
int read_once(Device& d, uint32_t port, uint32_t lane, uint16_t addr) {
    const uint32_t ctl = m2p_msgbus_ctl(port, lane);
    if (!d.wait(ctl, kM2pPending, 0, kMsgbusTimeoutUs)) return bus_reset(d, port, lane), -1;
    d.rmw(p2m_msgbus_status(port, lane), 0, kP2mReady | kP2mError);
    d.wr(ctl, kM2pPending | kM2pRead | (addr & kM2pAddrMask));
    uint32_t val = 0;
    if (!wait_ack(d, port, lane, kP2mReadAck, val)) return -1;
    d.rmw(p2m_msgbus_status(port, lane), 0, kP2mReady | kP2mError);
    bus_reset(d, port, lane);
    return static_cast<int>(val >> 16 & 0xff);
}

bool write_once(Device& d, uint32_t port, uint32_t lane, uint16_t addr, uint8_t data, bool committed) {
    const uint32_t ctl = m2p_msgbus_ctl(port, lane), st = p2m_msgbus_status(port, lane);
    if (!d.wait(ctl, kM2pPending, 0, kMsgbusTimeoutUs)) return bus_reset(d, port, lane), false;
    d.rmw(st, 0, kP2mReady | kP2mError);
    d.wr(ctl, kM2pPending | (committed ? kM2pWriteCommitted : kM2pWriteUncommitted) | uint32_t{data} << 16 |
                  (addr & kM2pAddrMask));
    if (!d.wait(ctl, kM2pPending, 0, kMsgbusTimeoutUs)) return bus_reset(d, port, lane), false;
    uint32_t val = 0;
    if (committed) {
        if (!wait_ack(d, port, lane, kP2mWriteAck, val)) return false;
    } else if (d.rd(st) & kP2mError) {
        return bus_reset(d, port, lane), false;
    }
    d.rmw(st, 0, kP2mReady | kP2mError);
    bus_reset(d, port, lane);
    return true;
}

// Three tries per transaction, as Linux assumes enough.
uint8_t rd1(Device& d, const PortInfo& p, uint32_t lane, uint16_t addr) {
    for (uint32_t i = 0; i < 3; ++i) {
        const int v = read_once(d, p.port, lane, addr);
        if (v >= 0) return static_cast<uint8_t>(v);
    }
    d.log("cx0: PHY read failed, address ", addr);
    return 0;
}

void wr1(Device& d, const PortInfo& p, uint32_t lane, uint16_t addr, uint8_t v, bool committed) {
    for (uint32_t i = 0; i < 3; ++i)
        if (write_once(d, p.port, lane, addr, v, committed)) return;
    d.log("cx0: PHY write failed, address ", addr);
}

void write(Device& d, const PortInfo& p, uint8_t lanes, uint16_t addr, uint8_t v, bool committed) {
    for (uint32_t l = 0; l < 2; ++l)
        if (lanes & (1u << l)) wr1(d, p, l, addr, v, committed);
}

uint8_t read(Device& d, const PortInfo& p, uint8_t lane_mask, uint16_t addr) {
    return rd1(d, p, lane_mask == kLane1 ? 1 : 0, addr);
}

void rmw(Device& d, const PortInfo& p, uint8_t lanes, uint16_t addr, uint8_t clr, uint8_t set, bool committed) {
    for (uint32_t l = 0; l < 2; ++l) {
        if (!(lanes & (1u << l))) continue;
        const uint8_t old = rd1(d, p, l, addr), v = static_cast<uint8_t>((old & ~clr) | set);
        if (v != old) wr1(d, p, l, addr, v, committed);
    }
}

void sram_write(Device& d, const PortInfo& p, uint8_t lane, uint16_t addr, uint16_t v) {
    write(d, p, lane, kC20WrAddrH, static_cast<uint8_t>(addr >> 8), false);
    write(d, p, lane, kC20WrAddrL, static_cast<uint8_t>(addr), false);
    write(d, p, lane, kC20WrDataH, static_cast<uint8_t>(v >> 8), false);
    write(d, p, lane, kC20WrDataL, static_cast<uint8_t>(v), true);
}

void program_msgbus_timer(Device& d, const PortInfo& p) {
    for (uint32_t l = 0; l < 2; ++l) d.rmw(msgbus_timer(p.port, l), kMsgbusTimerMask, kMsgbusTimerVal);
}

void c10_access_begin(Device& d, const PortInfo& p, uint8_t lanes) {
    if (p.kind == PhyKind::kC10) rmw(d, p, lanes, kC10VdrControl1, 0, kC10MsgbusAccess, true);
}

void c10_access_commit(Device& d, const PortInfo& p, uint8_t lanes, bool master) {
    if (p.kind == PhyKind::kC10) rmw(d, p, lanes, kC10VdrControl1, 0, kC10UpdateCfg | (master ? kC10MasterLane : 0), true);
}

// ---- C10 and C20 port clock from a PLL state (intel_cx0_phy.c:2042-2115) ----

uint32_t c10_clock(const uint8_t* pll) {
    uint32_t quot = 0, rem = 0, den = 1;
    if (pll[0] & kC10Pll0FracEn) {
        quot = uint32_t{pll[12]} << 8 | pll[11];
        rem = uint32_t{pll[14]} << 8 | pll[13];
        den = uint32_t{pll[10]} << 8 | pll[9];
    }
    const uint32_t refclk = 38400, mult = ((uint32_t{pll[3]} & 0xf) << 8 | pll[2]) / 2 + 16;
    const uint32_t tx_clk_div = pll[15] & 7, hdmi_div = pll[15] >> 3 & 7;
    const uint64_t num = uint64_t{refclk} * ((mult << 16) + quot) + (refclk * rem + den / 2) / den;
    const uint64_t div = uint64_t{10} << (tx_clk_div + 16);
    return static_cast<uint32_t>((num + div / 2) / div) * (hdmi_div ? 2 : 1);
}

uint32_t c20_clock(const uint16_t* tx, const uint16_t* mpll, bool mpllb) {
    const uint32_t refclk = 38400, tx_rate = tx[0] & 7;
    uint32_t frac_en, mult, tx_clk_div, ref_div, div4, rate_mult;
    if (mpllb) {
        rate_mult = 1, frac_en = mpll[6] >> 13 & 1, mult = mpll[0] & 0xfff, tx_clk_div = mpll[0] >> 13 & 7;
        ref_div = mpll[6] >> 10 & 7, div4 = 0;
    } else {
        rate_mult = 2, frac_en = mpll[6] >> 14 & 1, mult = mpll[0] & 0xfff, tx_clk_div = mpll[1] >> 8 & 7;
        ref_div = mpll[6] >> 10 & 7, div4 = mpll[0] >> 13 & 1;
    }
    const uint32_t frac = frac_en ? mpll[8] + (mpll[9] + mpll[7] / 2) / mpll[7] : 0;
    const uint32_t ref = (refclk * (1u << (1 + div4)) + (1u << ref_div) / 2) / (1u << ref_div);
    const uint32_t vco = static_cast<uint32_t>(((uint64_t{ref} * ((mult << 15) + frac) >> 17) + 5) / 10);
    return vco << rate_mult >> tx_clk_div >> tx_rate;
}

bool clock_matches(uint32_t a, uint32_t b) { return a + 1 >= b && b + 1 >= a; }

// ---- HDMI TMDS PLL computation outside the tables ----

uint32_t ilog2(uint64_t v) { return v ? 63u - static_cast<uint32_t>(__builtin_clzll(v)) : 0; }

uint64_t isqrt(uint64_t x) { // int_sqrt() (lib/math/int_sqrt.c:20-40)
    if (x <= 1) return x;
    uint64_t m = uint64_t{1} << (ilog2(x) & ~1u), y = 0;
    for (; m; m >>= 2) {
        const uint64_t b = y + m;
        y >>= 1;
        if (x >= b) x -= b, y += m;
    }
    return y;
}

// The kernel helpers with their operand widths: do_div() takes a 32-bit divisor, DIV64_U64_* divide unsigned. A zero
// divisor, where Linux would trap, gives 0.
uint64_t div_down(uint64_t n, uint64_t d) { return static_cast<uint32_t>(d) ? n / static_cast<uint32_t>(d) : 0; }
uint64_t div64_up(uint64_t n, uint64_t d) { return d ? (n + d - 1) / d : 0; }
uint64_t div64_closest(uint64_t n, uint64_t d) { return d ? (n + d / 2) / d : 0; }

// interp() divides through DIV64_U64_ROUND_UP, so falling segments (curve 1) wrap as unsigned, as in Linux.
int64_t interp(int64_t x, int64_t x1, int64_t x2, int64_t y1, int64_t y2) {
    const int64_t dydx = static_cast<int64_t>(div64_up(static_cast<uint64_t>((y2 - y1) * 100000), static_cast<uint64_t>(x2 - x1)));
    return static_cast<int64_t>(static_cast<uint64_t>(y1) +
                                div64_up(static_cast<uint64_t>(dydx) * static_cast<uint64_t>(x - x1), 100000));
}

struct SnpsOut {
    uint32_t ana_cp_int, ana_cp_prop, tx_clk_div, fracn_quot, fracn_rem, fracn_den, fracn_en, multiplier, v2i, freq_vco;
};

// get_ana_cp_int_prop() and compute_hdmi_tmds_pll() (intel_snps_hdmi_pll.c:43-206), C10 curves; bit-exact with
// Linux, including vco_clk holding the integer ratio after do_div().
SnpsOut snps_hdmi(uint64_t pixel_clock) {
    using namespace tables;
    constexpr uint64_t k4999 = 4999999900ull, k9999 = 2 * k4999, k16g = 16000000000ull;
    const uint32_t refclk = 38400000; // prescaler divider 0
    const uint64_t datarate = pixel_clock * 10000;
    SnpsOut o{};
    if (datarate <= k9999) o.v2i = 2, o.tx_clk_div = ilog2(k9999 / datarate);
    else o.v2i = 3, o.tx_clk_div = ilog2(k16g / datarate);
    uint64_t vco_clk = (datarate << o.tx_clk_div) >> 1;
    const uint32_t vco_int = static_cast<uint32_t>(vco_clk / refclk);
    const uint64_t vco_rem = vco_clk % refclk;
    vco_clk /= refclk;
    const uint32_t fracn = static_cast<uint32_t>((vco_rem << 32) / refclk);
    o.fracn_quot = fracn >> 16;
    o.fracn_rem = fracn & 0xffff;
    o.fracn_rem -= o.fracn_rem >> 15;
    o.fracn_den = 0xffff;
    o.fracn_en = o.fracn_quot || o.fracn_rem;
    o.multiplier = (vco_int - 16) * 2;
    const uint32_t c = o.v2i - 2;
    uint32_t a = 0;
    for (uint32_t i = 0; i < 8; i += 2)
        if (vco_clk <= kC10CurveFreqHz[c][i + 1]) {
            a = i, o.freq_vco = 3 - (a >> 1);
            break;
        }
    const uint64_t* f = kC10CurveFreqHz[c];
    const uint64_t vco_div_refclk = vco_clk * div_down(1000000000000ull, refclk);
    const uint64_t c0 = static_cast<uint64_t>(interp(static_cast<int64_t>(vco_clk), static_cast<int64_t>(f[a]), static_cast<int64_t>(f[a + 1]),
                                                     static_cast<int64_t>(kC10Curve0[c][a]), static_cast<int64_t>(kC10Curve0[c][a + 1])));
    const uint64_t c2 = static_cast<uint64_t>(interp(static_cast<int64_t>(vco_clk), static_cast<int64_t>(f[a]), static_cast<int64_t>(f[a + 1]),
                                                     static_cast<int64_t>(kC10Curve2[c][a]), static_cast<int64_t>(kC10Curve2[c][a + 1])));
    uint64_t c1 = static_cast<uint64_t>(interp(static_cast<int64_t>(vco_clk), static_cast<int64_t>(f[a]), static_cast<int64_t>(f[a + 1]),
                                               static_cast<int64_t>(kC10Curve1[c][a]), static_cast<int64_t>(kC10Curve1[c][a + 1])));
    c1 = div_down(c1, 100);
    const uint64_t t = c2 * (4 - o.v2i), c2s1 = div_down(t, 16000), c2s2 = div_down(t, 160);
    const uint64_t s1 = 112008301 * div_down(vco_div_refclk, 100000);
    const uint64_t adj1 = 1000000000000ull * div_down(s1, c0 * div_down(c1, 1000000000));
    const uint64_t cp_int = div64_closest(div_down(adj1, c2s1), 1000000000000ull);
    o.ana_cp_int = static_cast<uint32_t>(cp_int < 1 ? 1 : cp_int > 127 ? 127 : cp_int);
    const uint64_t prod = c1 * (c2s1 * o.ana_cp_int * div_down(c0, 1000000000));
    const uint64_t sq = isqrt(div64_up(prod, vco_div_refclk) * div_down(1000000000000ull, 55));
    const uint64_t s2 = div_down(vco_div_refclk + 1000000 - 1, 1000000);
    const uint64_t adj2 = 1460281 * div64_up(sq * s2, c1);
    const uint32_t cp_prop = static_cast<uint32_t>(div64_up(adj2, c2s2)); // u32 before the clamp, as in Linux
    o.ana_cp_prop = cp_prop < 1 ? 1 : cp_prop > 127 ? 127 : cp_prop;
    return o;
}

// intel_snps_hdmi_pll_compute_c10pll() (intel_snps_hdmi_pll.c:291-364): ref range 1, CP int GS 30, prop GS 28.
void c10_hdmi(uint32_t port_clock, Cx0Pll& s) {
    const SnpsOut o = snps_hdmi(port_clock);
    constexpr uint32_t int_gs = 30, prop_gs = 28;
    uint8_t* p = s.c10_pll;
    for (uint32_t i = 0; i < 20; ++i) p[i] = 0;
    s.c10_tx = 0x10, s.c10_cmn = 0x1;
    p[0] = static_cast<uint8_t>(1u << 2 | o.fracn_en << 4 | o.fracn_en << 5 | (o.freq_vco & 3) << 6); // DIV5CLK, FRACEN, PMIX
    p[2] = static_cast<uint8_t>(o.multiplier);
    p[3] = static_cast<uint8_t>(o.multiplier >> 8 & 0xf);
    p[8] = 1u << 5; // SSC up spread
    p[9] = static_cast<uint8_t>(o.fracn_den), p[10] = static_cast<uint8_t>(o.fracn_den >> 8);
    p[11] = static_cast<uint8_t>(o.fracn_quot), p[12] = static_cast<uint8_t>(o.fracn_quot >> 8);
    p[13] = static_cast<uint8_t>(o.fracn_rem), p[14] = static_cast<uint8_t>(o.fracn_rem >> 8);
    p[15] = static_cast<uint8_t>((o.tx_clk_div & 7) | 1u << 3); // HDMI divider 1
    p[16] = static_cast<uint8_t>((o.ana_cp_int & 0x7f) | (int_gs & 1) << 7);
    p[17] = static_cast<uint8_t>((int_gs >> 1 & 0x3f) | (o.ana_cp_prop & 3) << 6);
    p[18] = static_cast<uint8_t>((o.ana_cp_prop >> 2 & 0x1f) | (prop_gs & 7) << 5);
    p[19] = static_cast<uint8_t>((prop_gs >> 3 & 0xf) | (o.v2i & 3) << 4);
}

// intel_c20_compute_hdmi_tmds_pll() and intel_c20_hdmi_tmds_tx_cgf_1() (intel_cx0_phy.c:2352-2442); TX misc 3 on
// MTL-U, 7 otherwise (Linux's ARL-S host bridge check never matches: the loop leaves pdev NULL).
bool c20_hdmi(const Device& d, uint32_t port_clock, Cx0Pll& s) {
    if (port_clock < 25175 || port_clock > 600000) return false;
    const uint64_t datarate = uint64_t{port_clock} * 1000 * 10;
    const uint64_t tx_clk_div = ilog2(9999999999ull / datarate);
    const uint64_t shift = ilog2(4999999999ull * 256 / datarate);
    const uint64_t vco = (datarate << shift) >> 8;
    const uint64_t mult = (vco << 28) / (38400000 >> 4);
    const uint64_t mpll_mult = 2 * (mult >> 32);
    const uint8_t div_mult = static_cast<uint8_t>((vco * 16 + (datarate >> 1)) / datarate);
    const uint16_t freq_vco = vco <= 3000000000ull ? 3 : vco <= 3500000000ull ? 2 : vco <= 4000000000ull ? 1 : 0;
    const uint16_t tx_misc = d.devid == 0x7d40 || d.devid == 0x7d45 ? 3 : 7;
    s.c20_tx[0] = 0xbe88;
    s.c20_tx[1] = static_cast<uint16_t>(tx_misc | 8u << 8 | 1u << 12 | 2u << 13); // DCC cal range 8, bypass, term 2
    s.c20_tx[2] = 0;
    s.c20_cmn[0] = 0x0500, s.c20_cmn[1] = 0x0005, s.c20_cmn[2] = 0, s.c20_cmn[3] = 0;
    s.c20_mpllb = true;
    uint16_t* m = s.c20_mpll;
    m[0] = static_cast<uint16_t>((tx_clk_div << 13 & 0xe000) | (mpll_mult & 0xfff));
    m[1] = static_cast<uint16_t>(31u << 10 | 1u << 8 | div_mult); // CAL_DAC_CODE 31, WORD_CLK_DIV
    m[2] = static_cast<uint16_t>(freq_vco << 14 | 20u << 7 | 6);   // CP_PROP 20, CP_INT 6
    m[3] = static_cast<uint16_t>(2u << 14 | 30u << 7 | 28);        // V2I 2, CP_PROP_GS 30, CP_INT_GS 28
    m[4] = 0, m[5] = 0;
    m[6] = 1u << 13 | 1u << 9; // FRACEN, SSC up spread
    m[7] = 0xffff;
    m[8] = static_cast<uint16_t>(mult >> 16), m[9] = static_cast<uint16_t>(mult);
    m[10] = 1; // HDMI divider 1
    return true;
}

uint8_t c20_dp_rate(uint32_t clock) { // intel_c20_get_dp_rate() (intel_cx0_phy.c:2473-2506)
    static constexpr uint32_t kRates[] = {162000, 270000, 540000, 810000, 216000, 243000, 324000,
                                          432000, 1000000, 1350000, 2000000, 648000, 675000};
    for (uint8_t i = 0; i < sizeof(kRates) / sizeof(kRates[0]); ++i)
        if (kRates[i] == clock) return i;
    return 0;
}

bool hdmi_frl(uint32_t clock) {
    return clock == 300000 || clock == 600000 || clock == 800000 || clock == 1000000 || clock == 1200000;
}

// ---- lanes and power states (intel_cx0_phy.c:2919-3166) ----

uint32_t per_lane(uint8_t lanes, uint32_t (*f)(uint32_t)) {
    uint32_t v = 0;
    for (uint32_t l = 0; l < 2; ++l)
        if (lanes & (1u << l)) v |= f(l);
    return v;
}

uint32_t pd_states(uint8_t lanes, uint32_t state) {
    uint32_t v = 0;
    for (uint32_t l = 0; l < 2; ++l)
        if (lanes & (1u << l)) v |= lane_pd_state(l, state);
    return v;
}

void port_clock_ctl_program(Device& d, const PortInfo& p, const Cx0Pll& s, bool reversal) {
    d.rmw(port_buf_ctl1(p.port), kPortReversal, reversal ? kPortReversal : 0);
    uint32_t v = kForwardClockUngate | (reversal ? kLane1PhyClockSel : 0);
    v |= !s.dp && hdmi_frl(s.port_clock) ? kDdiClockSelDiv18 : kDdiClockSelMaxPclk;
    if (s.ssc) v |= clock_matches(s.port_clock, 1000000) || clock_matches(s.port_clock, 2000000) ? kSscPllA : kSscPllB;
    d.rmw(port_clock_ctl(p.port), kLane1PhyClockSel | kForwardClockUngate | kDdiClockSelMask | kSscPllA | kSscPllB, v);
}

void powerdown_change(Device& d, const PortInfo& p, uint8_t lanes, uint32_t state) {
    const uint32_t ctl2 = port_buf_ctl2(p.port);
    d.rmw(ctl2, pd_states(kBothLanes, 0xf), pd_states(lanes, state));
    for (uint32_t l = 0; l < 2; ++l)
        if ((lanes & (1u << l)) && !d.wait(m2p_msgbus_ctl(p.port, l), kM2pPending, 0, kMsgbusTimeoutUs)) bus_reset(d, p.port, l);
    const uint32_t upd = per_lane(lanes, lane_pd_update);
    d.rmw(ctl2, per_lane(kBothLanes, lane_pd_update), upd);
    if (!d.wait(ctl2, upd, 0, 2000)) d.log("cx0: powerdown state change failed, port ", p.port);
}

void setup_powerdown(Device& d, const PortInfo& p) {
    d.rmw(port_buf_ctl2(p.port), kPowerStateReadyMask, kP2Ready << 4);
    d.rmw(port_buf_ctl3(p.port), kPowerStateActiveMask | kLaneStaggerMask, kP0Active);
}

void lane_reset(Device& d, const PortInfo& p, uint8_t owned, bool reversal) {
    const uint8_t lane = reversal ? kLane1 : kLane0;
    const uint32_t reset = per_lane(owned, lane_pipe_reset), status = per_lane(owned, lane_phy_status);
    const uint32_t ctl2 = port_buf_ctl2(p.port), clk = port_clock_ctl(p.port);
    if (!d.wait(port_buf_ctl1(p.port), kSocPhyReady, kSocPhyReady, 100)) d.log("cx0: PHY not out of SOC reset, port ", p.port);
    d.rmw(ctl2, reset, reset);
    if (!d.wait(ctl2, status, status, 10)) d.log("cx0: PHY lane reset not started, port ", p.port);
    d.rmw(clk, per_lane(owned, pclk_refclk_req), per_lane(lane, pclk_refclk_req));
    if (!d.wait(clk, per_lane(owned, pclk_refclk_ack), per_lane(lane, pclk_refclk_ack), 10))
        d.log("cx0: PHY refclk request failed, port ", p.port);
    powerdown_change(d, p, kBothLanes, kP2Reset);
    setup_powerdown(d, p);
    d.rmw(ctl2, reset, 0);
    if (!d.wait(ctl2, status, 0, 15000)) d.log("cx0: PHY not out of lane reset, port ", p.port);
}

void program_lanes(Device& d, const PortInfo& p, uint8_t owned, uint32_t lane_count, bool reversal, bool dp_alt) {
    c10_access_begin(d, p, owned);
    uint8_t disables = static_cast<uint8_t>(reversal ? 0xfu >> lane_count : (0xfu << lane_count) & 0xf);
    if (dp_alt && lane_count == 1) disables = static_cast<uint8_t>((disables & ~3u) | 1u);
    for (uint32_t i = 0; i < 4; ++i) {
        const uint8_t lm = i < 2 ? kLane0 : kLane1;
        if (!(owned & lm)) continue;
        rmw(d, p, lm, cx0_tx_control(i % 2 + 1, 2), kDisableSingleTx, disables & (1u << i) ? kDisableSingleTx : 0, true);
    }
    c10_access_commit(d, p, owned, false);
}

// intel_c10_pll_program() (intel_cx0_phy.c:2276-2299): PLL registers on the master lane, custom width 8/10 on both.
void c10_program(Device& d, const PortInfo& p, const Cx0Pll& s) {
    c10_access_begin(d, p, kBothLanes);
    for (uint16_t i = 0; i < 20; ++i) write(d, p, kLane0, static_cast<uint16_t>(kC10Pll0 + i), s.c10_pll[i], (i % 4) == 0);
    write(d, p, kLane0, kC10Cmn0, s.c10_cmn, true);
    write(d, p, kLane0, kC10Tx0, s.c10_tx, true);
    rmw(d, p, kBothLanes, kCx0CustomWidth, 3, 0, true);
    c10_access_commit(d, p, kLane0, true);
}

// intel_c20_pll_program() (intel_cx0_phy.c:2825-2911): the context not in use gets the new state, then toggles.
void c20_program(Device& d, const PortInfo& p, const Cx0Pll& s, uint8_t owned, bool legacy) {
    const bool cntx = read(d, p, kLane0, kC20SerdesRate) & kC20ContextToggle;
    const uint32_t c = cntx ? 0 : 1; // context A = 0, B = 1
    if (legacy) { // protocol switch: clear the MPLLB calibration banks (RAWLANEAONX_DIG_TX_MPLLB_CAL_DONE_BANK)
        for (uint16_t i = 0; i < 4; ++i) sram_write(d, p, kLane0, static_cast<uint16_t>(0x303d + i), 0);
        d.delay_us(4000);
    }
    for (uint16_t i = 0; i < 3; ++i) sram_write(d, p, kLane0, static_cast<uint16_t>(kC20TxCntx[c] - i), s.c20_tx[i]);
    for (uint16_t i = 0; i < 4; ++i) sram_write(d, p, kLane0, static_cast<uint16_t>(kC20CmnCntx[c] - i), s.c20_cmn[i]);
    const uint16_t base = s.c20_mpllb ? kC20MpllbCntx[c] : kC20MpllaCntx[c];
    for (uint16_t i = 0; i < (s.c20_mpllb ? 11 : 10); ++i) sram_write(d, p, kLane0, static_cast<uint16_t>(base - i), s.c20_mpll[i]);
    // intel_c20_program_vdr_params()
    rmw(d, p, owned, kCx0CustomWidth, 3, s.custom_width, true);
    rmw(d, p, owned, kC20SerdesRate, kC20IsDp | kC20DpRateMask | kC20IsHdmiFrl, s.serdes_rate, true);
    if (!(s.serdes_rate & kC20IsDp)) rmw(d, p, kBothLanes, kC20HdmiRate, 3, s.hdmi_rate, true);
    rmw(d, p, owned, kC20SerdesRate, kC20ContextToggle, cntx ? 0 : kC20ContextToggle, true);
}

} // namespace

uint32_t cx0_pll_clock(const Cx0Pll& s) {
    return s.c10 ? c10_clock(s.c10_pll) : c20_clock(s.c20_tx, s.c20_mpll, s.c20_mpllb);
}

// intel_cx0pll_calc_state() (intel_cx0_phy.c:2121-2696): the tables first, HDMI computes what they lack. Without
// VBT the SSC stays off, so pll[4..8] of a C10 state are cleared.
bool cx0_pll_compute(Device& d, const PortInfo& p, OutType t, bool edp, uint32_t port_clock, uint32_t lanes, Cx0Pll& s) {
    using namespace tables;
    s = Cx0Pll{};
    s.c10 = p.kind == PhyKind::kC10, s.dp = t == OutType::kDp, s.edp = edp && s.dp, s.port_clock = port_clock;
    s.lanes = lanes;
    bool found = false;
    if (s.c10) {
        auto from = [&](const C10Pll* tab, size_t n) {
            for (size_t i = 0; i < n && !found; ++i) {
                if (!clock_matches(port_clock, c10_clock(tab[i].pll))) continue;
                for (uint32_t k = 0; k < 20; ++k) s.c10_pll[k] = tab[i].pll[k];
                s.c10_tx = tab[i].tx, s.c10_cmn = tab[i].cmn;
                found = true;
            }
        };
        if (s.edp) from(kMtlC10Edp, sizeof(kMtlC10Edp) / sizeof(kMtlC10Edp[0]));
        else if (s.dp) from(kMtlC10Dp, sizeof(kMtlC10Dp) / sizeof(kMtlC10Dp[0]));
        else from(kMtlC10Hdmi, sizeof(kMtlC10Hdmi) / sizeof(kMtlC10Hdmi[0]));
        if (!found && !s.dp) c10_hdmi(port_clock, s), found = true;
        if (!found) return false;
        for (uint32_t k = 4; k < 9; ++k) s.c10_pll[k] = 0;
        return true;
    }
    const C20Pll* tab = s.dp ? kMtlC20Dp : kMtlC20Hdmi;
    const size_t n = s.dp ? sizeof(kMtlC20Dp) / sizeof(kMtlC20Dp[0]) : sizeof(kMtlC20Hdmi) / sizeof(kMtlC20Hdmi[0]);
    for (size_t i = 0; i < n && !found; ++i) {
        if (!clock_matches(port_clock, c20_clock(tab[i].tx, tab[i].mpll, tab[i].mpllb))) continue;
        for (uint32_t k = 0; k < 3; ++k) s.c20_tx[k] = tab[i].tx[k];
        for (uint32_t k = 0; k < 4; ++k) s.c20_cmn[k] = tab[i].cmn[k];
        for (uint32_t k = 0; k < 11; ++k) s.c20_mpll[k] = tab[i].mpll[k];
        s.c20_mpllb = tab[i].mpllb;
        found = true;
    }
    if (!found && (s.dp || !c20_hdmi(d, port_clock, s))) return false;
    // intel_c20_calc_vdr_params()
    const bool dp2 = port_clock == 1000000 || port_clock == 1350000 || port_clock == 2000000;
    s.custom_width = s.dp && dp2 ? 2 : hdmi_frl(port_clock) ? 1 : 0;
    s.serdes_rate = s.dp ? static_cast<uint8_t>(kC20IsDp | c20_dp_rate(port_clock) << 1) : hdmi_frl(port_clock) ? kC20IsHdmiFrl : 0;
    s.hdmi_rate = s.dp ? 0 : port_clock >= 25175 && port_clock <= 600000 ? 0
                       : port_clock == 800000 ? 2 : port_clock == 1000000 ? 3 : 1;
    return true;
}

// intel_cx0pll_enable() (intel_cx0_phy.c:3168-3274)
void cx0_pll_enable(Device& d, const PortInfo& p, const Cx0Pll& s) {
    const uint32_t clock = cx0_pll_clock(s), clk = port_clock_ctl(p.port);
    const uint8_t maxpclk = s.reversal ? kLane1 : kLane0;
    program_msgbus_timer(d, p);
    port_clock_ctl_program(d, p, s, s.reversal);
    lane_reset(d, p, s.owned, s.reversal);
    powerdown_change(d, p, kBothLanes, kP2Ready);
    if (p.kind == PhyKind::kC10) c10_program(d, p, s);
    else c20_program(d, p, s, s.owned, s.tc_legacy);
    program_lanes(d, p, s.owned, s.lanes, s.reversal, s.dp_alt);
    d.wr(ddi_clk_valfreq(p.port), clock);
    d.rmw(clk, per_lane(kBothLanes, pclk_pll_req), per_lane(maxpclk, pclk_pll_req));
    if (!d.wait(clk, per_lane(kBothLanes, pclk_pll_ack), per_lane(maxpclk, pclk_pll_ack), 3200))
        d.log("cx0: PLL not locked, port ", p.port);
    if (!s.dp && s.c10) { // Wa_13013502646: HDMI lane to lane skew on C10, toggle P0 then P2
        powerdown_change(d, p, kBothLanes, kP0Active);
        powerdown_change(d, p, kBothLanes, kP2Ready);
    }
}

// intel_cx0pll_disable() (intel_cx0_phy.c:3465-3527)
void cx0_pll_disable(Device& d, const PortInfo& p) {
    const uint32_t clk = port_clock_ctl(p.port);
    program_msgbus_timer(d, p);
    powerdown_change(d, p, kBothLanes, p.kind == PhyKind::kC10 ? kP2pgDisable : kP4pgDisable);
    d.rmw(clk, per_lane(kBothLanes, pclk_pll_req) | per_lane(kBothLanes, pclk_refclk_req), 0);
    d.wr(ddi_clk_valfreq(p.port), 0);
    if (!d.wait(clk, per_lane(kBothLanes, pclk_pll_ack) | per_lane(kBothLanes, pclk_refclk_ack), 0, 20))
        d.log("cx0: PLL not unlocked, port ", p.port);
    d.rmw(clk, kDdiClockSelMask, 0);
    d.rmw(clk, kForwardClockUngate, 0);
}

// Buffer translation index for HDMI: the table's HDMI default entry (no VBT override).
uint32_t cx0_hdmi_level(const PortInfo& p) {
    return p.kind == PhyKind::kC10 ? tables::kMtlC10TransHdmiDefault : tables::kMtlC20TransHdmiHdmiDefault;
}

// intel_cx0_phy_set_signal_levels() (intel_cx0_phy.c:478-545); levels[] indexes mtl_get_c10/c20_buf_trans() per lane.
void cx0_set_levels(Device& d, const PortInfo& p, const Cx0Pll& s, const uint32_t* levels) {
    using namespace tables;
    const SnpsBufTrans* trans = kMtlC10Trans;
    uint32_t n = sizeof(kMtlC10Trans) / sizeof(kMtlC10Trans[0]);
    if (p.kind == PhyKind::kC20) {
        trans = s.dp ? kMtlC20TransDp : kMtlC20TransHdmi;
        n = s.dp ? sizeof(kMtlC20TransDp) / sizeof(kMtlC20TransDp[0]) : sizeof(kMtlC20TransHdmi) / sizeof(kMtlC20TransHdmi[0]);
    }
    program_msgbus_timer(d, p);
    c10_access_begin(d, p, s.owned);
    if (p.kind == PhyKind::kC10) {
        const bool hbr = s.dp && !s.edp && (s.port_clock == 540000 || s.port_clock == 810000);
        const uint8_t vboost = s.dp ? (hbr ? 5 : 4) : 5, term = s.dp ? (hbr ? 5 : 2) : 6;
        rmw(d, p, s.owned, kC10Cmn3, kTxvboostMask, static_cast<uint8_t>(vboost << 5), false);
        rmw(d, p, s.owned, kC10Tx1, kTermctlMask, static_cast<uint8_t>(term << 5), true);
    }
    for (uint32_t ln = 0; ln < s.lanes; ++ln) {
        const uint32_t lane = ln / 2, tx = ln % 2, level = levels[ln] < n ? levels[ln] : n - 1;
        const uint8_t lm = lane ? kLane1 : kLane0;
        if (!(lm & s.owned)) continue;
        const uint16_t base = static_cast<uint16_t>(kCx0VdrOvrd + (lane ^ tx) * 0x10);
        rmw(d, p, lm, base, kOvrdLevelMask, trans[level].pre_cursor, true);
        rmw(d, p, lm, static_cast<uint16_t>(base + 1), kOvrdLevelMask, trans[level].vswing, true);
        rmw(d, p, lm, static_cast<uint16_t>(base + 2), kOvrdLevelMask, trans[level].post_cursor, true);
    }
    rmw(d, p, s.owned, kC10VdrOvrd, 0, kC10OvrdTx1 | kC10OvrdTx2, true);
    c10_access_commit(d, p, s.owned, false);
}

} // namespace fb::xe
