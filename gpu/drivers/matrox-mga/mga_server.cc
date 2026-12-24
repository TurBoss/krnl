// matrox-mga: the G200 server chips (G200SE A/B, eV, eW, eW3, eH, eH3, eH5, eR): the display a BMC reads, and the
// 2D engine through MMIO. Sequences and limits of Linux mgag200 (per-chip files, mode.c, bmc.c, ddc.c) and
// xf86-video-mga; no 3D: no driver of them has any, the X driver calls DRI on the G200SE "not supported by hardware".
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "mga_internal.h"

namespace fb::mga {

namespace {

// DAC defaults a chip leaves out (mgag200_g200*_init_registers): the G200SE also the system PLL, the eV, eW and eH the
// pixel PLL sets at 0x44..0x4E
enum : uint8_t { kKeepSe, kKeepWb, kKeepEr };

// Linux mgag200 device_info and init values; the G200SE's limits depend on its revision (mga_srv_init)
constexpr MgaServerChip kChips[] = {
    {abi::kPciDevMatroxG200SE_A, "matrox-g200se-a", MgaPll::kSe00, 0x03, 0x01, 0x19, kKeepSe, 0x40049120u, 0x8000u, 0, 0, 0, 0, 0x01, 0x02, false, false},
    {abi::kPciDevMatroxG200SE_B, "matrox-g200se-b", MgaPll::kSe00, 0x03, 0x01, 0x19, kKeepSe, 0x40049120u, 0x8000u, 0, 0, 0, 0, 0x01, 0x02, false, false},
    {abi::kPciDevMatroxG200EV, "matrox-g200ev", MgaPll::kEv, 0x00, 0x01, 0x18, kKeepWb, 0x00000120u, 0xB000u, 0, 2048, 2048, 32700, 0x01, 0x02, false, false},
    {abi::kPciDevMatroxG200WB, "matrox-g200wb", MgaPll::kWb, 0x07, 0xC9, 0x1F, kKeepWb, 0x41049120u, 0xB000u, 0, 1280, 1024, 31877, 0x01, 0x02, true, false},
    {abi::kPciDevMatroxG200EW3, "matrox-g200ew3", MgaPll::kEw3, 0x07, 0xC9, 0x1F, kKeepWb, 0x41049120u, 0xB000u, 4u << 20, 2048, 2048, 0, 0x01, 0x02, true, false},
    {abi::kPciDevMatroxG200EH, "matrox-g200eh", MgaPll::kEh, 0x00, 0xC9, 0x18, kKeepWb, 0x00000120u, 0xB000u, 0, 2048, 2048, 37500, 0x02, 0x01, false, false},
    {abi::kPciDevMatroxG200EH3, "matrox-g200eh3", MgaPll::kEh3, 0x00, 0xC9, 0x18, kKeepWb, 0x00000120u, 0xB000u, 0, 2048, 2048, 0, 0x02, 0x01, false, false},
    {abi::kPciDevMatroxG200EH5, "matrox-g200eh5", MgaPll::kEh5, 0x00, 0xC9, 0x18, kKeepWb, 0x00000120u, 0xB000u, 0, 2048, 2048, 0, 0x02, 0x01, false, false},
    // Linux (mgag200_drv.c FIXME): 24-bit colour at 24 bpp does not work on the G200eR
    {abi::kPciDevMatroxG200ER, "matrox-g200er", MgaPll::kEr, 0x00, 0xC9, 0x1F, kKeepEr, 0, 0, 0, 2048, 2048, 55000, 0x02, 0x01, false, true},
};

constexpr uint8_t kPixClkDis = 0x04, kPixPllUp = 0x08; // XPIXCLKCTRL; Linux calls bit 3 POW_DOWN
constexpr uint8_t kScrOff = 0x20;                       // SEQ1
constexpr uint8_t kSyncOff = 0x30;                      // CRTCEXT1 VSYNCOFF, HSYNCOFF

MgaDev* dev_of(FbDev* self) { return reinterpret_cast<MgaDev*>(self); }

void w_gfx(uintptr_t mmio, uint8_t idx, uint8_t v) {
    w8(mmio, kMgaGfxIndex, idx);
    w8(mmio, kMgaGfxData, v);
}
void dac_or(uintptr_t mmio, uint8_t idx, uint8_t set, uint8_t clear = 0) {
    w_dac(mmio, idx, static_cast<uint8_t>((r_dac(mmio, idx) & ~clear) | set));
}
void misc_or(uintptr_t mmio, uint8_t set) { w8(mmio, kMgaMiscOut, static_cast<uint8_t>(r8(mmio, kMgaMiscIn) | set)); }

// mga_wait_vsync and mga_wait_busy of Linux: the display's STATUS vsyncsts, then the drawing engine
void wait_vsync(uintptr_t mmio) {
    static constexpr uint32_t kLevels[] = {0u, 8u};
    for (const uint32_t level : kLevels) {
        const uint64_t start = mga_now_us();
        while ((r32(mmio, kMgaStatus) & 8u) != level && mga_now_us() - start < 100000u) {}
    }
}
void wait_busy(uintptr_t mmio) {
    const uint64_t start = mga_now_us();
    while ((r8(mmio, kMgaStatus + 2u) & 1u) && mga_now_us() - start < 1000000u) {}
}

// Polls the DAC's SPAREREG each millisecond for 300 ms until (value & mask) == want
bool spare_poll(uintptr_t mmio, uint8_t mask, uint8_t want) {
    for (uint32_t ms = 0; ms <= 300u; ++ms) {
        if ((r_dac(mmio, kDacXSpareReg) & mask) == want) return true;
        mga_udelay(1000u);
    }
    return false;
}

// mgag200_init_registers and the chip's DAC defaults (MGAG200_DAC_DEFAULT)
void init_registers(MgaDev* m) {
    const uintptr_t mmio = m->mmio;
    const MgaServerChip& c = *m->srv;
    uint8_t dac[0x50] = {};
    dac[0x18] = c.vref, dac[0x1A] = c.pixclk, dac[0x1B] = 0xFF, dac[0x1C] = 0xBF, dac[0x1D] = 0x20, dac[0x1E] = c.misc, dac[0x1F] = 0x20;
    dac[0x2F] = 0x40;
    static constexpr uint8_t k30[16] = {0x00, 0xB0, 0x00, 0xC2, 0x34, 0x14, 0x02, 0x83, 0x00, 0x93, 0x00, 0x77, 0x00, 0x00, 0x00, 0x3A};
    for (uint32_t i = 0; i < 16u; ++i) dac[0x30 + i] = k30[i];
    for (uint8_t i = 0; i < sizeof(dac); ++i) {
        if (i <= 0x17u || i == 0x1Bu || i == 0x1Cu || (i >= 0x1Fu && i <= 0x29u) || (i >= 0x30u && i <= 0x37u)) continue;
        if (c.keep == kKeepSe && i >= 0x2Cu && i <= 0x2Eu) continue;
        if (c.keep == kKeepWb && i >= 0x44u && i <= 0x4Eu) continue;
        w_dac(mmio, i, dac[i]);
    }
    if (c.keep == kKeepEr) w_dac(mmio, 0x90, 0u);
    w_seq(mmio, 0x02, 0x0Fu);
    w_seq(mmio, 0x03, 0x00u);
    w_seq(mmio, 0x04, 0x0Eu);
    for (uint8_t i = 0x0A; i <= 0x0Fu; ++i) w_crtc(mmio, i, 0u);
    w_crtc(mmio, 0x11, static_cast<uint8_t>(r_crtc(mmio, 0x11) & ~0xB0u)); // CRTCPROTECT, VINTEN, VINTCLR
    misc_or(mmio, 0x01u);                                                   // IOADSEL
    if (c.keep == kKeepEr) w_ecrt(mmio, 0x24, 0x05u);
    if (c.device == abi::kPciDevMatroxG200EW3) w_ecrt(mmio, 0x34, 0x05u);
}

// mgag200_device_init: MGA mode, linear frame buffer, no interrupts
void device_init(MgaDev* m) {
    const uintptr_t mmio = m->mmio;
    w_ecrt(mmio, 0x03, static_cast<uint8_t>(r_ecrt(mmio, 0x03) | 0x80u));
    w_ecrt(mmio, 0x04, 0x00u);
    misc_or(mmio, 0x22u); // RAMMAPEN, HIGH_PG_SEL
    w32(mmio, kMgaIEn, 0u);
}

void write_pll(uintptr_t mmio, uint8_t i0, uint8_t v0, uint8_t i1, uint8_t v1, uint8_t i2, uint8_t v2) {
    w_dac(mmio, i0, v0);
    w_dac(mmio, i1, v1);
    w_dac(mmio, i2, v2);
}

// Linux waits for three lines of VCOUNT after the eW and eH PLLs started
bool vcount_runs(uintptr_t mmio) {
    uint32_t vcount = r8(mmio, kMgaVCount);
    for (uint32_t j = 0; j < 30u; ++j) {
        const uint32_t now = r8(mmio, kMgaVCount);
        if (now < vcount) vcount = 0;
        if (now - vcount > 2u) return true;
        mga_udelay(5u);
    }
    return false;
}

// The pixclkc_atomic_update of each chip
void program_pll(MgaDev* m, const MgaPllRegs& r) {
    const uintptr_t mmio = m->mmio;
    w8(mmio, kMgaMiscOut, static_cast<uint8_t>((r8(mmio, kMgaMiscIn) & ~0x0Cu) | 0x0Cu)); // CLKSEL_MGA
    switch (m->pll) {
    case MgaPll::kG200:
    case MgaPll::kSe00:
        write_pll(mmio, kDacXPixPllCM, r.m, kDacXPixPllCN, r.n, kDacXPixPllCP, r.p);
        return;
    case MgaPll::kSe04:
        write_pll(mmio, kDacXPixPllCM, r.m, kDacXPixPllCN, r.n, kDacXPixPllCP, r.p);
        w_dac(mmio, kDacXPixClkCtrl, 0x09u);
        mga_msleep(m->ring, 20u);
        w_dac(mmio, kDacXPixClkCtrl, 0x01u);
        return;
    case MgaPll::kWb:
    case MgaPll::kEw3: {
        bool locked = false;
        for (uint32_t i = 0; i <= 32u && !locked; ++i) {
            if (i > 0) {
                const uint8_t t = r_crtc(mmio, 0x1E);
                if (t < 0xFFu) w_crtc(mmio, 0x1E, static_cast<uint8_t>(t + 1u));
            }
            dac_or(mmio, kDacXPixClkCtrl, kPixClkDis);
            dac_or(mmio, kDacXRemHeadCtl, 0x01u); // CLKDIS
            misc_or(mmio, 0x0Cu);
            dac_or(mmio, kDacXPixClkCtrl, kPixPllUp | 0x80u);
            mga_udelay(500u);
            dac_or(mmio, kDacXVrefCtrl, 0, 0x04u); // PLL reset
            mga_udelay(50u);
            write_pll(mmio, kDacXSrvPll0, r.n, kDacXSrvPll1, r.m, kDacXSrvPll2, r.p);
            mga_udelay(50u);
            dac_or(mmio, kDacXVrefCtrl, 0x04u);
            mga_udelay(500u);
            dac_or(mmio, kDacXPixClkCtrl, 0x01u, 0x03u);  // the pixel PLL
            dac_or(mmio, kDacXRemHeadCtl, 0x02u, 0x06u); // CLKSL_PLL
            w_seq(mmio, 0x01, static_cast<uint8_t>(r_seq(mmio, 0x01) & ~0x08u)); // dot clock rate
            dac_or(mmio, kDacXPixClkCtrl, 0, kPixClkDis);
            locked = vcount_runs(mmio);
        }
        dac_or(mmio, kDacXRemHeadCtl, 0, 0x01u);
        return;
    }
    case MgaPll::kEv:
        dac_or(mmio, kDacXPixClkCtrl, kPixClkDis);
        misc_or(mmio, 0x0Cu);
        dac_or(mmio, kDacXPixPllStat, 0, 0x40u);
        dac_or(mmio, kDacXPixClkCtrl, kPixPllUp);
        write_pll(mmio, kDacXSrvPll0, r.m, kDacXSrvPll1, r.n, kDacXSrvPll2, r.p);
        mga_udelay(50u);
        dac_or(mmio, kDacXPixClkCtrl, 0, kPixPllUp);
        mga_udelay(500u);
        dac_or(mmio, kDacXPixClkCtrl, 0x01u, 0x03u);
        dac_or(mmio, kDacXPixPllStat, 0x40u);
        misc_or(mmio, 0x0Cu);
        dac_or(mmio, kDacXPixClkCtrl, 0, kPixClkDis);
        return;
    case MgaPll::kEh:
    case MgaPll::kEh3:
    case MgaPll::kEh5: {
        bool locked = false;
        for (uint32_t i = 0; i <= 32u && !locked; ++i) {
            dac_or(mmio, kDacXPixClkCtrl, kPixClkDis);
            misc_or(mmio, 0x0Cu);
            dac_or(mmio, kDacXPixClkCtrl, kPixPllUp);
            mga_udelay(500u);
            write_pll(mmio, kDacXSrvPll0, r.m, kDacXSrvPll1, r.n, kDacXSrvPll2, r.p);
            mga_udelay(500u);
            dac_or(mmio, kDacXPixClkCtrl, 0x01u, 0x03u);
            dac_or(mmio, kDacXPixClkCtrl, 0, kPixClkDis | kPixPllUp);
            locked = vcount_runs(mmio);
        }
        return;
    }
    case MgaPll::kEr:
        dac_or(mmio, kDacXPixClkCtrl, kPixClkDis);
        dac_or(mmio, kDacXRemHeadCtl, 0x01u);
        misc_or(mmio, 0xCCu);
        dac_or(mmio, kDacXPixClkCtrl, kPixPllUp, kPixClkDis);
        mga_udelay(500u);
        write_pll(mmio, kDacXSrvPll0, r.n, kDacXSrvPll1, r.m, kDacXSrvPll2, r.p);
        mga_udelay(50u);
        return;
    }
}

// mgag200_g200se_set_hiprilvl: the display's memory priority by bandwidth
void se_hiprilvl(MgaDev* m, const modes::ModeTiming& t, uint32_t depth) {
    uint32_t level = 4;
    if (m->srv_rev >= 4u) {
        level = 0;
    } else if (m->srv_rev >= 2u) {
        const uint32_t bpp = depth >= 24u ? 32u : depth == 8u ? 8u : 16u, mb = t.clock * bpp / 1000u;
        level = mb > 3100u ? 0u : mb > 2600u ? 1u : mb > 1900u ? 2u : mb > 1160u ? 3u : mb > 440u ? 4u : 5u;
    } else if (m->srv_rev >= 1u) {
        level = 3;
    }
    w_ecrt(m->mmio, 0x06, static_cast<uint8_t>(level));
}

// mgag200_g200er_reset_tagfifo, "undocumented magic value"
void er_reset_tagfifo(MgaDev* m) {
    const uint32_t memctl = r32(m->mmio, kMgaMemCtl);
    w32(m->mmio, kMgaMemCtl, memctl | 0x00200000u);
    mga_udelay(1000u);
    w32(m->mmio, kMgaMemCtl, memctl & ~0x00200000u);
}

void disable_display(uintptr_t mmio) {
    w_seq(mmio, 0x00, static_cast<uint8_t>(r_seq(mmio, 0x00) & ~0x02u)); // SYNCRST
    wait_vsync(mmio);
    wait_busy(mmio);
    w_ecrt(mmio, 0x01, static_cast<uint8_t>(r_ecrt(mmio, 0x01) | kSyncOff));
}

void enable_display(uintptr_t mmio) {
    w_seq(mmio, 0x00, static_cast<uint8_t>(r_seq(mmio, 0x00) | 0x03u)); // SYNCRST, ASYNCRST
    wait_vsync(mmio);
    wait_busy(mmio);
    w_ecrt(mmio, 0x01, static_cast<uint8_t>(r_ecrt(mmio, 0x01) & ~kSyncOff));
}

uint32_t pitch_of(uint32_t width, uint32_t depth) { return ((width + 31u) & ~31u) * (depth_bpp(depth) / 8u); }

// Scanout bandwidth (mgag200_calculate_mode_bandwidth) in the unit of max_bw * 1024, with the bytes of the depth
uint64_t bandwidth(const modes::ModeTiming& t, uint32_t depth) {
    if (!t.htotal || !t.vtotal) return ~uint64_t{0};
    const uint64_t pps = uint64_t{t.hdisplay} * t.vdisplay * t.clock * 1000u / (uint32_t{t.htotal} * t.vtotal);
    return pps * ((depth_bpp(depth) + 7u) / 8u) * 100u / 1024u;
}

void read_edid(MgaDev* m) {
    const uintptr_t mmio = m->mmio;
    w_dac(mmio, kDacXGenIoCtrl2, 1u);
    w_dac(mmio, kDacXGenIoData, 0xFFu);
    w_dac(mmio, kDacXGenIoCtrl, 0u);
    i2c::BitBang ddc;
    edid_ddc_init(ddc, &kMgaDdcOps, m, "mga DDC");
    gpu::Vec<uint8_t> raw;
    m->edid = modes::EdidInfo{};
    if (!edid_read_all(ddc.ad, raw) || !modes::edid_parse(raw.data(), raw.size(), m->edid) || !m->edid.valid) {
        m->edid = modes::EdidInfo{};
        return;
    }
    m->base.edid_data = m->edid.raw.data();
    m->base.edid_len = m->edid.raw.size();
}

} // namespace

static void push_mode(const FbDev* self, const modes::ModeTiming& t, bool preferred, gpu::Vec<abi::DrmModeInfo>& out) {
    for (size_t i = 0; i < out.size(); ++i)
        if (out[i].width == t.hdisplay && out[i].height == t.vdisplay && out[i].clock_khz == t.clock) return;
    abi::DrmModeInfo d{};
    d.width = t.hdisplay, d.height = t.vdisplay, d.refresh_hz = modes::mode_refresh(t), d.clock_khz = t.clock;
    d.hsync_start = t.hsync_start, d.hsync_end = t.hsync_end, d.htotal = t.htotal;
    d.vsync_start = t.vsync_start, d.vsync_end = t.vsync_end, d.vtotal = t.vtotal;
    d.flags = static_cast<uint16_t>((preferred ? abi::kDrmModeFlagPreferred : 0u) |
                                    (t.hdisplay == self->width && t.vdisplay == self->height ? abi::kDrmModeFlagCurrent : 0u) |
                                    (t.flags & modes::kModePHSync ? abi::kDrmModeFlagPHSync : 0u) | (t.flags & modes::kModeNHSync ? abi::kDrmModeFlagNHSync : 0u) |
                                    (t.flags & modes::kModePVSync ? abi::kDrmModeFlagPVSync : 0u) | (t.flags & modes::kModeNVSync ? abi::kDrmModeFlagNVSync : 0u));
    (void)out.push(d);
}

// Sizes offered without EDID, as drm_add_modes_noedid does up to the chip's limits; 1024x768 is the one for all BMCs
static constexpr uint16_t kNoEdid[][2] = {{640, 480}, {800, 600}, {1024, 768}, {1152, 864}, {1280, 720}, {1280, 800}, {1280, 960}, {1280, 1024},
                                   {1360, 768}, {1440, 900}, {1400, 1050}, {1600, 900}, {1600, 1200}, {1680, 1050}, {1920, 1080}, {1920, 1200},
                                   {2048, 1152}};

// Timing for w x h at depth that ok takes: EDID modes first (preferred, then closest to 60 Hz), else VESA DMT/CVT at 60 Hz
bool mga_pick_mode(const MgaDev* m, uint32_t w, uint32_t h, uint32_t depth, MgaModeOk ok, modes::ModeTiming& out) {
    const modes::EdidInfo& e = m->edid;
    int best = -1;
    uint32_t best_score = ~0u;
    for (size_t i = 0; e.valid && i < e.modes.size(); ++i) {
        const modes::ModeTiming& t = e.modes[i];
        if (t.hdisplay != w || t.vdisplay != h || !modes::mode_in_range(e, t) || !ok(m, t, depth)) continue;
        const uint32_t r = modes::mode_refresh(t), score = t.preferred ? 0u : 1u + (r > 60u ? r - 60u : 60u - r) * 2u + (r < 60u);
        if (score < best_score) best = static_cast<int>(i), best_score = score;
    }
    if (best >= 0) return out = e.modes[static_cast<size_t>(best)], true;
    // Without range limits only the EDID's modes, unless the chip shows none of them (drm_add_modes_noedid then)
    bool edid_usable = false;
    for (size_t i = 0; e.valid && !e.has_range && i < e.modes.size() && !edid_usable; ++i) edid_usable = ok(m, e.modes[i], depth);
    if (edid_usable) return false;
    modes::ModeTiming t;
    // The order of modes::mode_pick: DMT, DMT reduced blanking on digital inputs, CVT, CVT reduced
    const bool rb_ok = e.valid && e.digital;
    auto usable = [&](bool found) { return found && (!e.valid || modes::mode_in_range(e, t)) && ok(m, t, depth); };
    if (usable(modes::mode_dmt(w, h, 60, false, t)) || (rb_ok && usable(modes::mode_dmt(w, h, 60, true, t))) || usable(modes::mode_cvt(w, h, 60, false, t)) ||
        (rb_ok && usable(modes::mode_cvt(w, h, 60, true, t))))
        return out = t, true;
    return false;
}

// EDID modes ok takes at the screen's depth, else the sizes of drm_add_modes_noedid
void mga_list_modes(FbDev* self, MgaModeOk ok, gpu::Vec<abi::DrmModeInfo>& out) {
    const MgaDev* m = dev_of(self);
    const uint32_t depth = self->depth();
    for (size_t i = 0; m->edid.valid && i < m->edid.modes.size(); ++i) {
        const modes::ModeTiming& t = m->edid.modes[i];
        if (modes::mode_in_range(m->edid, t) && ok(m, t, depth)) push_mode(self, t, t.preferred, out);
    }
    if (!out.empty()) return;
    for (const auto& wh : kNoEdid) {
        modes::ModeTiming t;
        if (mga_pick_mode(m, wh[0], wh[1], depth, ok, t)) push_mode(self, t, wh[0] == 1024u && wh[1] == 768u, out);
    }
}

// The first mode of a board: the monitor's preferred size, else 1024x768, else the smallest any monitor takes; the
// deepest depth first
bool mga_first_mode(MgaDev* m) {
    uint32_t sizes[2][2] = {{1024u, 768u}, {1024u, 768u}};
    modes::ModeTiming pref;
    if (m->edid.valid && modes::mode_preferred(m->edid, ~0u, pref)) sizes[0][0] = pref.hdisplay, sizes[0][1] = pref.vdisplay;
    static constexpr uint32_t kDepths[] = {32u, 16u, 8u};
    for (const auto& wh : sizes)
        for (const uint32_t depth : kDepths)
            if (m->base.hw_set_mode(&m->base, wh[0], wh[1], depth)) return true;
    for (const auto& wh : kNoEdid)
        for (const uint32_t depth : kDepths)
            if (m->base.hw_set_mode(&m->base, wh[0], wh[1], depth)) return true;
    return false;

}

const MgaServerChip* mga_srv_chip(uint16_t device) {
    for (const MgaServerChip& c : kChips)
        if (c.device == device) return &c;
    return nullptr;
}

// mgag200_probe_vram: 16-bit patterns from 1 MiB on in 16 KiB steps until one does not stay or lands at offset 0
size_t mga_srv_probe_vram(volatile void* fb, size_t size) {
    const uint16_t orig = vr16(fb, 0);
    vw16(fb, 0, 0);
    size_t offset = 0x100000u;
    for (; offset < size; offset += 0x4000u) {
        const uint16_t orig1 = vr16(fb, offset), orig2 = vr16(fb, offset + 0x100u); // Linux restores only the low bytes
        vw16(fb, offset, 0xAA55u);
        vw16(fb, offset + 0x100u, 0xAA55u);
        const uint16_t test1 = vr16(fb, offset), test2 = vr16(fb, 0);
        vw16(fb, offset, orig1);
        vw16(fb, offset + 0x100u, orig2);
        if (test1 != 0xAA55u || test2) break;
    }
    vw16(fb, 0, orig);
    return offset > 65536u ? offset - 65536u : 0u;
}

// mgag200_crtc_helper_mode_valid and mgag200_mode_config_mode_valid, with the bandwidth of the depth, and a PLL setting
// within 0.5 %
bool mga_srv_mode_ok(const MgaDev* m, const modes::ModeTiming& t, uint32_t depth) {
    if ((t.flags & modes::kModeInterlace) || !(m->base.depths & depth_bit(depth))) return false;
    if (t.hdisplay > m->max_h || t.vdisplay > m->max_v || !t.hdisplay || !t.vdisplay) return false;
    if ((t.hdisplay | t.hsync_start | t.hsync_end | t.htotal) % 8u) return false;
    if (t.hdisplay > 2048u || t.hsync_start > 4096u || t.hsync_end > 4096u || t.htotal > 4096u || t.vdisplay > 2048u || t.vsync_start > 4096u ||
        t.vsync_end > 4096u || t.vtotal > 4096u)
        return false;
    if (m->max_bw && bandwidth(t, depth) > uint64_t{m->max_bw} * 1024u) return false;
    if (uint64_t{pitch_of(t.hdisplay, depth)} * t.vdisplay > m->base.vram_bytes) return false;
    MgaPllRegs r;
    return mga_pll_calc(m->pll, t.clock, m->pll_ref, r);
}

// BMC handshake of the G200eW and eW3 (mgag200_bmc_stop_scanout): ask the BMC to stop at the end of its frame
void mga_bmc_stop(MgaDev* m) {
    const uintptr_t mmio = m->mmio;
    dac_or(mmio, kDacXGenIoCtrl, 0x10u); // misc<0> an output,
    dac_or(mmio, kDacXGenIoData, 0x10u); // a 1 on it
    dac_or(mmio, kDacXSpareReg, 0x80u);  // remfreqmsk: no more scan requests
    if (!spare_poll(mmio, 0x01u, 0x00u)) return; // remhsyncsts: no scan active
    (void)spare_poll(mmio, 0x02u, 0x02u);        // remvsyncsts: the end of its frame
}

void mga_bmc_start(MgaDev* m) {
    const uintptr_t mmio = m->mmio;
    const uint8_t v = r_dac(mmio, kDacXRemHeadCtl2);
    w_dac(mmio, kDacXRemHeadCtl2, static_cast<uint8_t>(v | 0x08u)); // rstlvl2
    mga_udelay(10u);
    w_dac(mmio, kDacXRemHeadCtl2, static_cast<uint8_t>(v & ~0x08u));
    dac_or(mmio, kDacXSpareReg, 0, 0x80u);
    dac_or(mmio, kDacXGenIoData, 0, 0x10u);
}

// The atomic commit of Linux mgag200 for one CRTC: BMC off, display off, plane, CRTC with PLL, display and BMC on
bool mga_srv_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    MgaDev* m = dev_of(self);
    modes::ModeTiming t;
    MgaPllRegs pll;
    if (!mga_pick_mode(m, width, height, depth, mga_srv_mode_ok, t) || !mga_pll_calc(m->pll, t.clock, m->pll_ref, pll)) return false;
    const uintptr_t mmio = m->mmio;
    const uint32_t cpp = depth_bpp(depth) / 8u, pitch = pitch_of(width, depth);
    mga_wait_idle(self);
    if (m->srv->sync_bmc) mga_bmc_stop(m);
    disable_display(mmio);

    // The plane: byte swapping of the aperture, start and pitch
    m->opmode_swap = !abi::is_big_endian() ? 0u : cpp == 2u ? 0x10100u : cpp == 4u ? 0x20200u : 0u;
    w32(mmio, kMgaOpMode, (r32(mmio, kMgaOpMode) & ~0x30300u) | m->opmode_swap);
    mga_set_startadd(mmio, 0u);
    const uint32_t offset = pitch / 16u;
    w_crtc(mmio, 0x13, static_cast<uint8_t>(offset));
    w_ecrt(mmio, 0x00, static_cast<uint8_t>((r_ecrt(mmio, 0x00) & ~0x30u) | ((offset >> 4) & 0x30u)));
    w_seq(mmio, 0x01, static_cast<uint8_t>(r_seq(mmio, 0x01) & ~kScrOff));
    mga_msleep(m->ring, 20u);

    // The CRTC: format (mgag200_set_format_regs), timing, PLL, the chip's own, the LUT
    const uint8_t mul = depth == 8 ? 0x00 : depth == 15 ? 0x01 : depth == 16 ? 0x02 : depth == 24 ? 0x03 : 0x07;
    const uint8_t scale = depth == 8 ? 0 : depth <= 16 ? 1 : depth == 24 ? 2 : 3;
    w_dac(mmio, kDacXMulCtrl, mul);
    static constexpr uint8_t kGfx[9] = {0, 0, 0, 0, 0, 0x40, 0x0D, 0x0F, 0x0F}; // GCTL6 maps 0xB8000: Linux, for kexec on a G200SE rev 42
    for (uint8_t i = 0; i < 9u; ++i) w_gfx(mmio, i, kGfx[i]);
    w_ecrt(mmio, 0x03, static_cast<uint8_t>((r_ecrt(mmio, 0x03) & ~0x07u) | scale));
    mga_crtc_regs(mmio, t.hdisplay, t.hsync_start, t.hsync_end, t.htotal, t.vdisplay, t.vsync_start, t.vsync_end, t.vtotal, m->srv->sync_bmc);
    uint8_t misc = r8(mmio, kMgaMiscIn);
    misc = static_cast<uint8_t>(t.flags & modes::kModeNHSync ? misc | 0x40u : misc & ~0x40u);
    misc = static_cast<uint8_t>(t.flags & modes::kModeNVSync ? misc | 0x80u : misc & ~0x80u);
    w8(mmio, kMgaMiscOut, misc);
    program_pll(m, pll);
    if (m->pll == MgaPll::kSe00 || m->pll == MgaPll::kSe04) se_hiprilvl(m, t, depth);
    if (m->pll == MgaPll::kEv) w_ecrt(mmio, 0x06, 0u);
    if (m->pll == MgaPll::kEr) er_reset_tagfifo(m);
    w8(mmio, kMgaPalMask, 0xFFu);
    w8(mmio, kMgaDacIdx, 0u);
    for (uint32_t i = 0; i < 256u; ++i) {
        const uint32_t c = mga_lut(depth, i);
        w8(mmio, kMgaPalData, static_cast<uint8_t>(c >> 16));
        w8(mmio, kMgaPalData, static_cast<uint8_t>(c >> 8));
        w8(mmio, kMgaPalData, static_cast<uint8_t>(c));
    }
    enable_display(mmio);
    if (m->srv->sync_bmc) mga_bmc_start(m);

    m->mode = t;
    self->width = width, self->height = height, self->pitch = pitch;
    self->fb_bytes = size_t{pitch} * height;
    (void)self->set_depth(depth);
    m->cur_pitch_px = pitch / cpp;
    m->scanout_vram_off = 0;
    mga_init_2d(m);
    // The X driver's cure for a black screen of the G200eW: a blit of one pixel with XOR after the engine setup
    if (m->srv->sync_bmc) {
        mga_fifo(mmio, 7);
        w32(mmio, kMgaMAccess, mga_maccess(m, cpp));
        w32(mmio, kMgaDwgCtl, 0x00060000u | kDwgShiftZero | kDwgBitBlt | kDwgBfCol | 0x10u);
        w32(mmio, kMgaSgn, 0u);
        w32(mmio, kMgaAr5, 1u);
        w32(mmio, kMgaAr0, 1u);
        w32(mmio, kMgaAr3, 0u);
        w32(mmio, kMgaFxBndry, 1u << 16 | 1u);
        w32(mmio, kMgaYDstLen | kMgaExec, 1u << 16 | 1u);
        mga_wait_idle_mmio(mmio);
        mga_invalidate_cache(m);
    }
    (void)mga_hw_fill_rect(self, 0u, m->cur_pitch_px, 0u, 0u, width, height, 0u);
    mga_wait_idle(self);
    return true;
}

// Flips: start addresses in units of 8 bytes, at 24 bpp of 24 (G200 manual DSTORG); none but 0 where Linux knows
// bug_no_startadd (G200SE A before revision 3)
bool mga_srv_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    MgaDev* m = dev_of(self);
    if (vram_off >= self->vram_bytes || (vram_off && m->no_startadd) || vram_off % (self->bpp == 24u ? 24u : 8u) || vram_off / 8u > 0x1FFFFFu)
        return false;
    mga_wait_idle(self);
    if (vsync) wait_vsync(m->mmio);
    mga_set_startadd(m->mmio, vram_off);
    m->scanout_vram_off = vram_off;
    return true;
}

void mga_srv_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) { mga_list_modes(self, mga_srv_mode_ok, out); }

// Everything after the PCI options: registers, revision and limits, memory, monitor, first mode
bool mga_srv_init(MgaDev* m, size_t bar_bytes) {
    const MgaServerChip& c = *m->srv;
    const uintptr_t mmio = m->mmio;
    m->pll = c.pll, m->max_h = c.max_h, m->max_v = c.max_v, m->max_bw = c.max_bw;
    m->ddc_sda = c.ddc_sda, m->ddc_scl = c.ddc_scl;
    if (c.pll == MgaPll::kSe00) {
        m->srv_rev = r32(mmio, kMgaSeRev);
        if (!m->srv_rev) return false;
        const bool a = c.device == abi::kPciDevMatroxG200SE_A;
        m->max_h = m->srv_rev >= 3u ? 2048u : m->srv_rev >= 2u ? 1920u : 1600u;
        m->max_v = m->srv_rev >= 3u ? 2048u : m->srv_rev >= 2u ? 1200u : 1200u;
        m->max_bw = m->srv_rev >= 3u ? 55000u : m->srv_rev >= 2u ? 30100u : 24400u;
        m->no_startadd = a && m->srv_rev < 3u;
        if (m->srv_rev >= 4u) m->pll = MgaPll::kSe04;
    }
    device_init(m);
    init_registers(m);
    const size_t probe = c.vram_reserve && bar_bytes >= (16u << 20) ? bar_bytes - c.vram_reserve : bar_bytes;
    m->base.vram_bytes = mga_srv_probe_vram(m->base.pixels, probe);
    if (m->base.vram_bytes < (1u << 20)) return false;
    // The X driver offers no depth 15 on the G200SE A
    m->base.depths = kDepth8 | kDepth16 | kDepth32 | (c.device == abi::kPciDevMatroxG200SE_A ? 0u : kDepth15) | (c.no_depth24 ? 0u : kDepth24);
    read_edid(m);
    return mga_first_mode(m);
}

FbDev* mga_srv_probe(abi::IoRing& ring, const abi::PciDevInfo& pinfo, const MgaServerChip* chip) {
    MgaDev& m = g_mga;
    m = MgaDev{};
    m.mmio = abi::pci_bar_va(pinfo, 1), m.ring = &ring, m.srv = chip;
    m.device_id = pinfo.device, m.pci_rev = pinfo.rev, m.irq = pinfo.irq, m.chipset = MgaChipset::kG200;
    m.bdf = static_cast<uint32_t>(pinfo.bus) << 8 | static_cast<uint32_t>(pinfo.slot) << 3 | pinfo.func;
    mga_take_over(&m);
    // OPTION keeps HARDPWMSK (bit 14) of the G200SE as the BIOS set it
    if (chip->option | chip->option2) {
        const uint32_t keep = chip->pll == MgaPll::kSe00 ? 1u << 14 : 0u;
        if (!mga_cfg_write(m.ring, m.bdf, 0x40, chip->option, ~keep) || !mga_cfg_write(m.ring, m.bdf, 0x50, chip->option2, ~0u))
            usr::KlogLine(ring).s("[mga] ").s(chip->name).s(": PCI options not written");
    }
    m.base.pixels = reinterpret_cast<volatile uint32_t*>(abi::pci_bar_va(pinfo, 0));
    if (!mga_srv_attach(&m, static_cast<size_t>(pinfo.bar[0].map_size))) {
        usr::KlogLine(ring).s("[mga] ").s(chip->name).s(": no mode, revision ").x(m.srv_rev).s(", video memory ").u(static_cast<uint32_t>(m.base.vram_bytes >> 10)).s(" KiB");
        return nullptr;
    }
    usr::KlogLine(ring).s("[mga] ").s(chip->name).s(" revision ").x(m.srv_rev ? m.srv_rev : pinfo.rev).s(", video memory ").u(static_cast<uint32_t>(m.base.vram_bytes >> 10))
        .s(" KiB, ").u(m.base.width).s("x").u(m.base.height).s("x").u(m.base.depth()).s(m.edid.valid ? ", EDID" : ", no EDID");
    return &m.base;
}

// The hooks, then the chip as mga_srv_init leaves it; m holds mmio, srv and pixels
bool mga_srv_attach(MgaDev* m, size_t bar_bytes) {
    MgaDev& d = *m;
    d.base.name = d.srv->name;
    d.base.hw_present = true;
    d.base.hw_2d_accel = true;
    d.base.hw_fill_rect = mga_hw_fill_rect;
    d.base.hw_blit_2d = mga_hw_blit_2d;
    d.base.hw_blit_mono1bpp = mga_hw_blit_mono1bpp;
    d.base.hw_vram_clear = mga_hw_vram_clear;
    d.base.hw_set_mode = mga_srv_set_mode;
    d.base.hw_set_scanout = mga_srv_set_scanout;
    d.base.hw_get_modes = mga_srv_get_modes;
    d.base.hw_wait_idle = mga_wait_idle;
    d.base.hw_flush = mga_hw_flush;
    d.base.hw_fence = mga_hw_fence;
    d.base.hw_fence_passed = mga_hw_fence_passed;
    d.base.hw_stop = mga_stop;
    d.base.hw_status = mga_hw_status;
    return mga_srv_init(m, bar_bytes);
}

} // namespace fb::mga
