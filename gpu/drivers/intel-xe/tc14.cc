// Intel Xe display 14 (Meteor Lake) Type-C ports: live status, TCSS power and PHY ownership, pin assignment
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "display.h"

namespace fb::xe {

namespace {

using namespace reg;

constexpr uint32_t kReadyTimeoutUs = 500000, kTcssPowerTimeoutUs = 5000;

// xelpdp_tc_phy_wait_for_tcss_power(): PORT_BUF_CTL1 TCSS power state follows the request (intel_tc.c:1044-1063).
bool tcss_power(Device& d, const PortInfo& p, bool on) {
    d.rmw(port_buf_ctl1(p.port), kTcssPowerRequest, on ? kTcssPowerRequest : 0);
    if (on && !d.wait_for([&] {
            const uint32_t v = d.rd(tcss_ddi_status(p.tc));
            return v != ~0u && (v & kTcssDdiReady); // all ones: the PHY is in TC-cold
        }, kReadyTimeoutUs))
        return d.log("tc: PHY not ready on port ", p.port), false;
    if (!d.wait(port_buf_ctl1(p.port), kTcssPowerState, on ? kTcssPowerState : 0, kTcssPowerTimeoutUs))
        return d.log("tc: TCSS power timeout on port ", p.port), false;
    return true;
}

// mtl_get_max_lane_count(): pin assignment D is two lanes, C and E four (intel_tc.c:291-356).
uint8_t dp_alt_lanes(Device& d, const PortInfo& p) {
    const uint32_t v = d.rd(port_tx_dflexpa1(p.tc));
    if (v == ~0u) return 0;
    switch (v >> dp_pin_shift(p.tc) & 0xf) {
    case 0: return 0;
    case 3:
    case 5: return 4;
    default: return 2;
    }
}

void release(Device& d, const PortInfo& p) {
    d.rmw(port_buf_ctl1(p.port), kTcPhyOwnership, 0);
    (void)tcss_power(d, p, false);
}

} // namespace

PortState& port_state(Device& d, const PortInfo& p) { return disp(d).port_state[static_cast<size_t>(&p - disp(d).ports)]; }

// xelpdp_tc_phy_hpd_live_status(): DP-alt and TBT from PICAINTERRUPT_ISR, the legacy pin from SDEISR. Without a VBT a
// live legacy pin decides that the port is legacy; DP-alt, which the IOM confirms, wins over it.
TcMode tc_live(Device& d, const PortInfo& p) {
    const uint32_t pica = d.rd(kPicaIsr);
    if (pica & pica_dp_alt(p.tc)) return TcMode::kDpAlt;
    if (d.rd(kSdeIsr) & sde_tc_hotplug(p.tc)) return TcMode::kLegacy;
    return pica & pica_tbt(p.tc) ? TcMode::kTbt : TcMode::kDisconnected;
}

// xelpdp_tc_phy_connect(): TCSS power, PHY ownership, pin assignment, then the mode is checked again; Thunderbolt alt
// mode needs the TBT clock path and stays unused (intel_tc.c:1196-1226, 652-686).
bool tc_connect(Device& d, const PortInfo& p, uint32_t lanes) {
    PortState& st = port_state(d, p);
    const TcMode live = tc_live(d, p);
    if (st.mode != TcMode::kDisconnected) {
        if (st.mode == live && st.max_lanes >= lanes && (d.rd(port_buf_ctl1(p.port)) & kTcPhyOwnership)) return true;
        tc_disconnect(d, p);
    }
    if (live == TcMode::kDisconnected) return false;
    if (live == TcMode::kTbt) return d.log("tc: Thunderbolt alt mode on port ", p.port, " not driven"), false;
    if (!tcss_power(d, p, true)) {
        release(d, p);
        return false;
    }
    d.rmw(port_buf_ctl1(p.port), 0, kTcPhyOwnership);
    st.max_lanes = live == TcMode::kLegacy ? 4 : dp_alt_lanes(d, p);
    if (live == TcMode::kDpAlt && (tc_live(d, p) != TcMode::kDpAlt || st.max_lanes < lanes)) {
        d.log("tc: DP-alt lanes ", st.max_lanes, " on port ", p.port);
        release(d, p);
        return false;
    }
    st.mode = live;
    return true;
}

// xelpdp_tc_phy_disconnect(): ownership off, then TCSS power (intel_tc.c:1228-1242).
void tc_disconnect(Device& d, const PortInfo& p) {
    PortState& st = port_state(d, p);
    if (st.mode == TcMode::kDisconnected && !(d.rd(port_buf_ctl1(p.port)) & (kTcPhyOwnership | kTcssPowerRequest))) return;
    release(d, p);
    st.mode = TcMode::kDisconnected;
}

// Per port state; lane reversal as the firmware left it in DDI_BUF_CTL (intel_ddi.c:5418-5419), used in legacy mode.
bool tc_init(Device& d) {
    Display& ds = disp(d);
    if (!ds.port_state.resize(ds.nports)) return false;
    for (uint32_t i = 0; i < ds.nports; ++i) ds.port_state[i].reversal = (d.rd(ddi_buf_ctl(ds.ports[i].port)) & kDdiBufReversal) != 0;
    return true;
}

} // namespace fb::xe
