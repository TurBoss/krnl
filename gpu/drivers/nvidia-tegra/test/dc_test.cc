// Host test of the Tegra20/30 display driver (DC, HDMI, DDC, PLL_D) against the register model in dc_model.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstring>

#include "../dc.h"
#include "../disp_clk.h"
#include "dc_model.h"
#include "host_alloc.h"

namespace i2c {
void udelay(uint32_t) {}
} // namespace i2c

model::Model g_m;
using namespace fb::tegra;
namespace modes = fb::modes;

int g_checks = 0, g_failed = 0;

void expect(const char* what, uint64_t got, uint64_t want) {
    ++g_checks;
    if (got == want) return;
    ++g_failed;
    std::printf("FAIL %s: 0x%llx, expected 0x%llx\n", what, static_cast<unsigned long long>(got),
                static_cast<unsigned long long>(want));
}

void expect_clean(const char* what) {
    expect(what, g_m.violations.size(), 0);
    for (const auto& v : g_m.violations) std::printf("  violation: %s\n", v.c_str());
    g_m.violations.clear();
}

modes::ModeTiming timing(uint32_t clk, uint16_t hd, uint16_t hss, uint16_t hse, uint16_t ht, uint16_t vd, uint16_t vss,
                         uint16_t vse, uint16_t vt, uint16_t flags) {
    modes::ModeTiming m;
    m.clock = clk, m.hdisplay = hd, m.hsync_start = hss, m.hsync_end = hse, m.htotal = ht;
    m.vdisplay = vd, m.vsync_start = vss, m.vsync_end = vse, m.vtotal = vt, m.flags = flags;
    return m;
}

const modes::ModeTiming k720p = timing(74250, 1280, 1390, 1430, 1650, 720, 725, 730, 750, modes::kModePHSync | modes::kModePVSync);
const modes::ModeTiming k1080p =
    timing(148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, modes::kModePHSync | modes::kModePVSync);

void put_dtd(uint8_t* p, const modes::ModeTiming& m) {
    const uint32_t c = m.clock / 10, hb = m.htotal - m.hdisplay, vb = m.vtotal - m.vdisplay;
    const uint32_t hso = m.hsync_start - m.hdisplay, hsw = m.hsync_end - m.hsync_start;
    const uint32_t vso = m.vsync_start - m.vdisplay, vsw = m.vsync_end - m.vsync_start;
    p[0] = c & 0xff, p[1] = c >> 8;
    p[2] = m.hdisplay & 0xff, p[3] = hb & 0xff, p[4] = ((m.hdisplay >> 8) << 4) | (hb >> 8);
    p[5] = m.vdisplay & 0xff, p[6] = vb & 0xff, p[7] = ((m.vdisplay >> 8) << 4) | (vb >> 8);
    p[8] = hso & 0xff, p[9] = hsw & 0xff, p[10] = ((vso & 0xf) << 4) | (vsw & 0xf);
    p[11] = ((hso >> 8) << 6) | ((hsw >> 8) << 4) | ((vso >> 4) << 2) | (vsw >> 4);
    p[17] = 0x18 | (m.flags & modes::kModePHSync ? 2 : 0) | (m.flags & modes::kModePVSync ? 4 : 0);
}

void checksum(uint8_t* b) {
    uint8_t s = 0;
    for (int i = 0; i < 127; ++i) s = static_cast<uint8_t>(s + b[i]);
    b[127] = static_cast<uint8_t>(0x100 - s);
}

// EDID 1.3: 1080p60 preferred; with hdmi a CEA extension with the HDMI VSDB and a 720p60 DTD
std::vector<uint8_t> make_edid(bool hdmi) {
    std::vector<uint8_t> e(hdmi ? 256 : 128, 0);
    const uint8_t hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    std::memcpy(e.data(), hdr, 8);
    e[18] = 1, e[19] = 3, e[20] = 0x80, e[24] = 0x0a;
    put_dtd(&e[54], k1080p);
    for (int d = 1; d < 4; ++d) e[54 + d * 18 + 3] = 0x10;
    e[126] = hdmi ? 1 : 0;
    checksum(e.data());
    if (hdmi) {
        uint8_t* c = &e[128];
        c[0] = 2, c[1] = 3;
        const uint8_t blocks[] = {0x42, 0x90, 0x04, 0x65, 0x03, 0x0c, 0x00, 0x10, 0x00};
        std::memcpy(c + 4, blocks, sizeof(blocks));
        c[2] = static_cast<uint8_t>(4 + sizeof(blocks));
        put_dtd(c + c[2], k720p);
        checksum(c);
    }
    return e;
}

Soc g_soc;
DisplayBlocks blocks() {
    DisplayBlocks b;
    b.dc[0] = model::kDcA, b.dc[1] = model::kDcB, b.hdmi = model::kHdmi;
    b.i2c = model::kI2c;
    b.i2c_phys = g_soc.t30() ? 0x7000c700u : 0x7000c400u;
    b.hpd = HpdGpio{model::kGpio, 13 * 8 + 7, false};
    return b;
}

void boot(bool t30, bool hdmi_edid = true) {
    g_m.cold(t30);
    g_m.edid = make_edid(hdmi_edid);
    g_soc = Soc{t30 ? Chip::kTegra30 : Chip::kTegra20, model::kCar, 0, 0};
}

uint32_t act(uint32_t head, uint32_t bank, uint32_t word) { return g_m.dc[head].act[bank][word]; }
uint32_t hreg(uint32_t word) { return g_m.hdmi[word * 4]; }

void test_avi() {
    uint8_t f[17];
    avi_infoframe(k720p, f);
    uint8_t s = 0;
    for (uint8_t b : f) s = static_cast<uint8_t>(s + b);
    expect("avi checksum", s, 0);
    expect("avi type/version/length", f[0] | f[1] << 8 | f[2] << 16, 0x0d0282);
    expect("avi pb1 rgb, active format, underscan", f[4], 0x12);
    expect("avi pb2 16:9 picture aspect", f[5], 0x28);
    expect("avi vic 4", f[7], 4);
    avi_infoframe(k1080p, f);
    expect("avi vic 16", f[7], 16);
    modes::ModeTiming ntsc = k1080p;
    ntsc.clock = 148352;
    expect("vic of the 1000/1001 rate", cea_vic(ntsc, nullptr), 16);
    expect("vic of 640x480", cea_vic(timing(25175, 640, 656, 752, 800, 480, 490, 492, 525, 0xa), nullptr), 1);
    expect("no vic for 1024x768", cea_vic(timing(65000, 1024, 1048, 1184, 1344, 768, 771, 777, 806, 0xa), nullptr), 0);
}

void test_pll_calc() {
    clk::PllCfg c;
    expect("pll 148.5 MHz from 12 MHz", clk::pll_d_calc(Chip::kTegra30, 12000000, 148500000, c), 1);
    expect("pll 148.5 m/n/p", c.m << 24 | c.n << 8 | c.p, 12u << 24 | 297u << 8 | 1);
    expect("pll 148.5 rate", c.hz, 148500000);
    expect("pll 297 MHz", clk::pll_d_calc(Chip::kTegra30, 12000000, 297000000, c), 1);
    expect("pll 297 m/n/p", c.m << 24 | c.n << 8 | c.p, 12u << 24 | 297u << 8 | 0);
    expect("pll table row 594 MHz", clk::pll_d_calc(Chip::kTegra20, 12000000, 594000000, c), 1);
    expect("pll table row cpcon", c.cpcon, 8);
    expect("pll 19.2 MHz reference", clk::pll_d_calc(Chip::kTegra30, 19200000, 148500000, c), 1);
    expect("pll 19.2 MHz m", c.m, 16);
    expect("pll above the VCO limit", clk::pll_d_calc(Chip::kTegra30, 12000000, 1100000000, c), 0);
}

void probe(Display& d) {
    expect("probe", display_probe(g_soc, d, blocks()), 1);
}

void check_720p_t30(const Display& d) {
    expect("720p: PLL_D2 m/n/p enabled", g_m.car[0x4b8] & 0x7ffffff, 12u | 297u << 8 | 1u << 20);
    expect("720p: PLL_D2 enabled, not bypassed", g_m.car[0x4b8] >> 30, 1);
    expect("720p: DISP1 on pll_d2_out0", g_m.car[0x138] >> 29, 5);
    expect("720p: HDMI on pll_d2_out0, divider 1", g_m.car[0x18c] >> 29 << 8 | (g_m.car[0x18c] & 0xff), 5u << 8);
    expect("720p: sync width", act(0, 0, 0x407), 5u << 16 | 40u);
    expect("720p: back porch", act(0, 0, 0x408), 20u << 16 | 220u);
    expect("720p: front porch", act(0, 0, 0x40a), 5u << 16 | 110u);
    expect("720p: active", act(0, 0, 0x409), 720u << 16 | 1280u);
    expect("720p: ref to sync", act(0, 0, 0x406), 1u << 16 | 1u);
    expect("720p: c_display", (act(0, 0, 0x032) >> 5) & 3, 1);
    expect("720p: hdmi enable in DC", act(0, 0, 0x402) >> 30 & 1, 1);
    expect("720p: vsync h position", act(0, 0, 0x405), 1);
    expect("720p: 8 bpc without dither", act(0, 0, 0x430), 8);
    expect("720p: h_pulse2 position", act(0, 0, 0x416), 251u | 259u << 16);
    expect("720p: h_pulse2 enabled", act(0, 0, 0x400), 1u << 12);
    expect("720p: shift clock divider 0", act(0, 0, 0x42e), 0);
    expect("720p: power control", g_m.dc[0].direct[0x036], 0x50155);
    expect("720p: vblank status enabled", g_m.dc[0].direct[0x039] & 4, 4);
    expect("720p: no DC interrupt to the CPU", g_m.dc[0].direct[0x038], 0);
    expect("720p: sor refclk 74 MHz", hreg(0x95), 74u << 8);
    expect("720p: hdmi ctrl", hreg(0x44), 56u | 9u << 16 | 1u << 30);
    expect("720p: TMDS pll0 (T30 <= 74.25 MHz)", hreg(0x57), 3u << 12 | 1u << 24 | 1u << 4 | 1u << 8);
    expect("720p: TMDS pll1", hreg(0x58), 1u << 8 | 1u << 28);
    expect("720p: TMDS pe current", hreg(0x99), 0x0a0a0a0a);
    expect("720p: TMDS drive with fuse override", hreg(0x7e), 0x8a0a0a0a);
    expect("720p: sor state1 attached", hreg(0x02), 2u | 1u << 2 | 1u << 3);
    expect("720p: sor state2 positive syncs", hreg(0x03), 1u | 3u << 4 | 1u << 6 | 1u << 8);
    expect("720p: sor powered up", hreg(0x55), 1);
    expect("720p: sor cstm tmds", hreg(0x5a), 2u << 24 | 1u << 21 | 1u << 12);
    expect("720p: input control head 0 limited range", hreg(0x97), 2);
    expect("720p: avi infoframe on", hreg(0x23), 1);
    expect("720p: avi header", hreg(0x25), 0x0d0282);
    expect("720p: avi subpack 0 low (checksum, pb1-3)", hreg(0x26) >> 8, 0x2812);
    expect("720p: avi subpack 0 high (vic 4)", hreg(0x27), 4);
    expect("720p: hdmi sink", d.hdmi_sink, 1);
}

void test_modeset_t30() {
    boot(true);
    Display d;
    probe(d);
    expect("fresh: head 0", d.head, 0);
    expect("fresh: not taken over", d.took_over, 0);
    expect("fresh: hpd input", (g_m.gpio[0x304] & 0x80) && !(g_m.gpio[0x314] & 0x80), 1);
    gpu::Vec<modes::ModeTiming> ml;
    expect("modes", display_modes(d, ml), 1);
    expect("edid with HDMI VSDB", d.edid.hdmi, 1);
    expect("preferred 1080p first", ml.size() >= 2 && ml[0].hdisplay == 1920 && ml[0].clock == 148500, 1);
    bool has720 = false;
    for (size_t i = 0; i < ml.size(); ++i) has720 |= ml[i].hdisplay == 1280 && ml[i].vdisplay == 720;
    expect("720p listed", has720, 1);
    expect("set 720p", display_set_mode(d, k720p), 1);
    check_720p_t30(d);
    expect_clean("720p: no gated access or unsafe mux switch");

    // linear B8G8R8A8: takes effect at the next frame
    const uint32_t ac = g_m.ac_writes;
    expect("linear scanout queued", display_scanout(d, 0x10000000, 1280 * 4, 1280, 720, Format::kB8G8R8A8, false, false), 1);
    expect("linear scanout pending", display_flip_pending(d), 1);
    expect("not latched before vblank", act(0, 1, 0x800), 0);
    expect("vblank", display_wait_vblank(d), 1);
    expect("latched at vblank", display_flip_pending(d), 0);
    expect("start addr", act(0, 1, 0x800), 0x10000000);
    expect("line stride", act(0, 1, 0x70a), 5120);
    expect("size", act(0, 1, 0x705), 720u << 16 | 1280u);
    expect("prescaled size in bytes", act(0, 1, 0x706), 720u << 16 | 5120u);
    expect("color depth B8G8R8A8", act(0, 1, 0x703), 12);
    expect("linear addr mode", act(0, 1, 0x70d), 0);
    expect("window enabled", act(0, 1, 0x700), 1u << 30);
    expect("dda 1.0", act(0, 1, 0x709), 0x10001000);
    expect("opaque blend", act(0, 1, 0x710), 0x00ffff00);
    expect("one act request", g_m.ac_writes - ac, 1);

    // flip: only the address changes
    g_m.dc[0].asm_[1].erase(0x70a);
    expect("flip", display_scanout(d, 0x10400000, 1280 * 4, 1280, 720, Format::kB8G8R8A8, false, true), 1);
    expect("flip latched", act(0, 1, 0x800), 0x10400000);
    expect("flip rewrites no geometry", g_m.dc[0].asm_[1].count(0x70a), 0);

    // tiled R8G8B8A8
    expect("tiled scanout", display_scanout(d, 0x11000000, 5120, 1280, 720, Format::kR8G8B8A8, true, true), 1);
    expect("tiled addr mode", act(0, 1, 0x70d), 0x10001);
    expect("color depth R8G8B8A8", act(0, 1, 0x703), 13);
    expect("tiled pitch not 256-aligned", display_scanout(d, 0x11000000, 5120 + 64, 1280, 720, Format::kR8G8B8A8, true, false), 0);
    expect("tiled iova not 256-aligned", display_scanout(d, 0x11000080, 5120, 1280, 720, Format::kR8G8B8A8, true, false), 0);
    expect("linear pitch below the width", display_scanout(d, 0x12000000, 1000, 1280, 720, Format::kB8G8R8A8, false, false), 0);
    expect("larger than the mode", display_scanout(d, 0x12000000, 8192, 1920, 1080, Format::kB8G8R8A8, false, false), 0);
    expect("rgb565 linear", display_scanout(d, 0x12000000, 2560, 1280, 720, Format::kB5G6R5, false, true), 1);
    expect("color depth B5G6R5", act(0, 1, 0x703), 6);
    expect("rgb565 prescaled bytes", act(0, 1, 0x706) & 0x1fff, 2560);
    expect("rgb565 color expand", act(0, 1, 0x700), 1u << 30 | 1u << 6);

    // 1080p keeps the scanout
    expect("set 1080p", display_set_mode(d, k1080p), 1);
    expect("1080p: PLL_D2 297 MHz", g_m.car[0x4b8] & 0x7ffffff, 12u | 297u << 8);
    expect("1080p: PLL_D2 LFCON off below n 600", (g_m.car[0x4bc] >> 4) & 0xf, 0);
    expect("1080p: HDMI divider 1", g_m.car[0x18c] & 0xff, 0);
    expect("1080p: active", act(0, 0, 0x409), 1080u << 16 | 1920u);
    expect("1080p: TMDS pll0 vcocap 3", hreg(0x57), 3u << 12 | 1u << 24 | 1u << 4 | 3u << 8);
    expect("1080p: refclk 148 MHz", hreg(0x95), 148u << 8);
    expect("1080p: hdmi ctrl", hreg(0x44), 56u | 6u << 16 | 1u << 30);
    expect("1080p: avi vic 16", hreg(0x27), 16);
    expect("1080p: scanout kept", act(0, 1, 0x800) == 0x12000000 && (act(0, 1, 0x700) >> 30), 1);
    expect("1080p: vblank", display_wait_vblank(d), 1);
    expect_clean("1080p: no gated access or unsafe mux switch");

    expect("165 MHz rejected", display_mode_ok(d, timing(165000, 1920, 1968, 2000, 2080, 1200, 1203, 1209, 1235, 9)), 0);
    modes::ModeTiming il = k1080p;
    il.flags |= modes::kModeInterlace;
    expect("interlace rejected", display_set_mode(d, il), 0);

    display_off(d);
    expect("off: DC held in reset", g_m.gated(27), 1);
    expect("off: hdmi detached from DC", act(0, 0, 0x402) >> 30 & 1, 0);
    expect("off: stopped", (act(0, 0, 0x032) >> 5) & 3, 0);
    expect("off: no vblank", display_wait_vblank(d), 0);
    expect_clean("off: no gated access");
}

void test_sinks() {
    boot(true);
    g_m.hpd = false;
    Display d;
    probe(d);
    gpu::Vec<modes::ModeTiming> ml;
    expect("no sink: disconnected", display_connected(d), 0);
    expect("no sink: no modes", display_modes(d, ml), 0);
    expect("no sink: no DDC traffic", g_m.xfers, 0);

    boot(true, false);
    probe(d);
    expect("dvi: modes", display_modes(d, ml), 1);
    expect("dvi: no HDMI VSDB", d.edid.hdmi, 0);
    expect("dvi: set 1080p", display_set_mode(d, k1080p), 1);
    expect("dvi: hdmi ctrl without enable", hreg(0x44) >> 30 & 1, 0);
    expect("dvi: no avi infoframe", hreg(0x23), 0);
    expect("dvi: no avi header", hreg(0x25), 0);
    expect_clean("dvi: no gated access");

    boot(true);
    g_m.eeprom = false;
    probe(d);
    expect("nack: fallback modes", display_modes(d, ml), 1);
    expect("nack: DDC nacked", g_m.nacks > 0, 1);
    expect("nack: 1024x768 first", ml.size() && ml[0].hdisplay == 1024 && ml[0].clock == 65000, 1);
    expect("nack: controller back in packet mode", (g_m.i2c[0] >> 10) & 1, 1);
    expect("nack: set mode as DVI", display_set_mode(d, ml[0]) && !d.hdmi_sink, 1);
    expect_clean("nack: no gated access");
}

// Bootloader picture: DC A running 720p from PLL_D2 to HDMI, window A scanning a physical address
void bootloader(uint32_t head) {
    model::Model& m = g_m;
    const uint32_t clk = head ? 26 : 27;
    m.car[0x010] |= 1u << (clk % 32);
    m.car[0x004] &= ~(1u << (clk % 32));
    m.car[0x014] |= 1u << 19;
    m.car[0x008] &= ~(1u << 19);
    m.car[0x4b8] = (1u << 30) | 12u | 297u << 8 | 1u << 20;
    m.car[head ? 0x13c : 0x138] = 5u << 29;
    m.car[0x18c] = 5u << 29;
    model::Dc& dc = m.dc[head];
    dc.act[0][0x409] = 720u << 16 | 1280u;
    dc.act[0][0x40a] = 5u << 16 | 110u;
    dc.act[0][0x407] = 5u << 16 | 40u;
    dc.act[0][0x408] = 20u << 16 | 220u;
    dc.act[0][0x032] = 1u << 5;
    dc.act[1][0x700] = 1u << 30;
    dc.act[1][0x800] = 0xabc00000;
    dc.asm_[0] = dc.act[0];
    dc.asm_[1] = dc.act[1];
    m.hdmi[0x02 * 4] = 2u | 1u << 2 | 1u << 3;
    m.hdmi[0x55 * 4] = 1;
    m.hdmi[0x97 * 4] = head | 2u;
    m.hdmi[0x44 * 4] = 56u | 9u << 16 | 1u << 30;
}

void test_takeover() {
    for (uint32_t head = 0; head < 2; ++head) {
        boot(true);
        bootloader(head);
        if (!head) {
            // DC B running a second output from the bootloader
            g_m.car[0x010] |= 1u << 26;
            g_m.car[0x004] &= ~(1u << 26);
            g_m.dc[1].act[0][0x032] = g_m.dc[1].asm_[0][0x032] = 1u << 5;
            g_m.dc[1].act[3][0x700] = g_m.dc[1].asm_[3][0x700] = 1u << 30;
        }
        Display d;
        probe(d);
        if (!head) expect("takeover: window C of the other head off", act(1, 3, 0x700) >> 30 & 1, 0);
        expect("takeover: head", d.head, head);
        expect("takeover: active", d.active && d.took_over, 1);
        expect("takeover: mode 720p", d.mode.hdisplay == 1280 && d.mode.vdisplay == 720 && d.mode.htotal == 1650 &&
                                          d.mode.vtotal == 750 && d.mode.hsync_start == 1390, 1);
        expect("takeover: pixel clock", d.mode.clock, 74250);
        expect("takeover: positive syncs", d.mode.flags, modes::kModePHSync | modes::kModePVSync);
        expect("takeover: HDMI sink", d.hdmi_sink, 1);
        expect("takeover: window A off", act(head, 1, 0x700) >> 30 & 1, 0);
        expect("takeover: display still running", (act(head, 0, 0x032) >> 5) & 3, 1);
        expect("takeover: scanout", display_scanout(d, 0x20000000, 5120, 1280, 720, Format::kB8G8R8A8, true, true), 1);
        expect("takeover: scanout latched", act(head, 1, 0x800), 0x20000000);
        expect("takeover: set 1080p", display_set_mode(d, k1080p), 1);
        expect("takeover: stays HDMI without EDID", hreg(0x44) >> 30 & 1, 1);
        expect("takeover: input control head", hreg(0x97) & 1, head);
        expect("takeover: DC clock source", g_m.car[head ? 0x13c : 0x138] >> 29, 5);
        expect_clean("takeover: no gated access or unsafe mux switch");
    }
    // DISP1 left on a stopped PLL_D: it has to run before the mux leaves it
    boot(true);
    g_m.car[0x138] = 2u << 29;
    g_m.car[0xd0] = 12u | 216u << 8 | 1u << 20;
    Display d;
    probe(d);
    expect("stopped parent: set 720p", display_set_mode(d, k720p), 1);
    expect("stopped parent: PLL_D started", g_m.car[0xd0] >> 30, 1);
    expect_clean("stopped parent: no unsafe mux switch");
}

void test_t20() {
    boot(false);
    Display d;
    probe(d);
    expect("t20: hpd input", (g_m.gpio[0x184] & 0x80) && !(g_m.gpio[0x194] & 0x80), 1);
    gpu::Vec<modes::ModeTiming> ml;
    expect("t20: modes", display_modes(d, ml), 1);
    expect("t20: set 720p", display_set_mode(d, k720p), 1);
    expect("t20: PLL_D", g_m.car[0xd0] & 0x7ffffff, 12u | 297u << 8 | 1u << 20);
    expect("t20: PLL_D enabled", g_m.car[0xd0] >> 30, 1);
    expect("t20: DISP1 on pll_d_out0", g_m.car[0x138] >> 30, 1);
    expect("t20: HDMI on pll_d_out0", g_m.car[0x18c] >> 30, 1);
    expect("t20: TMDS pll0", hreg(0x57), 3u << 12 | 1u << 24 | 1u << 4 | 1u << 8 | 3u << 28);
    expect("t20: TMDS pe", hreg(0x99), 0x0c0c0c0c);
    expect("t20: TMDS drive", hreg(0x7e), 0x8f0f0f0f);
    expect("t20: I2C2 clock from pll_p", g_m.car[0x198], (408000000u + 799999u) / 800000u - 1u);
    expect_clean("t20: no gated access or unsafe mux switch");
}

int main() {
    g_io = IoHooks{[](uintptr_t a) { return g_m.rd(a); }, [](uintptr_t a, uint32_t v) { g_m.wr(a, v); },
                   [](uint32_t us) { g_m.delay(us); }};
    test_avi();
    test_pll_calc();
    test_modeset_t30();
    test_sinks();
    test_takeover();
    test_t20();
    std::printf("%s: %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
