// intel-xe (DG1) host test: probe, uncore, LMEM/GGTT, DPLL/CDCLK, display enable order, EDID/mode selection,
// DP link training, execlists ELSP/CSB flow, blitter command encoding against the DG1 simulator and RCS 3D
// batches decoded with Mesa's intel_batch_decoder
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-xe/eu/cg_int.h"
#include "sim.h"

#include "drivers/intel-xe/display.h"
#include "drivers/intel-xe/regs.h"
#include "drivers/intel-xe/gt.h"
#include "drivers/intel-xe/xe_tables.h"
#include "drivers/intel-common/render.h"
#include "core/pipe.h"
#include "core/shader/ir.h"
#include "../xe-dec/xe_dec.h"
#include "core/mem.h"
#include "common/read_all.h" // the host mock: /proc/cmdline from usr::g_test_cmdline
#include "core/shader/interp.h"
#include "drivers/intel-common/render_rect.cc" // the test runs its internal shaders
#include "core/util/sw_pipe.h"
#include "../xe-cg-test/eusim.h"
#include "../xe-cg-test/texel.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace fb;
using namespace fb::xe;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const char* what, int line) {
    if (ok) {
        ++g_pass;
        return;
    }
    ++g_fail;
    printf("  FAIL line %d: %s\n", line, what);
}
#define CHECK(c) check((c), #c, __LINE__)
#define CHECK_EQ(a, b)                                                                                              \
    do {                                                                                                            \
        const unsigned long long va_ = (a), vb_ = (b);                                                              \
        if (va_ == vb_) ++g_pass;                                                                                   \
        else {                                                                                                      \
            ++g_fail;                                                                                               \
            printf("  FAIL line %d: %s == %s (0x%llx != 0x%llx)\n", __LINE__, #a, #b, va_, vb_);                  \
        }                                                                                                           \
    } while (0)

#define CHECK_STR(a, b)                                                                                             \
    do {                                                                                                            \
        const std::string sa_ = (a), sb_ = (b);                                                                     \
        if (sa_ == sb_) ++g_pass;                                                                                   \
        else {                                                                                                      \
            ++g_fail;                                                                                               \
            printf("  FAIL line %d: %s == \"%s\" (got \"%s\")\n", __LINE__, #a, sb_.c_str(), sa_.c_str());       \
        }                                                                                                           \
    } while (0)

void section(const char* name) { printf("== %s\n", name); }

// XE_TEST_ONLY=name[,name...]: runs only the named tests (function names without test_); sub-tests of hdmi bring up hdmi first
bool listed(const char* name) {
    const char* f = getenv("XE_TEST_ONLY");
    if (!f || !*f) return true;
    const std::string l = std::string(",") + f + ",";
    return l.find(std::string(",") + name + ",") != std::string::npos;
}
bool run_top(const char* name) {
    static const char* const tops[] = {"algorithms", "native_layout", "uncore", "hdmi", "stop", "dp", "dvi", "rcs_failure", "failures", "mtl", "mtl3d", "gen12", "disp14", "cx0", "modeset14"};
    if (listed(name)) return true;
    if (strcmp(name, "hdmi")) return false;
    const std::string l = std::string(getenv("XE_TEST_ONLY")) + ",";
    for (size_t a = 0, b; (b = l.find(',', a)) != std::string::npos; a = b + 1) {
        const std::string n = l.substr(a, b - a);
        bool top = n.empty();
        for (const char* t : tops) top |= n == t;
        if (!top) return true;
    }
    return false;
}
#define RUN(name, ...) \
    if (listed("hdmi") || listed(#name)) test_##name(__VA_ARGS__)

// ---------------------------------------------------------------------------------------------- EDID builder

struct Dtd {
    uint32_t khz;
    uint16_t ha, hb, hso, hsw, va, vb, vso, vsw;
    bool hpos, vpos;
};

void put_dtd(uint8_t* p, const Dtd& t) {
    const uint32_t c = t.khz / 10;
    p[0] = c & 0xff, p[1] = c >> 8;
    p[2] = t.ha & 0xff, p[3] = t.hb & 0xff, p[4] = static_cast<uint8_t>((t.ha >> 8) << 4 | (t.hb >> 8));
    p[5] = t.va & 0xff, p[6] = t.vb & 0xff, p[7] = static_cast<uint8_t>((t.va >> 8) << 4 | (t.vb >> 8));
    p[8] = t.hso & 0xff, p[9] = t.hsw & 0xff, p[10] = static_cast<uint8_t>((t.vso & 0xf) << 4 | (t.vsw & 0xf));
    p[11] = static_cast<uint8_t>((t.hso >> 8) << 6 | (t.hsw >> 8) << 4 | (t.vso >> 4) << 2 | (t.vsw >> 4));
    p[12] = 0x40, p[13] = 0x30, p[14] = 0x21; // 576 x 304 mm
    p[17] = static_cast<uint8_t>(0x18 | (t.vpos ? 4 : 0) | (t.hpos ? 2 : 0));
}

void checksum(uint8_t* b) {
    uint8_t s = 0;
    for (int i = 0; i < 127; ++i) s = static_cast<uint8_t>(s + b[i]);
    b[127] = static_cast<uint8_t>(-s);
}

std::vector<uint8_t> make_edid(const Dtd& pref, const Dtd* second, bool hdmi) {
    std::vector<uint8_t> e(hdmi ? 256 : 128, 0);
    const uint8_t hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    memcpy(e.data(), hdr, 8);
    e[8] = 0x60, e[9] = 0xb4; // "XET"
    e[10] = 0x01, e[16] = 1, e[17] = 30, e[18] = 1, e[19] = 4;
    e[20] = 0x80, e[21] = 58, e[22] = 30, e[23] = 120, e[24] = 0x0a;
    for (int i = 38; i < 54; ++i) e[i] = 1;
    put_dtd(&e[54], pref);
    if (second) put_dtd(&e[72], *second);
    else {
        const uint8_t name[18] = {0, 0, 0, 0xfc, 0, 'X', 'E', ' ', 'T', 'E', 'S', 'T', '\n', ' ', ' ', ' ', ' ', ' '};
        memcpy(&e[72], name, 18);
    }
    const uint8_t dummy[18] = {0, 0, 0, 0x10};
    memcpy(&e[90], dummy, 18);
    memcpy(&e[108], dummy, 18);
    e[126] = hdmi ? 1 : 0;
    checksum(e.data());
    if (hdmi) {
        uint8_t* c = &e[128];
        c[0] = 2, c[1] = 3, c[2] = 10, c[3] = 0;
        const uint8_t vsdb[6] = {0x65, 0x03, 0x0c, 0x00, 0x10, 0x00}; // HDMI VSDB, OUI 00-0C-03, address 1.0.0.0
        memcpy(&c[4], vsdb, 6);
        checksum(c);
    }
    return e;
}

constexpr Dtd k1080p{148500, 1920, 280, 88, 44, 1080, 45, 4, 5, true, true};
constexpr Dtd k720p{74250, 1280, 370, 110, 40, 720, 30, 5, 5, true, true};
constexpr Dtd k1440rb{241500, 2560, 160, 48, 32, 1440, 41, 3, 5, true, false};
constexpr Dtd k1050rb{119000, 1680, 160, 48, 32, 1050, 30, 3, 6, true, false};

FbDev* probe(sim::Sim& s) {
    static abi::IoRing ring{};
    static uint8_t regs_dummy;
    abi::PciDevInfo pi{};
    pi.vendor = abi::kPciVendIntel;
    pi.device = 0x4905;
    pi.bar[0].va = reinterpret_cast<uintptr_t>(&regs_dummy);
    pi.bar[0].map_size = pi.bar[0].size = 16u << 20;
    pi.bar[0].flags = abi::kPciBarMapped;
    pi.bar[2].va = reinterpret_cast<uintptr_t>(s.lmem);
    pi.bar[2].map_size = pi.bar[2].size = s.lmem_bar;
    pi.bar[2].flags = abi::kPciBarMapped;
    return probe_intel_xe_pci(ring, pi);
}

bool has(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

// Meteor Lake (MTL-U 0x7d45): LMEMBAR is BAR2, optionally with a firmware framebuffer in stolen memory
FbDev* probe_mtl(sim::Sim& s, uint64_t fb_off = ~0ull, uint32_t w = 0, uint32_t h = 0) {
    static abi::IoRing ring{};
    static uint8_t regs_dummy;
    abi::PciDevInfo pi{};
    pi.vendor = abi::kPciVendIntel;
    pi.device = 0x7d45;
    pi.bar[0].va = reinterpret_cast<uintptr_t>(&regs_dummy);
    pi.bar[0].map_size = pi.bar[0].size = 16u << 20;
    pi.bar[0].flags = abi::kPciBarMapped;
    pi.bar[2].va = reinterpret_cast<uintptr_t>(s.lmem);
    pi.bar[2].map_size = pi.bar[2].size = s.lmem_bar;
    pi.bar[2].flags = abi::kPciBarMapped | abi::kPciBarWc;
    pi.fb_boot_off = fb_off;
    if (fb_off != ~0ull) pi.fb_boot_bar = 2, pi.fb_boot_bpp = 32, pi.fb_boot_width = w, pi.fb_boot_height = h, pi.fb_boot_pitch = w * 4;
    return probe_intel_xe_pci(ring, pi);
}

// ---------------------------------------------------------------------------------------------- i915 references

// icl_calc_wrpll() + icl_wrpll_get_multipliers() + icl_wrpll_params_populate() + icl_calc_dpll_state() with the
// display WA #22010492432 fraction halving at 38.4 MHz (L/display/intel_dpll_mgr.c:2537-2939), ported directly.
bool ref_wrpll(int port_clock, int ref_nssc, uint32_t& cfgcr0, uint32_t& cfgcr1) {
    const int ref_clock = ref_nssc == 38400 ? 19200 : ref_nssc;
    const uint32_t afe_clock = port_clock * 5, dco_min = 7998000, dco_max = 10000000, dco_mid = (dco_min + dco_max) / 2;
    static const int dividers[] = {2,  4,  6,  8,  10, 12, 14, 16, 18, 20, 24, 28, 30, 32, 36,  40,
                                   42, 44, 48, 50, 52, 54, 56, 60, 64, 66, 68, 70, 72, 76, 78,  80,
                                   84, 88, 90, 92, 96, 98, 100, 102, 3, 5, 7, 9, 15, 21};
    uint32_t best_dco = 0, best_c = 0xffffffffu;
    int best_div = 0, pdiv = 0, qdiv = 0, kdiv = 0;
    for (int d : dividers) {
        const uint32_t dco = afe_clock * d;
        if (dco <= dco_max && dco >= dco_min) {
            const uint32_t c = static_cast<uint32_t>(abs(static_cast<int>(dco - dco_mid)));
            if (c < best_c) best_c = c, best_div = d, best_dco = dco;
        }
    }
    if (!best_div) return false;
    if (best_div % 2 == 0) {
        if (best_div == 2) pdiv = 2, qdiv = 1, kdiv = 1;
        else if (best_div % 4 == 0) pdiv = 2, qdiv = best_div / 4, kdiv = 2;
        else if (best_div % 6 == 0) pdiv = 3, qdiv = best_div / 6, kdiv = 2;
        else if (best_div % 5 == 0) pdiv = 5, qdiv = best_div / 10, kdiv = 2;
        else if (best_div % 14 == 0) pdiv = 7, qdiv = best_div / 14, kdiv = 2;
    } else if (best_div == 3 || best_div == 5 || best_div == 7) {
        pdiv = best_div, qdiv = 1, kdiv = 1;
    } else {
        pdiv = best_div / 3, qdiv = 1, kdiv = 3;
    }
    const uint32_t pk = kdiv == 1 ? 1 : kdiv == 2 ? 2 : 4;
    const uint32_t pp = pdiv == 2 ? 1 : pdiv == 3 ? 2 : pdiv == 5 ? 4 : 8;
    const uint32_t dco = static_cast<uint32_t>((uint64_t{best_dco} << 15) / ref_clock);
    uint32_t frac = dco & 0x7fff;
    if (ref_nssc == 38400) frac = (frac + 1) / 2; // DIV_ROUND_CLOSEST(dco_fraction, 2)
    cfgcr0 = frac << 10 | dco >> 15;
    cfgcr1 = static_cast<uint32_t>(qdiv) << 10 | (qdiv == 1 ? 0 : 1u << 9) | pk << 6 | pp << 2;
    return true;
}

// intel_link_compute_m_n() with compute_m_n() and intel_reduce_m_n_ratio() (L/display/intel_display.c).
void ref_m_n(uint32_t pixel, uint32_t bpp, uint32_t lanes, uint32_t rate, uint32_t out[4]) {
    auto reduce = [](uint32_t& m, uint32_t& n) {
        while (m > 0xffffff || n > 0xffffff) m >>= 1, n >>= 1;
    };
    const uint32_t data_m = static_cast<uint32_t>((uint64_t{pixel} * bpp * 16 + 1000000ull * 16 * 8 / 1000000 - 1) /
                                                  (16 * 8)); // intel_dp_effective_data_rate(), overhead 1000000
    const uint32_t data_n = static_cast<uint32_t>(uint64_t{rate} * 10 * lanes * 800000 / (1000000ull * 8));
    uint32_t m = static_cast<uint32_t>(uint64_t{data_m} * 0x8000000 / data_n), n = 0x8000000;
    reduce(m, n);
    out[0] = m, out[1] = n;
    m = static_cast<uint32_t>(uint64_t{pixel} * 0x80000 / rate), n = 0x80000;
    reduce(m, n);
    out[2] = m, out[3] = n;
}

// ---------------------------------------------------------------------------------------------- tests

void test_algorithms() {
    section("DPLL / CDCLK / DP algorithms");
    PllState s;
    CHECK(wrpll_calc(148500, 38400, s));
    CHECK_EQ(s.cfgcr0, 0x001001D0u);
    CHECK_EQ(s.cfgcr1, 0x00000E84u);
    CHECK_EQ(pll_freq(s, 38400), 148500u);
    CHECK(dp_pll_calc(270000, 38400, s));
    CHECK_EQ(s.cfgcr0, 0x00E001A5u);
    CHECK_EQ(s.cfgcr1, 0x00000088u);
    CHECK_EQ(pll_freq(s, 38400), 270000u);
    for (uint32_t r : {162000u, 540000u, 810000u}) {
        CHECK(dp_pll_calc(r, 38400, s));
        CHECK_EQ(pll_freq(s, 38400), r);
    }
    CHECK(!dp_pll_calc(123456, 38400, s));

    uint32_t mismatches = 0, checked = 0, freq_off = 0;
    for (uint32_t clk = 25000; clk <= 340000; clk += 250) {
        uint32_t c0, c1;
        const bool ref_ok = ref_wrpll(static_cast<int>(clk), 38400, c0, c1);
        const bool ok = wrpll_calc(clk, 38400, s);
        ++checked;
        if (ok != ref_ok || (ok && (s.cfgcr0 != c0 || s.cfgcr1 != c1))) ++mismatches;
        if (ok) {
            const uint32_t f = pll_freq(s, 38400);
            if (f + clk / 500 < clk || f > clk + clk / 500) ++freq_off;
        }
    }
    printf("  WRPLL sweep 25..340 MHz: %u clocks, %u mismatches vs i915 port, %u readback off >0.2%%\n", checked,
           mismatches, freq_off);
    CHECK_EQ(mismatches, 0u);
    CHECK_EQ(freq_off, 0u);

    CHECK_EQ(cdclk_for_pixclk(148500), 74250u);
    CHECK_EQ(cdclk_for_pixclk(594000), 297000u);

    DpMn mn;
    uint32_t ref[4];
    dp_m_n(148500, 24, 4, 162000, mn);
    ref_m_n(148500, 24, 4, 162000, ref);
    CHECK_EQ(mn.data_m, ref[0]);
    CHECK_EQ(mn.data_n, ref[1]);
    CHECK_EQ(mn.link_m, ref[2]);
    CHECK_EQ(mn.link_n, ref[3]);
    CHECK_EQ(mn.data_m, 0x580000u);
    CHECK_EQ(mn.data_n, 0x800000u);
    CHECK_EQ(mn.link_m, 480597u);
    CHECK_EQ(mn.tu, 64u);
    dp_m_n(241500, 24, 4, 270000, mn);
    ref_m_n(241500, 24, 4, 270000, ref);
    CHECK_EQ(mn.data_m, ref[0]);
    CHECK_EQ(mn.link_m, ref[2]);
    // 8b/10b SST: required kB/s close to pixel clock x 3 bytes, never below it
    const uint32_t req = dp_required_rate(148500, 1920, 4, 24);
    CHECK(req >= 445500 && req < 445500 * 1.01);
}

void test_uncore() {
    section("forcewake / pcode / LMEM / GGTT");
    sim::Sim s(256u << 20);
    Device& d = *gpu::make<Device>();
    d.lmem_cpu = s.lmem;
    d.lmem_bar = s.lmem_bar;
    fw_init(d);
    for (uint32_t set : {0xa278u, 0xa188u, 0xa540u, 0xa548u, 0xa560u}) CHECK(s.first_write(set, ~0u, 0xefff0000u) >= 0);
    CHECK(fw_get(d, kFwGt | kFwRender));
    CHECK_EQ(s.rd(0x130044) & 1, 1u);
    CHECK_EQ(s.rd(0x0d84) & 1, 1u);
    CHECK(fw_get(d, kFwGt));
    fw_put(d, kFwGt);
    CHECK_EQ(s.rd(0x130044) & 1, 1u); // still held once
    fw_put(d, kFwGt | kFwRender);
    CHECK_EQ(s.rd(0x130044) & 1, 0u);

    s.fw_needs_fallback = true;
    const size_t t0 = s.trace.size();
    CHECK(fw_get(d, kFwVebox0));
    CHECK(s.first_write(0xa560, ~0u, 0x80008000u, t0) >= 0); // fallback kick
    fw_put(d, kFwVebox0);
    s.fw_needs_fallback = false;

    s.pcode_init_polls = 4;
    CHECK(pcode_wait_init(d, 100));
    s.pcode_never = true;
    CHECK(!pcode_wait_init(d, 20));
    s.pcode_never = false;

    CHECK(lmem_init(d));
    CHECK_EQ(d.lmem_size, 0xff800000ull);
    CHECK_EQ(d.dsm_base, 0xfb800000ull);
    CHECK_EQ(d.lmem_bar, 256ull << 20);
    CHECK(ggtt_init(d, 8u << 20));
    CHECK_EQ(d.ggtt_size, 4ull << 30);
    const uint64_t scratch_pte = d.scratch.lmem | 3;
    CHECK_EQ(s.gtt[0], scratch_pte);
    CHECK_EQ(s.gtt[(1u << 20) - 1], scratch_pte);

    Mem m = lmem_alloc(d, 5 * kPage, kPage, true);
    CHECK(m && m.lmem >= kLmemReserved && m.lmem + m.size <= d.lmem_bar);
    CHECK(ggtt_map(d, m));
    for (uint32_t i = 0; i < 5; ++i) CHECK_EQ(s.gtt[(m.gtt >> 12) + i], (m.lmem + i * kPage) | 3);
    CHECK_EQ(d.maps.size(), 1u);
    const uint64_t gtt = m.gtt;
    lmem_free(d, m);
    CHECK_EQ(s.gtt[gtt >> 12], scratch_pte);
    CHECK_EQ(d.maps.size(), 0u);
    Mem big = lmem_alloc(d, 64u << 20, kPage, false); // GPU-only window
    CHECK(big && big.lmem >= d.lmem_bar);
}

struct Ref { // CPU reference of the first bytes of the pool
    std::vector<uint32_t> px;
    uint32_t* mem = nullptr;
};

void fill_ref(Ref& r, uint32_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t c) {
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) r.px[(off + (y + j) * pitch) / 4 + x + i] = c;
}

void copy_ref(uint32_t* v, uint32_t doff, uint32_t soff, uint32_t pitch, uint32_t dx, uint32_t dy, uint32_t sx,
              uint32_t sy, uint32_t w, uint32_t h) {
    std::vector<uint32_t> tmp(size_t{w} * h);
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) tmp[j * w + i] = v[(soff + (sy + j) * pitch) / 4 + sx + i];
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) v[(doff + (dy + j) * pitch) / 4 + dx + i] = tmp[j * w + i];
}

bool ref_equal(const Ref& r) { return !memcmp(r.px.data(), r.mem, r.px.size() * 4); }

// Raw 1, 2 and 4 byte fills and copies between surfaces of different pitches against byte-wise references.
void test_areas(sim::Sim& s, FbDev* fb) {
    Device& d = dev(fb);
    CHECK(d.blt_narrow && d.blt_fast32 && d.blt_tiled && fb->hw_fill_area && fb->hw_copy_area);
    const uint64_t pool = d.scanout.gtt, ao = 60u << 20, bo = 61u << 20;
    auto* lm = s.lmem + d.scanout.lmem;
    auto find = [&](uint32_t op) {
        const sim::Cmd* r = nullptr;
        for (const auto& c : s.eng.history)
            if (c.dw[0] >> 29 == 2 && (c.dw[0] >> 22 & 0x7f) == op) r = &c;
        return r;
    };
    CHECK(fb->hw_fill_area(fb, {ao, 300, 7, 5}, 11, 3, 2, 0xbeef));
    CHECK(fb->hw_copy_area(fb, {bo, 700, 9, 2}, {ao, 300, 7, 5}, 11, 3, 2));
    fb->hw_wait_idle(fb);
    if (const sim::Cmd* c = find(0x44)) {
        const uint32_t want[11] = {0x51080009u, 2u << 21 | 299u, 5u << 16 | 7u, 8u << 16 | 18u, uint32_t(pool + ao),
                                   uint32_t((pool + ao) >> 32), 0, 0xbeef, 0, 0, 0};
        for (uint32_t i = 0; i < 11; ++i) CHECK_EQ(c->dw[i], want[i]);
    } else CHECK(!"XY_FAST_COLOR_BLT");
    if (const sim::Cmd* c = find(0x41)) {
        const uint32_t want[12] = {0x5048000au, 2u << 21 | 699u, 2u << 16 | 9u, 5u << 16 | 20u, uint32_t(pool + bo),
                                   uint32_t((pool + bo) >> 32), 0, 5u << 16 | 7u, 2u << 21 | 299u, uint32_t(pool + ao),
                                   uint32_t((pool + ao) >> 32), 0};
        for (uint32_t i = 0; i < 12; ++i) CHECK_EQ(c->dw[i], want[i]);
    } else CHECK(!"XY_BLOCK_COPY_BLT");

    constexpr uint32_t kH = 100, kBytes = 1024 * kH;
    for (uint32_t i = 0; i < kBytes; ++i) lm[ao + i] = static_cast<uint8_t>(i * 31 >> 3), lm[bo + i] = static_cast<uint8_t>(i * 7);
    std::vector<uint8_t> ref[2] = {{lm + ao, lm + ao + kBytes}, {lm + bo, lm + bo + kBytes}};
    uint32_t taken = 0, refused = 0;
    for (uint32_t it = 0; it < 4000; ++it) {
        const uint32_t cpp = 1u << rand() % 3, pitch[2] = {512u + 4 * (rand() % 128), 512u + 4 * (rand() % 128)};
        const uint32_t w = 1 + rand() % (256 / cpp), h = 1 + rand() % 40, di = rand() % 2, si = rand() % 2;
        const uint32_t sp = si == di ? pitch[di] : pitch[si];
        auto pos = [&] { return rand() % (512 / cpp - w); };
        const uint32_t dx = pos(), dy = rand() % (kH - h), sx = pos(), sy = rand() % (kH - h), px = rand() * 5u;
        std::vector<uint8_t>& to = ref[di];
        if (it % 3 == 0) {
            CHECK(fb->hw_fill_area(fb, {di ? bo : ao, pitch[di], dx, dy}, w, h, cpp, px));
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t i = 0; i < w * cpp; ++i)
                    to[(dy + y) * pitch[di] + dx * cpp + i] = static_cast<uint8_t>(px >> 8 * (i % cpp));
            continue;
        }
        if (!fb->hw_copy_area(fb, {di ? bo : ao, pitch[di], dx, dy}, {si ? bo : ao, sp, sx, sy}, w, h, cpp)) {
            CHECK_EQ(di, si); // only overlapping copies may be left to the caller
            ++refused;
            continue;
        }
        ++taken;
        const std::vector<uint8_t> from = ref[si];
        for (uint32_t y = 0; y < h; ++y)
            memcpy(&to[(dy + y) * pitch[di] + dx * cpp], &from[(sy + y) * sp + sx * cpp], w * cpp);
    }
    fb->hw_wait_idle(fb);
    CHECK(!memcmp(lm + ao, ref[0].data(), kBytes) && !memcmp(lm + bo, ref[1].data(), kBytes));
    CHECK(taken > 2000 && refused > 0 && refused < taken / 2);
    printf("  area copies: %u on BCS0, %u refused for overlap\n", taken, refused);

    const uint64_t end = d.scanout.size;
    CHECK(!fb->hw_fill_area(fb, {ao, 301, 0, 0}, 4, 4, 1, 0));            // pitch not a multiple of 4
    CHECK(!fb->hw_fill_area(fb, {ao + 2, 300, 0, 0}, 4, 4, 2, 0));        // base alignment
    CHECK(!fb->hw_fill_area(fb, {ao, 300, 149, 0}, 2, 1, 2, 0));          // beyond the row
    CHECK(!fb->hw_fill_area(fb, {ao, 300, 0xffffffffu, 0}, 2, 1, 1, 0));  // x + w wraps
    CHECK(!fb->hw_fill_area(fb, {ao, 300, 0, 0xffffffffu}, 1, 2, 1, 0));  // y + h wraps
    CHECK(!fb->hw_fill_area(fb, {end - 4096, 1024, 0, 0}, 4, 5, 1, 0));   // beyond the pool
    CHECK(!fb->hw_fill_area(fb, {ao, 300, 0, 0}, 4, 4, 3, 0));
    CHECK(s.eng.errors.empty());
    for (const auto& e : s.eng.errors) printf("  engine error: %s\n", e.c_str());
}

void test_blitter(sim::Sim& s, FbDev* fb) {
    section("BCS0 execlists blitter");
    Device& d = dev(fb);
    CHECK(has(s.log, "blt: BCS0 up, self-test ok"));
    CHECK(s.eng.errors.empty());
    for (const auto& e : s.eng.errors) printf("  engine error: %s\n", e.c_str());
    if (!fb->hw_fill_rect || !fb->hw_blit_2d || !fb->hw_wait_idle || !fb->pipe_copy || !fb->pipe_write || !fb->pipe_blit) {
        CHECK(!"blitter hooks installed");
        return;
    }

    // engine init (intel_execlists_submission.c, engine_fake_wa_init) and GT setup
    CHECK(s.first_write(0x220c4, ~0u, 0x3fff0102u) >= 0);
    CHECK(s.first_write(0x2229c, ~0u, 0x00080008u) >= 0);
    CHECK(s.first_write(0x2209c, ~0u, 0x01000000u) >= 0);
    CHECK(s.first_write(0x22098, ~0u, 0xffffffffu) >= 0);
    CHECK(s.first_write(0x223a0, ~0u, 0xffff0b0bu) >= 0);
    CHECK(s.first_write_any(0x22080) > s.first_write_any(0x223a0));
    const uint32_t pat[8] = {3, 1, 2, 0, 3, 3, 3, 3};
    for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(s.last_write(0x4800 + 4 * i), pat[i]);
    for (uint32_t i = 0; i < 32; ++i) {
        const uint32_t want = i == 0 || i == 24 ? 0x00100030u : i == 3 ? 0x00370033u : i == 4 ? 0x0030003fu
                              : i >= 30 ? 0x00100010u : 0x00300030u;
        CHECK_EQ(s.last_write(0xb020 + 4 * i), want);
    }
    CHECK_EQ(s.eng.lri[0x22204], 0x0202u); // BLIT_CCTL MOCS(1, 1)

    // context image, gen12_xcs_offsets
    uint64_t img;
    CHECK(s.ggtt_xlate(s.eng.lrca + 4096, img));
    const uint32_t regs1[] = {0x244, 0x034, 0x030, 0x038, 0x03c, 0x168, 0x140, 0x110, 0x1c0, 0x1c4, 0x1c8, 0x180, 0x2b4};
    const uint32_t regs2[] = {0x3a8, 0x28c, 0x288, 0x284, 0x280, 0x27c, 0x278, 0x274, 0x270};
    CHECK_EQ(s.lm32(img + 0), 0u);
    CHECK_EQ(s.lm32(img + 4), 0x11081019u);
    for (uint32_t i = 0; i < 13; ++i) CHECK_EQ(s.lm32(img + (2 + 2 * i) * 4), 0x22000u + regs1[i]);
    CHECK_EQ(s.lm32(img + 33 * 4), 0x11081011u);
    for (uint32_t i = 0; i < 9; ++i) CHECK_EQ(s.lm32(img + (34 + 2 * i) * 4), 0x22000u + regs2[i]);
    CHECK_EQ(s.lm32(img + 52 * 4), 0x05000001u);
    CHECK_EQ(s.lm32(img + 11 * 4), 0x0000f001u); // RING_CTL 64 KiB, valid
    CHECK_EQ(s.eng.force_restores, 1u);
    CHECK_EQ(s.eng.desc & 0xfff, 0x119u);
    CHECK_EQ(s.eng.desc >> 61, 3u);
    CHECK_EQ(s.eng.desc >> 37 & 0x7ff, 1u);
    CHECK(s.eng.seqno_writes >= 3);
    CHECK(s.eng.tlb_inval_cmds >= 3);

    const uint32_t pitch = fb->pitch, stride = pitch / 4, w = fb->width, h = fb->height;
    const uint64_t pool = d.scanout.gtt;

    // command encoding against i915 (XY_FAST_COLOR_BLT gen120.xml, XY_FAST_COPY_BLT intel_migrate.c)
    CHECK(fb->hw_fill_rect(fb, 0, stride, 10, 20, 30, 40, 0x123456));
    fb->hw_wait_idle(fb);
    const sim::Cmd* color = nullptr;
    for (const auto& c : s.eng.history)
        if (c.dw[0] >> 29 == 2 && (c.dw[0] >> 22 & 0x7f) == 0x44) color = &c;
    CHECK(color != nullptr);
    if (color) {
        const uint32_t want[11] = {0x51100009u, 2u << 21 | (pitch - 1), 20u << 16 | 10u, 60u << 16 | 40u,
                                   static_cast<uint32_t>(pool), static_cast<uint32_t>(pool >> 32), 0, 0x123456u, 0, 0, 0};
        for (uint32_t i = 0; i < 11; ++i) CHECK_EQ(color->dw[i], want[i]);
    }
    CHECK(fb->hw_blit_2d(fb, 0, 0, stride, 100, 200, 300, 400, 50, 60));
    fb->hw_wait_idle(fb);
    const sim::Cmd* fast = nullptr;
    for (const auto& c : s.eng.history)
        if (c.dw[0] >> 29 == 2 && (c.dw[0] >> 22 & 0x7f) == 0x42) fast = &c;
    CHECK(fast != nullptr);
    if (fast) {
        const uint32_t want[10] = {0x50800008u, 0x03000000u | pitch, 200u << 16 | 100u, 260u << 16 | 150u,
                                   static_cast<uint32_t>(pool), static_cast<uint32_t>(pool >> 32), 400u << 16 | 300u, pitch,
                                   static_cast<uint32_t>(pool), static_cast<uint32_t>(pool >> 32)};
        for (uint32_t i = 0; i < 10; ++i) CHECK_EQ(fast->dw[i], want[i]);
    }
    // pixel reads through system memory, larger than one staging buffer and with odd positions
    CHECK(fb->hw_read_rect != nullptr);
    if (fb->hw_read_rect) {
        const uint32_t rects[][4] = {{0, 0, 64, 4}, {13, 7, 101, 33}, {1, 0, 1900, 300}, {1919, 3, 1, 70}};
        for (const auto& r : rects) {
            std::vector<uint32_t> got(size_t{r[2]} * r[3] + 1, 0xdeadbeef);
            for (uint32_t y = 0; y < r[3]; ++y)
                for (uint32_t x = 0; x < r[2]; ++x) fb->pixels[(r[1] + y) * stride + r[0] + x] = (y << 16 | x) * 2654435761u;
            CHECK(fb->hw_read_rect(fb, 0, 0, stride * 4, r[0], r[1], r[2], r[3], got.data()));
            size_t bad = 0;
            for (uint32_t y = 0; y < r[3]; ++y)
                for (uint32_t x = 0; x < r[2]; ++x) bad += got[size_t{y} * r[2] + x] != (y << 16 | x) * 2654435761u;
            CHECK_EQ(bad, size_t{0});
            CHECK_EQ(got.back(), 0xdeadbeefu);
        }
        CHECK(!fb->hw_read_rect(fb, 0, 0, stride * 4, 0, 0, 4, 4, nullptr)); // small ones are cheaper directly
        // rows of 64 KiB and more, as of 4096 and 16384 RGBA32F texels
        const uint32_t wide[][5] = {{65536, 0, 0, 16384, 37}, {65536, 8191, 3, 8193, 20}, {262144, 0, 1, 65536, 9}, {262144, 32765, 2, 32771, 6}};
        for (const auto& r : wide) {
            const uint32_t words = r[0] / 4;
            std::vector<uint32_t> got(size_t{r[3]} * r[4] + 1, 0xdeadbeef);
            for (uint32_t y = 0; y < r[4]; ++y)
                for (uint32_t x = 0; x < r[3]; ++x) fb->pixels[(r[2] + y) * words + r[1] + x] = (y << 16 ^ x) * 2654435761u;
            const size_t before = s.eng.history.size();
            CHECK(fb->hw_read_rect(fb, 0, 0, r[0], r[1], r[2], r[3], r[4], got.data()));
            CHECK(s.eng.history.size() > before);
            size_t bad = 0;
            for (uint32_t y = 0; y < r[4]; ++y)
                for (uint32_t x = 0; x < r[3]; ++x) bad += got[size_t{y} * r[3] + x] != (y << 16 ^ x) * 2654435761u;
            CHECK_EQ(bad, size_t{0});
            CHECK_EQ(got.back(), 0xdeadbeefu);
        }
        CHECK(!fb->hw_read_rect(fb, 0, 0, 262208, 0, 0, 64, 4, nullptr));
        CHECK(s.eng.errors.empty());
    }
    const sim::Cmd& last = s.eng.history.back(); // fini breadcrumb tail
    CHECK(last.dw[0] == 0x02800000u || last.dw[0] == 0);

    // randomized fills and copies against a CPU reference, two surfaces of one frame each
    Ref ref;
    const uint32_t surf2 = (pitch * h + 4095) & ~4095u;
    ref.mem = reinterpret_cast<uint32_t*>(s.lmem + d.scanout.lmem);
    ref.px.assign(ref.mem, ref.mem + (surf2 * 2) / 4);
    srand(1234);
    uint32_t ops = 0, gpu_ops = 0, cpu_ops = 0;
    const uint32_t before = s.eng.loads;
    for (uint32_t it = 0; it < 6000; ++it) {
        s.exec_budget = it < 3000 ? 2048 : 24; // second half: submissions while the context still runs
        const uint32_t kind = rand() % 4;
        const uint32_t soff = rand() % 2 ? surf2 : 0, doff = rand() % 2 ? surf2 : 0;
        uint32_t rw = 1 + rand() % 200, rh = 1 + rand() % 150;
        const uint32_t x = rand() % (w - rw), y = rand() % (h - rh), c = rand() & 0xffffff;
        ++ops;
        if (kind == 0) {
            CHECK(fb->hw_fill_rect(fb, doff, stride, x, y, rw, rh, c));
            fill_ref(ref, doff, pitch, x, y, rw, rh, c);
            ++gpu_ops;
            continue;
        }
        uint32_t sx = rand() % (w - rw), sy = rand() % (h - rh);
        if (kind == 3) sx = x, sy = y + (rand() % 9) - 4 < h - rh ? y + (rand() % 9) - 4 : y; // tight vertical overlap
        if (sy > h - rh) sy = h - rh;
        if (fb->hw_blit_2d(fb, doff, soff, stride, x, y, sx, sy, rw, rh)) {
            ++gpu_ops;
        } else { // caller's CPU fallback after the hook waited for the engine
            ++cpu_ops;
            copy_ref(ref.mem, doff, soff, pitch, x, y, sx, sy, rw, rh);
        }
        copy_ref(ref.px.data(), doff, soff, pitch, x, y, sx, sy, rw, rh);
    }
    fb->hw_wait_idle(fb);
    printf("  %u random 2D ops: %u on BCS0, %u CPU fallback, %u ELSP loads, %u lite restores\n", ops, gpu_ops, cpu_ops,
           s.eng.loads - before, s.eng.lite_restores);
    CHECK(ref_equal(ref));
    CHECK(s.eng.errors.empty());
    CHECK(s.eng.loads - before > 1000); // the 64 KiB ring wrapped several times
    CHECK(cpu_ops > 0 && cpu_ops < ops / 4);
    CHECK(s.eng.lite_restores > 100);
    s.exec_budget = 2048;

    // console scroll as gpu-srv issues it (fb_scroll_up)
    CHECK(fb->hw_blit_2d(fb, 0, 0, stride, 0, 0, 0, 16, w, h - 16));
    copy_ref(ref.px.data(), 0, 0, pitch, 0, 0, 0, 16, w, h - 16);
    CHECK(fb->hw_fill_rect(fb, 0, stride, 0, h - 16, w, 16, 0x202020));
    fill_ref(ref, 0, pitch, 0, h - 16, w, 16, 0x202020);
    fb->hw_wait_idle(fb);
    CHECK(ref_equal(ref));

    // rejected requests leave memory untouched
    CHECK(!fb->hw_fill_rect(fb, 4, stride, 0, 0, 8, 8, 1));             // base not 64-byte aligned
    CHECK(!fb->hw_blit_2d(fb, 0, 0, stride, 10, 10, 12, 10, 100, 10));  // same-row overlap
    CHECK(!fb->hw_fill_rect(fb, 0, stride, 0, 0, stride + 1, 1, 1));    // wider than the pitch
    fb->hw_wait_idle(fb);
    CHECK(ref_equal(ref));

    test_areas(s, fb);

    // pipe hooks
    auto* lm = s.lmem + d.scanout.lmem;
    const uint64_t a = 32u << 20, b = 40u << 20;
    for (uint32_t i = 0; i < 200000; ++i) lm[b + i] = static_cast<uint8_t>(i * 7 + 3);
    const uint32_t copies0 = s.eng.fast_copies;
    CHECK(fb->pipe_copy(fb, a, b, 16384 * 5 + 1000));
    fb->hw_wait_idle(fb);
    CHECK(!memcmp(lm + a, lm + b, 16384 * 5 + 1000));
    CHECK(s.eng.fast_copies - copies0 == 2);
    std::vector<uint8_t> snap(lm + b, lm + b + 70000);
    CHECK(fb->pipe_copy(fb, b + 64, b, 70000)); // overlapping: CPU memmove
    CHECK(!memcmp(lm + b + 64, snap.data(), 70000));
    const uint8_t msg[13] = {'i', 'n', 't', 'e', 'l', '-', 'x', 'e', ' ', 'p', 'i', 'p', 'e'};
    CHECK(!fb->pipe_write(fb, d.scanout.size - 4, msg, sizeof(msg)));
    // dword writes travel in the batch: no wait, every alignment and size, neighbours untouched
    for (const uint32_t n : {4u, 8u, 12u, 64u, 4080u, 4084u, 8164u, 16384u})
        for (const uint32_t at : {0u, 4u}) {
            std::vector<uint8_t> data(n);
            for (auto& x : data) x = static_cast<uint8_t>(rand() >> 5);
            memset(lm + a, 0xa5, n + 16);
            const uint32_t st0 = s.stores;
            CHECK(fb->pipe_write(fb, a + at, data.data(), n));
            CHECK(s.stores == st0); // queued, not submitted yet
            fb->hw_wait_idle(fb);
            CHECK(s.stores > st0);
            CHECK(!memcmp(lm + a + at, data.data(), n));
            CHECK(lm[a + at + n] == 0xa5 && (!at || lm[a] == 0xa5));
        }
    const uint32_t one = 1, two = 2;
    CHECK(fb->pipe_write(fb, a, &one, 4) && fb->pipe_write(fb, a, &two, 4));
    fb->hw_wait_idle(fb);
    CHECK(lm[a] == 2);

    gpu::pipe::Surface ds, ss;
    ds.mem = {48u << 20, 1u << 20}, ds.width = 256, ds.height = 128, ds.pitch = 1024, ds.fmt = abi::PipeFmt::kB8G8R8A8Unorm;
    ss = ds, ss.mem.vram = 52u << 20;
    for (uint32_t i = 0; i < 256 * 128; ++i) reinterpret_cast<uint32_t*>(lm + ss.mem.vram)[i] = i * 2654435761u;
    const gpu::pipe::Rect dr{10, 20, 100, 50}, sr{30, 40, 100, 50};
    CHECK(fb->pipe_blit(fb, ds, dr, ss, sr, abi::PipeFilter::kNearest, false, false));
    fb->hw_wait_idle(fb);
    bool same = true;
    for (uint32_t y = 0; y < 50; ++y)
        same &= !memcmp(lm + ds.mem.vram + (20 + y) * 1024 + 40, lm + ss.mem.vram + (40 + y) * 1024 + 120, 400);
    CHECK(same);
    gpu::pipe::Surface s16 = ss;
    s16.fmt = abi::PipeFmt::kB5G6R5Unorm;
    const size_t rb0 = s.rcs.batches.size();
    CHECK(fb->pipe_blit(fb, ds, dr, s16, sr, abi::PipeFilter::kNearest, false, false)); // converting: RCS rect draw
    CHECK(gpu_idle(dev(fb)));
    CHECK_EQ(s.rcs.batches.size(), rb0 + 1);
    CHECK_EQ(s.eng.fast_copies, copies0 + 3);

    // PPGTT mirror of later GGTT mappings
    const uint32_t inval0 = s.tlb_inval_writes;
    Mem m = lmem_alloc(d, 3 * kPage, kPage, true);
    CHECK(ggtt_map(d, m));
    uint64_t off = 0, pte = 0;
    CHECK(s.ppgtt_xlate(m.gtt + kPage + 8, off, &pte) && off == m.lmem + kPage + 8);
    CHECK((pte & 0xfff) == (1u << 11 | 0x18 | 2 | 1));
    CHECK(s.tlb_inval_writes > inval0);
    const uint64_t va = m.gtt;
    lmem_free(d, m);
    CHECK(!s.ppgtt_xlate(va, off));

    // 2 MiB pages where they fit, small ones behind them, and small pages again in the same range
    CHECK(s.ppgtt_xlate(d.scanout.gtt, off, &pte) && off == d.scanout.lmem && (pte & 1u << 7));
    Mem big = lmem_alloc(d, 2 * kBigPage + 3 * kPage, kPage, true);
    CHECK(ggtt_map(d, big) && !(big.gtt & (kBigPage - 1)) && !(big.lmem & (kBigPage - 1)));
    const uint64_t at = big.gtt, probes[] = {0, kBigPage - 8, kBigPage + 5 * kPage + 16, 2 * kBigPage, 2 * kBigPage + 3 * kPage - 8};
    for (uint64_t p : probes) {
        CHECK(s.ppgtt_xlate(at + p, off, &pte) && off == big.lmem + p);
        CHECK_EQ(pte >> 7 & 1, p < 2 * kBigPage ? 1u : 0u);
    }
    CHECK(!s.ppgtt_xlate(at + 2 * kBigPage + 3 * kPage, off));
    lmem_free(d, big);
    for (uint64_t p : probes) CHECK(!s.ppgtt_xlate(at + p, off));
    std::vector<Mem> small;
    for (int i = 0; i < 600; ++i) {
        small.push_back(lmem_alloc(d, kPage, kPage, true));
        CHECK(ggtt_map(d, small.back()) && s.ppgtt_xlate(small.back().gtt + 4, off, &pte) && off == small.back().lmem + 4);
    }
    for (Mem& p : small) lmem_free(d, p);
    Mem again = lmem_alloc(d, kBigPage, kPage, true);
    CHECK(ggtt_map(d, again) && s.ppgtt_xlate(again.gtt + 4096, off, &pte) && (pte & 1u << 7) && off == again.lmem + 4096);
    lmem_free(d, again);

    // stale CSB entries in the HWSP: the driver reads the EXECLISTS_STATUS_BUF mirror
    s.csb_stale = true;
    for (uint32_t i = 0; i < 20; ++i) {
        CHECK(fb->hw_fill_rect(fb, 0, stride, i * 10, 0, 10, 10, 0xabcdef));
        fill_ref(ref, 0, pitch, i * 10, 0, 10, 10, 0xabcdef);
    }
    fb->hw_wait_idle(fb);
    s.csb_stale = false;
    CHECK(s.eng.mmio_csb_reads > 0);
    CHECK(ref_equal(ref));
    CHECK(s.eng.errors.empty());

}

size_t g_convert_batch = 0; // the converting blit of the blitter section

// A lost request: the engine is reset and goes on with a new context.
void test_engine_reset(sim::Sim& s, FbDev* fb) {
    section("engine reset");
    Device& d = dev(fb);
    const uint32_t stride = fb->pitch / 4;
    fb->hw_wait_idle(fb);
    s.eng.hung = true;
    for (uint32_t i = 0; i < 3; ++i) CHECK(fb->hw_fill_rect(fb, 0, stride, 0, 0, 4, 4, 0x11));
    fb->hw_wait_idle(fb);
    CHECK_EQ(s.eng.resets, 1u);
    CHECK(has(s.log, "bcs0: reset, lost requests"));
    CHECK(d.bcs->ok);
    CHECK(fb->hw_fill_rect(fb, 0, stride, 0, 0, 4, 4, 0x445566));
    fb->hw_wait_idle(fb);
    CHECK_EQ(reinterpret_cast<uint32_t*>(s.lmem + d.scanout.lmem)[3 * stride + 3], 0x445566u);
    s.rcs.hung = true;
    for (uint32_t i = 0; i < 2; ++i) CHECK(request_batch(*d.rcs, d.r3d->arena.gtt));
    CHECK(request_flush(*d.rcs));
    CHECK(request_batch(*d.rcs, d.r3d->arena.gtt));
    CHECK(engine_idle(*d.rcs));
    CHECK_EQ(s.rcs.resets, 1u);
    CHECK(has(s.log, "rcs0: reset, lost requests") && d.rcs->ok);
    const size_t n = s.rcs.batches.size();
    CHECK(request_batch(*d.rcs, d.r3d->arena.gtt) && engine_idle(*d.rcs));
    CHECK_EQ(s.rcs.batches.size(), n + 1);
    // A client that only polls its fence, behind work of either engine that is still in an open request
    auto* q = fb->pipe_query_create(fb, abi::PipeQueryType::kFence, 0);
    uint64_t v;
    for (uint32_t i = 0; i < 4; ++i) {
        sim::Engine& e = i & 1 ? s.eng : s.rcs;
        const uint32_t resets = e.resets;
        const bool hang = i < 2;
        e.hung = hang;
        if (i & 1) CHECK(fb->hw_fill_rect(fb, 0, stride, 0, 0, 4, 4, 0x11));
        else CHECK(request_batch(*d.rcs, d.r3d->arena.gtt));
        CHECK(fb->pipe_query_begin(fb, q) && fb->pipe_query_end(fb, q));
        const uint64_t t = xe::Sys::us;
        uint32_t polls = 0;
        QueryState st;
        while ((st = fb->pipe_query_result(fb, q, false, v)) == QueryState::kPending && ++polls < 100000) d.sys.sleep_ms(1);
        CHECK(st == (hang ? QueryState::kLost : QueryState::kReady));
        const uint64_t took = xe::Sys::us - t;
        CHECK_EQ(e.resets, resets + hang);
        CHECK(hang ? took > xe::kHangUs - 50000 && took < xe::kHangUs + 300000 : took < 20000);
        CHECK(d.rcs->ok && d.bcs->ok);
    }
    fb->pipe_query_destroy(fb, q);
    // No client waits: gpu-srv asks every 50 ms. Hung blitter, hung draw, a draw with endless progress, and one that gets done
    for (uint32_t i : {1u, 2u, 3u, 0u}) {
        sim::Engine& e = i == 1 ? s.eng : s.rcs;
        const uint32_t resets = e.resets;
        const size_t logged = s.log.size();
        e.hung = i;
        if (i == 1) CHECK(fb->hw_fill_rect(fb, 0, stride, 0, 0, 4, 4, 0x11));
        else CHECK(request_batch(*d.rcs, d.r3d->arena.gtt)); // still open
        const uint64_t t = xe::Sys::us;
        uint32_t looks = 0;
        for (; !fb->hw_rest(fb) && looks < 1000; ++looks) {
            if (i == 3) ++s.regs[0x2348]; // PS invocations
            d.sys.sleep_ms(50);
        }
        const uint64_t took = xe::Sys::us - t, limit = i == 3 ? intel::kRequestUs : xe::kHangUs;
        CHECK_EQ(e.resets, resets + (i ? 1 : 0));
        CHECK(i ? took > limit - 100000 && took < limit + 300000 : took < 120000);
        CHECK((s.log.find("request takes too long", logged) != std::string::npos) == (i == 3));
        CHECK(d.rcs->ok && d.bcs->ok && !d.rcs->open && fb->hw_rest(fb));
    }
    CHECK(s.eng.errors.empty() && s.rcs.errors.empty());
}

void test_blitter_hang(sim::Sim& s, FbDev* fb) {
    const uint32_t stride = fb->pitch / 4;
    fb->hw_wait_idle(fb); // the flag stops both engines: no writeback may be left for the render engine
    // engine hang: the wait times out, the blitter is switched off and the hooks fall back
    s.engine_hang = true;
    (void)fb->hw_fill_rect(fb, 0, stride, 0, 0, 4, 4, 0);
    fb->hw_wait_idle(fb);
    CHECK(has(s.log, "bcs0: timeout waiting for seqno"));
    CHECK(has(s.log, "bcs0: EXECLIST_STATUS"));
    CHECK(!fb->hw_fill_rect(fb, 0, stride, 0, 0, 4, 4, 0));
    s.engine_hang = false;
}

bool before(long a, long b) { return a >= 0 && b >= 0 && a < b; }

void test_rcs(sim::Sim& s, FbDev* fb) {
    section("RCS0 bring-up");
    Device& d = dev(fb);
    CHECK(has(s.log, "rcs: RCS0 up, self-test ok"));
    CHECK(has(fb->hw_info, " rcs"));
    CHECK(s.rcs.errors.empty());
    for (const auto& e : s.rcs.errors) printf("  rcs error: %s\n", e.c_str());

    // MCR steering to the first enabled DSS of slice 0 (icl_wa_init_mcr), dss mask 0x3f -> subslice 0
    CHECK_EQ(s.last_write(0xfdc) & 0x7f000000u, 0u);
    CHECK(d.rcs && d.rcs->ok);
    // GT and RCS engine workarounds (dg1/gen12 lists in intel_workarounds.c)
    namespace T = fb::xe::tables::i915;
    auto me = [](uint32_t b) { return b << 16 | b; };
    CHECK(s.rd(T::GEN10_DFR_RATIO_EN_AND_CHICKEN) & T::DFR_DISABLE);
    CHECK(!(s.rd(T::GEN7_MISCCPCTL) & T::GEN12_DOP_CLOCK_GATE_RENDER_ENABLE));
    CHECK(s.rd(T::SUBSLICE_UNIT_LEVEL_CLKGATE2) & T::CPSSUNIT_CLKGATE_DIS);
    CHECK(s.rd(T::UNSLICE_UNIT_LEVEL_CLKGATE2) & T::VSUNIT_CLKGATE_DIS_TGL);
    CHECK(s.rd(T::GEN9_CS_DEBUG_MODE1) & T::FF_DOP_CLOCK_GATE_DISABLE);
    CHECK(s.rd(T::GEN8_ROW_CHICKEN2) & T::GEN12_DISABLE_EARLY_READ);
    CHECK(s.rd(T::GEN7_FF_THREAD_MODE) & T::GEN12_FF_TESSELATION_DOP_GATE_DISABLE);
    const uint32_t sm = T::ENABLE_SMALLPL | T::GEN11_INDIRECT_STATE_BASE_ADDR_OVERRIDE;
    CHECK_EQ(s.rd(T::GEN10_SAMPLER_MODE) & sm, sm);
    CHECK(s.first_write_any(T::GEN8_MCR_SELECTOR) >= 0);
    CHECK(before(s.first_write_any(T::GEN8_MCR_SELECTOR), s.first_write_any(0x2550))); // steering before RCS submission

    // context workarounds (one LRI as intel_engine_emit_ctx_wa), L3 and pipeline select through the ring
    CHECK_EQ(s.rcs.lri[T::GEN11_COMMON_SLICE_CHICKEN3],
             me(T::GEN12_DISABLE_CPS_AWARE_COLOR_PIPE) | T::DG1_FLOAT_POINT_BLEND_OPT_STRICT_MODE_EN << 16);
    CHECK_EQ(s.rcs.lri[T::GEN8_CS_CHICKEN1], T::GEN9_PREEMPT_GPGPU_LEVEL_MASK << 16 | T::GEN9_PREEMPT_GPGPU_THREAD_GROUP_LEVEL);
    CHECK_EQ(s.rcs.lri[T::GEN12_FF_MODE2], T::FF_MODE2_TDS_TIMER_128 | T::FF_MODE2_GS_TIMER_224);
    CHECK_EQ(s.rcs.lri[T::HIZ_CHICKEN], me(T::DG1_HZ_READ_SUPPRESSION_OPTIMIZATION_DISABLE));
    CHECK(s.rcs.lri[T::GEN8_WM_CHICKEN2] & T::WAIT_ON_DEPTH_STALL_DONE_DISABLE);
    CHECK_EQ(s.rcs.lri[0xb134], 1u << 9);                                       // L3ALLOC full way
    CHECK_EQ(s.rcs.lri[T::GEN12_CS_DEBUG_MODE2], me(T::INSTRUCTION_STATE_CACHE_INVALIDATE)); // Wa_18022495364
    CHECK(s.rcs.pipeline_selects >= 1);
    CHECK_EQ(s.rcs.pipeline, 0u);              // 3D

    // execlists descriptor and context image (gen12_rcs_offsets)
    CHECK_EQ(s.rcs.desc >> 61, 0u);            // RENDER_CLASS
    CHECK_EQ(s.rcs.desc & 0xfff, 0x119u);
    CHECK_EQ(s.rcs.force_restores, 1u + s.rcs.resets);
    uint64_t img;
    CHECK(s.ggtt_xlate(s.rcs.lrca + 4096, img));
    CHECK_EQ(s.lm32(img + 4), 0x11081019u);
    CHECK_EQ(s.lm32(img + 2 * 4), 0x2244u);
    CHECK_EQ(s.lm32(img + 11 * 4), 0x0003f001u); // RING_CTL 256 KiB, valid
    CHECK_EQ(s.lm32(img + 0x42 * 4), 0x20c8u);   // R_PWR_CLK_STATE
    CHECK_EQ(s.lm32(img + 0x43 * 4), 0x80041000u); // RPCS enable, one slice
    CHECK(s.rcs.ctx_regs.count(0x20c8));

    // breadcrumbs: PIPE_CONTROL seqno stores via the GGTT, the self-test write and TLB invalidation
    CHECK(s.rcs.seqno_writes >= 2);
    CHECK(s.rcs.post_sync_writes >= 2 * s.rcs.seqno_writes);
    CHECK(s.gfx_tlb_inval_writes >= 1);
    const sim::Cmd* pc = nullptr;
    for (const auto& c : s.rcs.history)
        if (c.dw[0] == 0x7a000004u && (c.dw[1] & 1u << 24) && c.dw[4] == (0x3d5e1f00u + 1)) pc = &c;
    CHECK(pc != nullptr);
    if (pc) CHECK_EQ(pc->dw[1] & (1u << 20 | 3u << 14), 1u << 20 | 1u << 14);
}

// ---------------------------------------------------------------------------------------------- RCS 3D

// Mesa intel_batch_decoder reads GPU memory through the simulator (LMEM allocations are contiguous).
const void* dec_lookup(void* u, bool ppgtt, uint64_t addr, uint32_t* size) {
    auto& s = *static_cast<sim::Sim*>(u);
    uint64_t off;
    if (!(ppgtt ? s.ppgtt_xlate(addr, off) : s.ggtt_xlate(addr, off)) || off >= s.lmem_bar) return nullptr;
    const uint64_t n = s.lmem_bar - off;
    *size = static_cast<uint32_t>(n > (64u << 20) ? 64u << 20 : n);
    return s.lmem + off;
}

std::string decode(sim::Sim& s, uint64_t va) {
    uint32_t size = 0;
    const void* p = dec_lookup(&s, true, va, &size);
    if (!p) return "";
    char* t = xe_dec_batch(static_cast<const uint32_t*>(p), size, va, dec_lookup, &s);
    std::string r = t ? t : "";
    free(t);
    if (getenv("XE_DEC_DUMP")) printf("%s\n", r.c_str());
    return r;
}

size_t count(const std::string& h, const std::string& n) {
    size_t c = 0;
    for (size_t at = h.find(n); at != std::string::npos; at = h.find(n, at + 1)) ++c;
    return c;
}

// Decoded value of the first field `name` after `from` (Mesa prints "name: value").
std::string field(const std::string& t, const std::string& name, size_t from = 0) {
    const size_t at = t.find(name + ": ", from);
    if (at == std::string::npos) return "";
    const size_t b = at + name.size() + 2, e = t.find('\n', b);
    return t.substr(b, e == std::string::npos ? std::string::npos : e - b);
}

// Every batch decodes, ends with MI_BATCH_BUFFER_END and holds one full state set per 3DPRIMITIVE.
void check_batch(const std::string& t, uint32_t draws) {
    CHECK(!t.empty());
    CHECK_EQ(count(t, "unknown instruction"), 0u);
    CHECK_EQ(count(t, "MI_BATCH_BUFFER_END"), 1u);
    CHECK_EQ(count(t, "3DPRIMITIVE"), draws);
    CHECK_EQ(count(t, "STATE_BASE_ADDRESS"), draws);
    CHECK_EQ(count(t, "3DSTATE_VS\n") + count(t, "3DSTATE_VS "), draws);
    CHECK_EQ(count(t, "3DSTATE_PS\n") + count(t, "3DSTATE_PS "), draws);
    CHECK_EQ(count(t, "3DSTATE_DEPTH_BUFFER"), draws);
}

namespace S = gpu::shader;

S::Module draw_vs() {
    S::Module m;
    m.stage = S::Stage::kVertex;
    const uint32_t pos = m.input(S::Sem::kGeneric, 0), tc = m.input(S::Sem::kGeneric, 1);
    const uint32_t vid = m.input(S::Sem::kVertexId);
    const uint32_t op = m.output(S::Sem::kPosition), ot = m.output(S::Sem::kGeneric, 0), oc = m.output(S::Sem::kColor);
    m.cbuf(0, 2);
    m.emit(S::Op::kMul, S::odst(op), S::isrc(pos), S::csrc(0, 0));
    m.emit(S::Op::kMov, S::odst(ot), S::isrc(tc));
    m.emit(S::Op::kI2F, S::odst(oc), S::isrc(vid));
    return m;
}

// Equal shaders share a program: a different number of temporaries makes another one of it
S::Module draw_fs(uint32_t temps = 0) {
    S::Module m;
    m.temps = temps;
    m.stage = S::Stage::kFragment;
    const uint32_t tc = m.input(S::Sem::kGeneric, 0), col = m.input(S::Sem::kColor, 0, S::Interp::kFlat);
    const uint32_t o = m.output(S::Sem::kColor);
    m.sampler(0, S::TexTarget::k2DArray);
    m.cbuf(0, 1);
    const uint32_t t = m.temp();
    S::Inst& x = m.emit(S::Op::kTex, S::rdst(t), S::isrc(tc));
    x.unit = 0, x.target = S::TexTarget::k2DArray;
    m.emit(S::Op::kMad, S::odst(o), S::rsrc(t), S::csrc(0, 0), S::isrc(col));
    return m;
}

FbDev* g_fb = nullptr;

// Decoded batches submitted since batch index `from`, concatenated (after the engines ran them).
std::string decode_since(sim::Sim& s, size_t from, uint32_t* nbatches = nullptr) {
    std::string r;
    CHECK(gpu_idle(dev(g_fb)));
    for (size_t i = from; i < s.rcs.batches.size(); ++i) r += decode(s, s.rcs.batches[i]);
    if (nbatches) *nbatches = static_cast<uint32_t>(s.rcs.batches.size() - from);
    return r;
}

uint64_t hex_field(const std::string& t, const std::string& name, size_t from = 0) {
    return strtoull(field(t, name, from).c_str(), nullptr, 0);
}

// RENDER_SURFACE_STATEs of the PS binding table of the n-th 3DPRIMITIVE in t, decoded.
std::vector<std::string> ps_surfaces(sim::Sim& s, const std::string& t, uint32_t n) {
    std::vector<std::string> r;
    size_t at = 0;
    for (uint32_t i = 0; i <= n && at != std::string::npos; ++i) at = t.find("3DPRIMITIVE", at + 1);
    if (at == std::string::npos) return r;
    const size_t sba = t.rfind("STATE_BASE_ADDRESS", at), bt = t.rfind("Pointer to PS Binding Table", at);
    const size_t ps = t.rfind("3DSTATE_PS\n", at) != std::string::npos ? t.rfind("3DSTATE_PS\n", at) : t.rfind("3DSTATE_PS ", at);
    if (sba == std::string::npos || bt == std::string::npos || ps == std::string::npos) return r;
    const uint64_t base = hex_field(t, "Surface State Base Address", sba);
    const uint64_t ptr = hex_field(t, "Pointer to PS Binding Table", bt);
    const uint32_t count = static_cast<uint32_t>(hex_field(t, "Binding Table Entry Count", ps));
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t size = 0;
        const auto* e = static_cast<const uint32_t*>(dec_lookup(&s, true, base + ptr + i * 4, &size));
        const auto* ss = e ? static_cast<const uint32_t*>(dec_lookup(&s, true, base + *e, &size)) : nullptr;
        char* d = ss ? xe_dec_struct("RENDER_SURFACE_STATE", ss) : nullptr;
        r.push_back(d ? d : "");
        free(d);
    }
    return r;
}

bool has_str(const std::string& t, const char* n) { return t.find(n) != std::string::npos; }

void test_3d(sim::Sim& s, FbDev* fb) {
    section("RCS 3D pipe");
    g_fb = fb;
    Device& d = dev(fb);
    CHECK(has(fb->hw_info, " 3d"));
    CHECK(d.r3d && d.r3d->ok);
    CHECK(fb->pipe_draw && fb->pipe_clear && fb->pipe_blit && fb->pipe_draw_supported);
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK_EQ(caps.level, static_cast<uint32_t>(abi::PipeLevel::kSm4));
    CHECK_EQ(caps.max_fs_units, 32u);
    CHECK_EQ(caps.max_targets, 8u);
    auto* lm = s.lmem + d.scanout.lmem;

    // the converting blit of the blitter section: B5G6R5 sampled into B8G8R8A8
    {
        CHECK(gpu_idle(d));
        CHECK(g_convert_batch < s.rcs.batches.size());
        const std::string t = g_convert_batch < s.rcs.batches.size() ? decode(s, s.rcs.batches[g_convert_batch]) : "";
        check_batch(t, 1);
        CHECK_STR(field(t, "Primitive Topology Type"), "5 (TRISTRIP)");
        const auto sf = ps_surfaces(s, t, 0);
        CHECK_EQ(sf.size(), 9u);
        if (sf.size() == 9) {
            CHECK(has_str(sf[0], "B8G8R8A8_UNORM"));
            CHECK(has_str(sf[1], "SURFTYPE_NULL"));
            CHECK(has_str(sf[8], "B5G6R5_UNORM"));
            CHECK_STR(field(sf[8], "Tile Mode"), "0 (LINEAR)");
        }
    }

    // pipe draw: 2D array texture (Intel layout shadow), Z24S8 depth (Y-tiled shadow), push constants
    gpu::pipe::Shader* vs = fb->pipe_shader_create(fb, draw_vs());
    gpu::pipe::Shader* fs = fb->pipe_shader_create(fb, draw_fs());
    CHECK(vs && fs);
    gpu::pipe::State st;
    st.vs = vs, st.fs = fs;
    const S::Module fs_ir = draw_fs();
    st.fs_ir = &fs_ir;
    st.ncolor = 1;
    st.color[0].mem = {64u << 20, 256 * 1024}, st.color[0].width = 128, st.color[0].height = 64;
    st.color[0].pitch = 512, st.color[0].fmt = abi::PipeFmt::kR8G8B8A8Unorm;
    st.zs.mem = {66u << 20, 128 * 64 * 4}, st.zs.width = 128, st.zs.height = 64, st.zs.pitch = 512;
    st.zs.fmt = abi::PipeFmt::kZ24UnormS8Uint;
    st.ds.depth_test = st.ds.depth_write = true, st.ds.depth_func = abi::PipeCompare::kLessEqual;
    st.vp = {0, 0, 128, 64, 0, 1};
    st.blend[0].enable = true, st.blend[0].src_rgb = abi::PipeBlendFactor::kSrcAlpha;
    st.blend[0].dst_rgb = abi::PipeBlendFactor::kOneMinusSrcAlpha;
    gpu::pipe::Texture& tx = st.tex[1][0].tex;
    tx.mem = {68u << 20, 1u << 20}, tx.fmt = abi::PipeFmt::kB8G8R8A8Unorm, tx.target = abi::PipeTexTarget::k2DArray;
    tx.width = 64, tx.height = 32, tx.depth = 3, tx.levels = 4;
    st.tex[1][0].samp.min = abi::PipeFilter::kLinear;
    for (uint32_t i = 0; i < 64 * 32 * 3; ++i) reinterpret_cast<uint32_t*>(lm + tx.mem.vram)[i] = i;
    float vsc[8] = {1, 1, 1, 1, 0, 0, 0, 0}, fsc[4] = {0.5f, 0.5f, 0.5f, 1};
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(vsc), st.cb[0][0].bytes = sizeof(vsc);
    st.cb[1][0].cpu = reinterpret_cast<const uint8_t*>(fsc), st.cb[1][0].bytes = sizeof(fsc);
    st.vb[0].mem = {70u << 20, 4096}, st.vb[0].stride = 32;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0};
    st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16};
    st.nattrib = 2;
    st.ib.mem = {71u << 20, 4096}, st.ib.index_bytes = 2;
    gpu::pipe::Draw dr;
    dr.indexed = true, dr.count = 6, dr.base_vertex = 3, dr.instances = 2;
    {
        // refusals name their reason for gpu-srv's software stand-in report
        gpu::pipe::State bad = st;
        bad.attrib[1].fmt = abi::PipeFmt::kNone;
        CHECK(!fb->pipe_draw_supported(fb, bad, dr) && fb->pipe_reason &&
              !strcmp(fb->pipe_reason, "vertex attribute format") && fb->pipe_reason_val == 0);
    }
    CHECK(fb->pipe_draw_supported(fb, st, dr));
    const size_t b0 = s.rcs.batches.size();
    CHECK(fb->pipe_draw(fb, st, dr));
    {
        // texture shadow upload (4 levels x 3 layers), depth upload, then the draw in its own batch
        const std::string t = decode_since(s, b0), last = s.rcs.batches.empty() ? "" : decode(s, s.rcs.batches.back());
        CHECK_EQ(count(t, "unknown instruction"), 0u);
        CHECK_EQ(count(t, "3DPRIMITIVE"), 12u + 1u + 1u);
        check_batch(last, 1);
        CHECK_STR(field(last, "Primitive Topology Type"), "4 (TRILIST)");
        CHECK_STR(field(last, "Vertex Access Type"), "1 (RANDOM)");
        CHECK_STR(field(last, "Base Vertex Location"), "3");
        CHECK_STR(field(last, "Instance Count", last.find("3DPRIMITIVE")), "2");
        CHECK_STR(field(last, "Index Format"), "1 (WORD)");
        CHECK_STR(field(last, "Depth Test Function"), "4 (LEQUAL)");
        const size_t db = last.find("3DSTATE_DEPTH_BUFFER");
        CHECK_STR(field(last, "Surface Format", db), "3 (D24_UNORM_X8_UINT)");
        CHECK_STR(field(last, "Surface Type", db), "1 (SURFTYPE_2D)");
        CHECK_STR(field(last, "Surface Pitch", db), "511"); // Gen12 depth is always Y-tiled
        CHECK_STR(field(last, "Depth Write Enable", db), "true");
        // the SIMD16 kernel is KSP 2 beside SIMD8, each with its own code and dispatch start register
        {
            const size_t ps = last.find("3DSTATE_PS\n") != std::string::npos ? last.find("3DSTATE_PS\n") : last.find("3DSTATE_PS ");
            CHECK_STR(field(last, "8 Pixel Dispatch Enable", ps), "true");
            CHECK_STR(field(last, "16 Pixel Dispatch Enable", ps), "true");
            CHECK_STR(field(last, "32 Pixel Dispatch Enable", ps), "false");
            fb::xe::eu::Program p8, p16;
            CHECK(!fb::xe::eu::cg::compile_width(fs_ir, {}, 8, p8, nullptr) && !fb::xe::eu::cg::compile_width(fs_ir, {}, 16, p16, nullptr));
            CHECK_STR(field(last, "Dispatch GRF Start Register For Constant/Setup Data 0", ps), std::to_string(p8.grf_start));
            CHECK_STR(field(last, "Dispatch GRF Start Register For Constant/Setup Data 2", ps), std::to_string(p16.grf_start));
            CHECK(p16.grf_start == p8.grf_start + 2); // two more barycentric GRFs
            const uint64_t ib = hex_field(last, "Instruction Base Address");
            const fb::xe::eu::Program* const pp[2] = {&p8, &p16};
            const char* const ksp[2] = {"Kernel Start Pointer 0", "Kernel Start Pointer 2"};
            for (uint32_t k = 0; k < 2; ++k) {
                const uint64_t at = hex_field(last, ksp[k], ps);
                uint32_t size = 0;
                const void* code = dec_lookup(&s, true, ib + at, &size);
                CHECK(at && !(at & 63) && code && !memcmp(code, pp[k]->code.data(), pp[k]->code.size() * 4));
            }
        }
        const auto sf = ps_surfaces(s, last, 0);
        CHECK_EQ(sf.size(), 9u);
        if (sf.size() == 9) {
            CHECK(has_str(sf[0], "R8G8B8A8_UNORM"));
            CHECK(has_str(sf[8], "B8G8R8A8_UNORM"));
            CHECK_STR(field(sf[8], "Surface Array"), "true");
            CHECK_STR(field(sf[8], "Depth"), "2");
            CHECK_STR(field(sf[8], "MIP Count / LOD"), "3");
            // GFX4_2D: 32 + max(16, 8 + 4) = 48 rows per slice, programmed >> 2
            CHECK_STR(field(sf[8], "Surface QPitch"), "12");
        }
        // every level / slice upload renders through the R32_UINT alias at its GFX4_2D offset:
        // pitch 256, level 1 at row 32, levels 2 / 3 at x 32 px rows 32 / 40, slices 48 rows apart
        std::vector<uint64_t> rt;
        for (uint32_t i = 0; i < 13; ++i) {
            const auto u = ps_surfaces(s, t, i);
            if (u.size() > 0 && has_str(u[0], "R32_UINT")) rt.push_back(hex_field(u[0], "Surface Base Address"));
        }
        CHECK_EQ(rt.size(), 12u);
        const uint64_t lvl[4] = {0, 32 * 256, 32 * 256 + 128, 40 * 256 + 128};
        for (uint32_t l = 0; l < 4 && rt.size() == 12; ++l)
            for (uint32_t z = 0; z < 3; ++z) CHECK_EQ(rt[l * 3 + z] - rt[0], lvl[l] + z * 48 * 256);
        if (sf.size() == 9) CHECK_EQ(hex_field(sf[8], "Surface Base Address"), rt.empty() ? 0 : rt[0]);
        CHECK(has_str(t, "R8G8B8A8_UINT")); // Z24S8 depth copied through a UINT colour alias
    }
    {
        // alpha to coverage and alpha to one also with a single sample
        st.ms.alpha_to_coverage = st.ms.alpha_to_one = true;
        CHECK(fb->pipe_draw(fb, st, dr));
        CHECK(fb->hw_sync_read(fb, 0, 0, 0, 1, 1));
        const std::string d = decode(s, s.rcs.batches.back());
        CHECK_STR(field(d, "Alpha To Coverage Enable", d.find("3DSTATE_PS_BLEND")), "true");
        CHECK_STR(field(d, "Alpha To Coverage Enable", d.find("BLEND_STATE")), "true");
        st.ms.alpha_to_coverage = st.ms.alpha_to_one = false;
    }
    {
        // occlusion query: begin value once, end value with each counted draw, internal draws not counted
        using Q = gpu::pipe::Query;
        Q* q = fb->pipe_query_create(fb, abi::PipeQueryType::kSamplesPassed, 0);
        CHECK(q && fb->pipe_query_begin(fb, q));
        CHECK(!fb->pipe_query_begin(fb, q)); // one open interval
        uint64_t slot = 0, v = 99;
        for (uint32_t n = 0; n < 3; ++n) {
            st.count_samples = n < 2;
            CHECK(fb->pipe_draw(fb, st, dr));
            CHECK(fb->hw_sync_read(fb, 0, 0, 0, 1, 1)); // the batch ran
            const std::string d = decode(s, s.rcs.batches.back());
            check_batch(d, 1);
            CHECK_EQ(count(d, "Write PS Depth Count"), n == 0 ? 2u : n == 1 ? 1u : 0u);
            CHECK_STR(field(d, "Statistics Enable", d.find("3DSTATE_WM ")), n < 2 ? "true" : "false");
            if (!n) {
                const size_t at = d.find("\n    Address: ", d.find("Write PS Depth Count"));
                CHECK(at != std::string::npos);
                if (at == std::string::npos) return;
                slot = strtoull(d.c_str() + at + 14, nullptr, 0);
                CHECK(slot && !(slot & 15));
                CHECK(d.find("Write PS Depth Count") < d.find("3DPRIMITIVE"));
            }
        }
        uint64_t lo;
        CHECK(s.ppgtt_xlate(slot, lo));
        auto* c = reinterpret_cast<uint64_t*>(s.lmem + lo);
        c[0] = 0xfffffff0ull, c[1] = 0x1000000f0ull; // across 32 bits
        CHECK(fb->pipe_query_end(fb, q) && !fb->pipe_query_end(fb, q));
        CHECK((fb->pipe_query_result(fb, q, true, v) == QueryState::kReady));
        CHECK_EQ(v, 0x100u);
        CHECK(fb->pipe_query_begin(fb, q) && fb->pipe_query_end(fb, q)); // empty interval adds nothing
        CHECK((fb->pipe_query_result(fb, q, false, v) == QueryState::kReady));
        CHECK_EQ(v, 0x100u);
        CHECK(fb->pipe_query_begin(fb, q));
        fb->pipe_query_destroy(fb, q); // while open
        Q* q2 = fb->pipe_query_create(fb, abi::PipeQueryType::kSamplesPassed, 0);
        CHECK(q2 && fb->pipe_query_begin(fb, q2));
        fb->pipe_query_destroy(fb, q2);
        // elapsed time: both ends in batches of their own, also while samples are counted; 36-bit counter wraps
        st.count_samples = true;
        Q* sq = fb->pipe_query_create(fb, abi::PipeQueryType::kSamplesPassed, 0);
        Q* tq = fb->pipe_query_create(fb, abi::PipeQueryType::kTimeElapsed, 0);
        CHECK(sq && tq && fb->pipe_query_begin(fb, sq) && fb->pipe_query_begin(fb, tq));
        if (!tq) return;
        CHECK(fb->hw_sync_read(fb, 0, 0, 0, 1, 1));
        std::string d = decode(s, s.rcs.batches.back());
        CHECK_EQ(count(d, "Write Timestamp"), 1u);
        size_t at = d.find("\n    Address: ", d.find("Write Timestamp"));
        const uint64_t t0 = at == std::string::npos ? 0 : strtoull(d.c_str() + at + 14, nullptr, 0);
        CHECK(t0 && !(t0 & 15));
        CHECK(fb->pipe_draw(fb, st, dr));
        CHECK(fb->pipe_query_end(fb, tq) && !fb->pipe_query_end(fb, tq) && fb->pipe_query_end(fb, sq));
        CHECK(fb->hw_sync_read(fb, 0, 0, 0, 1, 1));
        d = decode(s, s.rcs.batches.back());
        CHECK_EQ(count(d, "Write Timestamp"), 1u);
        at = d.find("\n    Address: ", d.find("Write Timestamp"));
        CHECK_EQ(at == std::string::npos ? 0 : strtoull(d.c_str() + at + 14, nullptr, 0), t0 + 8);
        CHECK(s.ppgtt_xlate(t0, lo));
        c = reinterpret_cast<uint64_t*>(s.lmem + lo);
        c[0] = 0xffffffff0ull, c[1] = 0xf0ull; // 256 ticks
        CHECK((fb->pipe_query_result(fb, tq, true, v) == QueryState::kReady));
        CHECK_EQ(v, 256u * 1000000000ull / 19200000u);
        fb->pipe_query_destroy(fb, tq), fb->pipe_query_destroy(fb, sq);
        st.count_samples = false;
        // timestamps: the end value alone, extended to 64 bits near the clock at the end; the 36 bits wrap
        s.regs[0x2358] = 0xfffffff0u, s.regs[0x235c] = 0xf;
        const uint64_t n0 = fb->pipe_timestamp(fb);
        CHECK_EQ(n0, 0xffffffff0ull * 625 / 12);
        Q* ts = fb->pipe_query_create(fb, abi::PipeQueryType::kTimestamp, 0);
        CHECK(ts && fb->pipe_query_begin(fb, ts) && fb->pipe_query_end(fb, ts));
        CHECK(fb->hw_sync_read(fb, 0, 0, 0, 1, 1));
        d = decode(s, s.rcs.batches.back());
        CHECK_EQ(count(d, "Write Timestamp"), 1u);
        at = d.find("\n    Address: ", d.find("Write Timestamp"));
        const uint64_t te = at == std::string::npos ? 0 : strtoull(d.c_str() + at + 14, nullptr, 0);
        CHECK((te & 15) == 8 && s.ppgtt_xlate(te, lo));
        *reinterpret_cast<uint64_t*>(s.lmem + lo) = 0x10;
        CHECK((fb->pipe_query_result(fb, ts, true, v) == QueryState::kReady));
        CHECK_EQ(v, 0x1000000010ull * 625 / 12);
        fb->pipe_query_destroy(fb, ts);
        s.regs[0x2358] = 0x20, s.regs[0x235c] = 0;
        CHECK_EQ(fb->pipe_timestamp(fb), 0x1000000020ull * 625 / 12);
        // a fence covers the draws before it, which its end submits
        Q* fq = fb->pipe_query_create(fb, abi::PipeQueryType::kFence, 0);
        const size_t batches = s.rcs.batches.size();
        CHECK(fq && fb->pipe_draw(fb, st, dr));
        CHECK(fb->pipe_query_begin(fb, fq) && !fb->pipe_query_begin(fb, fq) && fb->pipe_query_end(fb, fq) && !fb->pipe_query_end(fb, fq));
        CHECK((fb->pipe_query_result(fb, fq, true, v) == QueryState::kReady) && (fb->pipe_query_result(fb, fq, false, v) == QueryState::kReady));
        CHECK(s.rcs.batches.size() > batches);
        fb->pipe_query_destroy(fb, fq);
        // instruction memory grows: kernels of a second chunk execute from their own address
        std::vector<gpu::pipe::Shader*> many;
        auto& kc = dev(fb).r3d->kernels;
        const size_t chunks = kc.size();
        std::vector<std::pair<uint64_t, uint64_t>> fill; // what is left of the first chunks
        for (fb::xe::KernelChunk* c : kc)
            for (uint64_t n = 1u << 20; n >= 256; n /= 2)
                while (const uint64_t a = c->heap.alloc(n, 64)) fill.push_back({a, n});
        many.push_back(fb->pipe_shader_create(fb, draw_fs(1)));
        CHECK(many.back() && kc.size() == chunks + 1);
        gpu::pipe::Shader* const old = st.fs;
        st.fs = many.back();
        CHECK(fb->pipe_draw(fb, st, dr) && fb->hw_sync_read(fb, 0, 0, 0, 1, 1));
        d = decode(s, s.rcs.batches.back());
        const uint64_t ksp = hex_field(d, "Kernel Start Pointer 0", d.find("3DSTATE_PS\n") != std::string::npos ? d.find("3DSTATE_PS\n") : d.find("3DSTATE_PS "));
        CHECK(ksp >= kc[chunks]->mem.gtt && ksp < kc[chunks]->mem.gtt + kc[chunks]->mem.size && !hex_field(d, "Instruction Base Address"));
        st.fs = old;
        for (gpu::pipe::Shader* x : many) fb->pipe_shader_destroy(fb, x);
        CHECK(shaders_trim(dev(fb), 0));
        for (size_t c = 0; c < chunks; ++c)
            for (const auto& [at, n] : fill)
                if (at >= kc[c]->mem.gtt && at < kc[c]->mem.gtt + kc[c]->mem.size) kc[c]->heap.release(at, n);
        many.assign(1, fb->pipe_shader_create(fb, draw_fs(1)));
        CHECK(many[0] && kc.size() == chunks + 1); // freed memory is used again
        fb->pipe_shader_destroy(fb, many[0]);

        // equal shaders share their programs, unused ones stay for the next user without waiting for the GPU
        fb::ShaderCache& cache = dev(fb).r3d->shaders;
        const size_t used = cache.size() - 1;
        CHECK(fb->pipe_shader_create(fb, draw_fs(1)) == many[0] && fb->pipe_shader_create(fb, draw_fs(1)) == many[0]);
        CHECK_EQ(cache.unused(), 0u);
        fb->pipe_shader_destroy(fb, many[0]);
        CHECK_EQ(cache.unused(), 0u);
        gpu::pipe::Shader* const keep = st.fs;
        st.fs = many[0];
        CHECK(fb->pipe_draw(fb, st, dr));
        st.fs = keep;
        const size_t submitted = s.rcs.batches.size();
        fb->pipe_shader_destroy(fb, many[0]);
        CHECK(cache.unused() > 0 && s.rcs.batches.size() == submitted);
        // the oldest ones go when they hold too much, shaders in use never do
        for (uint32_t i = 2; i < 8000; ++i) fb->pipe_shader_destroy(fb, fb->pipe_shader_create(fb, draw_fs(i)));
        CHECK(cache.unused() <= 8u << 20 && cache.size() > used + 1000 && cache.size() < used + 7900);
        const size_t n = cache.size();
        fb->pipe_shader_destroy(fb, fb->pipe_shader_create(fb, draw_fs(7999)));
        CHECK_EQ(cache.size(), n);
        fb->pipe_shader_destroy(fb, fb->pipe_shader_create(fb, draw_fs(2)));
        CHECK_EQ(cache.size(), n + 1);
        // and when the instruction memory is full
        CHECK(shaders_trim(dev(fb), 0) && !shaders_trim(dev(fb), 0));
        CHECK(cache.size() == used && cache.unused() == 0);
        CHECK(fb->pipe_draw(fb, st, dr) && fb->hw_sync_read(fb, 0, 0, 0, 1, 1));
    }
    CHECK(s.rcs.errors.empty());
    for (const auto& e : s.rcs.errors) printf("  rcs error: %s\n", e.c_str());

    // 1D array with mipmaps: levels side by side at 64 element alignment, QPitch in elements
    {
        gpu::pipe::State os = st;
        gpu::pipe::Texture& o = os.tex[1][0].tex;
        o.mem.vram = 69u << 20, o.target = abi::PipeTexTarget::k1DArray;
        o.width = 100, o.height = 1, o.depth = 2, o.levels = 3;
        const size_t o0 = s.rcs.batches.size();
        CHECK(fb->pipe_draw_supported(fb, os, dr));
        CHECK(fb->pipe_draw(fb, os, dr));
        CHECK(gpu_idle(d));
        const std::string t = decode_since(s, o0), last = decode(s, s.rcs.batches.back());
        const auto sf = ps_surfaces(s, last, 0);
        CHECK_EQ(sf.size(), 9u);
        if (sf.size() == 9) {
            CHECK_STR(field(sf[8], "Surface Type"), "0 (SURFTYPE_1D)");
            CHECK_STR(field(sf[8], "Surface Array"), "true");
            CHECK_STR(field(sf[8], "Surface QPitch"), "64");
            CHECK_STR(field(sf[8], "Width"), "99");
            CHECK_STR(field(sf[8], "MIP Count / LOD"), "2");
            const uint64_t base = hex_field(sf[8], "Surface Base Address"), lvl[3] = {0, 128 * 4, 192 * 4};
            for (uint32_t l = 0; l < 3; ++l)
                for (uint32_t z = 0; z < 2; ++z) {
                    const auto u = ps_surfaces(s, t, l * 2 + z);
                    CHECK(!u.empty());
                    if (!u.empty()) CHECK_EQ(hex_field(u[0], "Surface Base Address") - base, lvl[l] + z * 1024);
                }
        }
    }

    // buffer texture: the elements in place, their count split over the three size fields
    {
        gpu::pipe::State os = st;
        gpu::pipe::Texture& o = os.tex[1][0].tex;
        o = {};
        o.target = abi::PipeTexTarget::kBuffer, o.fmt = abi::PipeFmt::kR16G16B16A16Float;
        const uint32_t n = (2u << 21) + (9u << 7) + 5u + 1u;
        o.mem = {(69u << 20) + 64, uint64_t{n} * 8}, o.width = n, o.height = o.depth = o.levels = o.layers = 1;
        CHECK(fb->pipe_draw_supported(fb, os, dr));
        CHECK(fb->pipe_draw(fb, os, dr));
        CHECK(gpu_idle(d));
        const std::string last = decode(s, s.rcs.batches.back());
        const auto sf = ps_surfaces(s, last, 0);
        CHECK_EQ(sf.size(), 9u);
        if (sf.size() == 9) {
            CHECK_STR(field(sf[8], "Surface Type"), "4 (SURFTYPE_BUFFER)");
            CHECK_STR(field(sf[8], "Width"), "5");
            CHECK_STR(field(sf[8], "Height"), "9");
            CHECK_STR(field(sf[8], "Depth"), "2");
            CHECK_STR(field(sf[8], "Surface Pitch"), "7");
            CHECK_EQ(hex_field(sf[8], "Surface Base Address") & 0xfffff, 64u);
        }
        o.mem.vram += 4; // not a multiple of the element
        CHECK(!fb->pipe_draw_supported(fb, os, dr));
        o.mem.vram -= 4, o.width = (1u << 27) + 1;
        CHECK(!fb->pipe_draw_supported(fb, os, dr));
    }

    // clear: colour rect and the depth shadow in place; nothing resolves or uploads
    gpu::pipe::Clear cl;
    cl.mask = abi::kPipeClearColor | abi::kPipeClearDepth, cl.color[0] = 1, cl.depth = 0.5f;
    const size_t c0 = s.rcs.batches.size();
    CHECK(fb->pipe_clear(fb, st, cl));
    {
        const std::string t = decode_since(s, c0);
        CHECK_EQ(count(t, "unknown instruction"), 0u);
        CHECK_EQ(count(t, "3DPRIMITIVE"), 2u);
    }
    const size_t w0 = s.rcs.batches.size();
    CHECK(fb->pipe_draw(fb, st, dr));
    CHECK_EQ(count(decode_since(s, w0), "3DPRIMITIVE"), 1u); // both shadows still valid
    const size_t i0 = s.rcs.batches.size();
    fb->hw_wait_idle(fb); // writes the drawn depth back, the stencil byte is kept
    {
        const std::string t = decode_since(s, i0);
        CHECK_EQ(count(t, "3DPRIMITIVE"), 1u);
        CHECK_EQ(count(t, "Write Disable Alpha: true"), 1u);
    }

    // masked stencil clear: stencil upload (after the idle), then a replace without colour target
    gpu::pipe::State ss = st;
    ss.ds.stencil = true;
    ss.ds.front.func = abi::PipeCompare::kEqual, ss.ds.front.zpass = abi::PipeStencilOp::kInvert;
    ss.ds.front.ref = 0x21, ss.ds.front.mask = 0x43, ss.ds.front.writemask = 0x65;
    ss.ds.back.func = abi::PipeCompare::kLess, ss.ds.back.fail = abi::PipeStencilOp::kIncrWrap;
    ss.ds.back.zfail = abi::PipeStencilOp::kDecrWrap, ss.ds.back.ref = 0x12;
    cl.mask = abi::kPipeClearStencil, cl.stencil = 0x5a;
    const size_t sc = s.rcs.batches.size();
    CHECK(fb->pipe_clear(fb, ss, cl));
    {
        const std::string t = decode_since(s, sc), last = decode(s, s.rcs.batches.back());
        CHECK_EQ(count(t, "3DPRIMITIVE"), 2u);
        CHECK_STR(field(last, "Stencil Write Mask"), "101");
        CHECK_STR(field(last, "Stencil Reference Value"), "90");
        CHECK_STR(field(last, "Stencil Pass Depth Pass Op"), "2 (REPLACE)");
    }
    CHECK(fb->pipe_draw_supported(fb, ss, dr));
    CHECK(fb->pipe_draw(fb, ss, dr));
    CHECK(gpu_idle(dev(fb)));
    {
        const std::string last = decode(s, s.rcs.batches.back());
        check_batch(last, 1);
        const size_t wd = last.find("3DSTATE_WM_DEPTH_STENCIL"), sb = last.find("3DSTATE_STENCIL_BUFFER");
        CHECK_STR(field(last, "Stencil Test Enable", wd), "true");
        CHECK_STR(field(last, "Double Sided Stencil Enable", wd), "true");
        CHECK_STR(field(last, "Stencil Test Function", wd), "3 (EQUAL)");
        CHECK_STR(field(last, "Backface Stencil Test Function", wd), "2 (LESS)");
        CHECK_STR(field(last, "Stencil Pass Depth Pass Op", last.find("Backface Stencil Test Function", wd)), "7 (INVERT)");
        CHECK_STR(field(last, "Backface Stencil Fail Op", wd), "5 (INCR)");
        CHECK_STR(field(last, "Backface Stencil Pass Depth Fail Op", wd), "6 (DECR)");
        CHECK_STR(field(last, "Backface Stencil Reference Value", wd), "18");
        CHECK_STR(field(last, "Surface Type", sb), "1 (SURFTYPE_2D)");
        CHECK_STR(field(last, "Surface Pitch", sb), "127");
        CHECK_STR(field(last, "Stencil Write Enable", sb), "true");
    }

    // two-sided flat colours, logic op, stipples and smooth lines
    {
        S::Module cv = draw_vs(), cf;
        for (S::Io& io : cv.outputs)
            if (io.sem == S::Sem::kGeneric) io.sem = S::Sem::kBackColor, io.index = 0;
        cf.stage = S::Stage::kFragment;
        const uint32_t in = cf.input(S::Sem::kColor, 0), out = cf.output(S::Sem::kColor, 0);
        cf.emit(S::Op::kMov, S::odst(out), S::isrc(in));
        gpu::pipe::State cs = st;
        cs.vs = fb->pipe_shader_create(fb, cv), cs.fs = fb->pipe_shader_create(fb, cf), cs.fs_ir = &cf;
        CHECK(cs.vs && cs.fs);
        cs.blend[0].logic = true, cs.blend[0].logic_op = abi::PipeLogicOp::kAndReverse;
        cs.rs.flags = abi::kPipeRsFlatShade | abi::kPipeRsTwoSide | abi::kPipeRsLineStipple | abi::kPipeRsPolyStipple |
                      abi::kPipeRsFragCoordLowerLeft | abi::kPipeRsLineSmooth;
        cs.rs.line_factor = 4, cs.rs.line_pattern = 0x1234, cs.rs.line_width = 3.5f;
        for (uint32_t i = 0; i < 32; ++i) cs.rs.poly_stipple[i] = i;
        CHECK(fb->pipe_draw_supported(fb, cs, dr));
        CHECK(fb->pipe_draw(fb, cs, dr));
        CHECK(gpu_idle(d));
        const std::string t = decode(s, s.rcs.batches.back());
        check_batch(t, 1);
        CHECK_STR(field(t, "Swizzle Select"), "1 (INPUTATTR_FACING)");
        CHECK_STR(field(t, "Constant Interpolation Enable"), "1");
        CHECK_STR(field(t, "Logic Op Enable"), "true");
        CHECK_STR(field(t, "Logic Op Function"), "4 (AND_REVERSE)");
        CHECK_STR(field(t, "Color Buffer Blend Enable"), "false");
        CHECK_STR(field(t, "Line Stipple Enable"), "true");
        CHECK_STR(field(t, "Polygon Stipple Enable"), "true");
        CHECK_STR(field(t, "Line Stipple Pattern"), "4660");
        CHECK_STR(field(t, "Line Stipple Repeat Count"), "4");
        CHECK_STR(field(t, "Line Stipple Inverse Repeat Count"), "0.250000");
        CHECK_STR(field(t, "Pattern Row[0]"), "31"); // 64 rows, lower left origin
        CHECK_STR(field(t, "Antialiasing Enable"), "true");
        CHECK_STR(field(t, "Line Width"), "3.500000");
        fb->pipe_shader_destroy(fb, cs.vs), fb->pipe_shader_destroy(fb, cs.fs);
    }

    // edge flags: one more vertex buffer, and the last vertex element
    {
        gpu::pipe::State es = st;
        es.rs.poly_front = es.rs.poly_back = abi::PipePolyMode::kLine;
        es.edge.mem = {66u << 20, 64}, es.edge.stride = 1, es.edge.on = true;
        CHECK(fb->pipe_draw(fb, st, dr));
        CHECK(gpu_idle(d));
        const std::string t0 = decode(s, s.rcs.batches.back());
        CHECK(fb->pipe_draw(fb, es, dr));
        CHECK(gpu_idle(d));
        const std::string t = decode(s, s.rcs.batches.back());
        check_batch(t, 1);
        CHECK_EQ(count(t0, "Edge Flag Enable: true"), 0u);
        CHECK_EQ(count(t, "Edge Flag Enable: true"), 1u);
        CHECK_EQ(count(t, "VERTEX_ELEMENT_STATE"), count(t0, "VERTEX_ELEMENT_STATE") + 1);
        CHECK_EQ(count(t, "3DSTATE_VF_INSTANCING"), count(t0, "3DSTATE_VF_INSTANCING") + 1);
        CHECK(t.rfind("Edge Flag Enable: true") > t.rfind("Edge Flag Enable: false"));
    }

    // stream output: buffers, declarations with a hole, and the stage off again in the next draw
    {
        gpu::pipe::State os = st;
        const gpu::pipe::StreamDecl decl[2] = {{S::Sem::kPosition, 0, 0, 4, 0, 0}, {S::Sem::kGeneric, 0, 1, 2, 0, 20}};
        os.so.nbuf = 1, os.so.ndecl = 2, os.so.decl = decl, os.so.buf[0] = {{66u << 20, 84}, 28};
        os.rs.flags |= abi::kPipeRsDiscard;
        CHECK(fb->pipe_draw(fb, os, dr));
        CHECK(gpu_idle(d));
        const std::string t = decode(s, s.rcs.batches.back());
        const size_t so = t.find("3DSTATE_STREAMOUT");
        CHECK_STR(field(t, "SO Function Enable", so), "true");
        CHECK_STR(field(t, "Rendering Disable", so), "true");
        CHECK_STR(field(t, "Buffer 0 Surface Pitch", so), "28");
        CHECK_EQ(count(t, "3 (CLIPMODE_REJECT_ALL)"), 1u);
        for (uint32_t i = 0; i < 4; ++i) {
            const size_t at = t.find(("3DSTATE_SO_BUFFER_INDEX_" + std::to_string(i)).c_str());
            CHECK_STR(field(t, "SO Buffer Enable", at), i ? "false" : "true");
            if (!i) CHECK_STR(field(t, "Surface Size", at), "20");
        }
        CHECK_EQ(count(t, "unknown instruction"), 0u);
        CHECK_STR(field(t, "Num Entries [0]", t.find("3DSTATE_SO_DECL_LIST")), "3");
        CHECK(fb->pipe_draw(fb, st, dr));
        CHECK(gpu_idle(d));
        const std::string t1 = decode(s, s.rcs.batches.back());
        CHECK_STR(field(t1, "SO Function Enable", t1.find("3DSTATE_STREAMOUT")), "false");
    }

    // mirrored blit: the rect draw, not the blitter, and no error
    {
        gpu::pipe::Surface a = st.color[0], c = st.color[0];
        c.mem.vram = 65u << 20;
        const size_t m0 = s.rcs.batches.size();
        const gpu::pipe::Rect r{0, 0, 32, 32};
        CHECK(fb->pipe_blit(fb, c, r, a, r, abi::PipeFilter::kNearest, false, true));
        CHECK_EQ(count(decode_since(s, m0), "3DPRIMITIVE"), 1u);
        CHECK(fb->hw_sync_read(fb, uint32_t(c.mem.vram), 0, 0, 32, 32));
    }

    // more surfaces than the driver's LMEM holds: old copies make room, every draw succeeds
    for (uint32_t i = 0; i < 600; ++i) {
        gpu::pipe::State big = st;
        big.zs.mem = {(72ull << 20) + i * 4096, 2048 * 1024 * 4}, big.zs.width = 2048, big.zs.height = 1024;
        big.zs.pitch = 2048 * 4;
        if (!fb->pipe_draw(fb, big, dr)) {
            CHECK_EQ(i, 600u);
            break;
        }
    }
    s.rcs.batches.clear();
    fb->pipe_shader_destroy(fb, vs);
    fb->pipe_shader_destroy(fb, fs);
    CHECK(s.rcs.errors.empty());
}

// Executes the mono draws of decoded batches: vertices and glyph words come from the batch, the shader runs in the
// IR interpreter, the target from the surface state.
uint32_t run_mono(sim::Sim& s, const std::string& t) {
    const S::Module m = mono_fs();
    CHECK(S::validate(m));
    S::interp::Program* p = S::interp::create(m);
    S::interp::Machine vm;
    CHECK(p && vm.bind(p));
    const uint32_t n = static_cast<uint32_t>(count(t, "3DPRIMITIVE"));
    size_t at = 0;
    for (uint32_t i = 0; i < n; ++i) {
        at = t.find("3DPRIMITIVE", at + 1);
        const auto sf = ps_surfaces(s, t, i);
        constexpr uint32_t kCb = gpu::pipe::kMaxTargets + eu::kMaxTexUnits; // after targets and textures
        CHECK_EQ(sf.size(), kCb + 1);
        if (sf.size() != kCb + 1) break;
        const std::string &rt = sf[0], &cb = sf[kCb];
        CHECK(has_str(rt, "R32_UINT") && has_str(rt, "LINEAR") && has_str(cb, "RAW"));
        const uint32_t tw = uint32_t(hex_field(rt, "Width")) + 1, th = uint32_t(hex_field(rt, "Height")) + 1;
        const uint32_t pitch = uint32_t(hex_field(rt, "Surface Pitch")) + 1;
        const uint32_t bytes = (uint32_t(hex_field(cb, "Width")) | uint32_t(hex_field(cb, "Height")) << 7 |
                                uint32_t(hex_field(cb, "Depth")) << 21) + 1;
        uint32_t size = 0;
        const auto* c = static_cast<const uint8_t*>(dec_lookup(&s, true, hex_field(cb, "Surface Base Address"), &size));
        const size_t vb = t.rfind("3DSTATE_VERTEX_BUFFERS", at);
        const auto* v = static_cast<const float*>(dec_lookup(&s, true, hex_field(t, "Buffer Starting Address", vb), &size));
        auto* px = static_cast<const uint8_t*>(dec_lookup(&s, true, hex_field(rt, "Surface Base Address"), &size));
        CHECK(c && v && px);
        if (!c || !v || !px) break;
        vm.set_cbuf(0, c, bytes);
        bool done = true;
        auto win = [](float ndc, uint32_t dim) { return (ndc + 1) * 0.5f * static_cast<float>(dim); };
        const float x0 = win(v[0], tw), x1 = win(v[8], tw), y0 = win(v[1], th), y1 = win(v[17], th);
        for (uint32_t y = 0; y < th; ++y)
            for (uint32_t x = 0; x < tw; ++x) {
                const float fx = static_cast<float>(x) + 0.5f, fy = static_cast<float>(y) + 0.5f;
                if (fx < x0 || fx >= x1 || fy < y0 || fy >= y1) continue;
                const float tc[4] = {v[4] + (v[12] - v[4]) * (fx - x0) / (x1 - x0),
                                     v[5] + (v[21] - v[5]) * (fy - y0) / (y1 - y0), 0, 1};
                for (uint32_t k = 0; k < 4; ++k) memcpy(&vm.in(0)->v[k][0], &tc[k], 4);
                done &= vm.run(1, false) == 1;
                memcpy(const_cast<uint8_t*>(px) + uint64_t{y} * pitch + x * 4, &vm.out(0)->v[0][0], 4);
            }
        CHECK(done);
    }
    S::interp::destroy(p);
    return n;
}

// Executes texel fetch draws between linear surfaces, as uploads and copies use them.
uint32_t run_fetches(sim::Sim& s, const std::string& t) {
    const uint32_t n = static_cast<uint32_t>(count(t, "3DPRIMITIVE"));
    size_t at = 0;
    for (uint32_t i = 0; i < n; ++i) {
        at = t.find("3DPRIMITIVE", at + 1);
        const auto sf = ps_surfaces(s, t, i);
        CHECK(sf.size() > gpu::pipe::kMaxTargets);
        if (sf.size() <= gpu::pipe::kMaxTargets) break;
        const std::string &rt = sf[0], &tx = sf[gpu::pipe::kMaxTargets];
        CHECK(has_str(rt, "LINEAR") && has_str(tx, "LINEAR") && has_str(rt, "_UINT") && has_str(tx, "_UINT"));
        const uint32_t bpp = has_str(rt, "R32_UINT") ? 4 : has_str(rt, "R16_UINT") ? 2 : 1;
        CHECK_STR(field(rt, "Surface Format"), field(tx, "Surface Format").c_str());
        const uint32_t w = uint32_t(hex_field(rt, "Width")) + 1, h = uint32_t(hex_field(rt, "Height")) + 1;
        CHECK_EQ(uint32_t(hex_field(tx, "Width")) + 1, w);
        CHECK_EQ(uint32_t(hex_field(tx, "Height")) + 1, h);
        const uint32_t dp = uint32_t(hex_field(rt, "Surface Pitch")) + 1, sp = uint32_t(hex_field(tx, "Surface Pitch")) + 1;
        uint32_t size = 0;
        const size_t vb = t.rfind("3DSTATE_VERTEX_BUFFERS", at);
        const auto* v = static_cast<const float*>(dec_lookup(&s, true, hex_field(t, "Buffer Starting Address", vb), &size));
        auto* dst = static_cast<const uint8_t*>(dec_lookup(&s, true, hex_field(rt, "Surface Base Address"), &size));
        auto* src = static_cast<const uint8_t*>(dec_lookup(&s, true, hex_field(tx, "Surface Base Address"), &size));
        CHECK(v && dst && src);
        if (!v || !dst || !src) break;
        CHECK(hex_field(rt, "Surface Base Address") % bpp == 0 && hex_field(tx, "Surface Base Address") % 64 == 0);
        // the whole target, one texel per pixel
        CHECK(v[0] == -1 && v[1] == -1 && v[24] == 1 && v[25] == 1 && v[4] == 0 && v[5] == 0);
        CHECK(v[28] == static_cast<float>(w) && v[29] == static_cast<float>(h));
        for (uint32_t y = 0; y < h; ++y) memcpy(const_cast<uint8_t*>(dst) + uint64_t{y} * dp, src + uint64_t{y} * sp, size_t{w} * bpp);
    }
    return n;
}

#include "geom3d.inc"
#include "compute.inc"
#include "sample.inc"
#include "viewport.inc"
#include "disp14.inc"
#include "bptc.inc"
#include "storage.inc"
#include "cull.inc"
#include "tess3d.inc"
#include "native.inc"
#include "doubles.inc"

void test_uploads(sim::Sim& s, FbDev* fb) {
    section("uploads drawn from batch data");
    g_fb = fb;
    Device& d = dev(fb);
    auto* lm = s.lmem + d.scanout.lmem;
    struct Case {
        uint32_t at, pitch, row, rows, draws;
    };
    const Case cases[] = {{0, 1024, 1024, 256, 1}, {4, 4096, 1024, 256, 1}, {2, 514, 510, 100, 1}, {1, 777, 333, 64, 1},
                          {3, 13, 13, 1, 1},      {0, 70004, 70004, 1, 2}, {0, 4, 4, 5000, 1},    {0, 300000, 64, 400, 0},
                          {0, 70000, 70000, 3, 0}, {64, 16384, 16384, 300, 3}, {0, 4, 4, 20000, 2}};
    for (const Case& c : cases) {
        const uint64_t a = (32u << 20) + c.at, span = uint64_t{c.pitch} * (c.rows - 1) + c.row;
        std::vector<uint8_t> data(size_t{c.row} * c.rows), ref(span + 128, 0xa5);
        for (auto& x : data) x = static_cast<uint8_t>(rand() >> 5);
        memset(lm + a - 64 - c.at % 64, 0xa5, c.at % 64 + 64);
        memset(lm + a, 0xa5, span + 64);
        for (uint32_t r = 0; r < c.rows; ++r) memcpy(&ref[64 + uint64_t{r} * c.pitch], &data[size_t{r} * c.row], c.row);
        const size_t b0 = s.rcs.batches.size();
        CHECK(fb->pipe_write_rows(fb, a, c.pitch, data.data(), c.row, c.rows));
        const std::string t = decode_since(s, b0);
        CHECK_EQ(count(t, "unknown instruction"), 0u);
        const uint32_t n = run_fetches(s, t);
        if (c.draws) CHECK_EQ(n, c.draws);
        const bool same = !memcmp(lm + a - 64, ref.data(), ref.size());
        CHECK(same);
        if (!same) printf("  upload at %u pitch %u row %u rows %u differs\n", c.at, c.pitch, c.row, c.rows);
    }
    uint8_t few[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    const size_t b0 = s.rcs.batches.size();
    CHECK(fb->pipe_write_rows(fb, 32u << 20, 64, few, 4, 2)); // small: both rows stored by one batch
    CHECK(gpu_idle(d));
    CHECK_EQ(s.rcs.batches.size() - b0, 1u);
    CHECK(!memcmp(lm + (32u << 20), few, 4) && !memcmp(lm + (32u << 20) + 64, few + 4, 4));
    CHECK(!fb->pipe_write_rows(fb, d.scanout.size - 64, 64, few, 4, 2));
    CHECK(!fb->pipe_write_rows(fb, 0, 2, few, 4, 2)); // rows overlap
    CHECK(s.rcs.errors.empty());
}

void test_tiled(sim::Sim& s, FbDev* fb) {
    section("Y-tiled colour targets");
    Device& d = dev(fb);
    auto* lm = s.lmem + d.scanout.lmem;
    // colour targets: a full clear starts Y tiles, reads take them from there, the first write back ends them
    {
        constexpr uint32_t kW = 200, kH = 150, kPitch = kW * 4;
        gpu::pipe::State cs;
        cs.vs = fb->pipe_shader_create(fb, draw_vs()), cs.fs = fb->pipe_shader_create(fb, draw_fs());
        CHECK(cs.vs && cs.fs);
        float one[8] = {1, 1, 1, 1, 0, 0, 0, 0};
        for (auto& cb : {0, 1}) cs.cb[cb][0].cpu = reinterpret_cast<const uint8_t*>(one), cs.cb[cb][0].bytes = sizeof(one);
        cs.ncolor = 1, cs.color[0].fmt = abi::PipeFmt::kR8G8B8A8Unorm;
        cs.vb[0].mem = {70u << 20, 4096}, cs.vb[0].stride = 32;
        cs.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, cs.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16};
        cs.nattrib = 2;
        gpu::pipe::Draw dr;
        dr.count = 3, dr.instances = 1;
        cs.color[0].mem = {72u << 20, kPitch * kH}, cs.color[0].width = kW, cs.color[0].height = kH;
        cs.color[0].pitch = kPitch, cs.vp = {0, 0, kW, kH, 0, 1};
        auto target = [&] {
            CHECK(gpu_idle(d));
            const auto sf = ps_surfaces(s, decode(s, s.rcs.batches.back()), 0);
            CHECK(!sf.empty());
            return sf.empty() ? std::string{} : sf[0];
        };
        gpu::pipe::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
        CHECK(fb->pipe_draw(fb, cs, dr));
        CHECK_STR(field(target(), "Tile Mode"), "0 (LINEAR)");
        cs.scissor_en = true, cs.scissor = {0, 0, kW, kH - 1};
        CHECK(fb->pipe_clear(fb, cs, c)); // not all of it
        CHECK_STR(field(target(), "Tile Mode"), "0 (LINEAR)");
        cs.scissor_en = false;
        CHECK(fb->pipe_clear(fb, cs, c));
        const std::string t = target();
        CHECK_STR(field(t, "Tile Mode"), "3 (YMAJOR)");
        CHECK_STR(field(t, "Surface Pitch"), "895"); // 7 tiles
        const uint64_t tiles = hex_field(t, "Surface Base Address");
        CHECK(tiles != d.scanout.gtt + cs.color[0].mem.vram);
        CHECK(fb->pipe_draw(fb, cs, dr));
        CHECK_EQ(hex_field(target(), "Surface Base Address"), tiles);
        // what the draws would have left in the tiles
        uint64_t lo = 0;
        CHECK(s.ppgtt_xlate(tiles, lo));
        auto texel = [](uint32_t x, uint32_t y) { return y << 16 | x | 0x01000000u; };
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) {
                const uint32_t b = x * 4;
                *reinterpret_cast<uint32_t*>(s.lmem + lo + y / 32 * 896 * 32 + b / 128 * 4096 + b % 128 / 16 * 512 + y % 32 * 16 + b % 16) = texel(x, y);
            }
        auto* lin = reinterpret_cast<uint32_t*>(lm + cs.color[0].mem.vram);
        for (uint32_t i = 0; i < kW * kH; ++i) lin[i] = 0xeeeeeeee;
        // pixel reads of any size and 2D copies leave the tiles in use
        std::vector<uint32_t> px(kW * kH);
        CHECK(fb->hw_read_rect(fb, 72u << 20, 0, kPitch, 133, 77, 1, 1, px.data()) && px[0] == texel(133, 77));
        CHECK(fb->hw_read_rect(fb, 72u << 20, 0, kPitch, 0, 0, kW, kH, px.data()) && px[kW * 149 + 199] == texel(199, 149));
        CHECK(fb->hw_copy_area(fb, {80u << 20, 1024, 5, 6}, {72u << 20, kPitch, 10, 20}, 100, 90, 4));
        for (const auto& e : s.eng.errors) printf("  bcs error: %s\n", e.c_str());
        CHECK(s.eng.errors.empty());
        CHECK(gpu_idle(d));
        CHECK_EQ(reinterpret_cast<uint32_t*>(lm + (80u << 20))[(6 + 89) * 256 + 5 + 99], texel(109, 109));
        // depth texels copy unchanged, upside down too
        for (auto zf : {abi::PipeFmt::kZ16Unorm, abi::PipeFmt::kZ24UnormS8Uint, abi::PipeFmt::kZ32FloatS8X24Uint}) {
            const uint32_t n = gpu::pipe::fmt_info(zf).bytes;
            gpu::pipe::Surface zs, zd;
            zs.mem = {84u << 20, 64u * n * 48}, zs.fmt = zf, zs.width = 64, zs.height = 48, zs.pitch = 64 * n;
            zd = zs, zd.mem.vram = 86u << 20;
            auto* from = lm + zs.mem.vram;
            for (uint32_t i = 0; i < zs.mem.size; ++i) from[i] = static_cast<uint8_t>(i * 7 + n);
            CHECK(fb->pipe_blit(fb, zd, {0, 0, 64, 48}, zs, {0, 0, 64, 48}, abi::PipeFilter::kNearest, false, false));
            CHECK(gpu_idle(d));
            CHECK(!memcmp(lm + zd.mem.vram, from, zs.mem.size));
            CHECK(fb->pipe_blit(fb, zd, {0, 0, 64, 48}, zs, {0, 0, 64, 48}, abi::PipeFilter::kNearest, false, true));
            CHECK(gpu_idle(d));
            const auto sf = ps_surfaces(s, decode(s, s.rcs.batches.back()), 0);
            CHECK(sf.size() == 9 && has_str(sf[0], "UINT") && has_str(sf[8], "UINT"));
            gpu::pipe::Surface col = zs;
            col.fmt = abi::PipeFmt::kR8G8B8A8Unorm;
            CHECK(!fb->pipe_blit(fb, zd, {0, 0, 8, 8}, col, {0, 0, 8, 8}, abi::PipeFilter::kNearest, false, false));
            CHECK(fb->pipe_reason && !strcmp(fb->pipe_reason, "depth blit between formats dst<<8|src") &&
                  fb->pipe_reason_val == (static_cast<uint32_t>(zd.fmt) << 8 | static_cast<uint32_t>(col.fmt)));
        }
        // a blit of the same format copies from the tiles, a scaled one samples them
        gpu::pipe::Surface to = cs.color[0];
        to.mem.vram = 81u << 20;
        CHECK(fb->pipe_blit(fb, to, {0, 0, kW, kH}, cs.color[0], {0, 0, kW, kH}, abi::PipeFilter::kNearest, false, false));
        CHECK(gpu_idle(d));
        CHECK_EQ(reinterpret_cast<uint32_t*>(lm + to.mem.vram)[kW * 100 + 50], texel(50, 100));
        CHECK(fb->pipe_blit(fb, to, {0, 0, 100, 75}, cs.color[0], {0, 0, kW, kH}, abi::PipeFilter::kLinear, false, false));
        CHECK(gpu_idle(d));
        {
            const auto sf = ps_surfaces(s, decode(s, s.rcs.batches.back()), 0);
            CHECK(sf.size() == 9 && has_str(sf[8], "YMAJOR") && hex_field(sf[8], "Surface Base Address") == tiles);
        }
        // so does sampling the target as a texture
        gpu::pipe::State rs = cs;
        rs.color[0] = to;
        gpu::pipe::Texture& rt = rs.tex[1][0].tex;
        rt = {}, rt.mem = cs.color[0].mem, rt.fmt = cs.color[0].fmt, rt.target = abi::PipeTexTarget::k2D;
        rt.width = kW, rt.height = kH, rt.depth = 1, rt.levels = 1, rt.pitch = kPitch;
        CHECK(fb->pipe_draw(fb, rs, dr));
        CHECK(gpu_idle(d));
        {
            const auto sf = ps_surfaces(s, decode(s, s.rcs.batches.back()), 0);
            CHECK(sf.size() == 9 && has_str(sf[8], "YMAJOR") && hex_field(sf[8], "Surface Base Address") == tiles);
        }
        CHECK_EQ(lin[5], 0xeeeeeeeeu);
        CHECK(fb->hw_sync_read(fb, 72u << 20, 0, 0, 1, 1)); // CPU access
        uint32_t bad = 0;
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) bad += lin[y * kW + x] != texel(x, y);
        CHECK_EQ(bad, 0u);
        CHECK(fb->pipe_draw(fb, cs, dr));
        CHECK_STR(field(target(), "Tile Mode"), "0 (LINEAR)");
        CHECK(fb->pipe_clear(fb, cs, c));
        CHECK_STR(field(target(), "Tile Mode"), "3 (YMAJOR)");
        // float depth with stencil: D32_FLOAT and a stencil buffer from the two words of the linear texels
        {
            gpu::pipe::State zs = rs;
            zs.zs.mem = {90u << 20, 256 * 192 * 8}, zs.zs.width = 256, zs.zs.height = 192, zs.zs.pitch = 2048;
            zs.zs.fmt = abi::PipeFmt::kZ32FloatS8X24Uint;
            zs.ds.depth_test = zs.ds.depth_write = zs.ds.stencil = true;
            CHECK(gpu_idle(d));
            const size_t b0 = s.rcs.batches.size();
            CHECK(fb->pipe_draw(fb, zs, dr));
            CHECK(gpu_idle(d));
            std::string t, last;
            for (size_t i = b0; i < s.rcs.batches.size(); ++i) t += last = decode(s, s.rcs.batches[i]);
            CHECK_EQ(count(t, "unknown instruction"), 0u);
            CHECK_STR(field(last, "Surface Format", last.find("3DSTATE_DEPTH_BUFFER")), "1 (D32_FLOAT)");
            CHECK_STR(field(last, "Surface Type", last.find("3DSTATE_STENCIL_BUFFER")), "1 (SURFTYPE_2D)");
            CHECK(has_str(t, "R32G32_UINT"));
        }
        // consecutive draws share a batch, small writes elsewhere run before them
        {
            CHECK(gpu_idle(d));
            size_t b0 = s.rcs.batches.size();
            auto batches = [&] { return s.rcs.batches.size() - b0; };
            auto prims = [&](size_t k) { return count(decode(s, s.rcs.batches[b0 + k]), "3DPRIMITIVE"); };
            const uint32_t v[4] = {1, 2, 3, 4};
            gpu::pipe::Draw d1 = dr, d2 = dr;
            d2.first = 3;
            CHECK(fb->pipe_draw(fb, cs, d1));
            CHECK(fb->pipe_write(fb, (70u << 20) + 3 * 32, v, 16)); // vertices the first draw does not fetch
            CHECK(fb->pipe_draw(fb, cs, d2));
            CHECK_EQ(batches(), size_t{0});
            fb->hw_flush(fb);
            CHECK(gpu_idle(d));
            CHECK_EQ(batches(), size_t{2});
            if (batches() == 2) {
                CHECK_EQ(prims(0), 0u);
                CHECK_EQ(prims(1), 2u);
                const std::string t = decode(s, s.rcs.batches[b0 + 1]);
                CHECK_EQ(count(t, "STATE_BASE_ADDRESS"), 1u);
                CHECK_EQ(count(t, "3DSTATE_DEPTH_BUFFER"), 1u);
                CHECK_EQ(count(t, "unknown instruction"), 0u);
            }
            CHECK(!memcmp(lm + (70u << 20) + 96, v, 16));
            // overwriting vertices of an open draw ends its batch first
            b0 = s.rcs.batches.size();
            CHECK(fb->pipe_draw(fb, cs, d1) && fb->pipe_write(fb, (70u << 20) + 32, v, 16) && fb->pipe_draw(fb, cs, d1));
            CHECK(gpu_idle(d));
            CHECK_EQ(batches(), size_t{3});
            if (batches() == 3) CHECK(prims(0) == 1 && prims(1) == 0 && prims(2) == 1);
            // other targets and reading what was drawn do, too
            b0 = s.rcs.batches.size();
            CHECK(fb->pipe_draw(fb, cs, d1) && fb->pipe_draw(fb, rs, d1) && fb->pipe_draw(fb, rs, d1));
            CHECK(gpu_idle(d));
            CHECK_EQ(batches(), size_t{2});
            if (batches() == 2) CHECK(prims(0) == 1 && prims(1) == 2);
            // many draws spread over batches of limited state
            b0 = s.rcs.batches.size();
            for (uint32_t i = 0; i < 200; ++i) CHECK(fb->pipe_draw(fb, cs, d1));
            CHECK(gpu_idle(d));
            uint32_t sum = 0;
            for (size_t k = 0; k < batches(); ++k) sum += prims(k);
            CHECK_EQ(sum, 200u);
            CHECK(batches() > 1 && batches() < 40);
            printf("  200 draws in %zu batches\n", batches());
        }
        // buffers in system memory: copies and writes both ways, rendering, the limit and the release
        {
            const size_t pages = s.dma.size();
            uint64_t off = 0, none = 0;
            uint8_t *cpu = nullptr, *no_cpu = nullptr;
            fb->sys_limit = 8u << 20;
            CHECK(fb->hw_sys_take(fb, 4u << 20, off, cpu) && cpu && off >= fb->vram_bytes);
            CHECK(!fb->hw_sys_take(fb, 5u << 20, none, no_cpu)); // more than the limit
            CHECK_EQ(s.dma.size(), pages + 1024);
            for (uint32_t i = 0; i < 1u << 20; ++i) lm[(80u << 20) + i] = uint8_t(i * 7 + (i >> 9));
            CHECK(fb->pipe_copy(fb, off + 4096, 80u << 20, 1u << 20) && gpu_idle(d));
            CHECK(!memcmp(cpu + 4096, lm + (80u << 20), 1u << 20) && !cpu[4095] && !cpu[4096 + (1u << 20)]);
            CHECK(fb->pipe_copy(fb, 90u << 20, off + 8192, 65536) && gpu_idle(d));
            CHECK(!memcmp(cpu + 8192, lm + (90u << 20), 65536));
            const size_t drawn = s.rcs.batches.size();
            CHECK(fb->pipe_copy(fb, off + (2u << 20) + 1, off + 4099, 77) && gpu_idle(d) && s.rcs.batches.size() > drawn); // unaligned: a draw
            CHECK(fb->pipe_write(fb, off + 64, "system memory pages", 20) && gpu_idle(d) && !strcmp(reinterpret_cast<char*>(cpu) + 64, "system memory pages"));
            CHECK(!fb->pipe_copy(fb, fb->vram_bytes, 80u << 20, 1u << 20)); // between the two
            CHECK(!fb->hw_read_rect(fb, off, 0, 1024, 0, 0, 256, 256, px.data())); // the CPU reads it itself
            P::State ss = cs;
            ss.color[0].mem = {off, kPitch * kH}, ss.color[0].width = kW, ss.color[0].height = kH, ss.color[0].pitch = kPitch;
            P::Draw one;
            one.count = 3;
            CHECK(fb->pipe_draw(fb, ss, one) && gpu_idle(d));
            char base[32];
            snprintf(base, sizeof(base), "0x%llx", static_cast<unsigned long long>(fb::xe::kSysVa));
            CHECK(target().find(base) != std::string::npos);
            fb->hw_vram_free(fb, off, 4u << 20);
            fb->hw_sys_give(fb, off);
            uint64_t at = 0;
            CHECK(!s.ppgtt_xlate(fb::xe::kSysVa, at) && s.dma.size() == pages && !d.sys_bytes);
            CHECK(fb->hw_sys_take(fb, 8u << 20, off, cpu) && !cpu[4096]);
            fb->hw_sys_give(fb, off);
        }
        // a freed range is not written back, surfaces on the screen stay linear
        for (uint32_t i = 0; i < kW * kH; ++i) lin[i] = 0xeeeeeeee;
        const size_t n = d.r3d->shadows.size();
        fb->hw_vram_free(fb, 72u << 20, kPitch * kH);
        CHECK_EQ(d.r3d->shadows.size(), n - 1);
        CHECK(fb->hw_sync_read(fb, 72u << 20, 0, 0, 1, 1) && lin[5] == 0xeeeeeeee);
        cs.color[0].mem = {d.shown, fb->fb_bytes}, cs.color[0].width = fb->width, cs.color[0].height = fb->height, cs.color[0].pitch = fb->pitch;
        CHECK(fb->pipe_clear(fb, cs, c));
        CHECK_STR(field(target(), "Tile Mode"), "0 (LINEAR)");
        fb->pipe_shader_destroy(fb, cs.vs), fb->pipe_shader_destroy(fb, cs.fs);
    }
    CHECK(s.rcs.errors.empty());
    for (const auto& e : s.rcs.errors) printf("  rcs error: %s\n", e.c_str());
}

void test_mono(sim::Sim& s, FbDev* fb) {
    section("1 bpp text on the RCS");
    g_fb = fb;
    Device& d = dev(fb);
    fb->hw_wait_idle(fb); // writes depth of the previous section back
    CHECK(fb->hw_blit_mono1bpp != nullptr);
    if (!fb->hw_blit_mono1bpp) return;
    auto* lm = s.lmem + d.scanout.lmem;
    struct Case {
        uint32_t pitch, x, y, w, h;
    };
    const Case cases[] = {{1920, 0, 0, 8, 16}, {1920, 1912, 1064, 8, 16}, {801, 33, 7, 640, 16}, {640, 5, 3, 13, 9},
                          {256, 1, 2, 200, 700}, {64, 0, 0, 1, 1}, {2048, 0, 1, 2048, 70}};
    for (const Case& c : cases) {
        const uint32_t off = 80u << 20, row = (c.w + 7) / 8, fg = 0xffabcdefu, bg = 0x00123456u;
        std::vector<uint8_t> bits(size_t{row} * c.h);
        for (auto& b : bits) b = static_cast<uint8_t>(rand() >> 4);
        auto* px = reinterpret_cast<uint32_t*>(lm + off);
        const size_t total = size_t{c.pitch} * (c.y + c.h + 2);
        std::vector<uint32_t> ref(total, 0x55555555u);
        memcpy(px, ref.data(), total * 4);
        for (uint32_t y = 0; y < c.h; ++y)
            for (uint32_t x = 0; x < c.w; ++x)
                ref[size_t{c.y + y} * c.pitch + c.x + x] = (bits[y * row + x / 8] >> (7 - x % 8) & 1 ? fg : bg) & 0xffffff;
        const size_t b0 = s.rcs.batches.size();
        CHECK(fb->hw_blit_mono1bpp(fb, off, c.pitch, c.x, c.y, c.w, c.h, fg, bg, bits.data(), bits.size()));
        const std::string t = decode_since(s, b0);
        CHECK_EQ(count(t, "unknown instruction"), 0u);
        const uint32_t words = (c.w + 31) / 32, band = 4092 / words;
        CHECK_EQ(run_mono(s, t), (c.h + band - 1) / band);
        CHECK(!memcmp(px, ref.data(), total * 4));
    }
    const uint8_t one[4] = {};
    CHECK(!fb->hw_blit_mono1bpp(fb, 0, 1920, 0, 0, 8, 5, 0, 0, one, 4));            // too few bits
    CHECK(!fb->hw_blit_mono1bpp(fb, 0, 1920, 1916, 0, 8, 1, 0, 0, one, 4));         // beyond the row
    CHECK(!fb->hw_blit_mono1bpp(fb, 0, 1920, ~0u, 0, 8, 1, 0, 0, one, 4));
    CHECK(!fb->hw_blit_mono1bpp(fb, 0, 1920, 0, ~0u, 8, 1, 0, 0, one, 4));
    CHECK(!fb->hw_blit_mono1bpp(fb, 2, 1920, 0, 0, 8, 1, 0, 0, one, 4));            // not pixel aligned
    CHECK(!fb->hw_blit_mono1bpp(fb, uint32_t(d.scanout.size) - 4096, 1920, 0, 0, 8, 1, 0, 0, one, 4));
    CHECK(s.rcs.errors.empty());
    for (const auto& e : s.rcs.errors) printf("  rcs error: %s\n", e.c_str());
}

void test_hdmi() {
    section("probe + HDMI 1920x1080 on port B + blitter");
    sim::Sim s(256u << 20);
    s.sinks[1].kind = sim::Sink::kTmds;
    s.sinks[1].edid = make_edid(k1080p, &k720p, true);
    FbDev* fb = probe(s);
    CHECK(fb != nullptr);
    if (!fb) {
        printf("%s", s.log.c_str());
        return;
    }
    Device& d = dev(fb);
    printf("  hw_info: %s\n", fb->hw_info);
    CHECK(has(fb->hw_info, "display 1920x1080") && has(fb->hw_info, " blt") && has(fb->hw_info, " ok"));
    CHECK_EQ(fb->width, 1920u);
    CHECK_EQ(fb->height, 1080u);
    CHECK_EQ(fb->pitch, 7680u);
    CHECK_EQ(d.scanout.size, 206ull << 20);
    CHECK(has(s.log, "TMDS sink on port 0x1 HDMI"));
    if (getenv("XE_TEST_LOG")) printf("%s", s.log.c_str());

    // display core (icl_display_core_init) and CDCLK
    const long pw1 = s.first_write(0x45404, 2, 2), depll = s.first_write(0x46070, 1u << 31, 1u << 31);
    const long cdctl = s.first_write_any(0x46000), dbuf = s.first_write(0x45008, 1u << 31, 1u << 31);
    CHECK(before(s.first_write_any(0xc6204), pw1));
    CHECK(before(pw1, depll) && before(depll, cdctl) && before(cdctl, dbuf));
    CHECK_EQ(s.last_write(0x46070), 0x80000009u);
    CHECK_EQ(s.last_write(0x46000), 0x00380158u);
    CHECK(!s.pcode_voltage.empty() && s.pcode_voltage.back() == 0);
    bool prepare = false;
    for (uint32_t c : s.pcode_cmds) prepare |= c == 0x07;
    CHECK(prepare);
    CHECK((s.rd(0x45404) & 0x3ff) == 0x3ff); // PW1..PW5 requested and on

    // modeset order (hsw_crtc_enable, intel_ddi_pre_enable, intel_ddi_enable, intel_enable_ddi_hdmi)
    const long cfg0 = s.first_write_any(0x164284), pllen = s.first_write(0x46010, 1u << 31, 1u << 31);
    const long clkon = s.first_write(0x164280, 1u << 11, 0), ddipw = s.first_write(0x45454, 1u << 3, 1u << 3);
    const long clksel = s.first_write(0x46140, ~0u, 2u << 28), func = s.first_write(0x60400, 1u << 31, 1u << 31);
    const long tconf = s.first_write(0x70008, 1u << 31, 1u << 31), buf = s.first_write(0x64100, 1u << 31, 1u << 31);
    const long plane = s.first_write(0x70180, 1u << 31, 1u << 31), surf = s.first_write(0x7019c, ~0u, uint32_t(d.scanout.gtt));
    CHECK(before(cdctl, pllen));
    CHECK(before(cfg0, pllen) && before(pllen, clkon) && before(clkon, ddipw) && before(ddipw, clksel));
    CHECK(before(clksel, func) && before(func, tconf) && before(tconf, buf) && before(buf, plane) && before(plane, surf));
    CHECK_EQ(s.last_write(0x164284), 0x001001D0u);
    CHECK_EQ(s.last_write(0x164288), 0x00000E84u);
    CHECK_EQ(s.last_write(0x164280) >> 2 & 3, 0u); // PHY B on DPLL0
    const uint32_t fc = s.last_write(0x60400);
    CHECK_EQ(fc >> 27 & 0xf, 2u);                  // port B
    CHECK_EQ(fc >> 24 & 7, 0u);                    // HDMI
    CHECK_EQ(fc & 3u << 16, 3u << 16);              // +hsync +vsync
    CHECK_EQ(s.last_write(0x60000), 0x0897077fu);  // TRANS_HTOTAL
    CHECK_EQ(s.last_write(0x60004), 0x0897077fu);  // TRANS_HBLANK
    CHECK_EQ(s.last_write(0x60008), 0x080307d7u);  // TRANS_HSYNC
    CHECK_EQ(s.last_write(0x6000c), 0x04640437u);  // TRANS_VTOTAL
    CHECK_EQ(s.last_write(0x60014), 0x0440043bu);  // TRANS_VSYNC
    CHECK_EQ(s.last_write(0x6001c), 0x077f0437u);  // PIPESRC
    CHECK_EQ(s.last_write(0x70188), 120u);         // PLANE_STRIDE, 64-byte units
    CHECK_EQ(s.last_write(0x70190), 0x0437077fu);  // PLANE_SIZE
    // HDMI signal level entry 6 of _icl_combo_phy_trans_hdmi on PHY B (0x6c000)
    CHECK_EQ(s.rd(0x6c000 + 0x880 + 8), 0x3098u);
    CHECK_EQ(s.rd(0x6c000 + 0x880 + 16), 0x0000a035u);
    CHECK_EQ(s.rd(0x6c000 + 0x980 + 16), 0x8000a035u);
    CHECK_EQ(s.rd(0x6c000 + 0x880 + 28), 0x7f000000u);
    // DDB and watermarks
    const uint32_t bufcfg = s.last_write(0x7027c), curcfg = s.last_write(0x7017c);
    CHECK((bufcfg >> 16 & 0x7ff) > (bufcfg & 0x7ff) && (bufcfg >> 16 & 0x7ff) <= 2048);
    CHECK((curcfg >> 16 & 0x7ff) > (curcfg & 0x7ff));
    CHECK(s.last_write(0x70240) & 1u << 31);

    // combo PHY verify-state: a second init must not touch the PHYs
    const size_t t0 = s.trace.size();
    combo_phy_init(d);
    CHECK_EQ(s.trace.size(), t0);

    // flips, cursor, mode change
    CHECK(fb->hw_set_scanout(fb, 0x800000, true));
    CHECK_EQ(s.last_write(0x7019c), uint32_t(d.scanout.gtt + 0x800000));
    CHECK(!fb->hw_set_scanout(fb, 0x800010, false));
    uint32_t argb[64 * 64];
    for (uint32_t i = 0; i < 64 * 64; ++i) argb[i] = 0xff000000u | i;
    CHECK(fb->hw_cursor_set(fb, argb, 0, 0));
    CHECK(fb->hw_cursor_move(fb, -10, -5, true));
    CHECK_EQ(s.last_write(0x70088), 1u << 31 | 5u << 16 | 1u << 15 | 10u);
    CHECK_EQ(s.last_write(0x70080), 0x27u);
    CHECK(fb->hw_cursor_move(fb, 100, 100, false));
    CHECK_EQ(s.last_write(0x70080), 0u);

    g_fb = fb;
    RUN(blitter, s, fb);
    g_convert_batch = s.rcs.batches.size() - 1;
    RUN(tiled, s, fb);
#if __has_include("drivers/intel-xe/tiles.cc")
    RUN(color_tiles, s, fb);
#endif
    RUN(engine_reset, s, fb);
    RUN(blitter_hang, s, fb);
    RUN(rcs, s, fb);
    RUN(3d, s, fb);
    RUN(geometry, s, fb);
    RUN(tessellation, s, fb);
    RUN(sample_shading, s, fb);
    RUN(viewports, s, fb);
    RUN(bptc, s, fb);
    RUN(cull_distances, s, fb);
    RUN(tex_bindings, s, fb);
    RUN(no_targets, s, fb);
    RUN(stencil_views, s, fb);
    RUN(storage, s, fb);
    RUN(stores, s, fb);
    RUN(tess_stores, s, fb);
    RUN(compute, s, fb);
    RUN(doubles, s, fb);
    RUN(mono, s, fb);
    RUN(uploads, s, fb);
    RUN(native_copies, s, fb);
    RUN(native_targets, s, fb);
    RUN(hiz, s, fb);
    for (const auto& e : s.eng.errors) printf("  engine error: %s\n", e.c_str());

    section("mode change to 1280x720");
    s.engine_hang = false;
    CHECK(fb->hw_set_mode(fb, 1280, 720, 32));
    CHECK_EQ(fb->width, 1280u);
    PllState p;
    p.cfgcr0 = s.last_write(0x164284), p.cfgcr1 = s.last_write(0x164288);
    CHECK_EQ(pll_freq(p, 38400), 74250u);
    CHECK(!fb->hw_set_mode(fb, 1366, 768, 32)); // not in the EDID, no range limits
}

void test_stop() {
    section("orderly stop");
    sim::Sim s(256u << 20);
    FbDev* fb = probe(s);
    CHECK(fb != nullptr);
    if (!fb) return;
    CHECK_EQ(Sys::keep, 1);
    const uint32_t stride = fb->pitch / 4;
    CHECK(fb->hw_fill_rect(fb, 0, stride, 0, 0, 4, 4, 0x123456));
    Sys::stop = true;
    const size_t errors = s.eng.errors.size() + s.rcs.errors.size();
    CHECK(fb->hw_stop != nullptr);
    fb->hw_stop(fb);
    CHECK_EQ(reinterpret_cast<uint32_t*>(s.lmem + dev(fb).scanout.lmem)[3 * stride + 3], 0x123456u); // finished first
    CHECK(has(s.log, "gt: engines stopped"));
    CHECK_EQ(Sys::keep, 0);
    CHECK_EQ(s.eng.errors.size() + s.rcs.errors.size(), errors);
    // A wait for work that does not end gives up
    s.eng.hung = true;
    CHECK(!fb->hw_fill_rect(fb, 0, stride, 0, 0, 4, 4, 0x11) || !engine_idle(*dev(fb).bcs));
    s.eng.hung = false;
    Sys::stop = false;
}

void test_dp(uint32_t fail_rate) {
    section(fail_rate ? "DP 2560x1440 on port D, EQ fails at HBR -> retrain" : "DP 2560x1440 on port D");
    sim::Sim s(256u << 20);
    sim::Sink& k = s.sinks[3];
    k.kind = sim::Sink::kDp;
    k.edid = make_edid(k1440rb, nullptr, false);
    k.fail_eq_rate = fail_rate;
    k.dpcd[0] = 0x12, k.dpcd[1] = 0x14, k.dpcd[2] = 0x84 | 0x40, k.dpcd[3] = 0x01, k.dpcd[0xe] = 0;
    FbDev* fb = probe(s);
    CHECK(fb != nullptr);
    if (!fb) {
        printf("%s", s.log.c_str());
        return;
    }
    printf("  hw_info: %s\n", fb->hw_info);
    CHECK_EQ(fb->width, 2560u);
    CHECK(k.trained);
    const uint32_t rate = fail_rate ? 540000 : 270000, lanes = fail_rate ? 2 : 4;
    CHECK_EQ(k.trained_rate, rate);
    CHECK_EQ(k.trained_lanes, lanes);
    CHECK(k.cr_attempts >= 2); // first TPS1 at swing 0 is rejected, then the adjust request is honored
    CHECK_EQ(k.dpcd[0x102], 0u);
    bool tps3 = false;
    for (uint8_t p : k.patterns) tps3 |= p == 3;
    CHECK_EQ(tps3, fail_rate != 0);
    CHECK_EQ(s.last_write(0x60540) & (1u << 31 | 7u << 8), 1u << 31 | 3u << 8); // DP_TP_CTL normal
    PllState ps;
    CHECK(dp_pll_calc(rate, 38400, ps));
    CHECK_EQ(s.last_write(0x16c284), ps.cfgcr0); // PHY C (port D) uses DPLL2
    CHECK_EQ(s.last_write(0x16c288), ps.cfgcr1);
    const uint32_t fc = s.last_write(0x60400);
    CHECK_EQ(fc >> 27 & 0xf, 4u);
    CHECK_EQ(fc >> 24 & 7, 2u);
    CHECK_EQ(fc >> 1 & 7, lanes - 1);
    uint32_t ref[4];
    ref_m_n(241500, 24, lanes, rate, ref);
    CHECK_EQ(s.last_write(0x60030), 63u << 25 | ref[0]);
    CHECK_EQ(s.last_write(0x60034), ref[1]);
    CHECK_EQ(s.last_write(0x60040), ref[2]);
    CHECK_EQ(s.last_write(0x60044), ref[3]);
    size_t from = 0;
    if (fail_rate) { // the failed attempt was torn down, DPLL2 disabled, before the retry
        const long off = s.first_write(0x46030, 1u << 31, 0, s.first_write(0x46030, 1u << 31, 1u << 31) + 1);
        CHECK(off >= 0);
        from = static_cast<size_t>(off);
    }
    const long func_cfg = s.first_write(0x60400, 1u << 31, 0, from), tp = s.first_write(0x60540, 1u << 31, 1u << 31, from);
    const long buf = s.first_write(0x64300, 1u << 31, 1u << 31, from), norm = s.first_write(0x60540, 7u << 8, 3u << 8, from);
    const long linkn = s.first_write_any(0x60044, from), func = s.first_write(0x60400, 1u << 31, 1u << 31, from);
    const long tconf = s.first_write(0x70008, 1u << 31, 1u << 31, from);
    CHECK(before(func_cfg, tp) && before(tp, buf) && before(buf, norm) && before(norm, linkn) && before(linkn, func) &&
          before(func, tconf));
    CHECK(s.eng.errors.empty());
    CHECK(has(fb->hw_info, " blt"));
}

void test_dvi() {
    section("DVI 1680x1050 on port A");
    sim::Sim s(256u << 20);
    s.sinks[0].kind = sim::Sink::kTmds;
    s.sinks[0].edid = make_edid(k1050rb, nullptr, false);
    FbDev* fb = probe(s);
    CHECK(fb != nullptr);
    if (!fb) return;
    CHECK(has(s.log, "TMDS sink on port 0x0 DVI"));
    CHECK_EQ(fb->width, 1680u);
    const uint32_t fc = s.last_write(0x60400);
    CHECK_EQ(fc >> 27 & 0xf, 1u);
    CHECK_EQ(fc >> 24 & 7, 1u);
    PllState p;
    p.cfgcr0 = s.last_write(0x164284), p.cfgcr1 = s.last_write(0x164288);
    CHECK_EQ(pll_freq(p, 38400), 119000u);
}

void test_failures() {
    section("probe failures");
    {
        sim::Sim s(256u << 20);
        FbDev* fb = probe(s); // without a monitor: GPU and framebuffer work, setting a mode finds one that was connected since
        CHECK(fb != nullptr);
        if (fb) {
            CHECK(has(s.log, "no monitor") && has(fb->hw_info, "no monitor") && has(fb->hw_info, "3d"));
            CHECK(fb->width == 1920 && fb->height == 1080 && fb->pitch == 7680 && !fb->edid_data);
            CHECK(fb->hw_fill_rect && fb->pipe_draw && fb->hw_fill_rect(fb, 0, 1920, 10, 10, 100, 100, 0x123456));
            CHECK(fb->hw_set_scanout(fb, 16u << 20, true) && fb->hw_set_scanout(fb, 0, true));
            CHECK(!fb->hw_cursor_move(fb, 5, 5, true));
            CHECK(fb->hw_set_mode(fb, 1024, 768, 32) && fb->width == 1024 && fb->height == 768);
            CHECK(!fb->hw_set_mode(fb, 100000, 768, 32) && !fb->hw_set_mode(fb, 0, 0, 32) && fb->width == 1024);
            s.sinks[1].kind = sim::Sink::kTmds;
            s.sinks[1].edid = make_edid(k1080p, nullptr, true);
            CHECK(fb->hw_set_mode(fb, 1920, 1080, 32) && fb->width == 1920 && fb->edid_data && fb->edid_len >= 128);
            CHECK(fb->hw_cursor_move(fb, 5, 5, true) && fb->hw_set_scanout(fb, 16u << 20, true));
        }
        for (const auto& e : s.eng.errors) printf("  bcs error: %s\n", e.c_str());
    }
    {
        sim::Sim s(256u << 20);
        s.lmem_init = false;
        s.sinks[1].kind = sim::Sink::kTmds;
        s.sinks[1].edid = make_edid(k1080p, nullptr, true);
        CHECK(probe(s) == nullptr);
        CHECK(has(s.log, "LMEM_INIT clear"));
    }
    {
        sim::Sim s(256u << 20);
        s.pcode_never = true;
        CHECK(probe(s) == nullptr);
        CHECK(has(s.log, "pcode uncore init not ready"));
    }
    {
        sim::Sim s(256u << 20);
        s.de_present = false;
        CHECK(probe(s) == nullptr);
        CHECK(has(s.log, "DEPRESENT"));
    }
    {
        sim::Sim s(256u << 20);
        s.engine_hang = true; // blitter fails, the display stays usable
        s.sinks[1].kind = sim::Sink::kTmds;
        s.sinks[1].edid = make_edid(k1080p, nullptr, true);
        FbDev* fb = probe(s);
        CHECK(fb != nullptr);
        if (fb) {
            CHECK(has(fb->hw_info, "blt failed: blt: first request did not complete"));
            CHECK(fb->hw_fill_rect == nullptr);
        }
    }
}

} // namespace

// RCS self-test failure: diagnostics, RCS disabled, display and blitter stay up; MCR steering follows the DSS fuse.
// Meteor Lake: GMD_ID, media GT forcewake, stolen memory through LMEMBAR, 12.70 PAT/MOCS under MCR steering, Xe-HP
// execlists and the Gfx12.5 blitter with Tile4; optional adoption of the firmware framebuffer.
void test_mtl(bool gop) {
    section(gop ? "Meteor Lake: firmware framebuffer, BCS0" : "Meteor Lake: headless, BCS0");
    sim::Sim s(256u << 20);
    s.mtl = true;
    if (gop) s.gmd_gfx |= 4; // B0; the headless run is A0
    constexpr uint64_t kFbOff = 8ull << 20, kFbGtt = 16ull << 20;
    constexpr uint32_t kW = 1920, kH = 1080;
    if (gop) // the firmware maps the plane with LM and PAT 2
        for (uint64_t i = 0; i < (uint64_t{kW} * 4 * kH + 4095) / 4096; ++i) s.gtt[kFbGtt / 4096 + i] = (kFbOff + i * 4096) | 3 | 1ull << 53;
    usr::g_test_cmdline = gop ? "quiet intel_xe_gop=1" : "";
    FbDev* fb = gop ? probe_mtl(s, kFbOff, kW, kH) : probe_mtl(s);
    CHECK(fb != nullptr);
    if (!fb) {
        printf("%s", s.log.c_str());
        return;
    }
    if (getenv("XE_TEST_LOG")) printf("%s", s.log.c_str());
    Device& d = dev(fb);
    printf("  hw_info: %s\n", fb->hw_info);
    if (gop) { // a plane at GGTT 0 is not adopted (GGTT 0 stays unused)
        sim::Sim z(256u << 20);
        z.mtl = true;
        for (uint64_t i = 0; i < (uint64_t{kW} * 4 * kH + 4095) / 4096; ++i) z.gtt[i] = (kFbOff + i * 4096) | 3 | 1ull << 53;
        FbDev* zf = probe_mtl(z, kFbOff, kW, kH);
        CHECK(zf && !dev(zf).gop_fb && has(z.log, "firmware framebuffer at GGTT 0, not adopted"));
        // without intel_xe_gop=1 the firmware plane is not adopted, the driver sets a mode
        sim::Sim n(256u << 20);
        n.mtl = true;
        usr::g_test_cmdline = "";
        FbDev* nf = probe_mtl(n, kFbOff, kW, kH);
        CHECK(nf && !dev(nf).gop_fb && !has(nf->hw_info, " gop-fb"));
        usr::g_test_cmdline = "quiet intel_xe_gop=1";
        sim::g = &s;
    }
    CHECK(has(fb->hw_info, "mtl stolen ") && has(fb->hw_info, " blt") && has(fb->hw_info, " ok"));
    CHECK(!has(fb->hw_info, "failed"));
    for (const auto& e : s.eng.errors) printf("  engine error: %s\n", e.c_str());
    for (const auto& e : s.rcs.errors) printf("  rcs error: %s\n", e.c_str());
    CHECK(s.eng.errors.empty() && s.rcs.errors.empty());
    CHECK(d.mtl && d.gfx == 1270 && d.media == 1300 && d.disp_ip == 1400);
    CHECK_EQ(d.dss, 6u);
    CHECK_EQ(d.eus, 16u);
    CHECK_EQ(d.vdbox, 0x5u);
    CHECK_EQ(d.vebox, 0x1u);
    CHECK(s.pcode_cmds.empty());

    // stolen memory: GGC 64 MiB from 8 MiB, the top 4 MiB reserved
    CHECK_EQ(d.lmem_lo, 8ull << 20);
    CHECK_EQ(d.lmem_bar, 68ull << 20);
    CHECK(d.scanout.lmem >= d.lmem_lo && d.scanout.lmem + d.scanout.size <= d.lmem_bar);
    CHECK(d.lmem_bar - (d.scanout.lmem + d.scanout.size) >= (14ull << 20)); // the driver's share
    if (gop) {
        CHECK(d.gop_fb && has(fb->hw_info, " gop-fb"));
        CHECK_EQ(d.scanout.lmem, kFbOff);
        CHECK_EQ(d.scanout.gtt, kFbGtt);
        CHECK_EQ(fb->width, kW);
        CHECK_EQ(fb->height, kH);
    }

    // forcewake: GT ack at 0xdfc, the media GT domain at 0x380000 + 0xa188
    CHECK(s.first_write(0xa188, 0x10001, 0x10001) >= 0);
    CHECK(s.first_write(0x38a188, 0x10001, 0x10001) >= 0);
    CHECK(s.first_write_any(0xa540) < 0 && s.first_write_any(0x130044) < 0);

    // PAT 0-4 and MOCS under the steering semaphore (xelpg_setup_private_ppat, mtl_mocs_table)
    const uint32_t pat[5] = {0x0, 0x4, 0xc, 0x2, 0x3};
    for (uint32_t i = 0; i < 5; ++i) CHECK_EQ(s.last_write(0x4800 + 4 * i), pat[i]);
    CHECK(s.mcr_locks >= 5);
    CHECK_EQ(s.mcr_unlocked_writes, 0u);
    CHECK(!s.mcr_held);
    // mtl_mocs_table: 10-13 unused (entry 1), 14 display L4 WT, 15 CCS
    const uint32_t ctl[16] = {0x000, 0x100, 0x100, 0x10c, 0x100, 0x10c, 0x100, 0x10c,
                              0x100, 0x10c, 0x100, 0x100, 0x100, 0x100, 0x104, 0x100};
    const uint32_t l3[16] = {0xb0, 0xb0, 0x90, 0x90, 0xd0, 0xd0, 0x10, 0x10, 0x50, 0x50, 0xb0, 0xb0, 0xb0, 0xb0, 0xb0, 0x50};
    for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(s.last_write(0x4000 + 4 * i), ctl[i]);
    for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(s.last_write(0xb020 + 4 * i), l3[2 * i + 1] << 16 | l3[2 * i]);
    CHECK(has(s.log, "gt: PAT/MOCS readback ok"));

    // engine: CMD_CCTL and BLIT_CCTL at the uncached MOCS 9, Xe-HP descriptor, dg2_xcs_offsets context image
    CHECK(s.first_write(0x220c4, ~0u, 0x3fff0000u | 18u << 7 | 18u) >= 0);
    CHECK_EQ(s.eng.lri[0x22204], 18u << 8 | 18u);
    CHECK_EQ(s.eng.desc >> 39 & 0xffff, 1u);
    CHECK_EQ(s.eng.desc >> 61, 0u);
    uint64_t img;
    CHECK(s.ggtt_xlate(s.eng.lrca + 4096, img));
    CHECK_EQ(s.lm32(img + 4), 0x1108101du); // LRI(15, POSTED)
    CHECK(s.eng.ctx_regs.count(0x22120) && s.eng.ctx_regs.count(0x22124));

    // RCS: 12.70 GT and engine workarounds (MCR ones checked under the semaphore by the simulator), stepping dependent
    CHECK(has(fb->hw_info, " rcs") && has(s.log, "rcs: RCS0 up, self-test ok"));
    CHECK_EQ(d.gfx_step, gop ? 4u : 0u);
    CHECK(s.last_write(0xcf2c) & 0x8 && s.last_write(0xcf30) & 0x8); // FORCE_MISS_FTLB
    CHECK(s.last_write(0x8718) & 1u << 23);                         // GEN12_STRICT_RAR_ENABLE
    CHECK((s.last_write(0xe530) & 0x60) == 0x40);                   // STACKID_CTRL_512
    CHECK(s.first_write(0xe18c, ~0u, 0x00010001u) >= 0);            // INDIRECT_STATE_BASE_ADDR_OVERRIDE
    CHECK_EQ(s.first_write(0xe49c, ~0u, 0x02000200u) >= 0, gop);     // Wa_14017856879, B0 on
    CHECK_EQ(s.first_write(0xe7c8, 0x40000000u, 0x40000000u) >= 0, !gop); // Wa_22014226127, A steps
    CHECK_EQ(s.first_write_any(0xe90c) >= 0, !gop);                  // Wa_14014830051, A steps
    // context workarounds through one LRI, then 3DSTATE_MESH_CONTROL, L3 and PIPELINE_SELECT 3D
    CHECK_EQ(s.rcs.lri[0x7004], 0x08000800u);                        // CACHE_MODE_1 MSAA_OPTIMIZATION_REDUC_DISABLE
    CHECK_EQ(s.rcs.lri[0x7044], 0x00200020u);                        // XEHP_PSS_CHICKEN FD_END_COLLECT
    CHECK_EQ(s.rcs.lri[0x209c], 0x10000000u);                        // MI_MODE nested batch buffers off
    CHECK_EQ(s.rcs.lri[0x6208] & 0xffff0000u, s.rcs.lri[0x6208] << 16); // CHICKEN_RASTER_2 masked enable
    CHECK_EQ(s.rcs.lri[0xb158] & 0x3ff, 0x7fu);                       // L3 PWM timer
    CHECK_EQ(s.rcs.lri.count(0x26c0), size_t{gop});                  // DRAW_WATERMARK from B0
    CHECK_EQ(s.rcs.lri.count(0x62a8), size_t{!gop});                 // Wa_18019627453 VFLSKPD, A steps
    CHECK_EQ(s.rcs.mesh_controls, 1u);
    CHECK_EQ(s.rcs.pipeline, 0u);
    CHECK_EQ(s.rcs.lri[0xb134], 1u << 9);
    CHECK_EQ(s.rcs.desc >> 39 & 0xffff, 1u);
    // mtl_rcs_offsets: LRI(15) with 0x120/0x124, the PDPs, then 0x5a8/0x5ac and 0xc8
    uint64_t rimg;
    CHECK(s.ggtt_xlate(s.rcs.lrca + 4096, rimg));
    CHECK_EQ(s.lm32(rimg + 4), 0x1108101du);
    for (uint32_t r : {0x2120u, 0x2124u, 0x25a8u, 0x25acu, 0x20c8u, 0x2270u}) CHECK(s.rcs.ctx_regs.count(r));
    CHECK(s.rcs.post_sync_writes >= 1);

    // GGTT entries: LM and PAT 2 (UC), the stolen offset in LMEMBAR
    uint64_t bad_pte = 0;
    for (uint64_t e : s.gtt)
        if ((e & 1) && ((e & (3ull << 52)) != 1ull << 53 || !(e & 2) || (e & 0x3ffffffff000ull) >= d.lmem_bar)) ++bad_pte;
    CHECK_EQ(bad_pte, 0ull);

    // the blitter: 16-dword XY_FAST_COLOR_BLT with MOCS 9, linear fills and copies, Tile4 self-tests
    CHECK(has(s.log, "blt: BCS0 up, self-test ok"));
    CHECK(d.blt_narrow && d.blt_fast32 && d.blt_tiled);
    CHECK(s.eng.block_copies > 0 && s.eng.fast_colors > 0 && s.eng.fast_copies > 0);
    if (!fb->hw_fill_rect || !fb->hw_blit_2d || !fb->hw_wait_idle) {
        CHECK(!"blitter hooks installed");
        return;
    }
    const uint32_t pitch = fb->pitch, stride = pitch / 4;
    const uint64_t pool = d.scanout.gtt;
    CHECK(fb->hw_fill_rect(fb, 0, stride, 10, 20, 30, 40, 0x123456));
    fb->hw_wait_idle(fb);
    const sim::Cmd* color = nullptr;
    for (const auto& c : s.eng.history)
        if (c.dw[0] >> 29 == 2 && (c.dw[0] >> 22 & 0x7f) == 0x44) color = &c;
    CHECK(color && color->dw.size() == 16);
    if (color && color->dw.size() == 16) {
        const uint32_t want[16] = {0x5110000eu, 18u << 21 | (pitch - 1), 20u << 16 | 10u, 60u << 16 | 40u,
                                   static_cast<uint32_t>(pool), static_cast<uint32_t>(pool >> 32), 0, 0x123456u};
        for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(color->dw[i], want[i]);
    }
    const uint32_t* px = reinterpret_cast<const uint32_t*>(s.lmem + d.scanout.lmem);
    CHECK_EQ(px[20 * stride + 10], 0x123456u);
    CHECK_EQ(px[59 * stride + 39], 0x123456u);
    CHECK(px[60 * stride + 40] != 0x123456u);
    CHECK(fb->hw_blit_2d(fb, 0, 0, stride, 100, 200, 10, 20, 30, 40));
    fb->hw_wait_idle(fb);
    CHECK_EQ(px[200 * stride + 100], 0x123456u);
    CHECK_EQ(px[239 * stride + 129], 0x123456u);
    CHECK(s.eng.errors.empty());

    // pixel reads through snooped system memory (PAT 3 checked by the simulator)
    CHECK(fb->hw_read_rect != nullptr);
    if (fb->hw_read_rect) {
        std::vector<uint32_t> got(64 * 8 + 1, 0xdeadbeef);
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 64; ++x) fb->pixels[(300 + y) * stride + 7 + x] = (y << 16 | x) * 2654435761u;
        CHECK(fb->hw_read_rect(fb, 0, 0, pitch, 7, 300, 64, 8, got.data()));
        size_t bad = 0;
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 64; ++x) bad += got[size_t{y} * 64 + x] != (y << 16 | x) * 2654435761u;
        CHECK_EQ(bad, size_t{0});
        CHECK_EQ(got.back(), 0xdeadbeefu);
    }
    for (const auto& e : s.eng.errors) printf("  engine error: %s\n", e.c_str());
    CHECK(s.eng.errors.empty());
}

void test_rcs_failure() {
    section("RCS0 self-test failure");
    sim::Sim s(256u << 20);
    s.sinks[1].kind = sim::Sink::kTmds;
    s.sinks[1].edid = make_edid(k1080p, &k720p, true);
    s.dss_enable = 0x3c;
    s.drop_post_sync = true;
    FbDev* fb = probe(s);
    CHECK(fb != nullptr);
    if (!fb) return;
    Device& d = dev(fb);
    printf("  hw_info: %s\n", fb->hw_info);
    CHECK(has(fb->hw_info, " blt") && has(fb->hw_info, " rcs failed: "));
    CHECK(has(s.log, "rcs: self-test post-sync write mismatch"));
    CHECK(has(s.log, "rcs0: EXECLIST_STATUS"));
    CHECK(d.rcs && !d.rcs->ok);
    CHECK_EQ(s.last_write(0xfdc) & 0x07000000u, 2u << 24); // first enabled DSS of 0x3c
    CHECK(fb->hw_fill_rect && fb->hw_fill_rect(fb, 0, fb->pitch / 4, 0, 0, 8, 8, 0x112233));
    fb->hw_wait_idle(fb);
    CHECK_EQ(reinterpret_cast<uint32_t*>(s.lmem + d.scanout.lmem)[fb->pitch / 4 * 7 + 7], 0x112233u);
    CHECK(s.eng.errors.empty() && s.rcs.errors.empty());
}

#include "igpu.inc"

// Meteor Lake 3D: one draw with the Gfx12.5 state set (URB_ALLOC, CONSTANT_ALL, Tile4, scratch surfaces), decoded with
// Mesa's gen125 genxml
void test_mtl3d() {
    section("Meteor Lake: RCS 3D pipe, Gfx12.5 state");
    sim::Sim s(256u << 20);
    s.mtl = true;
    usr::g_test_cmdline = "";
    FbDev* fb = probe_mtl(s);
    CHECK(fb != nullptr);
    if (!fb) return;
    g_fb = fb;
    Device& d = dev(fb);
    if (getenv("XE_TEST_LOG")) printf("%s", s.log.c_str());
    printf("  hw_info: %s\n", fb->hw_info);
    CHECK(has(fb->hw_info, " 3d") && !has(fb->hw_info, " 3d sw") && !has(fb->hw_info, "failed"));
    CHECK(d.r3d && d.r3d->ok);
    if (!d.r3d || !fb->pipe_draw) return;
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK(!(caps.features & abi::kPipeFeatCompute)); // until COMPUTE_WALKER
    xe_dec_set_verx10(125);
    auto* lm = s.lmem + d.scanout.lmem;
    const uint64_t at = d.scanout.size - (8u << 20); // the top of the client pool
    gpu::pipe::Shader* vs = fb->pipe_shader_create(fb, draw_vs());
    gpu::pipe::Shader* fs = fb->pipe_shader_create(fb, draw_fs());
    CHECK(vs && fs);
    gpu::pipe::State st;
    st.vs = vs, st.fs = fs;
    const S::Module fs_ir = draw_fs();
    st.fs_ir = &fs_ir;
    st.ncolor = 1;
    st.color[0].mem = {at, 256 * 1024}, st.color[0].width = 128, st.color[0].height = 64;
    st.color[0].pitch = 512, st.color[0].fmt = abi::PipeFmt::kR8G8B8A8Unorm;
    st.zs.mem = {at + (1u << 20), 128 * 64 * 4}, st.zs.width = 128, st.zs.height = 64, st.zs.pitch = 512;
    st.zs.fmt = abi::PipeFmt::kZ24UnormS8Uint;
    st.ds.depth_test = st.ds.depth_write = true, st.ds.depth_func = abi::PipeCompare::kLessEqual;
    st.vp = {0, 0, 128, 64, 0, 1};
    gpu::pipe::Texture& tx = st.tex[1][0].tex;
    tx.mem = {at + (2u << 20), 1u << 20}, tx.fmt = abi::PipeFmt::kB8G8R8A8Unorm, tx.target = abi::PipeTexTarget::k2DArray;
    tx.width = 64, tx.height = 32, tx.depth = 3, tx.levels = 4;
    st.tex[1][0].samp.min = abi::PipeFilter::kLinear;
    for (uint32_t i = 0; i < 64 * 32 * 3; ++i) reinterpret_cast<uint32_t*>(lm + tx.mem.vram)[i] = i;
    float vsc[8] = {1, 1, 1, 1, 0, 0, 0, 0}, fsc[4] = {0.5f, 0.5f, 0.5f, 1};
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(vsc), st.cb[0][0].bytes = sizeof(vsc);
    st.cb[1][0].cpu = reinterpret_cast<const uint8_t*>(fsc), st.cb[1][0].bytes = sizeof(fsc);
    st.vb[0].mem = {at + (4u << 20), 4096}, st.vb[0].stride = 32;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0};
    st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16};
    st.nattrib = 2;
    gpu::pipe::Draw dr;
    dr.count = 3;
    CHECK(fb->pipe_draw_supported(fb, st, dr));
    const size_t b0 = s.rcs.batches.size();
    CHECK(fb->pipe_draw(fb, st, dr));
    const std::string t = decode_since(s, b0), last = s.rcs.batches.empty() ? "" : decode(s, s.rcs.batches.back());
    CHECK_EQ(count(t, "unknown instruction"), 0u);
    check_batch(last, 1);
    for (const char* c : {"3DSTATE_URB_ALLOC_VS", "3DSTATE_URB_ALLOC_HS", "3DSTATE_URB_ALLOC_DS", "3DSTATE_URB_ALLOC_GS",
                          "3DSTATE_URB_ALLOC_TASK", "3DSTATE_URB_ALLOC_MESH", "3DSTATE_CONSTANT_ALL"})
        CHECK_EQ(count(last, c), 1u);
    CHECK_EQ(count(last, "3DSTATE_URB_VS"), 0u);
    CHECK_EQ(count(last, "3DSTATE_PUSH_CONSTANT_ALLOC_PS"), 0u);
    CHECK_STR(field(last, "VS Number of URB Entries Slice0"), "448"); // 224 KB behind the push constants, 512 byte entries
    CHECK_STR(field(last, "Maximum Number of Threads", last.find("3DSTATE_VS")), "545");
    CHECK_STR(field(last, "Maximum Number of Threads Per PSD"), "63");
    const size_t db = last.find("3DSTATE_DEPTH_BUFFER");
    CHECK_STR(field(last, "Tiled Mode", db), "3 (TILE4)");
    CHECK_STR(field(last, "MOCS", db), "2");
    CHECK_STR(field(last, "L1 Cache Control", last.find("STATE_BASE_ADDRESS")), "2 (WB)");
    const auto sf = ps_surfaces(s, last, 0);
    CHECK_EQ(sf.size(), 9u);
    if (sf.size() == 9) {
        CHECK_STR(field(sf[0], "Surface Horizontal Alignment"), "3 (HALIGN_128)"); // linear colour
        // the linear Intel layout of the texture: levels 2 / 3 at x 32 px fit HALIGN_128, 48 rows per slice >> 2
        CHECK(has_str(sf[8], "B8G8R8A8_UNORM"));
        CHECK_STR(field(sf[8], "Tile Mode"), "0 (LINEAR)");
        CHECK_STR(field(sf[8], "Surface Horizontal Alignment"), "3 (HALIGN_128)");
        CHECK_STR(field(sf[8], "Surface QPitch"), "12");
        CHECK_STR(field(sf[8], "L1 Cache Control"), "2 (WB)");
    }
    for (const auto& e : s.rcs.errors) printf("  rcs error: %s\n", e.c_str());
    CHECK(s.rcs.errors.empty());
    xe_dec_set_verx10(120);
}

int main() {
    if (run_top("algorithms")) test_algorithms();
    if (run_top("native_layout")) test_native_layout(*std::make_unique<Device>());
    if (run_top("uncore")) test_uncore();
    if (run_top("hdmi")) test_hdmi();
    if (run_top("stop")) test_stop();
    if (run_top("dp")) test_dp(0);
    if (run_top("dp")) test_dp(270000);
    if (run_top("dvi")) test_dvi();
    if (run_top("rcs_failure")) test_rcs_failure();
    if (run_top("failures")) test_failures();
    if (run_top("mtl")) test_mtl(false), test_mtl(true);
    if (run_top("mtl3d")) test_mtl3d();
    if (run_top("disp14")) test_disp14();
    if (run_top("cx0")) test_cx0();
    if (run_top("modeset14")) {
        test_modeset14_dp(false), test_modeset14_dp(true), test_modeset14_hdmi();
        test_modeset14_tc(sim::Sink::kTcDpAlt, 3, false);
        test_modeset14_tc(sim::Sink::kTcDpAlt, 4, false);
        test_modeset14_tc(sim::Sink::kTcLegacy, 3, true);
        test_modeset14_tc(sim::Sink::kTcTbt, 3, false);
    }
    if (run_top("gen12")) test_gen12();
    printf("intel-xe host test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
