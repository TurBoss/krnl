// Intel Sandy Bridge to Haswell display connectors: sinks over GMBUS, their EDID and the modes for gpu-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-common/ddi.h"
#include "drivers/intel-common/dp_aux.h"
#include "drivers/intel-common/gmbus.h"
#include "gen6.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

// intel_hdmi_source_max_tmds_clock(), hdmi_port_clock_limit() without an HDMI block, PCH DPLL dot limit
constexpr uint32_t kHdmiMaxSnb = 225000, kHdmiMaxHsw = 300000, kDviMax = 165000, kDacMax = 350000;
constexpr uint32_t kDpMaxRateSnb = 270000, kDpMaxRateHsw = 540000, kDpMaxRateUlx = 270000;
// Haswell: CRT DAC 180 MHz (PRM "Maximum Port Link Rate") and what 2 FDI lanes carry with 5 % spread headroom
constexpr uint32_t kFdiMaxHsw = 2 * 270000 * 8 * 20 / (24 * 21), kCrtMaxHsw = kFdiMaxHsw < 180000 ? kFdiMaxHsw : 180000;
constexpr uint32_t kDotMaxPch = 350000; // PCH DPLL

// AUX send bits: 400 us timeout, the PRM default precharge (DP A 3, PCH 5 times 2 us), the 2 MHz bit clock divider
constexpr uint32_t kAuxPrechargeA = 3u << 16, kAuxPrechargePch = 5u << 16;
constexpr uint32_t kCdclkSnbMhz = 400; // fixed on Sandy and Ivy Bridge, the input of the DP A divider

// GMBUS pin pairs (PRM GMBUS0): 2 analog, 3 LVDS, 4 port C, 5 port B, 6 port D
constexpr uint8_t kDdcPin[] = {0, 5, 4, 6, 0, 2, 3};
static_assert(sizeof(kDdcPin) == static_cast<uint32_t>(Port::kCount));

bool parse_edid(Output& o, gpu::Vec<uint8_t>& raw) {
    return raw.size() >= 128 && modes::edid_parse(raw.data(), raw.size(), o.edid) && o.edid.valid;
}

constexpr uint32_t bit(Port p) { return 1u << static_cast<uint32_t>(p); }

// Sandy and Ivy Bridge: the straps of the CPU eDP and the PCH ports, as intel_setup_outputs() reads them
uint32_t cpt_connectors(const Device& d, uint32_t& dp) {
    uint32_t m = bit(Port::kCrt);
    dp = d.rd(reg::kDpA) & reg::kPortDetected ? bit(Port::kA) : 0;
    if (d.rd(reg::kPchLvds) & reg::kLvdsDetected) m |= bit(Port::kLvds);
    if (d.rd(reg::kPchHdmiB) & reg::kPortDetected) m |= bit(Port::kB);
    if (d.rd(reg::kPchHdmiC) & reg::kPortDetected) m |= bit(Port::kC);
    if (d.rd(reg::kPchHdmiD) & reg::kPortDetected) m |= bit(Port::kD);
    for (uint32_t p = static_cast<uint32_t>(Port::kB); p <= static_cast<uint32_t>(Port::kD); ++p)
        if (d.rd(pch_dp(static_cast<Port>(p))) & reg::kPortDetected) dp |= 1u << p;
    return m | dp;
}

// PP_ON_DELAYS 31:30: LVDS, DP A, DP C or DP D
Port pps_port(const Device& d) {
    static constexpr Port kSel[] = {Port::kLvds, Port::kA, Port::kC, Port::kD};
    return kSel[d.rd(reg::kPpOnDelays) >> 30];
}

intel::AuxCh aux_ch(const Device& d, Port p) {
    namespace ddi = intel::ddi;
    if (d.hsw() && p == Port::kA) return {ddi::aux_ctl(0), ddi::aux_send(hsw_cdclk(d))};
    if (d.hsw()) return {ddi::aux_ctl(static_cast<uint32_t>(p)), ddi::aux_send(d.disp.pch == Pch::kLpt ? ddi::kRawLptHKhz : ddi::kRawLptLpKhz)};
    if (p == Port::kA) return {reg::kAuxDpA, kAuxPrechargeA | (kCdclkSnbMhz + 1) / 2};
    const uint32_t raw = d.rd(reg::kRawclkFreq) & 0x3ff;
    return {reg::kAuxPchB + (static_cast<uint32_t>(p) - 1) * reg::kPchPortStride, kAuxPrechargePch | ((raw ? raw : 125) + 1) / 2};
}

bool detect_dp(Device& d, Port p, Output& o) {
    const bool edp = p == Port::kA || p == d.disp.pps_port;
    o.aux = aux_ch(d, p);
    const bool vdd = edp && panel_vdd(d, true);
    const auto dpcd = [&] { return intel::dpcd_read(d, o.aux, 0x000, o.dp.dpcd, sizeof(o.dp.dpcd)) && o.dp.dpcd[0] && o.dp.dpcd[1]; };
    bool ok = dpcd();
    if (!ok && d.hsw() && p != Port::kA && d.disp.pch == Pch::kLpt) // the PRM's second divider of the 125 MHz raw clock
        o.aux.send = intel::ddi::aux_send_div(intel::ddi::kAuxDivLptHRetry), ok = dpcd();
    gpu::Vec<uint8_t> raw;
    if (ok && intel::aux_edid(d, o.aux, raw)) (void)parse_edid(o, raw);
    if (vdd) (void)panel_vdd(d, false);
    if (!ok) return false;
    o.sink = edp ? Sink::kEdp : Sink::kDp;
    o.dp.enhanced = (o.dp.dpcd[2] & 0x80) != 0;
    const uint32_t max_rate = !d.hsw() ? kDpMaxRateSnb : d.ulx() ? kDpMaxRateUlx : kDpMaxRateHsw;
    // DDI A has 4 lanes only with the lane capability control taking those of DDI E
    const uint32_t max_lanes = d.hsw() && p == Port::kA && !(d.rd(intel::ddi::buf_ctl(0)) & intel::ddi::kBufLaneCapA) ? 2 : 4;
    o.dp.rate = o.dp.dpcd[1] * 27000u < max_rate ? o.dp.dpcd[1] * 27000u : max_rate;
    o.dp.lanes = (o.dp.dpcd[2] & 0x1f) < max_lanes ? o.dp.dpcd[2] & 0x1f : max_lanes;
    o.max_clock = o.dp.rate * o.dp.lanes / 3; // 24 bpp over 8b/10b lanes
    d.log("display: DP sink on port ", static_cast<uint32_t>(p), " DPCD rev ", o.dp.dpcd[0]);
    return true;
}

// Haswell: DDI A from its "init display detected" strap (DDI_BUF_CTL_A bit 0), B to D from the PCH fuses, any of them
// DP; the analog port goes through FDI on Lynx Point H only
uint32_t lpt_connectors(const Device& d, uint32_t& dp) {
    const uint32_t strap = d.rd(reg::kSfuseStrap);
    const bool h = d.disp.pch == Pch::kLpt;
    dp = (d.rd(intel::ddi::buf_ctl(0)) & 1 ? bit(Port::kA) : 0) | (strap & reg::kStrapDdiB ? bit(Port::kB) : 0) |
         (strap & reg::kStrapDdiC ? bit(Port::kC) : 0) | (h && strap & reg::kStrapDdiD ? bit(Port::kD) : 0);
    return dp | (h && !(strap & reg::kStrapCrtDisabled) ? bit(Port::kCrt) : 0);
}

bool detect_gmbus(Device& d, Port p, Output& o) {
    gpu::Vec<uint8_t> raw;
    o.ddc = kDdcPin[static_cast<uint32_t>(p)];
    if (!o.ddc || !intel::gmbus_edid(d, intel::kGmbusPch, o.ddc, raw) || !parse_edid(o, raw)) return false;
    if (p == Port::kLvds) o.sink = Sink::kLvds, o.max_clock = kDacMax;
    else if (p == Port::kCrt) {
        if (o.edid.digital) return false; // a DVI-D sink on a DVI-I connector
        o.sink = Sink::kVga, o.max_clock = d.hsw() ? kCrtMaxHsw : kDacMax;
    } else {
        if (!o.edid.digital) return false;
        o.sink = o.edid.hdmi ? Sink::kHdmi : Sink::kDvi;
        o.max_clock = !o.edid.hdmi ? kDviMax : d.hsw() ? kHdmiMaxHsw : kHdmiMaxSnb;
    }
    d.log("display: EDID on GMBUS pin ", o.ddc, " modes ", o.edid.modes.size());
    return true;
}

// The port that feeds the pipe the firmware lit
bool lit_port(const Device& d, Port& p) {
    if (d.hsw()) {
        if (d.disp.trans == reg::kTransEdp) return p = Port::kA, true;
        const uint32_t sel = d.rd(reg::kDdiFuncCtl + d.disp.trans) >> 28 & 7; // DDI E is the FDI to the PCH DAC
        return sel <= 4 ? (p = sel == 4 ? Port::kCrt : static_cast<Port>(sel), true) : false;
    }
    return pipe_port(d, d.disp.pipe / reg::kPipeStride, p);
}

abi::DrmModeInfo mode_info(const modes::ModeTiming& t) {
    abi::DrmModeInfo m{};
    m.width = t.hdisplay, m.height = t.vdisplay, m.refresh_hz = modes::mode_refresh(t), m.clock_khz = t.clock;
    m.hsync_start = t.hsync_start, m.hsync_end = t.hsync_end, m.htotal = t.htotal;
    m.vsync_start = t.vsync_start, m.vsync_end = t.vsync_end, m.vtotal = t.vtotal;
    m.flags = (t.flags & modes::kModePHSync ? abi::kDrmModeFlagPHSync : 0) | (t.flags & modes::kModeNHSync ? abi::kDrmModeFlagNHSync : 0) |
              (t.flags & modes::kModePVSync ? abi::kDrmModeFlagPVSync : 0) | (t.flags & modes::kModeNVSync ? abi::kDrmModeFlagNVSync : 0);
    return m;
}

// Monitors: the EDID timings within the sink, the PLL and the pool; panels: the native timing and what the fitter shows
void get_modes_hook(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    static constexpr uint16_t kSizes[][2] = {{1920, 1440}, {1920, 1200}, {1920, 1080}, {1600, 1200}, {1600, 900}, {1440, 960},
                                             {1280, 1024}, {1280, 960}, {1280, 800}, {1280, 720}, {1080, 720}, {1024, 768}, {800, 600}, {640, 480}};
    const Device& d = dev(self);
    const Display& s = d.disp;
    const auto has = [&](uint32_t w, uint32_t h) {
        for (const abi::DrmModeInfo& m : out) if (m.width == w && m.height == h) return true;
        return false;
    };
    const Output* o = active_output(d);
    abi::DrmModeInfo m{};
    m.width = s.width, m.height = s.height, m.refresh_hz = s.refresh;
    m.flags = abi::kDrmModeFlagPreferred;
    (void)out.push(m);
    if (o && modeset_wanted(d, 0, 0)) {
        for (const modes::ModeTiming& t : o->edid.modes) {
            const uint64_t bytes = uint64_t{(t.hdisplay * 4u + 63) & ~63u} * t.vdisplay;
            if (t.clock > s.dot_max || (o->max_clock && t.clock > o->max_clock) || t.flags & modes::kModeInterlace ||
                bytes > d.vram_bytes || has(t.hdisplay, t.vdisplay)) continue;
            (void)out.push(mode_info(t));
        }
        return;
    }
    m.flags = 0;
    // EDID modes the fitter can show within the timing of the link
    if (o)
        for (const modes::ModeTiming& t : o->edid.modes) {
            if (!s.can_scale || t.hdisplay > s.width || t.vdisplay > s.height || has(t.hdisplay, t.vdisplay)) continue;
            m.width = t.hdisplay, m.height = t.vdisplay, m.refresh_hz = s.refresh;
            (void)out.push(m);
        }
    for (const auto& z : kSizes) {
        if (!s.can_scale || z[0] > s.width || z[1] > s.height || has(z[0], z[1])) continue;
        m.width = z[0], m.height = z[1];
        (void)out.push(m);
    }
}

} // namespace

// Sandy and Ivy Bridge: DP A by its pipe select, the PCH ports by the transcoder of the pipe
bool pipe_port(const Device& d, uint32_t pipe, Port& p) {
    const auto on_pipe = [&](uint32_t r) {
        const uint32_t v = d.rd(r);
        return v >> 31 && (v >> reg::kPchPortSelShift & 3) == pipe;
    };
    const uint32_t a = d.rd(reg::kDpA);
    if (a >> 31 && (a >> (d.snb() ? 30 : 29) & (d.snb() ? 1 : 3)) == pipe) return p = Port::kA, true;
    const uint32_t tdp = d.rd(reg::kTransDpCtl + pipe * reg::kPipeStride);
    if (tdp >> 31) return p = static_cast<Port>(1 + (tdp >> 29 & 3)), (tdp >> 29 & 3) < 3;
    if (on_pipe(reg::kPchHdmiB)) return p = Port::kB, true;
    if (on_pipe(reg::kPchHdmiC)) return p = Port::kC, true;
    if (on_pipe(reg::kPchHdmiD)) return p = Port::kD, true;
    if (on_pipe(reg::kPchLvds)) return p = Port::kLvds, true;
    if (on_pipe(reg::kPchDac)) return p = Port::kCrt, true;
    return false;
}

uint32_t pch_dp(Port p) { return reg::kPchDpB + (static_cast<uint32_t>(p) - 1) * reg::kPchPortStride; }

const Output* active_output(const Device& d) {
    const Output* o = d.disp.out < Port::kCount ? &d.disp.outputs[static_cast<uint32_t>(d.disp.out)] : nullptr;
    return o && o->sink != Sink::kNone ? o : nullptr;
}

void outputs_detect(Device& d) {
    Display& s = d.disp;
    s.pch = !d.hsw() ? Pch::kCpt : (d.chip->device & 0xff00) == 0x0a00 ? Pch::kLptLp : Pch::kLpt;
    uint32_t dp = 0;
    const uint32_t conns = d.hsw() ? lpt_connectors(d, dp) : cpt_connectors(d, dp);
    s.pps_port = !d.hsw() ? pps_port(d) : dp & bit(Port::kA) ? Port::kA : Port::kCount; // eDP is on DDI A only
    s.dot_max = d.hsw() ? hsw_cdclk(d) : kDotMaxPch;
    Port lit = Port::kCount;
    if (!lit_port(d, lit)) lit = Port::kCount;
    uint32_t found = 0;
    for (uint32_t i = 0; i < static_cast<uint32_t>(Port::kCount); ++i) {
        Output& o = s.outputs[i];
        o = Output{};
        if (!(conns & 1u << i)) continue;
        if ((dp & 1u << i && detect_dp(d, static_cast<Port>(i), o)) || detect_gmbus(d, static_cast<Port>(i), o)) ++found;
        else o = Output{};
    }
    s.out = lit;
    const Output* o = active_output(d);
    d.log("display: outputs with a sink ", found, " lit port ", static_cast<uint32_t>(lit));
    d.edid_data = o && !o->edid.raw.empty() ? o->edid.raw.data() : nullptr;
    d.edid_len = d.edid_data ? o->edid.raw.size() : 0;
}

// The PPS write protection opens with the key in every write (PRM PP_CONTROL); a new VDD period waits out T4.
bool panel_vdd(Device& d, bool on) {
    Display& s = d.disp;
    const uint32_t ctl = d.rd(reg::kPpControl);
    if (on) {
        if (ctl & reg::kPpVdd || d.rd(reg::kPpStatus) & reg::kPpOn) return false;
        const uint32_t cyc = d.rd(reg::kPpDivisor) & 0x1f, cycle_ms = cyc ? (cyc - 1) * 100 : 0; // programmed + 1
        const uint64_t since = d.sys.now_us() - s.vdd_off_us;
        if (s.vdd_off_us && since < cycle_ms * 1000ull) d.delay_us(static_cast<uint32_t>(cycle_ms * 1000ull - since));
        (void)d.wait(reg::kPpStatus, reg::kPpCycleDelay, 0, cycle_ms * 1000 + 1000);
        d.wr(reg::kPpControl, (ctl & 0xffff) | reg::kPpUnlock | reg::kPpVdd);
        d.delay_us((d.rd(reg::kPpOnDelays) >> 16 & 0x1fff) * 100);
        return s.vdd = true;
    }
    if (!s.vdd) return false;
    d.wr(reg::kPpControl, (ctl & 0xffff & ~reg::kPpVdd) | reg::kPpUnlock);
    s.vdd = false, s.vdd_off_us = d.sys.now_us();
    return true;
}

void outputs_hooks(Device& d) { d.hw_get_modes = get_modes_hook; }

} // namespace fb::gen6
