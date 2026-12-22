// SGI IMPACT mode setting: MgrasSetTiming (MS §3, §10), PCD clock chip, RDRAM layouts, modes from the EDID
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Port of the mesa-remeber drm/impact impact_mode.c. The video format generator is impact_vfc.cc.

#include "drivers/common/mode.h"
#include "drivers/sgi-impact/impact.h"
#include "drivers/sgi-impact/impact_ge.h"

namespace fb::impact {

namespace {

constexpr uint32_t kModeMaxClockKhz = 160000; // DAC PLL limit of the rules

// PCD clock chip bytes, first entry with max MHz >= the pixel clock (MS §6)
struct ModePcdRow {
    uint32_t mhz;
    uint8_t b[7];
};
constexpr ModePcdRow kModePcd[] = {
    {12, {0x05, 0x20, 0x00, 0x25, 0x09, 0x04, 0x00}},  {16, {0x05, 0x20, 0x00, 0x26, 0x09, 0x04, 0x00}},
    {25, {0x05, 0x10, 0x00, 0x25, 0x04, 0x02, 0x00}},  {32, {0x05, 0x20, 0x00, 0x26, 0x09, 0x04, 0x00}},
    {50, {0x05, 0x00, 0x00, 0x25, 0x04, 0x02, 0x01}},  {64, {0x05, 0x00, 0x00, 0x26, 0x04, 0x02, 0x01}},
    {100, {0x01, 0x00, 0x00, 0x25, 0x04, 0x02, 0x03}}, {133, {0x00, 0x00, 0x00, 0x25, 0x05, 0x00, 0x06}},
    {160, {0x00, 0x00, 0x00, 0x26, 0x05, 0x00, 0x06}},
};

// Shipped MGRAS formats (usr/gfx/ucode/MGRAS/vof[/2RSS]) whose tables the generator reproduces byte for byte for 1
// and 2 RSS (test/mode_test.cc); the exact pixel clock in Hz, which the kHz of a mode loses
struct ModePreset {
    uint32_t pixclk;
    uint16_t h[4], v[4]; // active, front porch, sync, back porch
};
constexpr ModePreset kModePresets[] = {
    {25163040, {640, 16, 96, 48}, {480, 10, 2, 33}},     // 640x480_60
    {89571471, {1280, 32, 120, 248}, {1024, 26, 3, 35}}, // 1280x1024_49
    {89570930, {1280, 32, 120, 248}, {1024, 3, 3, 35}},  // 1280x1024_50
};

struct ModeTables {
    VfcOut o;
    uint32_t pixclk = 0, width = 0, height = 0;
};

uint32_t mode_refresh_of(const abi::DrmModeInfo& m) {
    const uint32_t tot = uint32_t{m.htotal} * m.vtotal;
    return tot ? static_cast<uint32_t>((uint64_t{m.clock_khz} * 1000 + tot / 2) / tot) : 0;
}

// The preset of a timing: same geometry, clock within the 0.5% VESA tolerance
const ModePreset* mode_find_preset(const abi::DrmModeInfo& m) {
    for (const ModePreset& p : kModePresets) {
        const uint32_t hss = p.h[0] + p.h[1], hse = hss + p.h[2], vss = p.v[0] + p.v[1], vse = vss + p.v[2];
        const uint64_t hz = uint64_t{m.clock_khz} * 1000, d = hz > p.pixclk ? hz - p.pixclk : p.pixclk - hz;
        if (m.width == p.h[0] && m.hsync_start == hss && m.hsync_end == hse && m.htotal == hse + p.h[3] &&
            m.height == p.v[0] && m.vsync_start == vss && m.vsync_end == vse && m.vtotal == vse + p.v[3] &&
            d * 200 <= p.pixclk)
            return &p;
    }
    return nullptr;
}

uint32_t mode_pixclk(const abi::DrmModeInfo& m) {
    const ModePreset* p = mode_find_preset(m);
    return p ? p->pixclk : m.clock_khz * 1000;
}

bool mode_to_vfc(const ImpactDev* d, const abi::DrmModeInfo& m, VfcMode& v) {
    if (m.hsync_start < m.width || m.hsync_end < m.hsync_start || m.htotal < m.hsync_end || m.vsync_start < m.height ||
        m.vsync_end < m.vsync_start || m.vtotal < m.vsync_end)
        return false;
    v.pixclk = mode_pixclk(m);
    v.hactive = m.width;
    v.hfp = m.hsync_start - m.width;
    v.hsync = m.hsync_end - m.hsync_start;
    v.hbp = m.htotal - m.hsync_end;
    v.vactive = m.height;
    v.vfp = m.vsync_start - m.height;
    v.vsync = m.vsync_end - m.vsync_start;
    v.vbp = m.vtotal - m.vsync_end;
    v.rss = d->num_rss < 1 ? 1 : d->num_rss > 2 ? 2 : d->num_rss;
    // the mgras.def rules drive both syncs active low [S]; the mode's polarity flags are not used [I]
    v.hsync_pos = v.vsync_pos = false;
    return true;
}

// Layouts in order of preference: two visible buffers with Z, DB32, Z, single. keep >= 0 starts at that entry: the
// PROM mode in the layout of IRIX's built-in table for the RSS count (2 RSS DB32 + Z, 1 RSS Z without DB32; DIR §6.7
// [T], the PROM using it is [I]), or the current layout for a timing of the same size.
bool mode_compile(const ImpactDev* d, const abi::DrmModeInfo& m, VfcOut& o, bool tables, int32_t keep, VfcError* why) {
    static constexpr bool kLayout[4][2] = {{true, true}, {true, false}, {false, true}, {false, false}};
    VfcMode v{};
    VfcError e = VfcError::kGeometry;
    if (!mode_to_vfc(d, m, v)) {
        if (why) *why = e;
        return false;
    }
    for (uint32_t i = keep > 0 ? static_cast<uint32_t>(keep) : 0; i < 4; i++) {
        v.db32 = kLayout[i][0];
        v.zbuf = kLayout[i][1];
        if (vfc_compile(v, o, false, &e)) {
            if (tables) vfc_compile(v, o, true, &e);
            break;
        }
        if (e != VfcError::kLayout) break;
    }
    if (why) *why = e;
    return e == VfcError::kNone;
}

int32_t mode_layout_index(bool db32, bool zbuf) { return (db32 ? 0 : 2) + (zbuf ? 0 : 1); }

int32_t mode_prom_layout(const ImpactDev* d) { return d->num_rss == 1 ? mode_layout_index(false, true) : 0; }

bool mode_is_prom(const ImpactDev* d, const abi::DrmModeInfo& m) {
    abi::DrmModeInfo p;
    prom_mode(d, p);
    return m.width == p.width && m.height == p.height && mode_refresh_of(m) == p.refresh_hz;
}

// mgras_pcd_write: 7 bytes LSB first, one bit per byte write, latch bit 1 on the last
void mode_pcd_write(ImpactDev* d, uint32_t mhz) {
    uint32_t e = 0;
    while (e + 1 < sizeof(kModePcd) / sizeof(kModePcd[0]) && kModePcd[e].mhz < mhz) e++;
    for (uint32_t i = 0; i < 7; i++) {
        dcb_wait(d, 8);
        for (uint32_t j = 0; j < 8; j++)
            w8(d->mmio, d->chip->pcd, static_cast<uint8_t>((kModePcd[e].b[i] >> j & 1) | (i == 6 && j == 7 ? 2 : 0)));
    }
}

// MgrasSetTiming, MS §10. full: the boot timing after a board reset (MgrasInitRasterBackend): RDRAM geometry and DIB
// pointers always, the kernel's DID frame tables. Else the same size keeps the RDRAM layout (the X server path).
bool mode_set_timing(ImpactDev* d, const ModeTables& t, bool full) {
    const Chip& c = *d->chip;
    const VfcOut& o = t.o;
    const uint32_t mhz = (t.pixclk + 500000) / 1000000;
    const bool xpath = !full && t.width == d->width && t.height == d->height;

    // MgrasSetTiming waits for nothing; the boot path after a reset runs as IRIX does
    if (!full && !wait_idle(d)) return false;
    dcb_wait(d, 8);
    xmap_dib(d, 0x20, 0);
    xmap_dib(d, 0x0c, 0);
    dcb_wait(d, 8);
    wr(d, c.clockcfg, c.clk_pll);
    dcb_wait(d, 8);
    dac_write(d, 0x0c, o.pll[0]);
    dac_write(d, 0x0f, o.pll[1]);
    dac_write(d, 0x09, o.pll[2]);
    sleep_ms(d, 101);
    // Indigo2: no PCD clock chip (§7.2.2 [T])
    if (c.pcd) mode_pcd_write(d, mhz);
    dcb_wait(d, 8);
    wr(d, c.clockcfg, c.clk_run);

    vc3_write(d, kVc3Config, 1);
    vc3_write(d, kVc3Config, mhz < 85 ? 3 : 1);
    const uint32_t nl = static_cast<uint32_t>(o.lineseq.size()), nf = static_cast<uint32_t>(o.frametab.size());
    vc3_load(d, 0, o.lineseq.data(), nl);
    // the readback mismatch count is ignored, as by IRIX's MgrasVerifyVC3SRAM caller
    (void)vc3_verify(d, 0, o.lineseq.data(), nl);
    vc3_write(d, kVc3FrameTab, kVc3FrameTabSram);
    vc3_load(d, kVc3FrameTabSram, o.frametab.data(), nf);
    (void)vc3_verify(d, kVc3FrameTabSram, o.frametab.data(), nf);

    // DID tables in the X server layout (RE-PHASE2 §1) for a new height
    if (full)
        d->did_frame[0] = 0x500, d->did_frame[1] = 0x93e;
    else if (!xpath)
        did_layout(d, t.height);
    vc3_write(d, kVc3ScanLen, static_cast<uint16_t>(t.width << 5));
    vc3_write(d, kVc3DidFrame0, static_cast<uint16_t>(d->did_frame[0]));
    vc3_write(d, kVc3DidFrame1, static_cast<uint16_t>(d->did_frame[1]));
    vc3_dctl_write(d);

    if (!xpath) {
        // RDRAM geometry; drbsize from the rules, the kernel derives it from boardinfo [S]
        vc3_write(d, kVc3DisplayCtl, 0);
        // Indigo2 (IP22 MgrasSetRSSTiming) writes these by PIO after a DCB credit wait of 1 (§7.2.5 [S]): not ported
        if (!wait_fifo(d, 4)) return false;
        Cmds cmds(d);
        cmds.rss(kRssDrbSize, o.drb_size).rss(kRssDrbPointers, o.drb_main);
        if (!cmds.flush()) return false;
        vc3_dctl_write(d);
        if (!full) {
            d->height = t.height;
            // the GE screen height before the XMAP timing (impact_ge_screenres, IRIX 640x480_60 trace [T])
            if (!ge_screenres(d)) return false;
        }
    }

    dcb_wait(d, 8);
    w8(d->mmio, c.xmap + kXmapPp1Select, 1);
    w8(d->mmio, c.xmap + kXmapIndex, 1);
    w8(d->mmio, c.xmap + kXmapConfigB, 0x48);
    dcb_wait(d, 8);
    xmap_dib(d, 0x20, o.ref_ctl);
    xmap_dib(d, 0x08, o.dib_skip);
    if (!xpath) {
        dcb_wait(d, 8);
        xmap_dib(d, 0x00, o.dib_pointer);
        dcb_wait(d, 8);
        xmap_dib(d, 0x04, o.dib_topscan);
        d->dib_topscan = o.dib_topscan;
    }
    dcb_wait(d, 8);
    xmap_dib(d, 0x0c, o.dib_ctl[0] | 0x100);
    xmap_dib(d, 0x10, o.dib_ctl[1]);
    dcb_wait(d, 8);
    xmap_dib(d, 0x14, o.dib_ctl[2]);
    xmap_dib(d, 0x18, o.dib_ctl[3]);
    dcb_wait(d, 8);
    // bits 21:20 = RSS count - 1 (DIR §6.7 [S code, T values 0x8073f/0x18073f])
    xmap_write(d, 0, kXmapConfig, 0x8073f | ((d->num_rss - 1) & 3) << 20);
    vc3_dctl_write(d);

    // What the DDX writes after a live load (MS §3a [T]): DIBTopScan of the start format (the X path skipped it), the
    // cursor control, DAC index 4 = 0xff unless blanked
    if (xpath) xmap_dib(d, 0x04, d->dib_topscan);
    vc3_write(d, kVc3CursorCtl, static_cast<uint16_t>(d->cursor_ctl));
    if (!d->blanked) {
        dcb_wait(d, 8);
        dac_write(d, 4, 0xff);
    }
    d->width = t.width;
    d->height = t.height;
    return true;
}

void mode_screen(ImpactDev* d) {
    FbDev& b = d->base;
    b.width = d->width;
    b.height = d->height;
    b.pitch = d->width * 4;
    (void)b.set_depth(32);
    b.fb_bytes = size_t{b.pitch} * b.height;
}

// The layout and screen of a timing that is on the board now
void mode_adopt(ImpactDev* d, ModeTables& t) {
    d->db32 = t.o.flag >> 17 & 1;
    d->zbuf = t.o.flag >> 16 & 1;
    d->visible_banks = t.o.visible_banks;
    d->total_banks = t.o.total_banks;
    d->drb_draw = t.o.drb_main;
    d->timing = static_cast<VfcOut&&>(t.o);
    mode_screen(d);
}

// Tables of a timing. One of the screen size keeps the RDRAM layout: the PROM's before the first mode set, else the
// current one, as the X path leaves the board's DRB as it is.
bool mode_prepare(const ImpactDev* d, const abi::DrmModeInfo& m, ModeTables& t) {
    const bool same = m.width == d->width && m.height == d->height;
    const int32_t keep = !same ? -1 : !d->mode_set ? mode_prom_layout(d) : mode_layout_index(d->db32, d->zbuf);
    if (!mode_compile(d, m, t.o, true, keep, nullptr)) return false;
    if (same && mode_layout_index(t.o.flag >> 17 & 1, t.o.flag >> 16 & 1) != keep) return false;
    t.pixclk = mode_pixclk(m);
    t.width = m.width;
    t.height = m.height;
    return true;
}

bool mode_commit(ImpactDev* d, ModeTables& t) {
    d->vc3_ctl = kVc3DctlNormal;
    // Linux recovers a hung board here (impact_hw_recover, not ported); the mode set runs in the X context
    if (!ge_x_ctx(d)) return false;
    slots_sync(d); // the new layout loses the buffers' pixels
    if (!mode_set_timing(d, t, false)) return false;
    mode_adopt(d, t);
    d->mode_set = true;
    rss_init(d);
    return slots_reset(d);
}

bool mode_to_drm(const modes::ModeTiming& t, abi::DrmModeInfo& m) {
    if (t.flags & modes::kModeInterlace) return false;
    m = abi::DrmModeInfo{};
    m.width = t.hdisplay;
    m.height = t.vdisplay;
    m.clock_khz = t.clock;
    m.hsync_start = t.hsync_start;
    m.hsync_end = t.hsync_end;
    m.htotal = t.htotal;
    m.vsync_start = t.vsync_start;
    m.vsync_end = t.vsync_end;
    m.vtotal = t.vtotal;
    m.refresh_hz = mode_refresh_of(m);
    m.flags = static_cast<uint16_t>((t.flags & modes::kModePHSync ? abi::kDrmModeFlagPHSync : 0) |
                                    (t.flags & modes::kModeNHSync ? abi::kDrmModeFlagNHSync : 0) |
                                    (t.flags & modes::kModePVSync ? abi::kDrmModeFlagPVSync : 0) |
                                    (t.flags & modes::kModeNVSync ? abi::kDrmModeFlagNVSync : 0) |
                                    (t.preferred ? abi::kDrmModeFlagPreferred : 0));
    return true;
}

bool mode_parse_edid(const ImpactDev* d, modes::EdidInfo& e) {
    return d->edid.size() >= 128 && modes::edid_parse(d->edid.data(), d->edid.size(), e) && e.valid;
}

bool mode_usable(const modes::EdidInfo* e, const modes::ModeTiming& t) {
    return t.clock <= kModeMaxClockKhz && !(t.flags & modes::kModeInterlace) && (!e || modes::mode_in_range(*e, t));
}

} // namespace

// PROM timing from the monitor ID (DDC §6): IDs 1, 9, 0xb boot 1280x1024@72 [S table], others @60
void prom_mode(const ImpactDev* d, abi::DrmModeInfo& m) {
    const bool r72 = d->monitor_id == 1 || d->monitor_id == 9 || d->monitor_id == 0xb;
    m = abi::DrmModeInfo{};
    m.width = 1280;
    m.height = 1024;
    m.clock_khz = r72 ? 129250 : 107352;
    m.hsync_start = static_cast<uint16_t>(1280 + (r72 ? 30 : 40));
    m.hsync_end = static_cast<uint16_t>(m.hsync_start + (r72 ? 140 : 120));
    m.htotal = 1680;
    m.vsync_start = 1027;
    m.vsync_end = 1030;
    m.vtotal = 1065;
    m.refresh_hz = mode_refresh_of(m);
    m.flags = abi::kDrmModeFlagNHSync | abi::kDrmModeFlagNVSync | abi::kDrmModeFlagPreferred;
}

// The PROM timing with no tables of ours writes nothing
bool mode_set(ImpactDev* d, const abi::DrmModeInfo& m) {
    if (!d->mode_set && mode_is_prom(d, m)) return true;
    ModeTables t;
    return mode_prepare(d, m, t) && mode_commit(d, t);
}

// MgrasInitRasterBackend's boot timing after a board reset: the PROM mode in IRIX's built-in layout, full path
bool mode_boot_timing(ImpactDev* d) {
    abi::DrmModeInfo m;
    prom_mode(d, m);
    ModeTables t;
    if (!mode_compile(d, m, t.o, true, mode_prom_layout(d), nullptr)) return false;
    t.pixclk = mode_pixclk(m);
    t.width = m.width;
    t.height = m.height;
    d->vc3_ctl = kVc3DctlNormal;
    if (!mode_set_timing(d, t, true)) return false;
    mode_adopt(d, t);
    d->mode_set = false;
    return true;
}

// The EDID's timing for w x h (common/mode.h); when the rules cannot generate it, the nearest of the size: other EDID
// timings, VESA within the EDID's range limits, the PROM mode
bool hw_set_mode_hook(FbDev* self, uint32_t w, uint32_t h, uint32_t depth) {
    ImpactDev* d = dev_of(self);
    if (depth != 32) return false;
    if (w == d->width && h == d->height) return mode_screen(d), true;
    modes::EdidInfo e;
    const modes::EdidInfo* edid = mode_parse_edid(d, e) ? &e : nullptr;
    modes::ModeTiming t;
    abi::DrmModeInfo m;
    ModeTables tab;
    if (!modes::mode_pick(edid, w, h, kModeMaxClockKhz, t)) {
        abi::DrmModeInfo p;
        prom_mode(d, p);
        return p.width == w && p.height == h && mode_prepare(d, p, tab) && mode_commit(d, tab);
    }
    if (mode_to_drm(t, m) && mode_prepare(d, m, tab)) return mode_commit(d, tab);
    bool found = false;
    for (size_t i = 0; edid && !found && i < e.modes.size(); i++)
        found = e.modes[i].hdisplay == w && e.modes[i].vdisplay == h && mode_usable(edid, e.modes[i]) &&
                mode_to_drm(e.modes[i], m) && mode_prepare(d, m, tab);
    if (!found && (!edid || e.has_range)) {
        found =
            modes::mode_dmt(w, h, 60, false, t) && mode_usable(edid, t) && mode_to_drm(t, m) && mode_prepare(d, m, tab);
        if (!found)
            found = modes::mode_cvt(w, h, 60, false, t) && mode_usable(edid, t) && mode_to_drm(t, m) &&
                    mode_prepare(d, m, tab);
    }
    if (!found) {
        prom_mode(d, m);
        found = m.width == w && m.height == h && mode_prepare(d, m, tab);
    }
    if (self->mode_missing)
        self->mode_missing(
            self, found ? "display: monitor timing outside the IMPACT video format rules, nearest one of the size"
                        : "display: no timing of the size that the IMPACT video format rules can generate");
    return found && mode_commit(d, tab);
}

// The EDID's timings that the rules can generate, then the PROM mode
void hw_get_modes_hook(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    ImpactDev* d = dev_of(self);
    modes::EdidInfo e;
    const bool have = mode_parse_edid(d, e);
    const size_t first = out.size();
    bool pref = false;
    VfcOut o;
    auto listed = [&](const abi::DrmModeInfo& m) {
        for (size_t i = first; i < out.size(); i++)
            if (out[i].width == m.width && out[i].height == m.height && out[i].refresh_hz == m.refresh_hz) return true;
        return false;
    };
    abi::DrmModeInfo m;
    for (size_t i = 0; have && i < e.modes.size(); i++) {
        if (!mode_usable(&e, e.modes[i]) || !mode_to_drm(e.modes[i], m) || listed(m) ||
            !mode_compile(d, m, o, false, -1, nullptr))
            continue;
        pref |= (m.flags & abi::kDrmModeFlagPreferred) != 0;
        (void)out.push(m);
    }
    prom_mode(d, m);
    if (pref) m.flags &= static_cast<uint16_t>(~abi::kDrmModeFlagPreferred);
    if (!listed(m)) (void)out.push(m);
    for (size_t i = first; i < out.size(); i++) {
        abi::DrmModeInfo& c = out[i];
        const bool cur =
            c.width == d->width && c.height == d->height &&
            (d->mode_set ? c.htotal == d->timing.htotal && c.vtotal == d->timing.vtotal : mode_is_prom(d, c));
        if (cur) {
            c.flags |= abi::kDrmModeFlagCurrent;
            break;
        }
    }
}

} // namespace fb::impact
