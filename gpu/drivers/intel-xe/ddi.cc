// Intel Xe (DG1, display 14) DDI ports: combo PHY signal levels, the display 14 port buffer, hotplug and DP link
// training
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "display.h"
#include "xe_tables.h"
#include "drivers/intel-common/combo_phy.h"

namespace fb::xe {

namespace {

using namespace reg;
namespace combo = intel::combo;

const combo::BufTrans* trans_table(OutType t, uint32_t port_clock, uint32_t& n) {
    if (t != OutType::kDp) {
        n = sizeof(combo::kHdmi) / sizeof(combo::kHdmi[0]);
        return combo::kHdmi;
    }
    // dg1_get_combo_buf_trans_dp() (intel_ddi_buf_trans.c:1523-1533)
    if (port_clock > 270000) {
        n = sizeof(tables::kDpTransHbr2Hbr3) / sizeof(tables::kDpTransHbr2Hbr3[0]);
        return tables::kDpTransHbr2Hbr3;
    }
    n = sizeof(tables::kDpTransRbrHbr) / sizeof(tables::kDpTransRbrHbr[0]);
    return tables::kDpTransRbrHbr;
}

// The combo PHY, DDI buffer and DP_TP_CTL of one port and transcoder for intel::dp_link_train()
struct TrainPort {
    Device& d;
    const PortInfo& p;
    uint32_t trans;
    void levels(const intel::DpLink& l) const {
        uint32_t lv[4];
        for (uint32_t ln = 0; ln < 4; ++ln) lv[ln] = combo::dp_level(l.vswing[ln < l.lanes ? ln : 0], l.preemph[ln < l.lanes ? ln : 0]);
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

// Display 14: the CX0 PHY levels follow the port buffer, which DP_TP_CTL pattern 1 precedes
// (mtl_ddi_prepare_link_retrain(), intel_ddi.c:3731-3787).
struct Cx0TrainPort {
    Device& d;
    const PortInfo& p;
    uint32_t trans;
    bool on = false;
    void lv(const intel::DpLink& l, uint32_t* out) const {
        for (uint32_t ln = 0; ln < 4; ++ln) out[ln] = combo::dp_level(l.vswing[ln < l.lanes ? ln : 0], l.preemph[ln < l.lanes ? ln : 0]);
    }
    void levels(const intel::DpLink& l) {
        uint32_t v[4];
        lv(l, v);
        if (on) cx0_set_levels(d, p, disp(d).cx0, v);
    }
    void lanes_up(const intel::DpLink&) {}
    void enable(const intel::DpLink& l) {
        d.wr(dp_tp_ctl(trans), kDpTpEnable | kDpTpPat1 | (l.enhanced ? kDpTpEnhancedFrame : 0));
        (void)d.rd(dp_tp_ctl(trans));
        uint32_t v[4];
        lv(l, v);
        mtl_buf_enable(d, p, l.lanes, v, true);
        on = true;
    }
    void pattern(uint32_t n) {
        static constexpr uint32_t kPat[] = {kDpTpNormal, kDpTpPat1, kDpTpPat2, kDpTpPat3, kDpTpPat4};
        d.rmw(dp_tp_ctl(trans), kDpTpTrainMask, kPat[n]);
    }
};

} // namespace

// icl_combo_phy_set_signal_levels(): 3 Tap Disable set as in icl_ddi_combo_vswing_program() (intel_ddi.c:1168-1283).
void combo_phy_set_levels(Device& d, const PortInfo& p, OutType t, uint32_t port_clock, uint32_t lanes,
                          const uint32_t* levels) {
    uint32_t n = 0;
    const combo::BufTrans* tr = trans_table(t, port_clock, n);
    combo::set_levels(d, p.phy, tr, n, t == OutType::kDp, port_clock, lanes, levels, true);
}

void combo_phy_power_up_lanes(Device& d, const PortInfo& p, uint32_t lanes) { combo::power_up_lanes(d, p.phy, lanes); }

// dg1_hpd_irq_setup(): invert DDI A-D, 250 us filter, enable detection on all four pins (intel_hotplug_irq.c:843-903).
// mtp_hpd_irq_setup() inverts the MTP pins and enables only DDI A/B here (intel_hotplug_irq.c:966-1070); the Type-C
// pins follow with the Type-C ports.
// The Type-C pins sense in SHOTPLUG_CTL_TC (legacy) and XELPDP_PORT_HOTPLUG_CTL (DP-alt, TBT; sticky bits written
// back clear) (xelpdp_pica_hpd_detection_setup(), intel_hotplug_irq.c:982-1126).
void hpd_init(Device& d) {
    d.rmw(kSouthChicken1, 0, d.mtl ? kInvertMtpHpd : kInvertDdiAtoDHpd);
    d.wr(kShpdFilterCnt, kShpdFilter250);
    uint32_t clr = 0, set = 0, tc = 0;
    const Display& ds = disp(d);
    for (uint32_t i = 0; i < ds.nports; ++i) {
        const PortInfo& p = ds.ports[i];
        if (p.tc != 0xff) {
            tc |= shotplug_tc_enable(p.tc);
            d.rmw(port_hotplug_ctl(p.tc), 0, kTbtHotplugEnable | kDpAltHotplugEnable);
            continue;
        }
        clr |= d.mtl ? shotplug_ddi_enable(p.hpd) : 0xfu << (p.hpd * 4), set |= shotplug_ddi_enable(p.hpd);
    }
    d.rmw(kShotplugCtlDdi, clr, set);
    if (tc) d.rmw(kShotplugCtlTc, tc, tc);
}

bool hpd_connected(Device& d, const PortInfo& p) {
    if (p.tc != 0xff) return tc_live(d, p) != TcMode::kDisconnected;
    return (d.rd(kSdeIsr) & sde_ddi_hotplug(p.hpd)) != 0;
}

// Display 14 reports the buffer state in XELPDP_PORT_BUF_CTL1 PHY_IDLE, 10 ms both ways (intel_ddi.c:191-243).
bool mtl_buf_wait(Device& d, const PortInfo& p, bool idle) {
    return d.wait(port_buf_ctl1(p.port), kPortBufPhyIdle, idle ? kPortBufPhyIdle : 0, 10000);
}

// mtl_ddi_enable_d2d() / mtl_ddi_disable_d2d(): the die to die link follows the request in 100 us (intel_ddi.c:2557-3082).
void mtl_d2d(Device& d, const PortInfo& p, bool on) {
    d.rmw(port_buf_ctl1(p.port), kPortBufD2dEnable, on ? kPortBufD2dEnable : 0);
    if (!d.wait(port_buf_ctl1(p.port), kPortBufD2dState, on ? kPortBufD2dState : 0, 100)) d.log("ddi: D2D link timeout on port ", p.port);
}

// D2D, signal levels, port width and the 10 bit data width, then DDI_BUF_CTL; HDMI leaves the data width alone
// (mtl_port_buf_ctl_program(), intel_ddi_enable_hdmi(), mtl_ddi_prepare_link_retrain(); intel_ddi.c:2588, 3426-3500, 3731-3787).
void mtl_buf_enable(Device& d, const PortInfo& p, uint32_t lanes, const uint32_t* levels, bool dp) {
    mtl_d2d(d, p, true);
    cx0_set_levels(d, p, disp(d).cx0, levels);
    d.rmw(port_buf_ctl1(p.port), kPortBufWidthMask | (dp ? kPortBufDataWidthMask : 0), ddi_port_width(lanes));
    d.wr(ddi_buf_ctl(p.port), kDdiBufEnable | ddi_port_width(lanes) | (disp(d).cx0.reversal ? kDdiBufReversal : 0));
    (void)d.rd(ddi_buf_ctl(p.port));
    if (!mtl_buf_wait(d, p, false)) d.log("ddi: DDI buffer did not become active on port ", p.port);
}

bool dp_link_train(Device& d, Output& o, uint32_t trans) {
    if (d.mtl) {
        Cx0TrainPort port{d, *o.port, trans};
        return intel::dp_link_train(d, aux_ch(d, *o.port), o.dp, port);
    }
    TrainPort port{d, *o.port, trans};
    return intel::dp_link_train(d, aux_ch(d, *o.port), o.dp, port);
}

} // namespace fb::xe
