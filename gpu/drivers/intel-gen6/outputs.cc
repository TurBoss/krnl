// Intel Sandy Bridge to Haswell display connectors: sinks over GMBUS, their EDID and the modes for gpu-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-common/gmbus.h"
#include "gen6.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

// intel_hdmi_source_max_tmds_clock(), hdmi_port_clock_limit() without an HDMI block, PCH DPLL dot limit
constexpr uint32_t kHdmiMaxSnb = 225000, kHdmiMaxHsw = 300000, kDviMax = 165000, kDacMax = 350000;

// GMBUS pin pairs (PRM GMBUS0): 2 analog, 3 LVDS, 4 port C, 5 port B, 6 port D
constexpr uint8_t kDdcPin[] = {0, 5, 4, 6, 0, 2, 3};
static_assert(sizeof(kDdcPin) == static_cast<uint32_t>(Port::kCount));

bool parse_edid(Output& o, gpu::Vec<uint8_t>& raw) {
    return raw.size() >= 128 && modes::edid_parse(raw.data(), raw.size(), o.edid) && o.edid.valid;
}

constexpr uint32_t bit(Port p) { return 1u << static_cast<uint32_t>(p); }

// Sandy and Ivy Bridge: the straps of the PCH ports, as intel_setup_outputs() reads them
uint32_t cpt_connectors(const Device& d) {
    uint32_t m = bit(Port::kCrt);
    if (d.rd(reg::kPchLvds) & reg::kLvdsDetected) m |= bit(Port::kLvds);
    if (d.rd(reg::kPchHdmiB) & reg::kPortDetected) m |= bit(Port::kB);
    if (d.rd(reg::kPchHdmiC) & reg::kPortDetected) m |= bit(Port::kC);
    if (d.rd(reg::kPchHdmiD) & reg::kPortDetected) m |= bit(Port::kD);
    return m;
}

// Haswell: the DDI straps of the PCH fuses; the analog port goes through FDI on Lynx Point H only
uint32_t lpt_connectors(const Device& d) {
    const uint32_t strap = d.rd(reg::kSfuseStrap);
    const bool h = d.disp.pch == Pch::kLpt;
    return (strap & reg::kStrapDdiB ? bit(Port::kB) : 0) | (strap & reg::kStrapDdiC ? bit(Port::kC) : 0) |
           (h && strap & reg::kStrapDdiD ? bit(Port::kD) : 0) | (h && !(strap & reg::kStrapCrtDisabled) ? bit(Port::kCrt) : 0);
}

bool detect_gmbus(Device& d, Port p, Output& o) {
    gpu::Vec<uint8_t> raw;
    o.ddc = kDdcPin[static_cast<uint32_t>(p)];
    if (!o.ddc || !intel::gmbus_edid(d, intel::kGmbusPch, o.ddc, raw) || !parse_edid(o, raw)) return false;
    if (p == Port::kLvds) o.sink = Sink::kLvds, o.max_clock = kDacMax;
    else if (p == Port::kCrt) {
        if (o.edid.digital) return false; // a DVI-D sink on a DVI-I connector
        o.sink = Sink::kVga, o.max_clock = kDacMax;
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
    const uint32_t pipe = d.disp.pipe / reg::kPipeStride;
    if (d.hsw()) {
        if (d.disp.trans == reg::kTransEdp) return p = Port::kA, true;
        const uint32_t sel = d.rd(reg::kDdiFuncCtl + d.disp.trans) >> 28 & 7; // DDI E is the FDI to the PCH DAC
        return sel <= 4 ? (p = sel == 4 ? Port::kCrt : static_cast<Port>(sel), true) : false;
    }
    const auto on_pipe = [&](uint32_t r) {
        const uint32_t v = d.rd(r);
        return v >> 31 && (v >> 29 & 3) == pipe;
    };
    if (d.rd(reg::kDpA) >> 31 && (d.rd(reg::kDpA) >> (d.snb() ? 30 : 29) & (d.snb() ? 1 : 3)) == pipe) return p = Port::kA, true;
    const uint32_t tdp = d.rd(reg::kTransDpCtl + pipe * reg::kPipeStride);
    if (tdp >> 31) return p = static_cast<Port>(1 + (tdp >> 29 & 3)), (tdp >> 29 & 3) < 3;
    if (on_pipe(reg::kPchHdmiB)) return p = Port::kB, true;
    if (on_pipe(reg::kPchHdmiC)) return p = Port::kC, true;
    if (on_pipe(reg::kPchHdmiD)) return p = Port::kD, true;
    if (on_pipe(reg::kPchLvds)) return p = Port::kLvds, true;
    if (on_pipe(reg::kPchDac)) return p = Port::kCrt, true;
    return false;
}

void get_modes_hook(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    static constexpr uint16_t kSizes[][2] = {{1920, 1440}, {1920, 1200}, {1920, 1080}, {1600, 1200}, {1600, 900}, {1440, 960},
                                             {1280, 1024}, {1280, 960}, {1280, 800}, {1280, 720}, {1080, 720}, {1024, 768}, {800, 600}, {640, 480}};
    const Device& d = dev(self);
    const Display& s = d.disp;
    const auto has = [&](uint32_t w, uint32_t h) {
        for (const abi::DrmModeInfo& m : out) if (m.width == w && m.height == h) return true;
        return false;
    };
    abi::DrmModeInfo m{};
    m.width = s.width, m.height = s.height, m.refresh_hz = s.refresh;
    m.flags = abi::kDrmModeFlagPreferred;
    (void)out.push(m);
    m.flags = 0;
    // EDID modes the fitter can show within the timing of the link
    if (const Output* o = active_output(d))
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

const Output* active_output(const Device& d) {
    const Output* o = d.disp.out < Port::kCount ? &d.disp.outputs[static_cast<uint32_t>(d.disp.out)] : nullptr;
    return o && o->sink != Sink::kNone ? o : nullptr;
}

void outputs_detect(Device& d) {
    Display& s = d.disp;
    s.pch = !d.hsw() ? Pch::kCpt : (d.chip->device & 0xff00) == 0x0a00 ? Pch::kLptLp : Pch::kLpt;
    const uint32_t conns = d.hsw() ? lpt_connectors(d) : cpt_connectors(d);
    Port lit = Port::kCount;
    if (!lit_port(d, lit)) lit = Port::kCount;
    uint32_t found = 0;
    for (uint32_t i = 0; i < static_cast<uint32_t>(Port::kCount); ++i) {
        Output& o = s.outputs[i];
        o = Output{};
        if (!(conns & 1u << i)) continue;
        if (detect_gmbus(d, static_cast<Port>(i), o)) ++found;
        else o = Output{};
    }
    s.out = lit;
    const Output* o = active_output(d);
    d.log("display: outputs with a sink ", found, " lit port ", static_cast<uint32_t>(lit));
    d.edid_data = o && !o->edid.raw.empty() ? o->edid.raw.data() : nullptr;
    d.edid_len = d.edid_data ? o->edid.raw.size() : 0;
}

void outputs_hooks(Device& d) { d.hw_get_modes = get_modes_hook; }

} // namespace fb::gen6
