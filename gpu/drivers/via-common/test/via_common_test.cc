// Host test of via-common: IGA1 timing and PLL against what via-chrome9 programmed before it moved to via-common
// (chrome9_ref.h), chrome9's mode check as it is now, the registers as a CRTC decodes them, the PLL encodings and
// the DDC lines
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/via-chrome9/chrome9_display.cc"
#include "drivers/via-common/test/chrome9_ref.h"
#include "drivers/via-common/test/vga_model.h"
#include "drivers/via-common/via_crtc.h"
#include "drivers/via-common/via_ddc.h"
#include "drivers/via-common/via_pll.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr
namespace i2c {
void udelay(uint32_t) {}
} // namespace i2c

namespace {

int g_pass, g_fail;
std::mt19937_64 g_rng(1);

bool check(bool ok, const char* fmt, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
    if (ok) return ++g_pass, true;
    ++g_fail;
    printf("FAIL: ");
    printf(fmt, a, b, c);
    printf("\n");
    return false;
}
uint32_t rnd(uint32_t n) { return static_cast<uint32_t>(g_rng() % n); }

fb::modes::ModeTiming to_common(const fb::chrome9::ModeTiming& c) {
    fb::modes::ModeTiming m;
    m.clock = c.clock_khz;
    m.hdisplay = static_cast<uint16_t>(c.hdisplay), m.hsync_start = static_cast<uint16_t>(c.hsync_start);
    m.hsync_end = static_cast<uint16_t>(c.hsync_end), m.htotal = static_cast<uint16_t>(c.htotal);
    m.vdisplay = static_cast<uint16_t>(c.vdisplay), m.vsync_start = static_cast<uint16_t>(c.vsync_start);
    m.vsync_end = static_cast<uint16_t>(c.vsync_end), m.vtotal = static_cast<uint16_t>(c.vtotal);
    m.flags = static_cast<uint16_t>((c.phsync ? fb::modes::kModePHSync : 0) | (c.nhsync ? fb::modes::kModeNHSync : 0) |
                                    (c.pvsync ? fb::modes::kModePVSync : 0) | (c.nvsync ? fb::modes::kModeNVSync : 0));
    return m;
}

// The registers chrome9 writes, under the masks it writes them with
bool same_as_chrome9(const ref::Iga1ModeState& s, const fb::via::Iga1Timing& t) {
    const uint8_t* r = t.cr;
    const uint8_t want[][2] = {{s.cr00, r[0x00]}, {s.cr01, r[0x01]}, {s.cr02, r[0x02]}, {static_cast<uint8_t>(s.cr03 & 0x9f), static_cast<uint8_t>(r[0x03] & 0x9f)},
                               {s.cr04, r[0x04]}, {static_cast<uint8_t>(s.cr05 & 0x9f), static_cast<uint8_t>(r[0x05] & 0x9f)}, {s.cr06, r[0x06]}, {s.cr07, r[0x07]},
                               {static_cast<uint8_t>(s.cr09 & 0x20), static_cast<uint8_t>(r[0x09] & 0x20)}, {s.cr10, r[0x10]},
                               {static_cast<uint8_t>(s.cr11 & 0x0f), static_cast<uint8_t>(r[0x11] & 0x0f)}, {s.cr12, r[0x12]}, {s.cr13, r[0x13]},
                               {s.cr15, r[0x15]}, {s.cr16, r[0x16]}, {static_cast<uint8_t>(s.cr33 & 0x30), t.cr33},
                               {static_cast<uint8_t>((s.cr35_timing & 0x1f) | (s.cr35_pitch & 0xe0)), t.cr35}, {static_cast<uint8_t>(s.cr36 & 8), t.cr36},
                               {static_cast<uint8_t>(s.cr45 & 4), static_cast<uint8_t>(t.cr45 & 4)}, {s.sr1c, static_cast<uint8_t>(t.fetch)},
                               {static_cast<uint8_t>(s.sr1d & 3), static_cast<uint8_t>(t.fetch >> 8)},
                               {static_cast<uint8_t>(s.misc & 0xc0), t.sync_misc}};
    for (const auto& w : want)
        if (w[0] != w[1]) return false;
    return true;
}

fb::chrome9::ModeTiming random_mode() {
    fb::chrome9::ModeTiming m{};
    m.hdisplay = 8 * (40 + rnd(217)), m.vdisplay = 200 + rnd(1849);
    m.hsync_start = m.hdisplay + 8 * rnd(40) + rnd(8), m.hsync_end = m.hsync_start + 16 + rnd(240);
    m.htotal = m.hsync_end + rnd(400), m.vsync_start = m.vdisplay + rnd(60);
    m.vsync_end = m.vsync_start + 1 + rnd(15), m.vtotal = m.vsync_end + rnd(200);
    m.clock_khz = 20000 + rnd(210001);
    m.nhsync = rnd(2), m.phsync = !m.nhsync, m.nvsync = rnd(2), m.pvsync = !m.nvsync;
    return m;
}

// chrome9's modes and random ones: wherever chrome9 took a mode, via-common gives the same registers and PLL, and
// chrome9 now takes the same modes
void test_chrome9_equivalence() {
    uint32_t taken = 0, timing_only = 0;
    for (uint32_t i = 0; i < 200000; ++i) {
        const fb::chrome9::ModeTiming c = i < sizeof(fb::chrome9::kStdModes) / sizeof(fb::chrome9::kStdModes[0]) ? fb::chrome9::kStdModes[i] : random_mode();
        const uint32_t pitch = (c.hdisplay * 4u + 31u) & ~31u;
        ref::Iga1ModeState s{};
        const bool old_ok = ref::build_iga1_mode(c, pitch, s);
        fb::via::Iga1Timing t;
        const bool new_ok = fb::via::iga1_timing(to_common(c), pitch, 4, true, t);
        fb::chrome9::Iga1ModeState now{};
        if (!check(fb::chrome9::build_iga1_mode(c, pitch, now) == old_ok, "mode %ux%u: chrome9 takes it %u, took it %u", c.hdisplay, c.vdisplay,
                   !old_ok))
            break;
        if (old_ok) {
            if (!check(same_as_chrome9(s, now.t) && now.pll.mul == s.sr44 && now.pll.div == s.sr46, "mode %ux%u: chrome9 registers changed", c.hdisplay,
                       c.vdisplay))
                break;
            ++taken;
            if (!check(new_ok && same_as_chrome9(s, t), "mode %ux%u, total %u: registers differ from chrome9", c.hdisplay, c.vdisplay, c.htotal)) break;
            const fb::via::Pll p = fb::via::pll_find(fb::via::PllFamily::kVx855, c.clock_khz * 1000u);
            if (!check(p.mul == s.sr44 && uint32_t{p.rshift} << 2 == s.sr45 && p.div == s.sr46, "PLL of %u kHz differs from chrome9", c.clock_khz)) break;
        } else if (new_ok && c.hdisplay >= 320 && c.hdisplay <= 2048 && c.vdisplay >= 200 && c.vdisplay <= 2048) {
            ++timing_only; // chrome9 refused it for its clock
            const uint32_t hz = c.clock_khz * 1000u, r = fb::via::pll_rate(fb::via::pll_find(fb::via::PllFamily::kVx855, hz));
            const uint32_t err = r > hz ? r - hz : hz - r;
            if (!check(err > std::max(hz / 200u, 100000u), "mode %ux%u taken by via-common only", c.hdisplay, c.vdisplay)) break;
        }
    }
    printf("%u chrome9 modes the same, %u refused by chrome9 for their clock only\n", taken, timing_only);
    check(taken > 1000, "too few modes compared: %u", taken);
}

// A CRTC's view of the registers written by iga1_apply
void test_apply() {
    for (const bool wide : {false, true})
        for (uint32_t i = 0; i < 20000; ++i) {
            const fb::chrome9::ModeTiming c = random_mode();
            fb::modes::ModeTiming m = to_common(c);
            const uint32_t bpp = 1u << rnd(3), pitch = (m.hdisplay * bpp + 7u + 8u * rnd(16)) & ~7u;
            fb::via::Iga1Timing t;
            if (!fb::via::iga1_timing(m, pitch, bpp, wide, t)) continue;
            emu::ViaVga v;
            memset(v.cr, 0xa5, sizeof(v.cr)), memset(v.sr, 0x5a, sizeof(v.sr)), v.cr[0x11] = 0x80;
            const fb::vga::Io io = v.io();
            fb::via::iga1_apply(io, t, wide);
            const uint8_t* r = v.cr;
            auto bit = [](uint8_t reg, uint32_t b, uint32_t to) { return static_cast<uint32_t>(reg >> b & 1u) << to; };
            const uint32_t ht = r[0] | bit(r[0x36], 3, 8), hd = r[1] | (wide ? bit(r[0x45], 1, 8) : 0), hbs = r[2] | (wide ? bit(r[0x45], 2, 8) : 0);
            const uint32_t hbe = (r[3] & 0x1fu) | bit(r[5], 7, 5) | bit(r[0x33], 5, 6), hss = r[4] | bit(r[0x33], 4, 8), hse = r[5] & 0x1fu;
            const uint32_t vt = r[6] | bit(r[7], 0, 8) | bit(r[7], 5, 9) | bit(r[0x35], 0, 10);
            const uint32_t vd = r[0x12] | bit(r[7], 1, 8) | bit(r[7], 6, 9) | bit(r[0x35], 2, 10);
            const uint32_t vbs = r[0x15] | bit(r[7], 3, 8) | bit(r[9], 5, 9) | bit(r[0x35], 3, 10), vbe = r[0x16];
            const uint32_t vss = r[0x10] | bit(r[7], 2, 8) | bit(r[7], 7, 9) | bit(r[0x35], 1, 10), vse = r[0x11] & 0x0fu;
            const uint32_t lc = r[0x18] | bit(r[7], 4, 8) | bit(r[9], 6, 9) | bit(r[0x35], 4, 10), off = r[0x13] | (r[0x35] >> 5) << 8;
            const uint32_t fetch = v.sr[0x1c] | (v.sr[0x1d] & 3u) << 8;
            bool ok = (ht + 5) * 8 == (m.htotal & ~7u) && (hd + 1) * 8 == m.hdisplay && hbs * 8 == m.hdisplay;
            ok &= hbe == ((m.htotal / 8u - 1u) & 0x7fu) && hss == m.hsync_start / 8u && hse == ((m.hsync_end / 8u - 1u) & 0x1fu);
            ok &= vt + 2 == m.vtotal && vd + 1 == m.vdisplay && vbs == m.vdisplay && vbe == ((m.vtotal - 1u) & 0xffu);
            ok &= vss == m.vsync_start && vse == ((m.vsync_end - 1u) & 0x0fu) && lc == 0x7ff && off * 8 == pitch;
            ok &= fetch == m.hdisplay * bpp / 16 + 4 && (r[0x11] & 0x80) && (r[3] & 0x80) && v.locked_writes == 0;
            ok &= (v.misc >> 6) == ((c.nhsync ? 1u : 0u) | (c.nvsync ? 2u : 0u));
            ok &= (r[0x05] & 0x60) == (0xa5 & 0x60) && (r[0x33] & ~0x30u) == (0xa5u & ~0x30u); // skew and the rest stay
            if (!check(ok, "mode %ux%u: CRTC decodes other timings (wide %u)", m.hdisplay, m.vdisplay, wide)) return;
        }
}

// Each family: the PLL as the registers hold it comes within 1 % of the VESA clocks (viafb tables: 25.175 MHz is
// 0.54 % off on CLE266, 0.72 % on K800; 75 MHz 0.73 % on CX700)
void test_pll() {
    using fb::via::PllFamily;
    for (const PllFamily f : {PllFamily::kCle266, PllFamily::kK800, PllFamily::kCx700, PllFamily::kVx855})
        for (const uint32_t khz : {25175u, 31500u, 40000u, 49500u, 65000u, 75000u, 78750u, 108000u, 135000u, 157500u, 162000u}) {
            const fb::via::Pll p = fb::via::pll_find(f, khz * 1000u);
            emu::ViaVga v;
            uint32_t resets = 0;
            v.on_sr = [&](uint8_t i) {
                if (i >= 0x44 && i <= 0x47 && !(v.sr[0x40] & 2)) ++resets; // written outside reset
            };
            fb::via::pll_apply(v.io(), f, p);
            uint32_t mul, div, rs;
            if (f == PllFamily::kCle266) {
                mul = v.sr[0x47], div = v.sr[0x46] & 0x3fu, rs = v.sr[0x46] >> 6;
            } else {
                const uint32_t sub = f == PllFamily::kVx855 ? 0 : 2;
                mul = (v.sr[0x44] | (v.sr[0x45] & 3u) << 8) + sub, div = v.sr[0x46] + sub, rs = v.sr[0x45] >> 2 & 7u;
            }
            const double rate = 14.31818e6 * mul / div / (1u << rs), want = khz * 1e3;
            check(std::fabs(rate - want) < want * 0.01 && !resets && (v.sr[0x40] & 2) == 0 && (v.misc & 0x0c) == 0x0c,
                  "PLL family %u at %u kHz: %u Hz", static_cast<uint32_t>(f), khz, static_cast<uint32_t>(rate));
        }
}

void test_ddc() {
    for (const uint8_t idx : {uint8_t{0x26}, uint8_t{0x31}}) {
        emu::ViaVga v;
        std::vector<uint8_t> edid(128);
        for (uint32_t i = 0; i < 128; ++i) edid[i] = static_cast<uint8_t>(i * 37 + 11);
        (idx == 0x26 ? v.ddc26 : v.ddc31).edid = edid;
        fb::via::DdcPort port{v.io(), idx};
        i2c::BitBang bb;
        fb::via::ddc_init(bb, port, "via-ddc");
        uint8_t got[128] = {};
        const int32_t n = i2c::read_reg_block(bb.ad, 0x50, 0, got, sizeof(got));
        check(n == 128 && !memcmp(got, edid.data(), 128) && (v.sr[idx] & 1), "EDID over SR%02X", idx);
        // the other bus has no slave
        fb::via::DdcPort other{v.io(), static_cast<uint8_t>(idx == 0x26 ? 0x31 : 0x26)};
        i2c::BitBang bb2;
        fb::via::ddc_init(bb2, other, "via-ddc2");
        check(i2c::read_reg_block(bb2.ad, 0x50, 0, got, 1) != 1, "no EDID on the empty bus of SR%02X", idx);
    }
}

} // namespace

int main() {
    test_chrome9_equivalence();
    test_apply();
    test_pll();
    test_ddc();
    printf("VIA COMMON TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    return g_fail ? 1 : 0;
}
