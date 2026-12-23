// Host test of the KYRO II driver on a model of the card: core clock and SDRAM, mode setting, PLL, LUT, DDC and EDID,
// the CH7009 encoder, the cursor, scanout flips and DPMS
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/powervr-kyro/driver.cc"
#include "drivers/powervr-kyro/kyro_display.cc"
#include "drivers/powervr-kyro/test/emu.h"
#include "drivers/common/test/fixed_driver.h"
#include <cmath>

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

namespace {

constexpr uintptr_t kRegsToken = 0x7000;
constexpr uint32_t kVram = 32u << 20;
emu::Kyro g_emu;
uint64_t g_clock = 0;

} // namespace

namespace fb::kyro {
uint32_t r32(uintptr_t regs, uint32_t off) {
    if (regs != kRegsToken) check(false, "register read of %lx", static_cast<unsigned long>(regs));
    return g_emu.read(off);
}
void w32(uintptr_t regs, uint32_t off, uint32_t v) {
    if (regs != kRegsToken) check(false, "register write of %lx", static_cast<unsigned long>(regs));
    g_emu.write(off, v);
}
uint16_t r16(uintptr_t, uint32_t off) { return g_emu.read16(off); }
void w16(uintptr_t, uint32_t off, uint16_t v) { g_emu.write16(off, v); }
void cfg_w16(abi::IoRing*, uint32_t, uint16_t off, uint16_t v) { g_emu.cfg_write16(off, v); }
uint64_t now_us(abi::IoRing*) { return g_clock += 3; }
void sleep_ms(abi::IoRing*, uint32_t ms) { g_clock += uint64_t{ms} * 1000; }
void delay_us(abi::IoRing*, uint32_t us) { g_clock += us; }
} // namespace fb::kyro

namespace {

namespace K = fb::kyro;
using K::g_kyro;

std::vector<uint8_t> make_edid(uint32_t pixclk_10khz, uint32_t ha, uint32_t hb, uint32_t hfp, uint32_t hs, uint32_t va, uint32_t vb, uint32_t vfp,
                               uint32_t vs, uint8_t flags) {
    std::vector<uint8_t> e(128);
    const uint8_t head[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x38, 0xa3, 0x01, 0x00, 0, 0, 0, 0, 1, 20, 1, 3, 0x0e, 30, 23, 0x78, 0x0a};
    memcpy(e.data(), head, sizeof(head));
    uint8_t* d = &e[54];
    d[0] = pixclk_10khz & 0xff, d[1] = pixclk_10khz >> 8;
    d[2] = ha & 0xff, d[3] = hb & 0xff, d[4] = static_cast<uint8_t>((ha >> 8) << 4 | (hb >> 8));
    d[5] = va & 0xff, d[6] = vb & 0xff, d[7] = static_cast<uint8_t>((va >> 8) << 4 | (vb >> 8));
    d[8] = hfp & 0xff, d[9] = hs & 0xff, d[10] = static_cast<uint8_t>((vfp & 15) << 4 | (vs & 15));
    d[11] = static_cast<uint8_t>((hfp >> 8) << 6 | (hs >> 8) << 4 | (vfp >> 4) << 2 | (vs >> 4));
    d[17] = flags;
    for (int i = 72; i < 126; i += 18) e[i + 3] = 0x10;
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}
// 1024x768@60, both syncs negative (DMT)
std::vector<uint8_t> edid_1024x768() { return make_edid(6500, 1024, 320, 24, 136, 768, 38, 3, 6, 0x18); }
// 1280x1024@60, VSync positive, HSync negative
std::vector<uint8_t> edid_1280x1024() { return make_edid(10800, 1280, 408, 48, 112, 1024, 42, 1, 3, 0x1c); }

struct CardCfg {
    uint8_t rev = 0x0f;
    uint16_t subsys = 0x0110, subsys_vendor = 0x104a; // memory type 1, speed 2
    bool fast_clock_fails = false;
    uint32_t vram = kVram;
    std::vector<uint8_t> crt_edid = edid_1024x768(), dvi_edid;
    bool encoder = false;
};

bool open_card(const CardCfg& c = {}) {
    g_emu = emu::Kyro{};
    g_emu.vram.assign(c.vram, 0);
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    g_emu.ddc.eeprom.edid = c.crt_edid;
    g_emu.encbus.eeprom.edid = c.dvi_edid;
    g_emu.encbus.enc.present = c.encoder;
    g_emu.fast_clock_fails = c.fast_clock_fails;
    K::KyroDev& d = g_kyro;
    d = K::KyroDev{};
    d.regs = kRegsToken, d.rev = c.rev, d.subsys = c.subsys, d.subsys_vendor = c.subsys_vendor;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data());
    d.base.mode_missing = on_missing;
    if (!K::core_init(&d)) return false;
    d.vram = K::vram_detect(&d, c.vram);
    return K::attach(&d);
}

struct PllParts {
    uint32_t r, f, od;
    double hz;
};
PllParts pll_decode(uint32_t w) {
    PllParts p{(w >> 11 & 31) + 2, (w >> 2 & 511) + 2, w & 3, 0};
    p.hz = 14318181.0 / p.r * p.f / (p.od == 3 ? 4 : p.od == 1 ? 2 : 1);
    return p;
}

// Every clock the PLL can make within f/256 is found; the word decodes to the clock within the window, inside the VCO
void test_pll() {
    g_where = "PLL";
    uint32_t bad = 0, missing = 0, n = 0;
    for (uint32_t khz = 20000; khz <= 360000; khz += 125, ++n) {
        const uint32_t hz = khz * 1000;
        bool any = false;
        for (uint32_t od = 0; od < 3 && !any; ++od)
            for (uint32_t r = 2; r <= 33 && !any; ++r)
                for (uint32_t f = 2; f <= 513 && !any; ++f) {
                    const double vco = 14318181.0 / r * f, clk = vco / (1u << od);
                    any = vco >= 100e6 && vco <= 500e6 && std::fabs(clk - hz) <= hz / 256.0;
                }
        K::PllWord w;
        const bool got = K::pll_search(hz, w);
        if (got != any) {
            if (++missing < 4) printf("  %u kHz: search %d, exhaustive %d\n", khz, got, any);
            continue;
        }
        if (!got) continue;
        const PllParts p = pll_decode(w.word);
        const double vco = 14318181.0 / p.r * p.f;
        bad += p.od == 2 || vco < 100e6 || vco > 500e6 || std::fabs(p.hz - hz) > hz / 256.0 || (w.word >> 16);
        bad += std::fabs(p.hz - w.hz) > 2;
    }
    check(!bad && !missing, "PLL: %u bad words, %u clocks found differently of %u", bad, missing, n);
    // Known words: the vendor's fallback of 31.5 MHz and the 25.175 MHz of 640x480
    check(std::fabs(pll_decode(K::kPllFallback).hz - 31.5e6) < 31.5e6 / 256, "PLL: fallback word decodes to %f", pll_decode(K::kPllFallback).hz);
    K::PllWord w;
    check(K::pll_search(25175000, w) && (w.word & 3) != 0, "PLL: 25.175 MHz takes a divider, word %x", w.word);
}

// SetCoreClockPLL: SDRAM from the subsystem id, 100 MHz, then 175 MHz with the SDRAM clock stopped on KYRO II
void test_init() {
    for (const uint8_t rev : {uint8_t{0x0f}, uint8_t{3}}) {
        g_where = rev >= 5 ? "init KYRO II" : "init KYRO";
        CardCfg c;
        c.rev = rev;
        const bool ok = open_card(c);
        const auto& r = g_emu.reg;
        const bool k2 = rev >= 5;
        check(ok, "%s: attach", g_where.c_str());
        check(r[K::kSdramArb / 4] == 0x80 && r[K::kSdramConf1 / 4] == (k2 ? 0x87d2u : 0x8732u) && r[K::kSdramConf0 / 4] == (k2 ? 0x4df1u : 0x49a1u) &&
                  r[K::kSdramConf2 / 4] == 0x31,
              "%s: SDRAM %x %x %x %x", g_where.c_str(), r[K::kSdramArb / 4], r[K::kSdramConf0 / 4], r[K::kSdramConf1 / 4], r[K::kSdramConf2 / 4]);
        check(r[K::kSdramRefresh / 4] == (k2 ? 0x38u : 40u), "%s: refresh %u", g_where.c_str(), r[K::kSdramRefresh / 4]);
        const std::vector<uint16_t> want = k2 ? std::vector<uint16_t>{0xdb, 0xbd} : std::vector<uint16_t>{0xdb};
        check(g_emu.core_plls == want && !g_emu.pll_clock_running, "%s: %zu core PLL words, last %x, clock running %d", g_where.c_str(),
              g_emu.core_plls.size(), g_emu.core_pll, g_emu.pll_clock_running);
        check(g_kyro.core_175 == k2 && r[K::kThread0 / 4] == 0 && r[K::kThread1 / 4] == 0 && r[K::kIntMask / 4] == 0xffff && r[K::kSoftReset / 4] == K::kRstAll,
              "%s: core state", g_where.c_str());
        check(g_kyro.vram == kVram, "%s: %u MB detected", g_where.c_str(), g_kyro.vram >> 20);
    }
    // 175 MHz without a running SDRAM clock: back to 100 MHz and the timing of SetCoreClockPLL
    g_where = "init, 175 MHz fails";
    CardCfg c;
    c.fast_clock_fails = true;
    check(open_card(c) && !g_kyro.core_175 && g_emu.core_pll == K::kCorePll100 && g_emu.reg[K::kSdramRefresh / 4] == 40 &&
              !(g_emu.reg[K::kSdramConf2 / 4] & K::kSdramClockStop) && !g_emu.pll_clock_running,
          "%s: core PLL %x refresh %u conf2 %x", g_where.c_str(), g_emu.core_pll, g_emu.reg[K::kSdramRefresh / 4], g_emu.reg[K::kSdramConf2 / 4]);
    // The board with the captured VBIOS SDRAM words: those before 175 MHz, the saved ones after a failure
    for (const bool fails : {false, true}) {
        g_where = fails ? "init, VBIOS SDRAM words, 175 MHz fails" : "init, VBIOS SDRAM words";
        c = {};
        c.subsys_vendor = K::kSubsysVbiosVendor, c.subsys = K::kSubsysVbiosDevice, c.fast_clock_fails = fails;
        const bool ok = open_card(c);
        const auto& r = g_emu.reg;
        const uint32_t want[5] = {fails ? 0x80u : 0x80u, fails ? 0x4df1u : 0x49a5u, fails ? 0x87d2u : 0x8732u, 0x31u, fails ? 36u : 0x38u};
        check(ok && g_kyro.core_175 == !fails && g_emu.core_pll == (fails ? K::kCorePll100 : K::kCorePll175) && r[K::kSdramArb / 4] == want[0] &&
                  r[K::kSdramConf0 / 4] == want[1] && r[K::kSdramConf1 / 4] == want[2] && r[K::kSdramConf2 / 4] == want[3] && r[K::kSdramRefresh / 4] == want[4],
              "%s: core PLL %x SDRAM %x %x %x %x %u", g_where.c_str(), g_emu.core_pll, r[K::kSdramArb / 4], r[K::kSdramConf0 / 4], r[K::kSdramConf1 / 4],
              r[K::kSdramConf2 / 4], r[K::kSdramRefresh / 4]);
    }
    g_where = "init, unknown memory";
    c = {};
    c.subsys = 0x0050;
    check(!open_card(c), "%s: attach refused", g_where.c_str());
    // 16 MiB that alias at 32: the detection stops at the first alias
    g_where = "init, 16 MiB";
    c = {};
    c.vram = 16u << 20;
    check(open_card(c) && g_kyro.vram == 16u << 20 && g_kyro.base.vram_low_end + K::kCursorSlot * 2 == 16u << 20, "%s: %u MB, heap below %zx",
          g_where.c_str(), g_kyro.vram >> 20, g_kyro.base.vram_low_end);
}

// The six positions per axis give back the mode
void check_vtg(const fb::modes::ModeTiming& m) {
    const auto& r = g_emu.reg;
    const uint32_t h0 = r[K::kVtgH0 / 4], h1 = r[K::kVtgH1 / 4], h2 = r[K::kVtgH2 / 4], v0 = r[K::kVtgV0 / 4], v1 = r[K::kVtgV1 / 4], v2 = r[K::kVtgV2 / 4];
    const uint32_t ht = h0 & 0xfff, hsw = h0 >> 16, hstart = h1 & 0xfff, hd = (h2 & 0xfff) - hstart;
    const uint32_t vt = v0 & 0xfff, vsw = v0 >> 16, vstart = v1 & 0xfff, vd = (v2 & 0xfff) - vstart;
    const bool borders = (h1 >> 16) == hstart && (h2 >> 16) == (h2 & 0xfff) && (v1 >> 16) == vstart && (v2 >> 16) == (v2 & 0xfff);
    check(ht == m.htotal && hd == m.hdisplay && hsw == uint32_t(m.hsync_end - m.hsync_start) && ht - hstart == m.hsync_start && vt == m.vtotal &&
              vd == m.vdisplay && vsw == uint32_t(m.vsync_end - m.vsync_start) && vt - vstart == m.vsync_start && borders,
          "%s: timing %u/%u/%u/%u %u/%u/%u/%u", g_where.c_str(), hd, ht, hsw, hstart, vd, vt, vsw, vstart);
}

// The order of crt2.o:WriteCRT2ModeRegs from the DAC reset on; the PLL after the timing, the sync control last
void check_order(size_t from) {
    auto at = [&](uint32_t off) {
        for (size_t i = g_emu.log.size(); i-- > from;)
            if (g_emu.log[i].off == off) return static_cast<long>(i);
        return -1L;
    };
    long reset = -1;
    for (size_t i = from; i < g_emu.log.size(); ++i)
        if (g_emu.log[i].off == K::kSoftReset && !(g_emu.log[i].val & K::kRstDac)) reset = static_cast<long>(i);
    const long base = at(K::kScanBase), pll = at(K::kDacPll), burst = at(K::kBurstCtl), stream = at(K::kStreamCtl), sync = at(K::kSyncCtl);
    long timing = 0;
    for (const uint32_t r : {K::kVtgH0, K::kVtgH1, K::kVtgH2, K::kVtgV0, K::kVtgV1, K::kVtgV2, K::kScanSize, K::kDacFormat}) timing = std::max(timing, at(r));
    check(reset >= 0 && reset < base && timing < pll && pll < burst && burst < stream && stream < sync, "%s: order reset %ld base %ld timing %ld PLL %ld burst %ld stream %ld sync %ld",
          g_where.c_str(), reset, base, timing, pll, burst, stream, sync);
}

// The EDID through the DDC lines, its mode at every depth: timing, stride, pixel format, LUT, PLL, polarity
void test_display() {
    for (const bool positive : {false, true}) {
        CardCfg c;
        c.crt_edid = positive ? edid_1280x1024() : edid_1024x768();
        g_where = positive ? "display 1280x1024" : "display 1024x768";
        check(open_card(c), "%s: attach", g_where.c_str());
        const uint32_t w = positive ? 1280 : 1024, h = positive ? 1024 : 768;
        check(g_kyro.edid_info.valid && g_kyro.base.edid_len == 128 && g_kyro.disp.out == K::Output::kCrt, "%s: EDID over DDC", g_where.c_str());
        for (const uint32_t depth : {8u, 15u, 16u, 24u, 32u}) {
            g_where = (positive ? "display 1280x1024 at " : "display 1024x768 at ") + std::to_string(depth);
            const size_t from = g_emu.log.size();
            g_emu.lut_stale = 0;
            const bool ok = g_kyro.base.hw_set_mode(&g_kyro.base, w, h, depth);
            check(ok && g_kyro.base.width == w && g_kyro.base.height == h && g_kyro.base.depth() == depth, "%s: mode set", g_where.c_str());
            if (!ok) continue;
            const fb::modes::ModeTiming& m = g_kyro.disp.mode;
            check_vtg(m), check_order(from);
            const uint32_t cpp = (fb::depth_bpp(depth) + 7) / 8, pitch = g_kyro.base.pitch, size = g_emu.reg[K::kScanSize / 4];
            check(pitch % 128 == 0 && pitch >= w * cpp && (size & 0x7ff) == pitch / 16 && (size >> 12 & 0x7ff) == h - 1 && (size >> 23) == w * cpp / 16 - 1,
                  "%s: scanout size %x pitch %u", g_where.c_str(), size, pitch);
            const uint32_t fmt = g_emu.reg[K::kDacFormat / 4];
            check((fmt & 7) == (depth == 8 ? 0u : depth == 15 ? 1u : depth == 16 ? 2u : depth == 24 ? 3u : 4u) && (fmt >> 8 & 3) == 2, "%s: format %x", g_where.c_str(), fmt);
            uint32_t lut_bad = 0;
            for (uint32_t i = 0; i < 256; ++i) lut_bad += g_emu.lut[i] != fb::dac_ramp(depth, i);
            check(!lut_bad && !g_emu.lut_stale, "%s: %u LUT entries wrong, %u without index", g_where.c_str(), lut_bad, g_emu.lut_stale);
            const PllParts p = pll_decode(g_emu.reg[K::kDacPll / 4]);
            check(std::fabs(p.hz - m.clock * 1000.0) <= m.clock * 1000.0 / 256, "%s: pixel clock %f for %u kHz", g_where.c_str(), p.hz, m.clock);
            const uint32_t sync = g_emu.reg[K::kSyncCtl / 4];
            check(sync == (K::kSyncVtg | (positive ? K::kSyncHNeg : K::kSyncVNeg | K::kSyncHNeg)) && g_emu.reg[K::kStreamCtl / 4] == 1 && g_emu.reg[K::kBurstCtl / 4] == K::kBurstKyro,
                  "%s: sync %x", g_where.c_str(), sync);
        }
    }
    // Out of range: a mode beyond the 650 MB/s of scanout at 32 bpp, and no stride field for 4096 bytes of a row
    CardCfg c;
    c.crt_edid = {};
    g_where = "display without EDID";
    check(open_card(c) && !g_kyro.edid_info.valid && g_kyro.base.width == 1024, "%s: falls back to 1024x768", g_where.c_str());
    check(!g_kyro.base.hw_set_mode(&g_kyro.base, 1920, 1440, 32) && g_kyro.base.width == 1024, "%s: 1920x1440 at 32 bpp refused", g_where.c_str());
    check(g_kyro.base.hw_set_mode(&g_kyro.base, 1600, 1200, 16), "%s: 1600x1200 at 16 bpp", g_where.c_str());
}

// The CH7009 answering with a panel on its bus: DVI with LCDGo's register writes, the mux and DigVidPortCtrl
void test_dvi() {
    CardCfg c;
    c.encoder = true, c.dvi_edid = edid_1280x1024();
    g_where = "DVI";
    check(open_card(c) && g_kyro.ch7009 && g_kyro.disp.out == K::Output::kDvi && g_kyro.base.width == 1280, "%s: panel found", g_where.c_str());
    const std::vector<std::pair<uint8_t, uint8_t>> lcd_go = {{0x48, 0x00}, {0x48, 0x18}, {0x49, 0xff}, {0x49, 0xde}, {0x1c, 0x04}, {0x1d, 0xc6}, {0x1e, 0x30},
                                                             {0x1f, 0x98}, {0x15, 0x00}, {0x31, 0x00}, {0x32, 0x2d}, {0x33, 0x07}, {0x34, 0x26}, {0x35, 0x30},
                                                             {0x36, 0xe0}, {0x37, 0x00}, {0x00, 0x00}};
    const auto& wr = g_emu.encbus.enc.writes;
    check(wr.size() >= lcd_go.size() && std::equal(lcd_go.begin(), lcd_go.end(), wr.end() - static_cast<long>(lcd_go.size())), "%s: %zu encoder writes", g_where.c_str(),
          wr.size());
    const uint32_t mux = g_emu.reg[K::kOutputMux / 4];
    check((mux & K::kMuxLcdSet) == K::kMuxLcdSet && !(mux & K::kMuxLcdClear) && g_emu.reg[K::kDigVidPort / 4] == 0x0c02 && g_emu.reg[K::kSyncCtl / 4] == 0x8000000au,
          "%s: mux %x port %x sync %x", g_where.c_str(), mux, g_emu.reg[K::kDigVidPort / 4], g_emu.reg[K::kSyncCtl / 4]);
    // back to the CRT: the encoder off, the mux on the DAC
    const size_t n = wr.size();
    check(g_kyro.base.hw_set(&g_kyro.base, "dvi", 3, 0), "%s: switch to CRT", g_where.c_str());
    check(wr.size() >= n + 3 && wr[n].first == 0x21 && !(g_emu.reg[K::kOutputMux / 4] & K::kMuxCrtClear) && g_emu.reg[K::kDigVidPort / 4] == 0,
          "%s: CRT routing", g_where.c_str());
    // the encoder alone, no panel: the CRT's EDID decides
    c.dvi_edid = {};
    g_where = "DVI without panel";
    check(open_card(c) && g_kyro.ch7009 && g_kyro.disp.out == K::Output::kCrt && g_kyro.base.width == 1024, "%s: CRT", g_where.c_str());
    c.encoder = false;
    g_where = "no encoder";
    check(open_card(c) && !g_kyro.ch7009 && !g_kyro.base.hw_set(&g_kyro.base, "dvi", 3, 1), "%s: no DVI", g_where.c_str());
}

// The shape in 3:3:2 with the transparent code, the hot spot, moves off the edges by shifting it in the other slot
void test_cursor() {
    g_where = "cursor";
    check(open_card(), "%s: attach", g_where.c_str());
    std::vector<uint32_t> argb(64 * 64, 0);
    for (uint32_t y = 0; y < 20; ++y)
        for (uint32_t x = 0; x <= y && x < 12; ++x) argb[(y + 4) * 64 + x + 6] = x == 0 || x == y ? 0xff000000u : y == 10 ? 0xff0000ffu : 0xffffffffu;
    argb[5 * 64 + 7] = 0xff002000u; // a green that would be the transparent code
    argb[6 * 64 + 7] = 0xff200000u; // a red that would be the invert code
    fb::FbDev& b = g_kyro.base;
    check(b.hw_cursor_set(&b, argb.data(), 6, 4), "%s: shape", g_where.c_str());
    auto expect = [&](int32_t sx, int32_t sy, uint32_t x, uint32_t y) { // the 32x32 window from (6, 4) shifted
        if (x + sx >= 32 || y + sy >= 32) return K::kCursorClear;
        const uint32_t px = argb[(y + sy + 4) * 64 + x + sx + 6];
        uint8_t c = static_cast<uint8_t>((px >> 16 & 0xe0) | (px >> 11 & 0x1c) | (px >> 6 & 3));
        return px >> 24 < 0x80 ? K::kCursorClear : c == K::kCursorClear ? uint8_t{0x08} : c == K::kCursorInvert ? uint8_t{0x40} : c;
    };
    auto shown = [&](int32_t sx, int32_t sy) {
        const uint32_t addr = (g_emu.reg[K::kCursorAddr / 4] & 0x1fffff) << 4;
        uint32_t bad = 0;
        for (uint32_t y = 0; y < 32; ++y)
            for (uint32_t x = 0; x < 32; ++x) bad += g_emu.vram[addr + y * 32 + x] != expect(sx, sy, x, y);
        return bad;
    };
    const size_t from = g_emu.log.size();
    b.hw_cursor_move(&b, 100, 50, true);
    const int ctl = g_emu.last(K::kCursorCtl), addr = g_emu.last(K::kCursorAddr);
    check(g_emu.reg[K::kCursorCtl / 4] == (K::kCursorOn | 100u << 16 | 50u) && !shown(0, 0), "%s: at 100, 50: %x, %u texels wrong", g_where.c_str(),
          g_emu.reg[K::kCursorCtl / 4], shown(0, 0));
    check(ctl >= int(from) && ctl < addr && g_emu.log[addr].vblank, "%s: slot changes after the position, in the blanking", g_where.c_str());
    const uint32_t slot = g_emu.reg[K::kCursorAddr / 4];
    b.hw_cursor_move(&b, 120, 60, true);
    check(g_emu.reg[K::kCursorAddr / 4] == slot && g_emu.reg[K::kCursorCtl / 4] == (K::kCursorOn | 120u << 16 | 60u), "%s: a move keeps the slot", g_where.c_str());
    b.hw_cursor_move(&b, -3, -3, true);
    check(g_emu.reg[K::kCursorAddr / 4] != slot && g_emu.reg[K::kCursorCtl / 4] == K::kCursorOn && !shown(3, 3), "%s: off the top left: %u texels wrong",
          g_where.c_str(), shown(3, 3));
    b.hw_cursor_move(&b, -3, -3, false);
    check(!(g_emu.reg[K::kCursorCtl / 4] & K::kCursorOn), "%s: hidden", g_where.c_str());
    // a shape larger than 32: the part with the hot spot
    std::fill(argb.begin(), argb.end(), 0xffff0000u);
    check(b.hw_cursor_set(&b, argb.data(), 40, 40), "%s: large shape", g_where.c_str());
    b.hw_cursor_move(&b, 200, 200, true);
    check(g_kyro.cursor.hot_x < 32 && g_kyro.cursor.hot_y < 32 && (g_emu.reg[K::kCursorCtl / 4] >> 16 & 0xfff) == 200 - g_kyro.cursor.hot_x,
          "%s: large shape hot spot %u, %u", g_where.c_str(), g_kyro.cursor.hot_x, g_kyro.cursor.hot_y);
}

// Flips in the blanking, refused off the field or unaligned; DPMS values of PMX2DLDpms
void test_scanout_dpms() {
    g_where = "scanout";
    check(open_card(), "%s: attach", g_where.c_str());
    fb::FbDev& b = g_kyro.base;
    check(b.hw_set_scanout(&b, 0x400000, true) && g_emu.reg[K::kScanBase / 4] == 0x40000 && g_emu.log[g_emu.last(K::kScanBase)].vblank, "%s: flip", g_where.c_str());
    check(!b.hw_set_scanout(&b, 0x400008, true) && !b.hw_set_scanout(&b, kVram, false), "%s: bad offsets refused", g_where.c_str());
    g_where = "DPMS";
    const uint32_t s = g_emu.reg[K::kSyncCtl / 4];
    const uint32_t want[4] = {s, s | 0x401, s | 0x404, (s & ~K::kSyncVtg) | 0x405};
    for (uint32_t i : {1u, 2u, 3u, 0u}) {
        check(b.hw_set(&b, "dpms", 4, i) && g_emu.reg[K::kSyncCtl / 4] == want[i], "%s %u: %x", g_where.c_str(), i, g_emu.reg[K::kSyncCtl / 4]);
    }
}

} // namespace

int main(int argc, char** argv) {
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    const std::string only = argc > 3 ? argv[3] : "";
    auto want = [&](const char* name) { return only.empty() || only == name; };
    if (want("pll")) test_pll();
    if (want("init")) test_init();
    if (want("display")) test_display();
    if (want("dvi")) test_dvi();
    if (want("cursor")) test_cursor();
    if (want("scanout")) test_scanout_dpms();
    printf("KYRO TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
