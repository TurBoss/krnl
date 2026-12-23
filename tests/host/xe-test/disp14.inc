// Meteor Lake display 14 host tests: core init, CDCLK crawl and squash, PM demand, AUX power and transfers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

namespace disp14 {

uint32_t field(uint32_t v, uint32_t hi, uint32_t lo) { return v >> lo & ((2u << (hi - lo)) - 1); }

// CDCLK from the simulated registers, as bxt_get_cdclk() reads them
uint32_t hw_cdclk(sim::Sim& s) {
    const uint32_t pll = s.rd(0x46070);
    if (!(pll & 1u << 30)) return 19200;
    static constexpr uint32_t kDiv[] = {2, 3, 4, 8};
    const uint32_t vco = (pll & 0xff) * 38400, div = kDiv[s.rd(0x46000) >> 22 & 3], sq = s.rd(0x46008);
    const uint32_t ones = sq & 1u << 31 ? static_cast<uint32_t>(__builtin_popcount(sq & 0xffff)) : 16;
    return (vco * ones + 8 * div) / (16 * div);
}

// Simulator errors land on the engine that ran last
bool no_errors(sim::Sim& s) {
    for (const auto& e : s.eng.errors) printf("  engine error: %s\n", e.c_str());
    for (const auto& e : s.rcs.errors) printf("  rcs error: %s\n", e.c_str());
    return s.eng.errors.empty() && s.rcs.errors.empty();
}

} // namespace disp14

void test_disp14() {
    section("Meteor Lake display 14: core, CDCLK, PM demand, AUX");
    using namespace disp14;
    sim::Sim s(256u << 20);
    s.mtl = true;
    FbDev* fb = probe_mtl(s); // headless: the sinks are connected after the probe
    CHECK(fb != nullptr);
    if (!fb) {
        printf("%s", s.log.c_str());
        return;
    }
    if (getenv("XE_TEST_LOG")) printf("%s", s.log.c_str());
    Device& d = dev(fb);
    Display& ds = *d.disp;
    CHECK(ds.core_ok && ds.ports == kMtlPorts && ds.nports == 6 && ds.outputs.size() == 6);
    CHECK(has(s.log, "display: core up, ref kHz 0x9600 cdclk kHz 0x2a300")); // 38400, 172800

    // icl_display_core_init() order: DC off, Wa_14011294188, PCH/PICA handshake, PW1, PHY latches, CDCLK, DBUF, PW2
    const long dc = s.first_write(0x45504, 0, 0), gate = s.first_write(0xc2020, 1u << 15, 1u << 15);
    const long hs = s.first_write(0x46408, 0x50, 0x50), pw1 = s.first_write(0x45404, 2, 2);
    const long latch = s.first_write(0x45504, 3u << 20, 0, pw1 < 0 ? 0 : pw1), pll = s.first_write(0x46070, 1u << 31, 1u << 31);
    const long pw2 = s.first_write(0x45404, 8, 8);
    CHECK(dc >= 0 && gate > dc && hs > gate && pw1 > hs && latch > pw1 && pll > latch && pw2 > pll);
    for (uint32_t idx = 5; idx <= 8; ++idx) CHECK(s.rd(0x45404) & 1u << (idx * 2)); // PW_A..PW_D
    CHECK_EQ(s.rd(0x46548) & 0xaa000000u, 0u);                                    // Wa_22021048059
    CHECK(s.first_write(0x46438, 1u << 19, 1u << 19) >= 0);                        // Wa_14016740474, display A0
    CHECK_EQ(s.rd(0x41000) >> 31, 1u);                                             // VGA plane off
    CHECK(s.pcode_cmds.empty());

    // CDCLK: the minimum 172.8 MHz, ratio 16, squash waveform 0xad5a, decimal 344
    CHECK_EQ(s.rd(0x46070) & 0xff, 16u);
    CHECK_EQ(s.rd(0x46008), 0x8f00ad5au);
    CHECK_EQ(s.rd(0x46000), 7u << 19 | 344u);
    CHECK_EQ(hw_cdclk(s), 172800u);
    CHECK(ds.cdclk_khz == 172800 && ds.cdclk_vco == 614400 && ds.voltage == 0);

    // DBUF: S1 announced to the Punit, then powered; BW buddy page mask for LPDDR5 x4
    CHECK_EQ(s.d14.pmd_reqs.size(), 1u);
    if (!s.d14.pmd_reqs.empty()) CHECK_EQ(field(s.d14.pmd_reqs[0].first, 5, 4), 1u);
    const long pmd = s.first_write(0x45234, 1u << 31, 1u << 31), s1 = s.first_write(0x45008, 1u << 31, 1u << 31);
    CHECK(pmd >= 0 && s1 > pmd);
    CHECK(!(s.rd(0x44fe8) & 1u << 31) && !(s.rd(0x44300) & 1u << 31));
    CHECK_EQ(s.rd(0x45134), 0x38u);
    CHECK_EQ(s.rd(0x45144), 0x38u);
    CHECK_EQ(ds.dbuf_slices, 1u);

    // WM latencies from MTL_LATENCY_LP*: level 0 and 1 from the first register, level 5 zero ends the list
    CHECK_EQ(ds.wm_levels, 6u);
    CHECK(ds.mem_latency_us[0] == 2 && ds.mem_latency_us[1] == 4 && ds.mem_latency_us[2] == 8);
    CHECK(ds.mem_latency_us[4] == 16 && ds.mem_latency_us[5] == 20 && ds.sagv_block_us == 10);

    // CDCLK up 172.8 -> 192 MHz: same VCO, squash only; then 480 MHz (crawl, squasher off); then down to 307.2
    // (crawl back to ratio 16, no squash); then 172.8 (squash only). No transition relocks the PLL.
    const uint32_t relocks = s.d14.relocks;
    CHECK(cdclk_set_14(d, 180000));
    CHECK_EQ(hw_cdclk(s), 192000u);
    CHECK_EQ(s.rd(0x46008), 0x8f00b6b6u);
    CHECK(cdclk_set_14(d, 400000));
    CHECK_EQ(hw_cdclk(s), 480000u);
    CHECK_EQ(s.rd(0x46070) & 0xff, 25u);
    CHECK_EQ(s.rd(0x46008), 0u);
    CHECK_EQ(s.d14.crawls, 1u);
    // 192 MHz at ratio 16 -> 480 MHz at 25: waveform 0xb6b6 -> none, same divider: squash to full first at 614.4 VCO
    // (mid 307.2 MHz), then crawl
    CHECK_EQ(ds.voltage, 1u);
    CHECK(cdclk_set_14(d, 300000));
    CHECK_EQ(hw_cdclk(s), 307200u);
    CHECK(cdclk_set_14(d, 0));
    CHECK_EQ(hw_cdclk(s), 172800u);
    CHECK_EQ(s.d14.relocks, relocks);
    CHECK_EQ(s.d14.crawls, 2u);

    // PM demand: before a change the larger of old and new, after it the new values
    const size_t n0 = s.d14.pmd_reqs.size();
    CHECK(cdclk_set_14(d, 556800));
    Pmdemand next = pmdemand_for(d, 1, 810000, true);
    CHECK(next.voltage == 2 && next.cdclk_mhz == 557 && next.ddiclk_mhz == 810 && next.phys == 1 && next.plls == 2);
    CHECK(pmdemand_program(d, next, true));
    CHECK(pmdemand_program(d, next, false));
    Pmdemand low = pmdemand_for(d, 1, 162000, true);
    low.cdclk_mhz = 173, low.voltage = 0;
    CHECK(pmdemand_program(d, low, true)); // the old values stay until the change is done
    CHECK(pmdemand_program(d, low, false));
    CHECK_EQ(s.d14.pmd_reqs.size(), n0 + 2); // the second pre request equals the programmed values
    if (s.d14.pmd_reqs.size() == n0 + 2) {
        const auto& r = s.d14.pmd_reqs[n0];
        CHECK_EQ(field(r.first, 31, 16), 0xffffu);
        CHECK_EQ(field(r.first, 14, 12), 2u);
        CHECK_EQ(field(r.first, 7, 6), 1u);
        CHECK_EQ(field(r.first, 2, 0), 1u);
        CHECK_EQ(field(r.second, 30, 20), 557u);
        CHECK_EQ(field(r.second, 18, 8), 810u);
        CHECK_EQ(field(r.second, 6, 4), 7u);
        CHECK_EQ(field(r.second, 2, 0), 2u);
        const auto& q = s.d14.pmd_reqs[n0 + 1];
        CHECK_EQ(field(q.first, 14, 12), 0u);
        CHECK_EQ(field(q.second, 30, 20), 173u);
        CHECK_EQ(field(q.second, 18, 8), 162u);
    }

    // AUX: power request on the XELPDP AUX_CH_CTL, kept in every transfer; DPCD from port A (C10) and TC1 (C20)
    sim::Sink& a = s.sinks[0];
    a.kind = sim::Sink::kDp;
    a.dpcd[0] = 0x12, a.dpcd[1] = 0x14, a.dpcd[2] = 0x84, a.dpcd[3] = 0x01;
    sim::Sink& t = s.sinks[3];
    t.kind = sim::Sink::kDp, t.tc = sim::Sink::kTcDpAlt;
    t.dpcd[0] = 0x14, t.dpcd[1] = 0x1e, t.dpcd[2] = 0x82;
    CHECK(tc_connect(d, kMtlPorts[2], 1));
    for (uint32_t i : {0u, 2u}) {
        const PortInfo& p = kMtlPorts[i];
        aux_power_14(d, p, true);
        uint8_t dpcd[16]{};
        CHECK(intel::dpcd_read(d, aux_ch(d, p), 0, dpcd, sizeof(dpcd)));
        CHECK_EQ(dpcd[0], i ? 0x14u : 0x12u);
        CHECK(s.rd(p.aux) & 1u << 18);
        aux_power_14(d, p, false);
        CHECK(!(s.rd(p.aux) & 1u << 19));
    }
    CHECK(no_errors(s));
}

#ifdef XE_CX0_REF
extern "C" {
void ref_c10_hdmi(unsigned clock, unsigned char* tx, unsigned char* cmn, unsigned char pll[20]);
int ref_c20_hdmi(unsigned clock, int mtl_u, unsigned short tx[3], unsigned short cmn[4], unsigned short mpllb[11]);
unsigned ref_c10_clock(const unsigned char pll[20]);
unsigned ref_c20_clock(const unsigned short tx[3], const unsigned short* mpll, int mpllb);
}

namespace disp14 {

// C10 and C20 PLL states against Linux's own functions (cx0_ref.c): table clocks and the HDMI computation for every
// kHz the tables lack
void cx0_reference(Device& d) {
    using namespace tables;
    uint32_t bad_clock = 0, tables_seen = 0;
    auto c10_tab = [&](const C10Pll* t, size_t n) {
        for (size_t i = 0; i < n; ++i, ++tables_seen) {
            Cx0Pll s;
            for (uint32_t k = 0; k < 20; ++k) s.c10_pll[k] = t[i].pll[k];
            const uint32_t ours = cx0_pll_clock(s), ref = ref_c10_clock(t[i].pll);
            if (ours != ref || ours + 1 < t[i].clock || ours > t[i].clock + 1) ++bad_clock;
        }
    };
    auto c20_tab = [&](const C20Pll* t, size_t n) {
        for (size_t i = 0; i < n; ++i, ++tables_seen) {
            Cx0Pll s;
            s.c10 = false, s.c20_mpllb = t[i].mpllb;
            for (uint32_t k = 0; k < 3; ++k) s.c20_tx[k] = t[i].tx[k];
            for (uint32_t k = 0; k < 11; ++k) s.c20_mpll[k] = t[i].mpll[k];
            const uint32_t ours = cx0_pll_clock(s), ref = ref_c20_clock(t[i].tx, t[i].mpll, t[i].mpllb);
            if (ours != ref || ours + 1 < t[i].clock || ours > t[i].clock + 1) ++bad_clock;
        }
    };
    c10_tab(kMtlC10Dp, sizeof(kMtlC10Dp) / sizeof(kMtlC10Dp[0]));
    c10_tab(kMtlC10Edp, sizeof(kMtlC10Edp) / sizeof(kMtlC10Edp[0]));
    c10_tab(kMtlC10Hdmi, sizeof(kMtlC10Hdmi) / sizeof(kMtlC10Hdmi[0]));
    c20_tab(kMtlC20Dp, sizeof(kMtlC20Dp) / sizeof(kMtlC20Dp[0]));
    c20_tab(kMtlC20Hdmi, sizeof(kMtlC20Hdmi) / sizeof(kMtlC20Hdmi[0]));
    CHECK_EQ(bad_clock, 0u);
    CHECK(tables_seen > 40);

    auto in_c10 = [](uint32_t clock) {
        for (const auto& e : kMtlC10Hdmi)
            if (clock + 1 >= ref_c10_clock(e.pll) && clock <= ref_c10_clock(e.pll) + 1) return true;
        return false;
    };
    auto in_c20 = [](uint32_t clock) {
        for (const auto& e : kMtlC20Hdmi) {
            const uint32_t c = ref_c20_clock(e.tx, e.mpll, e.mpllb);
            if (clock + 1 >= c && clock <= c + 1) return true;
        }
        return false;
    };
    uint32_t c10_bad = 0, c20_bad = 0, computed = 0;
    const uint16_t devid = d.devid;
    for (uint32_t clock = 25175; clock <= 600000; ++clock) {
        Cx0Pll s;
        if (!in_c10(clock)) {
            uint8_t tx = 0, cmn = 0, pll[20];
            ref_c10_hdmi(clock, &tx, &cmn, pll);
            for (uint32_t k = 4; k < 9; ++k) pll[k] = 0; // no SSC (intel_c10pll_update_pll)
            if (!cx0_pll_compute(d, kMtlPorts[0], OutType::kHdmi, false, clock, 4, s) || s.c10_tx != tx || s.c10_cmn != cmn ||
                memcmp(s.c10_pll, pll, 20))
                ++c10_bad;
            ++computed;
        }
        if (!in_c20(clock)) {
            for (const uint16_t id : {uint16_t{0x7d45}, uint16_t{0x7d55}}) { // MTL-U, MTL-H
                d.devid = id;
                uint16_t tx[3], cmn[4], m[11];
                const bool ok = ref_c20_hdmi(clock, id == 0x7d45, tx, cmn, m) == 0;
                if (cx0_pll_compute(d, kMtlPorts[2], OutType::kHdmi, false, clock, 4, s) != ok ||
                    (ok && (!s.c20_mpllb || memcmp(s.c20_tx, tx, sizeof(tx)) || memcmp(s.c20_cmn, cmn, sizeof(cmn)) ||
                            memcmp(s.c20_mpll, m, sizeof(m)) || s.serdes_rate || s.hdmi_rate || s.custom_width)))
                    ++c20_bad;
            }
            ++computed;
        }
    }
    d.devid = devid;
    CHECK_EQ(c10_bad, 0u);
    CHECK_EQ(c20_bad, 0u);
    CHECK(computed > 1000000);
}

} // namespace disp14
#endif

void test_cx0() {
    section("Meteor Lake CX0 PHYs: C10 on port A, C20 on TC1, levels, HDMI against Linux");
    using namespace disp14;
    sim::Sim s(256u << 20);
    s.mtl = true;
    FbDev* fb = probe_mtl(s);
    CHECK(fb != nullptr);
    if (!fb) {
        printf("%s", s.log.c_str());
        return;
    }
    Device& d = dev(fb);
    const PortInfo& a = kMtlPorts[0];
    const PortInfo& tc = kMtlPorts[2];

    // C10 DP HBR from mtl_c10_dp_tables, SSC registers cleared
    Cx0Pll c10;
    CHECK(cx0_pll_compute(d, a, OutType::kDp, false, 270000, 2, c10));
    CHECK(c10.c10 && cx0_pll_clock(c10) == 270000);
    CHECK_EQ(c10.c10_pll[4] | c10.c10_pll[8], 0u);
    CHECK_EQ(c10.c10_pll[0], tables::kMtlC10Dp[1].pll[0]);
    cx0_pll_enable(d, a, c10);
    auto& pa = s.d14.phy[0];
    bool same = true;
    for (uint32_t i = 0; i < 20; ++i) same &= pa.lane[0].reg[0xc00 + i] == c10.c10_pll[i];
    CHECK(same);
    CHECK(pa.lane[0].reg[0xc20] == c10.c10_cmn && pa.lane[0].reg[0xc30] == c10.c10_tx);
    CHECK(pa.programmed && pa.c10_commits >= 1);
    CHECK_EQ(s.rd(0x64030), 270000u);
    CHECK_EQ(s.rd(0x640e0) & (1u << 31 | 1u << 30 | 0xf000 | 1u << 10), 1u << 31 | 1u << 30 | 8u << 12 | 1u << 10);
    CHECK_EQ(s.rd(0x640d8), 0xa000u);
    // two lanes: TX 1 and 2 of PHY lane 0 on, both TX of lane 1 disabled
    CHECK(!(pa.lane[0].reg[0x402] & 0x40) && !(pa.lane[0].reg[0x602] & 0x40));
    CHECK((pa.lane[1].reg[0x402] & 0x40) && (pa.lane[1].reg[0x602] & 0x40));
    CHECK(pa.pd_log.size() == 2 && pa.lane[0].pd == 2 && pa.lane[1].pd == 2);

    // DP levels per lane: pre-cursor, swing, post-cursor overrides, then the override enables
    const uint32_t lv[4] = {0, 5, 0, 0};
    cx0_set_levels(d, a, c10, lv);
    const auto& t = tables::kMtlC10Trans;
    CHECK(pa.lane[0].reg[0xd80] == t[0].pre_cursor && pa.lane[0].reg[0xd81] == t[0].vswing && pa.lane[0].reg[0xd82] == t[0].post_cursor);
    CHECK(pa.lane[0].reg[0xd90] == t[5].pre_cursor && pa.lane[0].reg[0xd91] == t[5].vswing && pa.lane[0].reg[0xd92] == t[5].post_cursor);
    CHECK_EQ(pa.lane[0].reg[0xd71] & 5u, 5u);
    CHECK_EQ(pa.lane[0].reg[0xc23] >> 5, 4u); // TX vboost 4 below HBR2
    CHECK_EQ(pa.lane[0].reg[0xc31] >> 5, 2u); // termination 2

    cx0_pll_disable(d, a);
    CHECK_EQ(pa.lane[0].pd, 9u); // P2PG on C10
    CHECK_EQ(s.rd(0x640e0) & (0xf000 | 1u << 10 | 1u << 31 | 1u << 29), 0u);
    CHECK_EQ(s.rd(0x64030), 0u);

    // C10 HDMI 148.5 MHz from the table: lane skew workaround toggles P0 then P2
    Cx0Pll h10;
    CHECK(cx0_pll_compute(d, a, OutType::kHdmi, false, 148500, 4, h10));
    cx0_pll_enable(d, a, h10);
    CHECK(pa.pd_log.size() >= 3);
    if (pa.pd_log.size() >= 3) {
        const size_t n = pa.pd_log.size();
        CHECK(pa.pd_log[n - 2] == 0 && pa.pd_log[n - 1] == 2);
    }
    const uint32_t hl[4] = {cx0_hdmi_level(a), cx0_hdmi_level(a), cx0_hdmi_level(a), cx0_hdmi_level(a)};
    cx0_set_levels(d, a, h10, hl);
    CHECK_EQ(pa.lane[1].reg[0xd81], t[tables::kMtlC10TransHdmiDefault].vswing);
    CHECK_EQ(pa.lane[0].reg[0xc31] >> 5, 6u);

    // C20 DP HBR2 on TC1, a DP-alt sink with pin assignment C: the B context gets the state while A is active, then
    // the toggle selects it
    s.sinks[3].kind = sim::Sink::kDp, s.sinks[3].tc = sim::Sink::kTcDpAlt;
    CHECK(tc_connect(d, tc, 4));
    CHECK_EQ(s.rd(0x16f200) & 0x70u, 0x70u);
    Cx0Pll c20;
    CHECK(cx0_pll_compute(d, tc, OutType::kDp, false, 540000, 4, c20));
    CHECK(!c20.c10 && cx0_pll_clock(c20) == 540000 && c20.serdes_rate == (0x40 | 2 << 1));
    cx0_pll_enable(d, tc, c20);
    auto& pt = s.d14.phy[3];
    auto ctx_ok = [&](uint32_t c) {
        bool ok = true;
        static constexpr uint16_t kTx[] = {0xcf2e, 0xcf2a}, kCmn[] = {0xcdaa, 0xcda5}, kA[] = {0xccf0, 0xcce5}, kB[] = {0xcb5a, 0xcb4e};
        for (uint32_t i = 0; i < 3; ++i) ok &= pt.sram[kTx[c] - i] == c20.c20_tx[i];
        for (uint32_t i = 0; i < 4; ++i) ok &= pt.sram[kCmn[c] - i] == c20.c20_cmn[i];
        for (uint32_t i = 0; i < (c20.c20_mpllb ? 11u : 10u); ++i) ok &= pt.sram[(c20.c20_mpllb ? kB : kA)[c] - i] == c20.c20_mpll[i];
        return ok;
    };
    CHECK(ctx_ok(1));
    CHECK_EQ(pt.lane[0].reg[0xd00], 0x40u | 2u << 1 | 1u);
    CHECK_EQ(pt.c20_toggles, 1u);
    CHECK_EQ(s.rd(0x16f260) & (1u << 31 | 1u << 30), 1u << 31 | 1u << 30);
    CHECK_EQ(s.rd(0x64330), 540000u);
    cx0_pll_disable(d, tc);
    CHECK_EQ(pt.lane[0].pd, 0xcu); // P4PG on C20
    CHECK(cx0_pll_compute(d, tc, OutType::kDp, false, 810000, 4, c20));
    cx0_pll_enable(d, tc, c20);
    CHECK(ctx_ok(0));
    CHECK_EQ(pt.lane[0].reg[0xd00], 0x40u | 3u << 1);
    CHECK_EQ(pt.c20_toggles, 2u);
    const uint32_t lv20[4] = {9, 9, 9, 9};
    cx0_set_levels(d, tc, c20, lv20);
    CHECK_EQ(pt.lane[1].reg[0xd91], tables::kMtlC20TransDp[9].vswing);
    CHECK_EQ(pt.lane[0].reg[0xc70], 0u); // no C10 message bus access on C20

    // A DP rate missing from the tables fails; HDMI at a computed rate succeeds on both PHYs
    Cx0Pll x;
    CHECK(!cx0_pll_compute(d, a, OutType::kDp, false, 300000, 4, x));
    CHECK(cx0_pll_compute(d, a, OutType::kHdmi, false, 154000, 4, x) && (x.c10_pll[15] >> 3 & 7) == 1);
    CHECK(cx0_pll_compute(d, tc, OutType::kHdmi, false, 154000, 4, x) && x.c20_mpllb);
#ifdef XE_CX0_REF
    cx0_reference(d);
#else
    printf("  SKIP cx0 reference: built without a Linux tree (LINUX)\n");
#endif

    CHECK(no_errors(s));
}

namespace disp14 {

// The pipe A state of a display 14 modeset against the joined MBUS and the SAGV watermark registers
constexpr uint32_t port_reg(uint32_t port, uint32_t a, uint32_t u) { return port < 3 ? a + port * 0x100 : u + (port - 3) * 0x200; }

void check_pipe14(sim::Sim& s, Device& d, uint32_t phys = 1) {
    const Display& ds = *d.disp;
    CHECK_EQ(s.rd(0x4438c) & (1u << 31 | 1u << 30 | 7u << 26), 0xdc000000u); // MBUS joined, 1x4 hashing, no pipe
    CHECK_EQ(s.rd(0x7003c), 0x0103ca4cu);
    for (uint32_t r : {0x45008u, 0x44fe8u, 0x44300u, 0x44304u}) CHECK((s.rd(r) & (1u << 30 | 7u << 16)) == (1u << 30 | 3u << 16));
    CHECK(ds.dbuf_slices == 0xf && ds.ddb_blocks == 4096);
    const uint32_t cur = s.rd(0x7017c), pl = s.rd(0x7027c);
    CHECK_EQ(cur >> 16 & 0x1fff, 4095u);
    CHECK_EQ(pl & 0x1fff, 0u);
    CHECK_EQ((pl >> 16 & 0x1fff) + 1, cur & 0x1fff);
    // levels 0..5 in PLANE_WM, the SAGV level in PLANE_WM_SAGV from level 0 plus the block time; WM0 stays level 0
    CHECK(s.rd(0x70240) & 1u << 31);
    CHECK_EQ(s.rd(0x70240), ds.primary.wm[0]);
    CHECK(ds.primary.wm_sagv & 1u << 31);
    CHECK_EQ(s.rd(0x70258), ds.primary.wm_sagv);
    CHECK((ds.primary.wm_sagv & 0x1fff) >= (ds.primary.wm[0] & 0x1fff));
    CHECK_EQ(s.rd(0x70158), ds.cursor.wm_sagv);
    CHECK_EQ(s.first_write_any(0x700a0), -1); // no CUR_FBC_CTL
    // context latency 0 instead of VBLANK_START, CHICKEN_TRANS moved, PIPE_CHICKEN underrun recovery off
    CHECK_EQ(s.rd(0x6007c), 0u);
    CHECK_EQ(s.rd(0x60010) & 0x1fff, 0u);
    CHECK_EQ(s.rd(0x604e0) & (1u << 15 | 1u << 4), 1u << 15);
    CHECK_EQ(s.first_write_any(0x420c0), -1);
    CHECK(s.rd(0x70038) & 1u << 30);
    CHECK(s.rd(0x70008) & 1u << 31);
    // PM demand: one pipe, the CDCLK and the port clock, one dedicated PHY
    CHECK(!s.d14.pmd_reqs.empty());
    if (!s.d14.pmd_reqs.empty()) {
        const auto& r = s.d14.pmd_reqs.back();
        CHECK_EQ(field(r.first, 7, 6), 1u);
        CHECK_EQ(field(r.first, 5, 4), 3u);
        CHECK_EQ(field(r.first, 2, 0), phys);
        CHECK_EQ(field(r.second, 2, 0), phys + 1);
        CHECK_EQ(field(r.second, 30, 20), (ds.cdclk_khz + 999) / 1000);
        CHECK_EQ(field(r.second, 18, 8), (ds.port_clock + 999) / 1000);
    }
}

// Switching off: DDI buffer idle before D2D, PLL request off, MBUS split, S1 only, no pipe in the PM demand
void check_off14(sim::Sim& s, Device& d, uint32_t port) {
    modeset_off(d);
    CHECK(no_errors(s));
    CHECK(!(s.rd(0x64000 + 0x100 * port) & 1u << 31));
    CHECK((s.rd(port_reg(port, 0x64004, 0x16f200)) & (1u << 29 | 1u << 28 | 1u << 7 | 7u << 4)) == 1u << 7); // TCSS off
    CHECK(!(s.rd(port_reg(port, 0x640e0, 0x16f260)) & (1u << 31 | 1u << 27)));
    CHECK_EQ(s.rd(0x46140), 0u);
    CHECK(!(s.rd(0x70008) & 1u << 31));
    CHECK_EQ(s.rd(0x4438c) & (1u << 31 | 1u << 30 | 7u << 26), 0x1c000000u);
    CHECK(!(s.rd(0x44fe8) & 1u << 30) && !(s.rd(0x44300) & 1u << 30) && !(s.rd(0x44304) & 1u << 30));
    CHECK(s.rd(0x45008) & 1u << 30);
    if (!s.d14.pmd_reqs.empty()) CHECK_EQ(field(s.d14.pmd_reqs.back().first, 7, 6), 0u);
    CHECK(!d.disp->pipe_on);
}

} // namespace disp14

// DP 2560x1440 on port A over the C10 PHY: HBR x4; the second run takes over a pipe the firmware left on
void test_modeset14_dp(bool takeover) {
    section(takeover ? "Meteor Lake modeset: DP on port A after the firmware pipe" : "Meteor Lake modeset: DP 2560x1440 on port A (C10)");
    using namespace disp14;
    sim::Sim s(256u << 20);
    s.mtl = true;
    sim::Sink& k = s.sinks[0];
    k.kind = sim::Sink::kDp;
    k.edid = make_edid(k1440rb, nullptr, false);
    k.dpcd[0] = 0x12, k.dpcd[1] = 0x14, k.dpcd[2] = 0x84, k.dpcd[3] = 0x01, k.dpcd[0xe] = 0;
    if (takeover) { // pipe A, DDI A with D2D and the C10 PLL as the firmware left them
        s.regs[0x70008] = 1u << 31 | 1u << 30;
        s.regs[0x60400] = 1u << 31 | 1u << 27 | 2u << 24 | 3u << 1;
        s.regs[0x64000] = 1u << 31 | 3u << 1;
        s.regs[0x64004] = 1u << 29 | 3u << 1;
        s.regs[0x46140] = 1u << 28;
        s.d14.phy[0].programmed = true;
        s.d14.phy[0].lane[0].pd = s.d14.phy[0].lane[1].pd = 0;
        s.regs[0x640e0] = 1u << 31 | 1u << 29 | 1u << 25 | 1u << 15;
    }
    FbDev* fb = probe_mtl(s);
    CHECK(fb != nullptr);
    if (!fb) {
        printf("%s", s.log.c_str());
        return;
    }
    if (getenv("XE_TEST_LOG")) printf("%s", s.log.c_str());
    Device& d = dev(fb);
    CHECK(no_errors(s));
    CHECK_EQ(has(s.log, "display: switching off the firmware pipe"), takeover);
    CHECK_EQ(fb->width, 2560u);
    CHECK(k.trained);
    CHECK_EQ(k.trained_rate, 270000u);
    CHECK_EQ(k.trained_lanes, 4u);
    CHECK_EQ(s.last_write(0x60540) & (1u << 31 | 7u << 8), 1u << 31 | 3u << 8);
    // DDI A: 4 lanes, 10 bit, D2D up, the PHY out of idle; C10 PLL at the link rate
    CHECK_EQ(s.rd(0x64000), 1u << 31 | 3u << 1);
    CHECK_EQ(s.rd(0x64004) & (1u << 29 | 1u << 28 | 3u << 18 | 1u << 11 | 1u << 7 | 7u << 1), 1u << 29 | 1u << 28 | 3u << 1);
    CHECK_EQ(s.rd(0x64030), 270000u);
    CHECK(s.d14.phy[0].programmed);
    CHECK_EQ(s.rd(0x46140), 1u << 28);
    const uint32_t fc = s.rd(0x60400);
    CHECK_EQ(fc, 1u << 31 | 1u << 27 | 2u << 24 | 1u << 16 | 3u << 1); // +hsync -vsync
    CHECK_EQ(s.rd(0x600a0), 0u);
    // intel_atomic_commit_tail(): PM demand, MBUS join, PLL, DDI buffer, transcoder in this order
    const long pmd = s.first_write(0x45230, 3u << 6, 1u << 6), mbus = s.first_write(0x4438c, 1u << 31, 1u << 31);
    const long pll = s.first_write(0x640e0, 1u << 31, 1u << 31, mbus < 0 ? 0 : mbus);
    const long buf = s.first_write(0x64000, 1u << 31, 1u << 31, pll < 0 ? 0 : pll);
    const long tc = s.first_write(0x70008, 1u << 31, 1u << 31, buf < 0 ? 0 : buf);
    CHECK(pmd >= 0 && mbus > pmd && pll > mbus && buf > pll && tc > buf);
    check_pipe14(s, d);
    CHECK_EQ(d.disp->cdclk_khz, 172800u);

    // Tile4 scanout: PLANE_CTL tiling 5, stride in 128 byte tiles
    PlaneFb t{d.scanout.gtt, 2560 * 4, true};
    CHECK(plane_flip(d, t, false));
    CHECK_EQ(s.rd(0x70180), 0x84001400u);
    CHECK_EQ(s.rd(0x70188), 2560u * 4 / 128);
    CHECK_EQ(s.rd(0x70258), d.disp->wm_tiled_sagv);
    check_off14(s, d, 0);
}

// HDMI 1920x1080 on port B over the C10 PHY: four lanes in TRANS_DDI_FUNC_CTL and DDI_BUF_CTL, HDMI levels
void test_modeset14_hdmi() {
    section("Meteor Lake modeset: HDMI 1920x1080 on port B (C10)");
    using namespace disp14;
    sim::Sim s(256u << 20);
    s.mtl = true;
    s.sinks[1].kind = sim::Sink::kTmds;
    s.sinks[1].edid = make_edid(k1080p, &k720p, true);
    FbDev* fb = probe_mtl(s);
    CHECK(fb != nullptr);
    if (!fb) {
        printf("%s", s.log.c_str());
        return;
    }
    if (getenv("XE_TEST_LOG")) printf("%s", s.log.c_str());
    Device& d = dev(fb);
    CHECK(no_errors(s));
    CHECK(has(s.log, "TMDS sink on port 0x1 HDMI"));
    CHECK_EQ(fb->width, 1920u);
    CHECK_EQ(s.rd(0x64100), 1u << 31 | 3u << 1);
    CHECK_EQ(s.rd(0x64104) & (1u << 29 | 1u << 28 | 1u << 7 | 7u << 1), 1u << 29 | 1u << 28 | 3u << 1);
    CHECK_EQ(s.rd(0x64130), 148500u);
    CHECK(s.d14.phy[1].programmed);
    CHECK_EQ(s.rd(0x46140), 2u << 28);
    CHECK_EQ(s.rd(0x60400), 1u << 31 | 2u << 27 | 0u << 24 | 1u << 17 | 1u << 16 | 3u << 1);
    // HDMI default level of the C10 table in all lanes' VDR override
    const uint8_t* reg = s.d14.phy[1].lane[0].reg.data();
    CHECK(reg[0xd80 + 1] != 0 || reg[0xd90 + 1] != 0);
    check_pipe14(s, d);
    check_off14(s, d, 1);
}

// Type-C ports over C20: DP-alt with pin assignment C (4 lanes) and D (2 lanes, PHY lane 0 only), legacy HDMI, and a
// Thunderbolt sink that is not driven
void test_modeset14_tc(sim::Sink::Tc tc, uint8_t pin, bool hdmi) {
    const bool tbt = tc == sim::Sink::kTcTbt;
    const uint32_t port = tbt ? 6 : hdmi ? 5 : pin == 4 ? 4 : 3, t = port - 3;
    char title[96];
    snprintf(title, sizeof(title), "Meteor Lake modeset: %s on TC%u (C20)",
             tbt ? "Thunderbolt sink" : hdmi ? "legacy HDMI" : pin == 4 ? "DP-alt pin D" : "DP-alt pin C", t + 1);
    section(title);
    using namespace disp14;
    sim::Sim s(256u << 20);
    s.mtl = true;
    sim::Sink& k = s.sinks[port];
    k.kind = hdmi ? sim::Sink::kTmds : sim::Sink::kDp;
    k.tc = tc, k.pin = pin;
    k.edid = hdmi ? make_edid(k1080p, &k720p, true) : make_edid(k1440rb, nullptr, false);
    k.dpcd[0] = 0x12, k.dpcd[1] = 0x14, k.dpcd[2] = 0x84, k.dpcd[3] = 0x01, k.dpcd[0xe] = 0;
    FbDev* fb = probe_mtl(s);
    CHECK(fb != nullptr);
    if (!fb) {
        printf("%s", s.log.c_str());
        return;
    }
    if (getenv("XE_TEST_LOG")) printf("%s", s.log.c_str());
    Device& d = dev(fb);
    CHECK(no_errors(s));
    // detection: legacy pins in SHOTPLUG_CTL_TC, DP-alt and TBT in XELPDP_PORT_HOTPLUG_CTL
    CHECK_EQ(s.rd(0xc4034), 0x8888u);
    for (uint32_t i = 0; i < 4; ++i) CHECK_EQ(s.rd(0x16f270 + 0x200 * i) & 0x44u, 0x44u);
    const uint32_t b1 = port_reg(port, 0x64004, 0x16f200);
    if (tbt) {
        CHECK(has(s.log, "Thunderbolt alt mode on port 0x6 not driven"));
        CHECK(!d.disp->active);
        CHECK_EQ(s.rd(b1) & 0x70u, 0u);
        return;
    }
    const uint32_t lanes = hdmi ? 4 : pin == 4 ? 2 : 4;
    CHECK_EQ(fb->width, hdmi ? 1920u : 2560u);
    if (!hdmi) {
        CHECK(k.trained);
        CHECK_EQ(k.trained_lanes, lanes);
        CHECK_EQ(k.trained_rate, pin == 4 ? 540000u : 270000u);
    }
    // the PHY is owned with TCSS power, no TBT IO; C20 PLL at the port clock; TRANS_CLK_SEL selects PHY F + tc
    CHECK_EQ(s.rd(b1) & (1u << 29 | 1u << 28 | 1u << 11 | 1u << 7 | 7u << 4 | 7u << 1), 1u << 29 | 1u << 28 | 7u << 4 | (lanes == 4 ? 3u : 1u) << 1);
    CHECK_EQ(s.rd(0x64000 + 0x100 * port), 1u << 31 | (lanes == 4 ? 3u : 1u) << 1);
    CHECK_EQ(s.rd(0x64030 + 0x100 * port), hdmi ? 148500u : pin == 4 ? 540000u : 270000u);
    CHECK(s.d14.phy[port].programmed && s.d14.phy[port].c20_toggles >= 1);
    CHECK_EQ(s.rd(0x46140), (port + 3) << 28);
    CHECK_EQ(s.rd(0x60400) >> 27 & 0xf, port + 1);
    CHECK_EQ(d.disp->cx0.owned, pin == 4 && !hdmi ? 1u : 3u);
    CHECK_EQ(d.disp->cx0.dp_alt, !hdmi);
    CHECK_EQ(d.disp->cx0.tc_legacy, hdmi);
    check_pipe14(s, d, 0);
    check_off14(s, d, port);
}
