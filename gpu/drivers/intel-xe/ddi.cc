// Intel Xe (DG1) DDI ports: combo PHY signal levels, hotplug and DP link training
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "display.h"
#include "xe_tables.h"

namespace fb::xe {

namespace {

using namespace reg;

const tables::ComboBufTrans* trans_table(OutType t, uint32_t port_clock, uint32_t& n) {
    if (t != OutType::kDp) {
        n = sizeof(tables::kHdmiTrans) / sizeof(tables::kHdmiTrans[0]);
        return tables::kHdmiTrans;
    }
    // dg1_get_combo_buf_trans_dp() (intel_ddi_buf_trans.c:1523-1533)
    if (port_clock > 270000) {
        n = sizeof(tables::kDpTransHbr2Hbr3) / sizeof(tables::kDpTransHbr2Hbr3[0]);
        return tables::kDpTransHbr2Hbr3;
    }
    n = sizeof(tables::kDpTransRbrHbr) / sizeof(tables::kDpTransRbrHbr[0]);
    return tables::kDpTransRbrHbr;
}

// icl_combo_phy_loadgen_select() (intel_ddi.c:1157-1166).
uint32_t loadgen(uint32_t port_clock, uint32_t lanes, uint32_t ln) {
    if (port_clock > 600000) return 0;
    if (lanes == 4) return ln >= 1 ? kTxLoadgenSelect : 0;
    return ln == 1 || ln == 2 ? kTxLoadgenSelect : 0;
}

// index_to_dp_signal_levels[] order (intel_ddi.c:94-105): swing 0..3 with pre-emphasis 3..0 remaining.
uint32_t dp_level(uint8_t vs, uint8_t pe) {
    static constexpr uint8_t kBase[] = {0, 4, 7, 9};
    return kBase[vs] + pe;
}

uint32_t phy_reg(const PortInfo& p, uint32_t off) { return combo_phy_base(p.phy) + off; }

// The combo PHY, DDI buffer and DP_TP_CTL of one port and transcoder for intel::dp_link_train()
struct TrainPort {
    Device& d;
    const PortInfo& p;
    uint32_t trans;
    void levels(const intel::DpLink& l) const {
        uint32_t lv[4];
        for (uint32_t ln = 0; ln < 4; ++ln) lv[ln] = dp_level(l.vswing[ln < l.lanes ? ln : 0], l.preemph[ln < l.lanes ? ln : 0]);
        combo_phy_set_levels(d, p, OutType::kDp, l.rate, l.lanes, lv);
    }
    void lanes_up(const intel::DpLink& l) const { combo_phy_power_up_lanes(d, p, l.lanes); }
    // intel_ddi_prepare_link_retrain(): DP_TP_CTL with pattern 1, then the DDI buffer
    void enable(const intel::DpLink& l) const {
        d.wr(dp_tp_ctl(trans), kDpTpEnable | kDpTpPat1 | (l.enhanced ? kDpTpEnhancedFrame : 0));
        (void)d.rd(dp_tp_ctl(trans));
        d.wr(ddi_buf_ctl(p.port), kDdiBufEnable | ddi_port_width(l.lanes));
        (void)d.rd(ddi_buf_ctl(p.port));
        if (!d.wait(ddi_buf_ctl(p.port), kDdiBufIsIdle, 0, 10000)) d.log("dp: DDI buffer still idle");
    }
    void pattern(uint32_t n) const {
        static constexpr uint32_t kPat[] = {kDpTpNormal, kDpTpPat1, kDpTpPat2, kDpTpPat3, kDpTpPat4};
        d.rmw(dp_tp_ctl(trans), kDpTpTrainMask, kPat[n]);
    }
};

} // namespace

// icl_combo_phy_set_signal_levels() with icl_ddi_combo_vswing_program() (intel_ddi.c:1168-1283).
void combo_phy_set_levels(Device& d, const PortInfo& p, OutType t, uint32_t port_clock, uint32_t lanes,
                          const uint32_t* levels) {
    uint32_t n = 0;
    const tables::ComboBufTrans* tr = trans_table(t, port_clock, n);
    uint32_t v = d.rd(phy_reg(p, kPhyPcsDw1Ln0));
    v = t == OutType::kDp ? v | kCommonKeeperEn : v & ~kCommonKeeperEn;
    d.wr(phy_reg(p, kPhyPcsDw1Grp), v);
    for (uint32_t ln = 0; ln < 4; ++ln)
        d.rmw(phy_reg(p, phy_tx_ln(ln) + 4 * 4), kTxLoadgenSelect, loadgen(port_clock, lanes, ln));
    d.rmw(phy_reg(p, kPhyClDw5), 0, kSusClockConfig);
    d.wr(phy_reg(p, kPhyTxGrp + 5 * 4), d.rd(phy_reg(p, phy_tx_ln(0) + 5 * 4)) & ~kTxTrainingEn);

    v = d.rd(phy_reg(p, phy_tx_ln(0) + 5 * 4));
    v &= ~(7u << kTxScalingModeShift | 7u << kTxRtermShift | kTxCoeffPolarity | kTxCursorProgram | kTxTap2Dis | kTxTap3Dis);
    v |= 2u << kTxScalingModeShift | 6u << kTxRtermShift | kTxTap3Dis;
    d.wr(phy_reg(p, kPhyTxGrp + 5 * 4), v);
    for (uint32_t ln = 0; ln < 4; ++ln) {
        const tables::ComboBufTrans& e = tr[levels[ln] < n ? levels[ln] : n - 1];
        d.rmw(phy_reg(p, phy_tx_ln(ln) + 2 * 4), kTxSwingUpper | 7u << kTxSwingLowerShift | kTxRcompScalarMask,
              (e.dw2_swing_sel >> 3 ? kTxSwingUpper : 0) | (e.dw2_swing_sel & 7u) << kTxSwingLowerShift | 0x98);
    }
    for (uint32_t ln = 0; ln < 4; ++ln) { // per lane: a GRP write would overwrite the loadgen selection
        const tables::ComboBufTrans& e = tr[levels[ln] < n ? levels[ln] : n - 1];
        d.rmw(phy_reg(p, phy_tx_ln(ln) + 4 * 4), 0x3fu << kTxPostCursor1Shift | 0x3fu << kTxPostCursor2Shift | 0x3f,
              uint32_t{e.dw4_post_cursor_1} << kTxPostCursor1Shift | uint32_t{e.dw4_post_cursor_2} << kTxPostCursor2Shift |
                  e.dw4_cursor_coeff);
    }
    for (uint32_t ln = 0; ln < 4; ++ln) {
        const tables::ComboBufTrans& e = tr[levels[ln] < n ? levels[ln] : n - 1];
        d.rmw(phy_reg(p, phy_tx_ln(ln) + 7 * 4), kTxNScalarMask, uint32_t{e.dw7_n_scalar} << kTxNScalarShift);
    }
    d.wr(phy_reg(p, kPhyTxGrp + 5 * 4), d.rd(phy_reg(p, phy_tx_ln(0) + 5 * 4)) | kTxTrainingEn);
}

// intel_combo_phy_power_up_lanes() without lane reversal (intel_combo_phy.c:260-307).
void combo_phy_power_up_lanes(Device& d, const PortInfo& p, uint32_t lanes) {
    const uint32_t mask = lanes == 1 ? 0xeu : lanes == 2 ? 0xcu : 0;
    d.rmw(phy_reg(p, kPhyClDw10), 0xfu << 4, mask << 4);
}

// dg1_hpd_irq_setup(): invert DDI A-D, 250 us filter, enable detection on all four pins (intel_hotplug_irq.c:843-903).
void hpd_init(Device& d) {
    d.rmw(kSouthChicken1, 0, kInvertDdiAtoDHpd);
    d.wr(kShpdFilterCnt, kShpdFilter250);
    uint32_t clr = 0, set = 0;
    for (const PortInfo& p : kPorts) clr |= 0xfu << (p.hpd * 4), set |= shotplug_ddi_enable(p.hpd);
    d.rmw(kShotplugCtlDdi, clr, set);
}

bool hpd_connected(Device& d, const PortInfo& p) { return (d.rd(kSdeIsr) & sde_ddi_hotplug(p.hpd)) != 0; }

bool dp_link_train(Device& d, Output& o, uint32_t trans) {
    TrainPort port{d, *o.port, trans};
    return intel::dp_link_train(d, aux_ch(*o.port), o.dp, port);
}

} // namespace fb::xe
