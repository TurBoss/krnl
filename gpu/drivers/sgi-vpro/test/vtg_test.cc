// Host test: the VPro VTG compiler port against the Linux odyssey_vtg.c it was ported from
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/common/mode.h"
#include "drivers/sgi-vpro/vpro_vtg.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

extern "C" {
#include "odyssey_vtg.h"
}

namespace usr { // the allocator of gpu::Vec
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

namespace {

using namespace fb::modes;
namespace vp = fb::vpro;

#include "drivers/common/dmt_data.h"

struct Case {
    char name[96];
    odsy_timing o;
    odsy_field of[vp::kVtgMaxFields + 1];
    vp::Field pf[vp::kVtgMaxFields + 1];
};

int g_modes, g_ok, g_err, g_fail, g_codes[5];

odsy_vsync_style to_c(vp::VsyncStyle s) {
    return s == vp::VsyncStyle::Block ? ODSY_VSYNC_BLOCK : s == vp::VsyncStyle::BlockSer ? ODSY_VSYNC_BLOCK_SER
                                                                                         : ODSY_VSYNC_SERRATED;
}

int map_err(int e) {
    switch (e) {
    case 0: return 0;
    case -ERANGE: return vp::kVtgRange;
    case -EINVAL: return vp::kVtgInvalid;
    case -ENOMEM: return vp::kVtgNoMem;
    case -E2BIG: return vp::kVtgTooBig;
    default: return 1000 + e; // -EOVERFLOW has no port equivalent: the event list grows
    }
}

void fail(const char* name, const char* what, long a, long b) {
    if (g_fail++ < 20) printf("MISMATCH %s: %s original %ld port %ld\n", name, what, a, b);
}

// The test fills the port's Timing; the original's struct is derived from it.
void run(const char* name, const vp::Timing& t) {
    Case c = {};
    snprintf(c.name, sizeof(c.name), "%s", name);
    c.o.hact = t.hact, c.o.hfp = t.hfp, c.o.hs = t.hs, c.o.hbp = t.hbp;
    c.o.vact = t.vact, c.o.vfp = t.vfp, c.o.vs = t.vs, c.o.vbp = t.vbp;
    c.o.clock_hz = t.clock_hz, c.o.ttl_sync = t.ttl_sync, c.o.style = to_c(t.style);
    c.o.gen_scan = t.gen_scan, c.o.stereo = t.stereo, c.o.builtin = t.builtin, c.o.nfield = t.nfield;
    for (uint32_t i = 0; t.field && i < t.nfield && i <= vp::kVtgMaxFields; i++) {
        const vp::Field& f = t.field[i];
        c.of[i] = {f.vs, f.vbp, f.vact, f.vfp, to_c(f.style), f.eye};
    }
    c.o.field = t.field ? c.of : nullptr;

    odsy_vtg ov = {};
    vp::Vtg pv;
    const int oc = odsy_vtg_check(&c.o), pc = vp::vtg_check(t);
    const int orc = odsy_vtg_build(&c.o, &ov), prc = vp::vtg_build(t, pv);
    const int before = g_fail;
    g_modes++;
    if (map_err(oc) != pc) fail(name, "check", oc, pc);
    if (map_err(orc) != prc) fail(name, "build", orc, prc);
    // scalars are filled in the same order, also on the way to an error
    for (int i = 0; i < 8; i++) {
        if (ov.ics[i] != pv.ics[i]) fail(name, "ics", ov.ics[i], pv.ics[i]);
        if (ov.ami[i] != pv.ami[i]) fail(name, "ami", ov.ami[i], pv.ami[i]);
    }
    for (int i = 0; i < 12; i++)
        if (ov.gen[i] != pv.gen[i]) fail(name, "gen", ov.gen[i], pv.gen[i]);
    const uint32_t os[] = {ov.dcb, ov.ddc, ov.i2c, ov.dac, ov.dp, ov.sm, ov.vtg_control, ov.vtg_init,
                           ov.vtg_chanen, ov.width, ov.height, ov.stereo, ov.ami_khz, ov.ics_khz};
    const uint32_t ps[] = {pv.dcb, pv.ddc, pv.i2c, pv.dac, pv.dp, pv.sm, pv.vtg_control, pv.vtg_init,
                           pv.vtg_chanen, pv.width, pv.height, pv.stereo, pv.ami_khz, pv.ics_khz};
    static const char* const sn[] = {"dcb", "ddc", "i2c", "dac", "dp", "sm", "vtg_control", "vtg_init",
                                     "vtg_chanen", "width", "height", "stereo", "ami_khz", "ics_khz"};
    for (size_t i = 0; i < sizeof(os) / sizeof(os[0]); i++)
        if (os[i] != ps[i]) fail(name, sn[i], os[i], ps[i]);
    if (ov.nframe != pv.frame.size()) fail(name, "nframe", ov.nframe, long(pv.frame.size()));
    if (ov.nline != pv.line.size()) fail(name, "nline", ov.nline, long(pv.line.size()));
    for (uint32_t i = 0; i < ov.nframe && i < pv.frame.size(); i++)
        if (ov.frame[i] != pv.frame[i]) {
            fail(name, "frame word", ov.frame[i], pv.frame[i]);
            break;
        }
    for (uint32_t i = 0; i < ov.nline && i < pv.line.size(); i++)
        if (ov.line[i] != pv.line[i]) {
            fail(name, "line word", ov.line[i], pv.line[i]);
            break;
        }
    if (g_fail == before) (orc ? g_err : g_ok)++;
    if (prc <= 0 && prc >= -4) g_codes[-prc]++;
    odsy_vtg_free(&ov);
}

vp::Timing from_mode(const ModeTiming& m) {
    vp::Timing t;
    t.hact = m.hdisplay, t.hfp = m.hsync_start - m.hdisplay, t.hs = m.hsync_end - m.hsync_start;
    t.hbp = m.htotal - m.hsync_end;
    t.vact = m.vdisplay, t.vfp = m.vsync_start - m.vdisplay, t.vs = m.vsync_end - m.vsync_start;
    t.vbp = m.vtotal - m.vsync_end;
    t.clock_hz = m.clock * 1000;
    t.ttl_sync = (m.flags & kModeNHSync) && (m.flags & kModeNVSync) ? 3 : 1;
    return t;
}

vp::Timing from_row(const DmtRow& r) {
    ModeTiming m;
    m.clock = r.clock;
    m.hdisplay = r.hd, m.hsync_start = r.hss, m.hsync_end = r.hse, m.htotal = r.ht;
    m.vdisplay = r.vd, m.vsync_start = r.vss, m.vsync_end = r.vse, m.vtotal = r.vt;
    m.flags = r.flags;
    return from_mode(m);
}

// The base timing plus the record variants of the driver: syncs, CSYNC shapes, built-in, stereo scan
void run_variants(const char* name, const vp::Timing& base, bool all) {
    char n[96];
    run(name, base);
    vp::Timing t = base;
    t.ttl_sync = base.ttl_sync == 3 ? 1 : 3;
    snprintf(n, sizeof(n), "%s ttl%u", name, t.ttl_sync);
    run(n, t);
    if (!all) return;
    t = base;
    t.style = vp::VsyncStyle::BlockSer, t.builtin = true;
    snprintf(n, sizeof(n), "%s block_ser builtin", name);
    run(n, t);
    t = base;
    t.style = vp::VsyncStyle::Serrated, t.gen_scan = 5, t.stereo = true;
    snprintf(n, sizeof(n), "%s serrated gen5 stereo", name);
    run(n, t);
    t = base;
    t.ttl_sync = 0;
    snprintf(n, sizeof(n), "%s ttl0", name);
    run(n, t);
    t.ttl_sync = 7;
    snprintf(n, sizeof(n), "%s ttl7", name);
    run(n, t);
}

constexpr vp::Field eyes(uint32_t vs, uint32_t vbp, uint32_t vact, uint32_t vfp, uint32_t eye) {
    return {vs, vbp, vact, vfp, vp::VsyncStyle::Serrated, eye};
}

// Odyssey stereo presets (odyssey_kms.c) and synthetic multi-field formats
void run_fields(const char* name, uint32_t hact, uint32_t hfp, uint32_t hs, uint32_t hbp, uint32_t hz,
                const vp::Field* f, uint32_t nf) {
    const vp::Field f0 = f ? f[0] : eyes(6, 30, 768, 3, vp::kEyeLeft);
    vp::Timing t;
    t.hact = hact, t.hfp = hfp, t.hs = hs, t.hbp = hbp;
    t.vact = f0.vact, t.vfp = f0.vfp, t.vs = f0.vs, t.vbp = f0.vbp;
    t.clock_hz = hz, t.style = f0.style, t.gen_scan = 5, t.stereo = true;
    t.field = f, t.nfield = nf;
    run(name, t);
}

uint32_t g_rng = 0x2545f491;
uint32_t rnd(uint32_t lo, uint32_t hi) {
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 17, g_rng ^= g_rng << 5;
    return lo + g_rng % (hi - lo + 1);
}

} // namespace

int main() {
    char n[96];

    for (const DmtRow& r : kDmtModes) {
        snprintf(n, sizeof(n), "DMT %ux%u %u kHz%s", r.hd, r.vd, r.clock, r.rb ? " RB" : "");
        run_variants(n, from_row(r), true);
    }
    for (const DmtRow& r : kEstModes) {
        snprintf(n, sizeof(n), "EST %ux%u %u kHz", r.hd, r.vd, r.clock);
        run(n, from_row(r));
    }
    static constexpr uint16_t cvt[][3] = {
        {640, 480, 60}, {640, 480, 72}, {640, 480, 75}, {800, 600, 56}, {800, 600, 60}, {800, 600, 72},
        {800, 600, 75}, {1024, 768, 60}, {1024, 768, 70}, {1024, 768, 75}, {1024, 768, 85}, {1152, 864, 75},
        {1280, 720, 60}, {1280, 960, 60}, {1280, 1024, 60}, {1280, 1024, 72}, {1280, 1024, 75}, {1280, 1024, 85},
        {1600, 1200, 60}, {1680, 1050, 60}, {1920, 1080, 60}, {1920, 1080, 72}, {1920, 1200, 60}, {1366, 768, 60},
        {1440, 900, 75}, {2048, 1536, 60}, {2560, 1440, 50}, {1600, 900, 72}, {720, 576, 50}, {854, 480, 85},
    };
    for (const auto& c : cvt)
        for (int rb = 0; rb < 2; rb++) {
            ModeTiming m;
            if (!mode_cvt(c[0], c[1], c[2], rb, m)) continue;
            snprintf(n, sizeof(n), "CVT %ux%u@%u%s", c[0], c[1], c[2], rb ? " RB" : "");
            run_variants(n, from_mode(m), false);
        }
    // CEA-861 1280x720@60, 1920x1080@60 and the driver's presets with VOF DesiredFrequency
    run_variants("CEA 1280x720@60", {1280, 110, 40, 220, 720, 5, 5, 20, 74250000}, false);
    run_variants("CEA 1920x1080@60", {1920, 88, 44, 148, 1080, 4, 5, 36, 148500000}, false);
    run("1280x1024_60 preset", {1280, 48, 112, 248, 1024, 1, 3, 38, 107964480});
    run("1280x720_72 preset", {1280, 48, 96, 232, 720, 3, 3, 36, 90858570});
    vp::Timing b72 = {1280, 30, 140, 230, 1024, 3, 3, 35, 129250000};
    b72.style = vp::VsyncStyle::BlockSer, b72.builtin = true;
    run("built-in 1280x1024_72", b72);

    const vp::Field st768[] = {eyes(6, 30, 768, 3, vp::kEyeLeft), eyes(3, 33, 768, 3, vp::kEyeRight)};
    const vp::Field st1024[] = {eyes(6, 42, 1024, 2, vp::kEyeLeft), eyes(3, 45, 1024, 2, vp::kEyeRight)};
    run_fields("1024x768_96s", 1024, 26, 104, 182, 103502592, st768, 2);
    run_fields("1280x1024_96s", 1280, 40, 148, 104, 162079488, st1024, 2);
    run_fields("1280x1024_100s", 1280, 62, 200, 268, 194394000, st1024, 2);
    vp::Field many[vp::kVtgMaxFields + 1];
    for (uint32_t i = 0; i <= vp::kVtgMaxFields; i++)
        many[i] = {i ? 3u : 4u, 10 + i, 480, 2 + i % 3, i % 2 ? vp::VsyncStyle::Block : vp::VsyncStyle::Serrated,
                   1 + i % 3};
    static constexpr uint32_t nfs[] = {3, 4, 5, 8, 16, 17};
    for (uint32_t nf : nfs) {
        snprintf(n, sizeof(n), "%u fields 640x480", nf);
        run_fields(n, 640, 16, 96, 48, 25175000 * (nf < 8 ? nf : 7), many, nf);
    }
    vp::Field bad[2] = {eyes(6, 30, 768, 3, vp::kEyeLeft), eyes(3, 33, 768, 3, 0)};
    run_fields("field eye 0", 1024, 26, 104, 182, 103502592, bad, 2);
    bad[1].eye = vp::kEyeRight, bad[0].vact = 767;
    run_fields("field 0 vact mismatch", 1024, 26, 104, 182, 103502592, bad, 2);
    run_fields("no field array", 1024, 26, 104, 182, 103502592, nullptr, 2);

    // limits and table overflows
    run("clock low", {640, 16, 96, 48, 480, 10, 2, 33, 11999999});
    run("clock min", {640, 16, 96, 48, 480, 10, 2, 33, 12000000});
    run("clock max", {1600, 64, 192, 304, 1200, 1, 3, 46, 202600000});
    run("clock high", {1600, 64, 192, 304, 1200, 1, 3, 46, 202600001});
    run("hact 4096", {4096, 64, 64, 64, 480, 3, 3, 10, 200000000});
    run("hact 4097", {4097, 64, 64, 64, 480, 3, 3, 10, 200000000});
    run("vact 2048", {640, 16, 96, 48, 2048, 3, 3, 10, 100000000});
    run("vact 2049", {640, 16, 96, 48, 2049, 3, 3, 10, 100000000});
    run("vs 1", {640, 16, 96, 48, 480, 10, 1, 33, 25175000});
    run("hs 0", {640, 16, 0, 144, 480, 10, 2, 33, 25175000});
    run("min hblank 64", {1024, 20, 20, 24, 768, 3, 6, 29, 60000000});
    run("min hblank 63", {1024, 20, 20, 23, 768, 3, 6, 29, 60000000});
    run("min hblank 128-w%64", {1000, 40, 40, 48, 768, 3, 6, 29, 60000000});
    run("line > 32768", {4096, 28000, 400, 400, 480, 3, 3, 10, 200000000});
    run("line 32768 (line table)", {4096, 27872, 400, 400, 480, 3, 3, 10, 200000000});
    run("long porches 2048", {2048, 9000, 400, 900, 600, 3, 3, 10, 150000000});
    run("gen_scan 2", {640, 16, 96, 48, 480, 10, 2, 33, 25175000, 1, vp::VsyncStyle::Block, 2});

    // deterministic random geometries across the supported range
    for (int i = 0; i < 400; i++) {
        vp::Timing t;
        t.hact = rnd(80, 300) * 8, t.hfp = rnd(1, 200), t.hs = rnd(1, 300), t.hbp = rnd(1, 400);
        t.vact = rnd(470, 1300), t.vfp = rnd(0, 40), t.vs = rnd(1, 12), t.vbp = rnd(0, 60);
        t.clock_hz = rnd(11000000, 210000000);
        t.ttl_sync = rnd(0, 3), t.style = vp::VsyncStyle(rnd(0, 2)), t.gen_scan = rnd(0, 7) ? 1 : 5;
        t.builtin = !rnd(0, 7), t.stereo = !rnd(0, 7);
        snprintf(n, sizeof(n), "random %d %ux%u %u Hz", i, t.hact, t.vact, t.clock_hz);
        run(n, t);
    }

    printf("%d modes: %d built, %d refused with the same error (range %d, invalid %d, nomem %d, too big %d), "
           "%d mismatched\n", g_modes, g_ok, g_err, g_codes[1], g_codes[2], g_codes[3], g_codes[4],
           g_modes - g_ok - g_err);
    if (g_fail) {
        printf("VTG TEST FAIL\n");
        return 1;
    }
    printf("VTG TEST PASS %d modes\n", g_modes);
    return 0;
}
