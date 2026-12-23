// Intel Xe (DG1) display engine state: ports, PLLs, CDCLK, outputs, pipe A and its planes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "xe.h"
#include "regs.h"
#include "drivers/common/mode.h"
#include "core/mem.h"

namespace fb::xe {

using modes::ModeTiming;

enum class PhyKind : uint8_t { kCombo, kC10, kC20 };

// One DDI with its PHY, AUX channel and DDC pin.
struct PortInfo {
    uint8_t port;  // PORT_* enum value: register index of DDI_BUF_CTL, AUX, TRANS_DDI_FUNC_CTL port select
    uint8_t phy;   // PHY A.. (combo PHY on DG1); display 14 TC ports are PHY F..I (intel_display.c:1873-1878)
    uint8_t pll0;  // DG1: first of the two DPLLs the PHY may use (intel_dpll_mgr.c:3386-3395)
    uint8_t ddc;   // GMBUS pin
    uint8_t hpd;   // SDE hotplug pin index
    char name;
    PhyKind kind = PhyKind::kCombo;
    uint8_t tc = 0xff;    // Type-C port index, 0xff for a dedicated PHY
    uint32_t aux = 0;     // AUX_CH_CTL register, the five data registers follow
};
// DG1 ports A, B, TC1 (= D) and TC2 (= E); all four PHYs are combo PHYs (intel_display_device.c:1047-1057), the DDC pin
// is phy + 1 (intel_hdmi.c:2942-2945), the AUX channel follows the port.
inline constexpr PortInfo kPorts[] = {
    {0, 0, 0, 1, 0, 'A', PhyKind::kCombo, 0xff, 0x64010},
    {1, 1, 0, 2, 1, 'B', PhyKind::kCombo, 0xff, 0x64110},
    {3, 2, 2, 3, 2, 'D', PhyKind::kCombo, 0xff, 0x64310},
    {4, 3, 2, 4, 3, 'E', PhyKind::kCombo, 0xff, 0x64410},
};
// Display 14 (MTL): C10 PHYs on A and B, C20 PHYs on TC1..TC4 (intel_cx0_phy.c intel_encoder_is_c10phy). DDC pins
// GMBUS_PIN_1_BXT + port and GMBUS_PIN_9_TC1_ICP + tc (intel_hdmi.c icl_encoder_to_ddc_pin), AUX channels at
// XELPDP_DP_AUX_CH_CTL (intel_dp_aux_regs.h:35-45).
inline constexpr PortInfo kMtlPorts[] = {
    {0, 0, 0, 1, 0, 'A', PhyKind::kC10, 0xff, 0x64010},
    {1, 1, 0, 2, 1, 'B', PhyKind::kC10, 0xff, 0x64110},
    {3, 5, 0, 9, 4, 'D', PhyKind::kC20, 0, 0x16f210},
    {4, 6, 0, 10, 5, 'E', PhyKind::kC20, 1, 0x16f410},
    {5, 7, 0, 11, 6, 'F', PhyKind::kC20, 2, 0x16f610},
    {6, 8, 0, 12, 7, 'G', PhyKind::kC20, 3, 0x16f810},
};

enum class OutType : uint8_t { kNone, kHdmi, kDvi, kDp };

struct PllState {
    uint32_t cfgcr0 = 0, cfgcr1 = 0;
};

// Display 14 port PLL: C10 register bytes or C20 SRAM words plus the vendor rate fields (intel_cx0_phy.c)
struct Cx0Pll {
    bool c10 = true, dp = true, edp = false, ssc = false;
    bool reversal = false, dp_alt = false, tc_legacy = false; // port state: lane reversal, Type-C mode
    uint8_t owned = 3;                                        // PHY lanes owned by display (bit 0 lane 0, bit 1 lane 1)
    uint32_t port_clock = 0, lanes = 0;
    uint8_t c10_pll[20]{}, c10_cmn = 0, c10_tx = 0;
    uint16_t c20_tx[3]{}, c20_cmn[4]{}, c20_mpll[11]{};
    bool c20_mpllb = false;
    uint8_t serdes_rate = 0, hdmi_rate = 0, custom_width = 0;
};

// XELPDP_INITIATE_PMDEMAND_REQUEST fields (intel_pmdemand.c intel_pmdemand_params)
struct Pmdemand {
    uint32_t qclk_gv_bw = 0, voltage = 0, qclk_gv_index = 0, phys = 0, pipes = 0, dbufs = 0;
    uint32_t cdclk_mhz = 0, ddiclk_mhz = 0, scalers = 0, plls = 0;
};

struct DpLink {
    uint8_t dpcd[16]{};      // DPCD receiver capabilities 0x000-0x00f
    uint32_t rate = 0;        // link symbol clock kHz (162000, 270000, 540000, 810000)
    uint32_t lanes = 0;
    uint8_t vswing[4]{}, preemph[4]{};
    bool enhanced = false;
};

// Display 14 Type-C port mode (intel_tc.c TC_PORT_*); Thunderbolt alt mode is not driven
enum class TcMode : uint8_t { kDisconnected, kTbt, kDpAlt, kLegacy };

// Per port state that outlives detection: Type-C mode and lanes, lane reversal the firmware set up
struct PortState {
    TcMode mode = TcMode::kDisconnected;
    uint8_t max_lanes = 4;
    bool reversal = false;
};

struct Output {
    const PortInfo* port = nullptr;
    OutType type = OutType::kNone;
    modes::EdidInfo edid;
    DpLink dp;
    uint32_t max_clock = 0; // kHz: TMDS limit for HDMI/DVI, max link rate x lanes data rate for DP
};

struct DpMn {
    uint32_t data_m = 0, data_n = 0, link_m = 0, link_n = 0, tu = 0;
};

struct Plane {
    Mem mem;            // LMEM + GGTT mapping
    uint32_t ddb_start = 0, ddb_end = 0; // DBUF blocks, end exclusive
    uint32_t wm[8]{};   // PLANE_WM / CUR_WM level values
    uint32_t wm_trans = 0;
    uint32_t wm_sagv = 0; // display 14 PLANE_WM_SAGV / CUR_WM_SAGV
};

// What the primary plane shows: linear rows or Y tiles
struct PlaneFb {
    uint64_t gtt = 0;
    uint32_t pitch = 0;
    bool tiled_y = false;
};

// Output per port of the device's port table, allocated once at display init.
class Outputs {
public:
    Outputs() = default;
    Outputs(const Outputs&) = delete;
    Outputs& operator=(const Outputs&) = delete;
    ~Outputs() {
        for (uint32_t i = 0; i < n_; ++i) p_[i].~Output();
        usr::free(p_);
    }
    bool init(uint32_t n) {
        p_ = static_cast<Output*>(usr::malloc(n * sizeof(Output)));
        if (!p_) return false;
        for (uint32_t i = 0; i < n; ++i) new (&p_[i]) Output();
        n_ = n;
        return true;
    }
    uint32_t size() const { return n_; }
    Output& operator[](uint32_t i) { return p_[i]; }

private:
    Output* p_ = nullptr;
    uint32_t n_ = 0;
};

struct Display {
    uint32_t ref_khz = 0;      // CDCLK / DPLL reference (DSSM)
    uint32_t cdclk_khz = 0, cdclk_vco = 0, voltage = 0;
    uint16_t cdclk_waveform = 0; // display 14 CDCLK squash waveform, 0 = squasher off
    bool core_ok = false;
    const PortInfo* ports = kPorts;
    uint32_t nports = sizeof(kPorts) / sizeof(kPorts[0]);
    Outputs outputs;           // per ports entry, type kNone if nothing answered
    Pmdemand pmd;              // display 14: parameters of the last PM demand request
    uint8_t dram_type = 0, dram_channels = 0, qgv_points = 0; // display 14 MEM_SS_INFO
    uint32_t dbuf_slices = 0;  // display 14 powered DBUF slices
    Cx0Pll cx0;                // display 14 PLL state of the active port
    Pmdemand pmd_next;         // display 14 PM demand of the modeset in progress
    gpu::Vec<PortState> port_state; // display 14, one per ports[] entry
    uint32_t ddb_blocks = 2048; // DDB of pipe A: DG1 2048, display 14 joined MBUS 4096
    Output* active = nullptr;
    uint32_t pll = 0;          // DPLL id driving the active port
    PllState pll_state;
    uint32_t port_clock = 0;   // kHz: TMDS character rate or DP link rate
    ModeTiming mode;
    bool pipe_on = false;
    uint32_t mem_latency_us[8]{}; // WM latency per level from pcode, 0 = level unusable
    uint32_t wm_levels = 0;
    uint32_t sagv_block_us = 0;
    bool hw_sagv_wm = false; // HAS_HW_SAGV_WM: six levels, separate SAGV registers, 255 lines
    Plane primary, cursor;
    uint32_t wm_tiled[8]{}; // PLANE_WM for Y tiles (Tile4 on display 14)
    uint32_t wm_tiled_sagv = 0;
    PlaneFb shown;
    uint64_t fb_gtt = 0;       // GGTT address of FbDev::pixels (offset 0 of the gpu-srv pool)
    uint32_t cur_hot_x = 0, cur_hot_y = 0;
    bool cur_visible = false;
};

// dpll.cc: pure computations, then programming.
bool wrpll_calc(uint32_t port_clock, uint32_t ref_khz, PllState& out);
bool dp_pll_calc(uint32_t link_rate, uint32_t ref_khz, PllState& out);
uint32_t pll_freq(const PllState& s, uint32_t ref_khz); // port clock in kHz
bool dpll_enable(Device& d, uint32_t pll, const PllState& s);
void dpll_disable(Device& d, uint32_t pll);
void ddi_clock_enable(Device& d, uint32_t phy, uint32_t pll);
void ddi_clock_disable(Device& d, uint32_t phy);

// disp_core.cc
bool display_core_init(Device& d);
void dc_states_off(Device& d);
bool power_well_enable(Device& d, uint32_t ctl, uint32_t idx, uint32_t fuse_pg);
void power_well_disable(Device& d, uint32_t ctl, uint32_t idx);
bool cdclk_set(Device& d, uint32_t min_khz);
uint32_t cdclk_for_pixclk(uint32_t pixel_khz);
void combo_phy_init(Device& d);

// disp14.cc: display version 14 core
bool display_core_init_14(Device& d);
bool cdclk_set_14(Device& d, uint32_t min_khz);
// cdclk_khz/slices 0: the current CDCLK and DBUF slices
Pmdemand pmdemand_for(Device& d, uint32_t pipes, uint32_t port_clock, bool dedicated_phy, uint32_t cdclk_khz = 0,
                      uint32_t slices = 0);
uint32_t cdclk_pick_14(const Device& d, uint32_t min_khz);
void mbus_join_14(Device& d, bool join);
bool pmdemand_program(Device& d, const Pmdemand& next, bool pre);
void aux_power_14(Device& d, const PortInfo& p, bool on);
void wm_read_latency_14(Device& d);

// cx0.cc: display version 14 C10/C20 PHYs
bool cx0_pll_compute(Device& d, const PortInfo& p, OutType t, bool edp, uint32_t port_clock, uint32_t lanes, Cx0Pll& s);
uint32_t cx0_pll_clock(const Cx0Pll& s);
void cx0_pll_enable(Device& d, const PortInfo& p, const Cx0Pll& s);
void cx0_pll_disable(Device& d, const PortInfo& p);
uint32_t cx0_hdmi_level(const PortInfo& p);
void cx0_set_levels(Device& d, const PortInfo& p, const Cx0Pll& s, const uint32_t* levels);

// ddi.cc
void combo_phy_set_levels(Device& d, const PortInfo& p, OutType t, uint32_t port_clock, uint32_t lanes,
                          const uint32_t* levels);
void combo_phy_power_up_lanes(Device& d, const PortInfo& p, uint32_t lanes);
bool dp_sink_power_on(Device& d, const PortInfo& p);
uint32_t dp_required_rate(uint32_t pixel_khz, uint32_t hdisplay, uint32_t lanes, uint32_t bpp);
void dp_m_n(uint32_t pixel_khz, uint32_t bpp, uint32_t lanes, uint32_t rate, DpMn& out);
bool mtl_buf_wait(Device& d, const PortInfo& p, bool idle);
void mtl_d2d(Device& d, const PortInfo& p, bool on);
void mtl_buf_enable(Device& d, const PortInfo& p, uint32_t lanes, const uint32_t* levels, bool dp);
bool hpd_connected(Device& d, const PortInfo& p);
void hpd_init(Device& d);
bool aux_xfer(Device& d, const PortInfo& p, const uint8_t* tx, uint32_t tx_len, uint8_t* rx, uint32_t& rx_len);
bool dpcd_read(Device& d, const PortInfo& p, uint32_t addr, uint8_t* buf, uint32_t len);
bool dpcd_write(Device& d, const PortInfo& p, uint32_t addr, const uint8_t* buf, uint32_t len);
bool aux_edid(Device& d, const PortInfo& p, gpu::Vec<uint8_t>& out);
bool dp_link_train(Device& d, Output& o, uint32_t trans);

// gmbus.cc
bool gmbus_edid(Device& d, uint32_t pin, gpu::Vec<uint8_t>& out);

// modeset.cc
bool modeset(Device& d, Output& o, const ModeTiming& m);
void modeset_off(Device& d);
void modeset_takeover(Device& d);
// tc14.cc: display 14 Type-C ports
TcMode tc_live(Device& d, const PortInfo& p);
bool tc_connect(Device& d, const PortInfo& p, uint32_t lanes);
void tc_disconnect(Device& d, const PortInfo& p);
bool tc_init(Device& d);
PortState& port_state(Device& d, const PortInfo& p);
bool plane_enable(Device& d, const PlaneFb& fb);
bool plane_flip(Device& d, const PlaneFb& fb, bool vsync);
bool cursor_update(Device& d, int32_t x, int32_t y, bool visible);
void wm_read_latency(Device& d);

inline Display& disp(Device& d) { return *d.disp; }
inline const Display& disp(const Device& d) { return *d.disp; }

} // namespace fb::xe
