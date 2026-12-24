// Host test of the G200 server chips of the Matrox driver: PLL settings against Linux mgag200 and the chips' VCO ranges,
// the mode set with its BMC handshake on a model of the display, mode limits, memory size, DDC, scanout and 2D at each
// depth; the DDC lines of the G200 to G550; the TVP3026 boards (Millennium 2064W and 2164W) and the memory probe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/matrox-mga/driver.cc"
#include "drivers/matrox-mga/mga_display.cc"
#include "drivers/matrox-mga/mga_2d.cc"
#include "drivers/matrox-mga/mga_3d.cc"
#include "drivers/matrox-mga/mga_pll.cc"
#include "drivers/matrox-mga/mga_server.cc"
#include "drivers/matrox-mga/mga_tvp3026.cc"
namespace fb { using namespace mga; }
#include "drivers/matrox-mga/test/emu.h"
#include "drivers/matrox-mga/test/mga_pll_linux.h"
namespace dmt {
using namespace fb::modes;
#include "drivers/common/dmt_data.h"
} // namespace dmt

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}
namespace i2c {
void udelay(uint32_t) {}
} // namespace i2c

using fb::mga::MgaPll;

static emu::Display g_disp;
static uint64_t g_us;
static std::string g_where;

namespace fb::mga {
uint8_t r8(uintptr_t, uintptr_t off) { return g_disp.r8(static_cast<uint32_t>(off)); }
void w8(uintptr_t, uintptr_t off, uint8_t v) { g_disp.w8(static_cast<uint32_t>(off), v); }
uint32_t r32(uintptr_t, uintptr_t off) { return g_disp.r32(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_disp.w32(static_cast<uint32_t>(off), v); }
void mga_udelay(uint32_t us) { g_us += us; }
void mga_msleep(abi::IoRing*, uint32_t ms) { g_us += uint64_t{ms} * 1000u; }
uint64_t mga_now_us() { return ++g_us; }
uint16_t vr16(volatile void*, size_t off) { return g_disp.vr16(off); }
void vw16(volatile void*, size_t off, uint16_t v) { g_disp.vw16(off, v); }
uint32_t vr32(volatile void*, size_t off) { return g_disp.vr32(off); }
void vw32(volatile void*, size_t off, uint32_t v) { g_disp.vw32(off, v); }
} // namespace fb::mga

namespace {

const char* const kPllName[] = {"G200", "G200SE", "G200SE rev 4", "G200eW", "G200eW3", "G200eV", "G200eH", "G200eH3", "G200eH5", "G200eR"};
const char* pll_name(MgaPll p) { return kPllName[static_cast<int>(p)]; }

// Within the 0.5 % Linux allows the server chips, the 3.7 % the G200 search reaches at worst, and inside the VCO range
bool pll_good(const emu::PllOut& o, uint32_t khz, bool g200 = false) {
    return o.ok && o.vco >= o.vco_min && o.vco <= o.vco_max && std::fabs(o.hz - khz * 1e3) <= khz * (g200 ? 37.0 : 5.0);
}

// The table of Linux settings: the same registers where Linux finds a good setting; where it programs a clock more than
// 0.5 % off, one outside the VCO or impossible values, either no setting or a good one. The G200, which Linux sets to the
// closest clock of the lowest VCO, at least as close.
void test_pll_linux() {
    uint32_t same = 0, refused = 0, better = 0, worst_g200 = 0, closer = 0;
    for (const LinuxPll& l : kLinuxPll) {
        fb::mga::MgaPllRegs k;
        const bool kok = fb::mga::mga_pll_calc(l.pll, l.clock, l.ref, k);
        const emu::PllOut lo = emu::pll_decode(l.pll, l.m, l.n, l.p, l.ref), ko = emu::pll_decode(l.pll, k.m, k.n, k.p, l.ref);
        const bool g200 = l.pll == MgaPll::kG200;
        const bool lgood = l.ok && pll_good(lo, l.clock);
        if (g200 && kok && l.ok && lo.ok) {
            const double ek = std::fabs(ko.hz - l.clock * 1e3), el = std::fabs(lo.hz - l.clock * 1e3);
            check(pll_good(ko, l.clock, true) && ek <= el + 1, "G200 %u kHz at %u: %.0f Hz, Linux %.0f Hz", l.clock, l.ref, ko.hz, lo.hz);
            closer += ek + 1 < el;
            worst_g200 = std::max(worst_g200, static_cast<uint32_t>(el * 10.0 / l.clock));
            continue;
        }
        if (lgood) {
            check(kok && k.m == l.m && k.n == l.n && k.p == l.p, "%s %u kHz: Linux %02x %02x %02x, here %s %02x %02x %02x", pll_name(l.pll), l.clock, l.m, l.n,
                  l.p, kok ? "" : "none", k.m, k.n, k.p);
            ++same;
        } else if (!kok) {
            ++refused;
        } else {
            check(pll_good(ko, l.clock), "%s %u kHz: %02x %02x %02x give %.0f Hz", pll_name(l.pll), l.clock, k.m, k.n, k.p, ko.hz);
            ++better;
        }
    }
    check(same > 300, "PLL: %u settings as Linux, %u clocks refused, %u better where Linux is off", same, refused, better);
    printf("  PLL: %u settings as Linux, %u clocks refused, %u better where Linux is off; G200 %u closer than Linux, which is up to %u/10000 off\n", same,
           refused, better, closer, worst_g200);
}

// A setting for each VESA DMT mode a chip shows: within its size limits and below its highest PLL output
void test_pll_dmt() {
    struct Top {
        MgaPll pll;
        uint32_t w, h, khz;
    };
    static constexpr Top kTops[] = {{MgaPll::kG200, 2048, 2048, 230000}, {MgaPll::kSe00, 2048, 2048, 320000}, {MgaPll::kSe04, 2048, 2048, 400000},
                                    {MgaPll::kWb, 1280, 1024, 550000},   {MgaPll::kEw3, 2048, 2048, 400000}, {MgaPll::kEv, 2048, 2048, 280000},
                                    {MgaPll::kEh, 2048, 2048, 400000},   {MgaPll::kEh3, 2048, 2048, 400000}, {MgaPll::kEh5, 2048, 2048, 400000},
                                    {MgaPll::kEr, 2048, 2048, 248000}};
    for (const Top& t : kTops) {
        uint32_t n = 0, missing = 0, first = 0;
        for (const fb::modes::DmtRow& r : dmt::kDmtModes) {
            if (r.hd > t.w || r.vd > t.h || r.clock > t.khz || (r.flags & fb::modes::kModeInterlace)) continue;
            fb::mga::MgaPllRegs k;
            ++n;
            if (!fb::mga::mga_pll_calc(t.pll, r.clock, 27050, k) && !missing++) first = r.clock;
        }
        check(!missing, "%s PLL: %u VESA modes, %u without a setting, the first at %u kHz", pll_name(t.pll), n, missing, first);
    }
}

// Every setting of each chip from 1 to 420 MHz is good; the clocks in a chip's range without a setting are counted
void test_pll_sweep() {
    struct Range {
        MgaPll pll;
        uint32_t lo, hi; // kHz the search has to cover
    };
    // 1/8 of the lowest VCO up to the pixel clock limit Linux knows for each chip
    static constexpr Range kRanges[] = {{MgaPll::kG200, 6250, 230000}, {MgaPll::kSe00, 20000, 320000}, {MgaPll::kSe04, 25000, 400000},
                                        {MgaPll::kWb, 18750, 420000},  {MgaPll::kEw3, 8200, 420000},   {MgaPll::kEv, 9375, 420000},
                                        {MgaPll::kEh, 25000, 420000},  {MgaPll::kEh3, 10000, 420000},  {MgaPll::kEh5, 9800, 420000},
                                        {MgaPll::kEr, 4200, 248000}};
    for (const Range& r : kRanges) {
        const uint32_t step = r.pll == MgaPll::kEw3 ? 1999u : r.pll == MgaPll::kEh5 ? 997u : 251u;
        uint32_t bad = 0, missing = 0, first_missing = 0, last_missing = 0, n = 0;
        for (uint32_t khz = 1000; khz <= 420000u; khz += step) {
            fb::mga::MgaPllRegs k;
            if (!fb::mga::mga_pll_calc(r.pll, khz, 27050, k)) {
                if (khz >= r.lo && khz <= r.hi && !missing++) first_missing = khz;
                if (khz >= r.lo && khz <= r.hi) last_missing = khz;
                continue;
            }
            ++n;
            const emu::PllOut o = emu::pll_decode(r.pll, k.m, k.n, k.p, 27050);
            const bool good = pll_good(o, khz, r.pll == MgaPll::kG200);
            if (!good && !bad++) printf("  %s %u kHz: %02x %02x %02x give %.0f Hz, VCO %.0f\n", pll_name(r.pll), khz, k.m, k.n, k.p, o.hz, o.vco);
        }
        check(!bad, "%s PLL: %u settings, %u bad", pll_name(r.pll), n, bad);
        if (missing) printf("  %s PLL: %u clocks without a setting from %u to %u kHz\n", pll_name(r.pll), missing, first_missing, last_missing);
    }
}

// The reference clock of the G200 from the setting set A has
void test_g200_ref() {
    g_disp = emu::Display{};
    g_disp.dac[0x44] = 0x15, g_disp.dac[0x45] = 0x28, g_disp.dac[0x46] = 0x01; // reset values
    check(fb::mga::mga_g200_ref_khz(0) == 27050, "G200 reference from the reset values of set A");
    fb::mga::MgaPllRegs k;
    check(fb::mga::mga_pll_calc(MgaPll::kG200, 25175, 14318, k), "G200 25.175 MHz at 14.318 MHz");
    g_disp.dac[0x44] = k.m, g_disp.dac[0x45] = k.n, g_disp.dac[0x46] = k.p;
    check(fb::mga::mga_g200_ref_khz(0) == 14318, "G200 reference 14.318 MHz from set A");
    g_disp.dac[0x44] = 0x01, g_disp.dac[0x45] = 0x7f, g_disp.dac[0x46] = 0x00;
    check(fb::mga::mga_g200_ref_khz(0) == 27050, "G200 reference without a VGA clock in set A");
}

std::vector<uint8_t> edid_with(const uint8_t dtd[18]) {
    std::vector<uint8_t> e(128);
    const uint8_t head[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x38, 0xa3, 0x01, 0x00, 0, 0, 0, 0, 1, 20, 1, 3, 0x0e, 30, 23, 0x78, 0x0a};
    memcpy(e.data(), head, sizeof(head));
    memcpy(&e[54], dtd, 18);
    for (int i = 72; i < 126; i += 18) e[i + 3] = 0x10; // empty descriptors
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}
constexpr uint8_t kDtd1024[18] = {0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 0x18, 0x88, 0x36, 0x00, 0x2c, 0x01, 0x11, 0x00, 0x00, 0x18};
constexpr uint8_t kDtd1080[18] = {0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c, 0x45, 0x00, 0x2c, 0x01, 0x11, 0x00, 0x00, 0x1e};

struct Chip {
    uint16_t device;
    uint32_t rev;
};
constexpr Chip kChips[] = {
    {abi::kPciDevMatroxG200SE_A, 0x01}, {abi::kPciDevMatroxG200SE_A, 0x02}, {abi::kPciDevMatroxG200SE_A, 0x03}, {abi::kPciDevMatroxG200SE_B, 0x04},
    {abi::kPciDevMatroxG200EV, 0},      {abi::kPciDevMatroxG200WB, 0},      {abi::kPciDevMatroxG200EW3, 0},     {abi::kPciDevMatroxG200EH, 0},
    {abi::kPciDevMatroxG200EH3, 0},     {abi::kPciDevMatroxG200EH5, 0},     {abi::kPciDevMatroxG200ER, 0},
};

constexpr uint8_t kSentinel = 0x5a;

// A board: the chip, its memory in a larger aperture, the monitor
fb::MgaDev& open_chip(const Chip& c, size_t vram, size_t bar, const std::vector<uint8_t>& edid) {
    const fb::mga::MgaServerChip* srv = fb::mga::mga_srv_chip(c.device);
    g_disp = emu::Display{};
    g_disp.card.chip = emu::Card::kG200;
    g_disp.card.vram.assign(vram, 0);
    g_disp.card.reg[0x1c1c / 4] = ~0u;
    g_disp.card.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    g_disp.error = [](const std::string& s) { check(false, "display: %s (%s)", s.c_str(), g_where.c_str()); };
    g_disp.pll = srv->pll == MgaPll::kSe00 && c.rev >= 4 ? MgaPll::kSe04 : srv->pll;
    g_disp.sync_bmc = srv->sync_bmc, g_disp.ddc_sda = srv->ddc_sda, g_disp.ddc_scl = srv->ddc_scl, g_disp.rev = c.rev;
    g_disp.bar_bytes = static_cast<uint32_t>(bar);
    g_disp.ddc.edid = edid;
    for (uint32_t i = 0x2c; i <= 0x2e; ++i) g_disp.dac[i] = kSentinel;
    for (uint32_t i = 0x44; i <= 0x4e; ++i) g_disp.dac[i] = kSentinel;
    g_disp.seq[0] = 3; // the BIOS left the display on
    fb::MgaDev& m = fb::g_mga;
    m = fb::MgaDev{};
    m.mmio = 0x1000, m.srv = srv, m.chipset = fb::MgaChipset::kG200, m.device_id = c.device;
    m.base.pixels = reinterpret_cast<volatile uint32_t*>(g_disp.card.vram.data());
    return m;
}

// The timing the CRTC registers hold (mgag200_set_mode_regs backwards)
struct Crtc {
    uint32_t hd, hss, hse, ht, vd, vss, vse, vt;
};
Crtc crtc_timing() {
    const uint8_t* c = g_disp.crtc;
    const uint8_t e1 = g_disp.ecrt[1], e2 = g_disp.ecrt[2], ov = c[7];
    Crtc t;
    t.hd = (c[1] + 1u) * 8u;
    t.hss = ((c[4] | (e1 >> 2 & 1u) << 8) + 1u) * 8u;
    t.hse = t.hss + ((((c[5] & 0x1fu) - ((t.hss / 8u - 1u) & 0x1fu)) & 0x1fu) * 8u);
    t.ht = ((c[0] | (e1 & 1u) << 8) + 4u + 1u) * 8u;
    t.vd = (c[0x12] | (ov >> 1 & 1u) << 8 | (ov >> 6 & 1u) << 9 | (e2 >> 2 & 1u) << 10) + 1u;
    t.vss = (c[0x10] | (ov >> 2 & 1u) << 8 | (ov >> 7 & 1u) << 9 | (e2 >> 5 & 3u) << 10) + 1u;
    t.vse = t.vss + ((((c[0x11] & 0x0fu) - ((t.vss - 1u) & 0x0fu)) & 0x0fu));
    t.vt = (c[6] | (ov & 1u) << 8 | (ov >> 5 & 1u) << 9 | (e2 & 3u) << 10) + 2u;
    return t;
}

void check_crtc(const fb::modes::ModeTiming& t, const char* what) {
    const Crtc c = crtc_timing();
    const bool ht_quirk = ((t.htotal / 8u - 1u) & 7u) == 4u || ((t.htotal / 8u - 1u) & 7u) == 6u; // Linux adds one character
    check(c.hd == t.hdisplay && c.hss == t.hsync_start && c.hse == t.hsync_end && c.ht == t.htotal + (ht_quirk ? 8u : 0u) && c.vd == t.vdisplay &&
              c.vss == t.vsync_start && c.vse == t.vsync_end && c.vt == t.vtotal,
          "%s: CRTC %ux%u, %u %u %u / %u %u %u", what, c.hd, c.vd, c.hss, c.hse, c.ht, c.vss, c.vse, c.vt);
}

void check_mode(const fb::MgaDev& m, const char* what) {
    const fb::modes::ModeTiming& t = m.mode;
    check_crtc(t, what);
    const emu::PllOut o = g_disp.clock();
    check(pll_good(o, t.clock, g_disp.pll == MgaPll::kG200), "%s: pixel clock %.0f Hz for %u kHz, VCO %.0f (%.0f to %.0f)", what, o.hz, t.clock, o.vco, o.vco_min, o.vco_max);
    const uint32_t depth = m.base.depth(), cpp = fb::depth_bpp(depth) / 8u;
    const uint32_t offset = (g_disp.crtc[0x13] | (g_disp.ecrt[0] >> 4 & 3u) << 8) * 16u;
    static constexpr uint8_t kMul[33] = {0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0, 0, 0, 0, 0, 0, 0x01, 0x02, 0, 0, 0, 0, 0, 0, 0, 0x03, 0, 0, 0, 0, 0, 0, 0, 0x07};
    const uint8_t scale = depth == 8 ? 0 : depth <= 16 ? 1 : depth == 24 ? 2 : 3;
    check(offset == m.base.pitch && m.base.pitch % (32u * cpp) == 0 && g_disp.dac[0x19] == kMul[depth] && (g_disp.ecrt[3] & 0x87u) == (0x80u | scale),
          "%s: pitch %u, offset %u, XMULCTRL %02x, CRTCEXT3 %02x at depth %u", what, m.base.pitch, offset, g_disp.dac[0x19], g_disp.ecrt[3], depth);
    check((g_disp.seq[0] & 3u) == 3u && !(g_disp.seq[1] & 0x20u) && !(g_disp.ecrt[1] & 0x30u), "%s: display on: SEQ0 %02x SEQ1 %02x CRTCEXT1 %02x", what,
          g_disp.seq[0], g_disp.seq[1], g_disp.ecrt[1]);
    check(((g_disp.ecrt[1] & 0x88u) == 0x88u) == m.srv->sync_bmc, "%s: VRSTEN and HRSTEN with a BMC only", what);
    const bool nh = t.flags & fb::modes::kModeNHSync, nv = t.flags & fb::modes::kModeNVSync;
    check(((g_disp.misc & 0x40u) != 0) == nh && ((g_disp.misc & 0x80u) != 0) == nv && (g_disp.misc & 0x0cu) == 0x0cu, "%s: MISC %02x", what, g_disp.misc);
    bool lut = true;
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t v = fb::mga::mga_lut(depth, i);
        lut &= g_disp.pal[i * 3] == (v >> 16 & 255) && g_disp.pal[i * 3 + 1] == (v >> 8 & 255) && g_disp.pal[i * 3 + 2] == (v & 255);
    }
    check(lut && g_disp.palmask == 0xff, "%s: palette at depth %u", what, depth);
}

// What a fill, a copy and a mono expansion leave in memory at the screen's depth
void check_2d(fb::MgaDev& m, const char* what) {
    fb::FbDev* d = &m.base;
    const uint32_t cpp = d->bpp / 8u, pitch_px = d->pitch / cpp;
    const uint32_t colour = d->bpp == 8 ? 0xa5u : d->bpp == 16 ? 0xf81fu : 0x00c08040u;
    bool ok = d->hw_fill_rect(d, 0, pitch_px, 8, 4, 40, 10, colour);
    ok &= d->hw_blit_2d(d, 0, 0, pitch_px, 100, 20, 8, 4, 40, 10);
    static const uint8_t bits[2] = {0xf0, 0x0f};
    ok &= d->hw_blit_mono1bpp(d, 0, pitch_px, 200, 30, 8, 2, colour, 0, bits, sizeof(bits));
    fb::mga::mga_wait_idle(d);
    auto px = [&](uint32_t x, uint32_t y) {
        uint32_t v = 0;
        memcpy(&v, &g_disp.card.vram[(size_t{y} * pitch_px + x) * cpp], cpp);
        return v;
    };
    const uint32_t want = colour & (cpp == 4 ? 0xffffffu : cpp == 3 ? 0xffffffu : (1u << (8 * cpp)) - 1u);
    bool fill = true, copy = true, mono = true;
    for (uint32_t y = 0; y < 40; ++y)
        for (uint32_t x = 0; x < 260; ++x) {
            const bool in_fill = x >= 8 && x < 48 && y >= 4 && y < 14, in_copy = x >= 100 && x < 140 && y >= 20 && y < 30;
            const bool in_mono = x >= 200 && x < 208 && y >= 30 && y < 32;
            const uint32_t v = px(x, y);
            if (in_fill) fill &= v == want;
            else if (in_copy) copy &= v == want;
            else if (in_mono) mono &= v == ((bits[y - 30] >> (7 - (x - 200)) & 1) ? want : 0u);
            else fill &= v == 0;
        }
    check(ok && fill && copy && mono, "%s: 2D at depth %u: fill %d, copy %d, mono %d", what, d->depth(), fill, copy, mono);
}

// The order of the handshake: the BMC stops before the sequencer, the sequencer runs again before the BMC restarts
void check_bmc(const char* what) {
    const std::vector<std::string>& e = g_disp.events;
    auto at = [&e](const char* s, size_t from = 0) {
        for (size_t i = from; i < e.size(); ++i)
            if (e[i] == s) return i;
        return e.size();
    };
    const size_t stop = at("bmc stop"), off = at("sequencer off", stop), on = at("sequencer on", off), pulse = at("bmc rstlvl2", on),
                 start = at("bmc start", pulse);
    check(stop < off && off < on && on < pulse && pulse < start && start < e.size() && g_disp.bmc == emu::Display::kScanning,
          "%s: BMC handshake order (%zu events)", what, e.size());
}

void test_chip(const Chip& c) {
    const fb::mga::MgaServerChip* srv = fb::mga::mga_srv_chip(c.device);
    char what[64];
    snprintf(what, sizeof(what), "%s rev %u", srv->name, c.rev);
    g_where = what;
    // 8 MiB in a 16 MiB aperture that repeats it; the G200eW3 probes all but 4 MiB of it
    fb::MgaDev& m = open_chip(c, 8u << 20, 16u << 20, edid_with(kDtd1024));
    check(fb::mga::mga_srv_attach(&m, 16u << 20), "%s: init", what);
    check(m.base.vram_bytes == (8u << 20) - 65536u, "%s: video memory %zu", what, m.base.vram_bytes);
    check(m.base.edid_len == 128 && !memcmp(m.base.edid_data, g_disp.ddc.edid.data(), 128), "%s: EDID through DDC", what);
    check(m.base.width == 1024 && m.base.height == 768 && m.base.depth() == 32, "%s: first mode %ux%ux%u", what, m.base.width, m.base.height,
          m.base.depth());
    check(!m.base.hw_3d_accel && !m.base.hw_cursor && !m.dma_enabled && !m.base.pipe_caps && !m.base.draw_tris && !m.base.draw_fixed && !m.base.pipe_draw,
          "%s: no 3D (PipeLevel kNone), cursor or DMA", what);
    const bool se = srv->pll == MgaPll::kSe00;
    bool kept = true;
    for (uint32_t i = 0x2c; i <= 0x2e; ++i) kept &= (g_disp.dac[i] == kSentinel) == se;
    for (uint32_t i = 0x44; i <= 0x4e; ++i) kept &= (g_disp.dac[i] == kSentinel) == (!se && srv->pll != MgaPll::kEr);
    check(kept && g_disp.dac[0x1e] == srv->misc, "%s: DAC defaults", what);
    check((g_disp.ecrt[3] & 0x80u) && !g_disp.ecrt[4] && (g_disp.misc & 0x23u) == 0x23u && !g_disp.card.R(0x1e1c), "%s: device init", what);
    if (srv->pll == MgaPll::kEr) check(g_disp.ecrt[0x24] == 5 && g_disp.tagfifo_pulses == 1, "%s: tag FIFO reset", what);
    if (c.device == abi::kPciDevMatroxG200EW3) check(g_disp.ecrt[0x34] == 5, "%s: CRTCEXT34", what);
    if (srv->pll == MgaPll::kEv) check(g_disp.ecrt[6] == 0, "%s: CRTCEXT6", what);
    if (se) { // mgag200_g200se_set_hiprilvl: 1024x768 at 65 MHz, 32 bpp: 2080 MB/s
        const uint8_t want = c.rev >= 4 ? 0 : c.rev >= 2 ? 2 : c.rev == 1 ? 3 : 4;
        check(g_disp.ecrt[6] == want, "%s: CRTCEXT6 %u", what, g_disp.ecrt[6]);
    }
    check_mode(m, what);
    if (srv->sync_bmc) check_bmc(what);
    check(!g_disp.spare_touched && !g_disp.pll_writes_running && !g_disp.display_writes_scanning, "%s: display changes", what);

    for (const uint32_t depth : {8u, 15u, 16u, 24u, 32u}) {
        const bool want = m.base.depths & fb::depth_bit(depth);
        check(want == !((depth == 15 && c.device == abi::kPciDevMatroxG200SE_A) || (depth == 24 && srv->no_depth24)), "%s: depth %u offered", what, depth);
        if (!want) {
            check(!m.base.hw_set_mode(&m.base, 1024, 768, depth), "%s: depth %u refused", what, depth);
            continue;
        }
        g_disp.events.clear();
        std::fill(g_disp.card.vram.begin(), g_disp.card.vram.end(), 0xcc);
        snprintf(what, sizeof(what), "%s rev %u, depth %u", srv->name, c.rev, depth);
        check(m.base.hw_set_mode(&m.base, 1024, 768, depth) && m.base.depth() == depth, "%s: mode", what);
        std::fill(g_disp.card.vram.begin(), g_disp.card.vram.begin() + m.base.fb_bytes, 0);
        check_mode(m, what);
        if (srv->sync_bmc) check_bmc(what);
        check_2d(m, what);
        // flips: in steps of 8 bytes, at 24 bpp of 24; none on the first G200SE A
        const uint32_t step = depth == 24 ? 24u : 8u, off = m.base.pitch * 10u;
        const bool flip = m.base.hw_set_scanout(&m.base, off, true);
        const uint32_t sa = g_disp.crtc[0x0d] | g_disp.crtc[0x0c] << 8 | (g_disp.ecrt[0] & 0x0fu) << 16 | (g_disp.ecrt[0] >> 6 & 1u) << 20;
        if (m.no_startadd) check(!flip, "%s: no flips", what);
        else check(flip == (off % step == 0) && (!flip || sa * 8u == off), "%s: scanout at %u, start address %u", what, off, sa);
        check(!m.base.hw_set_scanout(&m.base, step / 2u, false) || step / 2u % 8u == 0, "%s: scanout at %u refused", what, step / 2u);
        (void)m.base.hw_set_scanout(&m.base, 0, false);
    }
    snprintf(what, sizeof(what), "%s rev %u", srv->name, c.rev);
    gpu::Vec<abi::DrmModeInfo> list;
    m.base.hw_get_modes(&m.base, list);
    bool pref = false;
    for (size_t i = 0; i < list.size(); ++i) pref |= list[i].width == 1024 && list[i].height == 768 && (list[i].flags & abi::kDrmModeFlagPreferred);
    check(list.size() >= 1 && pref, "%s: %zu modes from EDID", what, list.size());
}

// Without a monitor: the sizes up to the chip's limits, 1024x768 first choice; a BMC that does not answer
void test_no_monitor() {
    for (const Chip& c : kChips) {
        const fb::mga::MgaServerChip* srv = fb::mga::mga_srv_chip(c.device);
        char what[64];
        snprintf(what, sizeof(what), "%s rev %u without monitor", srv->name, c.rev);
        g_where = what;
        fb::MgaDev& m = open_chip(c, 16u << 20, 16u << 20, {});
        check(fb::mga::mga_srv_attach(&m, 16u << 20) && !m.edid.valid && m.base.width == 1024 && m.base.height == 768, "%s: init", what);
        check(m.base.vram_bytes == (c.device == abi::kPciDevMatroxG200EW3 ? (12u << 20) : (16u << 20)) - 65536u, "%s: video memory %zu", what,
              m.base.vram_bytes);
        gpu::Vec<abi::DrmModeInfo> list;
        m.base.hw_get_modes(&m.base, list);
        bool pref = false, fit = true;
        for (size_t i = 0; i < list.size(); ++i) {
            pref |= list[i].width == 1024 && list[i].height == 768 && (list[i].flags & abi::kDrmModeFlagPreferred);
            fit &= list[i].width <= m.max_h && list[i].height <= m.max_v;
        }
        check(list.size() >= 4 && pref && fit, "%s: %zu modes", what, list.size());
    }
    // A monitor whose only mode is larger than the G200eW shows: the next size
    const Chip wb = {abi::kPciDevMatroxG200WB, 0};
    g_where = "G200eW, 1920x1080 monitor";
    fb::MgaDev& m = open_chip(wb, 16u << 20, 16u << 20, edid_with(kDtd1080));
    check(fb::mga::mga_srv_attach(&m, 16u << 20) && m.edid.valid, "G200eW with a 1920x1080 monitor: init");
    check(!m.base.hw_set_mode(&m.base, 1920, 1080, 32), "G200eW: 1920x1080 refused");
}

// A BMC that never finishes its line: the mode set goes on after the timeout of 300 ms, as in Linux
void test_bmc_timeout() {
    g_where = "G200eW, silent BMC";
    fb::MgaDev& m = open_chip({abi::kPciDevMatroxG200WB, 0}, 16u << 20, 16u << 20, edid_with(kDtd1024));
    g_disp.bmc_answers = false;
    g_disp.error = [](const std::string&) {};
    const uint64_t before = g_us;
    check(fb::mga::mga_srv_attach(&m, 16u << 20) && m.base.width == 1024, "silent BMC: mode set");
    check(g_us - before >= 300000u, "silent BMC: %llu us", static_cast<unsigned long long>(g_us - before));
}

// mgag200_mode_config_mode_valid and the chips' limits for VESA modes, the bandwidth with the depth's bytes
void test_limits() {
    struct Case {
        uint16_t device;
        uint32_t rev, w, h, hz;
        bool rb;
        uint32_t depth;
        bool ok;
    };
    static constexpr Case kCases[] = {
        {abi::kPciDevMatroxG200SE_A, 1, 1280, 1024, 60, false, 32, false}, {abi::kPciDevMatroxG200SE_A, 1, 1280, 1024, 60, false, 16, true},
        {abi::kPciDevMatroxG200SE_A, 1, 1920, 1080, 60, false, 16, false}, {abi::kPciDevMatroxG200SE_A, 2, 1920, 1200, 60, true, 32, false},
        {abi::kPciDevMatroxG200SE_A, 2, 1920, 1200, 60, true, 16, true},   {abi::kPciDevMatroxG200SE_B, 3, 1920, 1200, 60, true, 32, true},
        {abi::kPciDevMatroxG200WB, 0, 1280, 1024, 60, false, 32, true},    {abi::kPciDevMatroxG200WB, 0, 1440, 900, 60, true, 32, false},
        {abi::kPciDevMatroxG200WB, 0, 1280, 1024, 85, false, 32, false},   {abi::kPciDevMatroxG200WB, 0, 1280, 1024, 85, false, 16, true},
        {abi::kPciDevMatroxG200EV, 0, 1600, 1200, 60, false, 32, false},   {abi::kPciDevMatroxG200EV, 0, 1600, 1200, 60, false, 16, true},
        {abi::kPciDevMatroxG200EH, 0, 1920, 1200, 60, true, 32, false},    {abi::kPciDevMatroxG200EH, 0, 1920, 1200, 60, true, 16, true},
        {abi::kPciDevMatroxG200EH, 0, 1920, 1080, 60, false, 16, false}, // hsync end 2052 is no multiple of 8
        {abi::kPciDevMatroxG200EH3, 0, 1920, 1200, 60, false, 32, true},   {abi::kPciDevMatroxG200ER, 0, 1920, 1200, 60, true, 32, true},
        {abi::kPciDevMatroxG200EW3, 0, 1920, 1200, 60, false, 32, true},   {abi::kPciDevMatroxG200ER, 0, 1024, 768, 60, false, 24, false},
    };
    for (const Case& k : kCases) {
        const Chip c = {k.device, k.rev};
        fb::MgaDev& m = open_chip(c, 16u << 20, 16u << 20, {});
        g_where = "limits";
        check(fb::mga::mga_srv_attach(&m, 16u << 20), "limits: init");
        fb::modes::ModeTiming t;
        check(fb::modes::mode_dmt(k.w, k.h, k.hz, k.rb, t), "DMT %ux%u@%u", k.w, k.h, k.hz);
        const bool ok = fb::mga::mga_srv_mode_ok(&m, t, k.depth);
        check(ok == k.ok, "%s rev %u: %ux%u@%u%s at depth %u %s", m.srv->name, k.rev, k.w, k.h, k.hz, k.rb ? " RB" : "", k.depth, ok ? "taken" : "refused");
    }
    // timing in units of 8 pixels, no interlace, the memory
    fb::MgaDev& m = open_chip({abi::kPciDevMatroxG200EH, 0}, 2u << 20, 2u << 20, {});
    check(fb::mga::mga_srv_attach(&m, 2u << 20), "limits: 2 MiB init");
    fb::modes::ModeTiming t;
    (void)fb::modes::mode_dmt(1024, 768, 60, false, t);
    fb::modes::ModeTiming odd = t;
    odd.hsync_start += 4;
    fb::modes::ModeTiming il = t;
    il.flags |= fb::modes::kModeInterlace;
    check(!fb::mga::mga_srv_mode_ok(&m, odd, 16) && !fb::mga::mga_srv_mode_ok(&m, il, 16), "limits: timing");
    check(fb::mga::mga_srv_mode_ok(&m, t, 16) && !fb::mga::mga_srv_mode_ok(&m, t, 32), "limits: 1024x768 in 2 MiB at 16 bpp, not at 32");
    // 1920x1080 by CVT, whose timing the CRTC takes
    fb::MgaDev& eh = open_chip({abi::kPciDevMatroxG200EH, 0}, 16u << 20, 16u << 20, {});
    check(fb::mga::mga_srv_attach(&eh, 16u << 20) && eh.base.hw_set_mode(&eh.base, 1920, 1080, 16) && eh.mode.hsync_end % 8 == 0, "G200eH: 1920x1080 by CVT");
    check_mode(eh, "G200eH 1920x1080");
}

// The DDC lines of the G200 to G550: data on bit 1, clock on bit 3 of XGENIODATA (Linux, matroxfb, the X driver)
void test_ddc_g400() {
    g_where = "G400 DDC";
    g_disp = emu::Display{};
    g_disp.sync_bmc = false, g_disp.ddc_sda = 0x02, g_disp.ddc_scl = 0x08;
    g_disp.error = [](const std::string& s) { check(false, "display: %s (G400 DDC)", s.c_str()); };
    g_disp.ddc.edid = edid_with(kDtd1024);
    fb::MgaDev& m = fb::g_mga;
    m = fb::MgaDev{};
    m.mmio = 0x1000, m.chipset = fb::MgaChipset::kG400;
    i2c::BitBang ddc;
    fb::edid_ddc_init(ddc, &fb::mga::kMgaDdcOps, &m, "mga DDC");
    gpu::Vec<uint8_t> raw;
    check(fb::edid_read_all(ddc.ad, raw) && raw.size() == 128 && !memcmp(raw.data(), g_disp.ddc.edid.data(), 128), "G400: EDID through DDC (%zu bytes)", raw.size());
}

// The cursor of the MGA-1064 DAC as the display shows it: dark, light and transparent pixels in rows of three, pixel 0
// and 63 of each line included
void test_g_cursor() {
    for (const fb::MgaChipset chipset : {fb::MgaChipset::kG200, fb::MgaChipset::kG400, fb::MgaChipset::kG100}) {
        const char* what = chipset == fb::MgaChipset::kG200 ? "G200 cursor" : chipset == fb::MgaChipset::kG400 ? "G400 cursor" : "G100 cursor";
        g_where = what;
        g_disp = emu::Display{};
        g_disp.card.vram.assign(8u << 20, 0);
        g_disp.error = [](const std::string& s) { check(false, "display: %s (%s)", s.c_str(), g_where.c_str()); };
        fb::MgaDev& m = fb::g_mga;
        m = fb::MgaDev{};
        m.mmio = 0x1000, m.chipset = chipset;
        m.base.pixels = reinterpret_cast<volatile uint32_t*>(g_disp.card.vram.data()), m.base.vram_bytes = g_disp.card.vram.size();
        std::vector<uint32_t> img(64 * 64);
        for (uint32_t i = 0; i < 64 * 64; ++i) img[i] = i % 3 == 0 ? 0xff101010u : i % 3 == 1 ? 0xffe0e0e0u : 0x00ffffffu;
        check(fb::mga::mga_hw_cursor_set(&m.base, img.data(), 3, 5) && fb::mga::mga_hw_cursor_move(&m.base, 100, 50, true), "%s: set", what);
        check(g_disp.cursor_x() == 97 && g_disp.cursor_y() == 45, "%s: at %d,%d", what, g_disp.cursor_x(), g_disp.cursor_y());
        uint32_t wrong = 0, first = ~0u;
        for (uint32_t i = 0; i < 64 * 64; ++i) {
            const int c = g_disp.g_cursor(static_cast<int>(i % 64), static_cast<int>(i / 64));
            const bool ok = i % 3 == 2 ? c == -1 : c >= 0 && g_disp.g_cursor_col(c) == (i % 3 == 0 ? 0x000000u : 0xffffffu);
            if (!ok && !wrong++) first = i;
        }
        check(!wrong, "%s: %u pixels wrong, first at %u,%u", what, wrong, first % 64, first / 64);
        check(fb::mga::mga_hw_cursor_move(&m.base, 0, 0, false) && g_disp.g_cursor(0, 0) == -1, "%s: hidden", what);
    }
}

// The G100: the G200 DAC, pixel PLL and DDC in front of the Storm drawing engine without a plane mask
void test_g100() {
    for (const uint16_t dev : {abi::kPciDevMatroxG100_PCI, abi::kPciDevMatroxG100}) {
        const fb::mga::MgaChip* chip = fb::mga::mga_chip(dev);
        char what[48];
        snprintf(what, sizeof(what), "G100 %04x", dev);
        g_where = what;
        check(chip && chip->chipset == fb::MgaChipset::kG100 && chip->max_vram == (8u << 20) && chip->pitches, "%s: chip table", what);
        if (!chip) continue;
        g_disp = emu::Display{};
        g_disp.pll = MgaPll::kG200, g_disp.ddc_sda = 0x02, g_disp.ddc_scl = 0x08;
        g_disp.card.chip = emu::Card::kStorm, g_disp.card.g100 = true;
        for (const uint16_t* p = chip->pitches; *p; ++p) g_disp.card.lin_pitches.push_back(*p);
        g_disp.card.vram.assign(8u << 20, 0);
        g_disp.card.reg[0x1c1c / 4] = ~0u;
        g_disp.card.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
        g_disp.error = [](const std::string& s) { check(false, "display: %s (%s)", s.c_str(), g_where.c_str()); };
        g_disp.ddc.edid = edid_with(kDtd1024);
        g_disp.dac[0x44] = 0x15, g_disp.dac[0x45] = 0x28, g_disp.dac[0x46] = 0x01; // reset values of set A
        g_disp.dac[0x18] = kSentinel, g_disp.ecrt[6] = kSentinel;
        fb::MgaDev& m = fb::g_mga;
        m = fb::MgaDev{};
        m.mmio = 0x1000, m.info = chip, m.chipset = chip->chipset, m.device_id = dev;
        m.base.pixels = reinterpret_cast<volatile uint32_t*>(g_disp.card.vram.data()), m.base.vram_bytes = g_disp.card.vram.size();
        m.base.hw_fill_rect = fb::mga_hw_fill_rect, m.base.hw_blit_2d = fb::mga_hw_blit_2d, m.base.hw_blit_mono1bpp = fb::mga_hw_blit_mono1bpp;
        m.base.hw_wait_idle = fb::mga_wait_idle;
        check(fb::mga_g200_pll(&m) && fb::mga_g_dac(&m) && fb::mga_is_storm(&m) && !fb::mga_plane_mask(&m), "%s: G200 PLL and DAC, Storm engine", what);
        m.pll_ref = fb::mga::mga_g200_ref_khz(m.mmio);
        check(m.pll_ref == 27050, "%s: reference %u kHz", what, m.pll_ref);
        i2c::BitBang ddc;
        fb::edid_ddc_init(ddc, &fb::mga::kMgaDdcOps, &m, "mga DDC");
        gpu::Vec<uint8_t> raw;
        check(fb::edid_read_all(ddc.ad, raw) && raw.size() == 128 && !memcmp(raw.data(), g_disp.ddc.edid.data(), 128), "%s: EDID through DDC", what);
        check(fb::mga_hw_set_mode(&m.base, 1024, 768, 32), "%s: 1024x768", what);
        const emu::PllOut c = g_disp.clock(m.pll_ref);
        check(c.ok && std::fabs(c.hz - 65e6) <= 65e6 * 0.005, "%s: pixel clock %.0f Hz", what, c.hz);
        check(g_disp.dac[0x18] == 0x03 && g_disp.ecrt[6] == 0, "%s: XVREFCTRL %x, CRTCEXT6 %x", what, g_disp.dac[0x18], g_disp.ecrt[6]);
        check(m.base.width == 1024 && m.base.pitch == 4096 && m.cur_pitch_px == 1024, "%s: pitch", what);
        check_2d(m, what);
    }
}

} // namespace

// The TVP3026 PLL for every clock from 14 to 220 MHz: the closest setting of the X driver's ranges (65 - N to 25, 65 - M
// to 64) with the VCO from 110 to 220 MHz, refused beyond 2 %
void test_tvp_pll() {
    uint32_t bad = 0, refused = 0, over_half = 0;
    for (uint32_t khz = 14000; khz <= 220000; khz += 125) {
        double best = 1e30;
        for (int p = 0; p < 4; ++p)
            for (int nd = 3; nd <= 25; ++nd)
                for (int md = 3; md <= 64; ++md) {
                    const double vco = 8 * 14.31818e6 * md / nd;
                    if (vco >= 110e6 && vco <= 220e6) best = std::min(best, std::fabs(vco / (1 << p) - khz * 1e3));
                }
        uint8_t n, m, p;
        const bool ok = fb::mga::mga_tvp_pll(khz, n, m, p);
        refused += !ok;
        if (ok != (best <= khz * 20.0)) ++bad;
        if (!ok) continue;
        g_disp = emu::Display{};
        g_disp.tvp_pll[0][0] = n, g_disp.tvp_pll[0][1] = m, g_disp.tvp_pll[0][2] = p;
        const emu::Display::TvpClock c = g_disp.tvp_clock(0);
        bad += !c.ok || std::fabs(c.hz - khz * 1e3) > best + 2 || n < 40 || n > 62 || m < 1 || m > 62 || p > 3;
        over_half += std::fabs(c.hz - khz * 1e3) > khz * 5.0;
    }
    check(!bad, "TVP3026 PLL: %u bad", bad);
    // refresh counts at 50 MHz: the X driver's 12 on the 2064W; by the 2164W manual at most 1660 clocks, 33.2 us
    fb::MgaDev& d = fb::g_mga;
    d = fb::MgaDev{};
    d.chipset = fb::MgaChipset::kStorm2064;
    const uint32_t r2064 = fb::mga::mga_tvp_rfhcnt(&d, 50000);
    d.chipset = fb::MgaChipset::kStorm2164;
    const uint32_t r2164 = fb::mga::mga_tvp_rfhcnt(&d, 50000), c2164 = (r2164 >> 1) * 512 + (r2164 & 1) * 64 + 1;
    const uint32_t r2164_1 = r2164 + 1, c_next = (r2164_1 >> 1) * 512 + (r2164_1 & 1) * 64 + 1;
    check(r2064 == 12 && c2164 <= 1660 && c_next > 1660, "rfhcnt at 50 MHz: 2064W %u, 2164W %u", r2064, r2164);
    printf("  TVP3026 PLL: %u clocks refused, %u more than 0.5 %% off\n", refused, over_half);
}

struct TvpBoard {
    uint16_t device;
    uint32_t vram, bar;
    bool aliasing, bios_mclk;
};

// A Millennium: the memory in its aperture, a monitor, the memory clock a BIOS left or none
fb::MgaDev& open_tvp(const TvpBoard& b, const std::vector<uint8_t>& edid) {
    const fb::mga::MgaChip* chip = fb::mga::mga_chip(b.device);
    g_disp = emu::Display{};
    g_disp.card.chip = emu::Card::kStorm;
    for (const uint16_t* p = chip->pitches; *p; ++p) g_disp.card.lin_pitches.push_back(*p);
    g_disp.card.has_tmu = !(chip->flags & fb::mga::kMgaNoTmu);
    g_disp.card.vram.assign(b.vram, 0);
    g_disp.card.reg[0x1c1c / 4] = ~0u;
    g_disp.card.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    g_disp.error = [](const std::string& s) { check(false, "display: %s (%s)", s.c_str(), g_where.c_str()); };
    g_disp.tvp = true, g_disp.ddc_sda = 0x04, g_disp.ddc_scl = 0x10;
    g_disp.bar_bytes = b.bar, g_disp.aliasing = b.aliasing;
    g_disp.ddc.edid = edid;
    if (b.bios_mclk) g_disp.tvp_pll[1][0] = 0xc0 | 48, g_disp.tvp_pll[1][1] = 40, g_disp.tvp_pll[1][2] = 0xb0 | 2; // 168.4 MHz / 4
    g_disp.seq[0] = 3;
    fb::MgaDev& m = fb::g_mga;
    m = fb::MgaDev{};
    m.mmio = 0x1000, m.info = chip, m.chipset = chip->chipset, m.device_id = b.device;
    m.base.pixels = reinterpret_cast<volatile uint32_t*>(g_disp.card.vram.data());
    m.base.hw_fill_rect = fb::mga_hw_fill_rect, m.base.hw_blit_2d = fb::mga_hw_blit_2d, m.base.hw_blit_mono1bpp = fb::mga_hw_blit_mono1bpp;
    m.base.hw_set_scanout = fb::mga_hw_set_scanout, m.base.hw_wait_idle = fb::mga_wait_idle;
    m.base.vram_bytes = fb::mga::mga_probe_vram(&m, m.base.pixels, std::min<size_t>(b.bar, chip->max_vram));
    if (m.base.vram_bytes >= (2u << 20)) fb::mga::mga_tvp_init(&m);
    return m;
}

// What the TVP3026 and the CRTC hold for the mode: X driver registers by depth, both PLLs, offset, syncs, palette
void check_tvp_mode(const fb::MgaDev& m, const char* what) {
    const fb::modes::ModeTiming& t = m.mode;
    check_crtc(t, what);
    const emu::Display::TvpClock c = g_disp.tvp_clock(0);
    check(c.ok && std::fabs(c.hz - t.clock * 1e3) <= t.clock * 20.0 && t.clock <= m.info->max_pixclk && (g_disp.tvp_pll[0][0] & 0xc0) == 0xc0 &&
              (g_disp.tvp_pll[0][2] & 0xf0) == 0xb0,
          "%s: pixel clock %.0f Hz for %u kHz, VCO %.0f", what, c.hz, t.clock, c.vco);
    const uint32_t depth = m.base.depth(), bpp = depth == 15 ? 16u : depth, bus = m.interleave ? 64u : 32u;
    const uint32_t ln = 4u * bus / bpp, z = 2750u * ln * 1000u / static_cast<uint32_t>(c.hz / 1000); // mga_dac3026.c:366-475
    const uint8_t lp = static_cast<uint8_t>(0xf0u | (z <= 200 ? 0 : z <= 400 ? 1 : z <= 800 ? 2 : 3)), lq = static_cast<uint8_t>(z > 1600 ? z / 1600 : 0);
    check(g_disp.tvp_pll[2][0] == (0xc0 | (65 - ln)) && g_disp.tvp_pll[2][1] == 61 && g_disp.tvp_pll[2][2] == lp && g_disp.tvp_reg[0x39] == (0x38 | lq),
          "%s: loop PLL %02x %02x %02x, MEMPLLCTRL %02x", what, g_disp.tvp_pll[2][0], g_disp.tvp_pll[2][1], g_disp.tvp_pll[2][2], g_disp.tvp_reg[0x39]);
    const uint8_t* r = g_disp.tvp_reg;
    const int d = depth == 8 ? 0 : depth == 15 ? 1 : depth == 16 ? 2 : 3;
    static constexpr uint8_t kLatch[] = {0x06, 0x07, 0x07, 0x07}, kTrue[] = {0x80, 0x04, 0x05, 0x06}, kMux[] = {0x4b, 0x53, 0x53, 0x5b};
    static constexpr uint8_t kClk[] = {0x25, 0x15, 0x15, 0x05}, kMisc[] = {0x0c, 0x2c, 0x2c, 0x2c};
    bool keys = r[0x37] == 0 && r[0x38] == 0;
    for (int i = 0x30; i < 0x37; ++i) keys &= r[i] == 0xff;
    check(r[0x0f] == kLatch[d] && r[0x18] == kTrue[d] && r[0x19] == kMux[d] + (m.interleave ? 1 : 0) && r[0x1a] == kClk[d] && r[0x1e] == kMisc[d] && keys &&
              r[0x1c] == 0 && (r[0x06] & 0x03) == 0,
          "%s: TVP3026 %02x %02x %02x %02x %02x at depth %u", what, r[0x0f], r[0x18], r[0x19], r[0x1a], r[0x1e], depth);
    check((r[0x1d] & 1) == ((t.flags & fb::modes::kModePHSync) != 0) && ((r[0x1d] >> 1) & 1) == ((t.flags & fb::modes::kModePVSync) != 0) &&
              (g_disp.misc & 0xcc) == 0xcc,
          "%s: syncs XGENCTRL %02x MISC %02x", what, r[0x1d], g_disp.misc);
    const uint32_t shift = (depth == 8 ? 0u : depth <= 16 ? 1u : 2u) + (m.interleave ? 0u : 1u);
    const uint32_t offset = g_disp.crtc[0x13] | (g_disp.ecrt[0] >> 4 & 3u) << 8, pitch_px = m.base.pitch / (bpp / 8);
    const uint8_t viddelay = m.base.vram_bytes == (4u << 20) ? 0x00 : m.base.vram_bytes < (4u << 20) ? 0x08 : 0x10;
    bool listed = false;
    for (const uint16_t* p = m.info->pitches; *p; ++p) listed |= *p == pitch_px;
    check(listed && offset == pitch_px >> (4 - shift) && g_disp.ecrt[3] == (0x80 | ((1u << shift) - 1) | viddelay), "%s: pitch %u, offset %u, CRTCEXT3 %02x",
          what, pitch_px, offset, g_disp.ecrt[3]);
    check((g_disp.seq[0] & 3u) == 3u && !(g_disp.seq[1] & 0x20u) && g_disp.gfx[6] == 0x05, "%s: display on", what);
    bool lut = true;
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t v = fb::mga::mga_lut(depth == 8 ? 8 : 32, i);
        lut &= g_disp.pal[i * 3] == (v >> 16 & 255) && g_disp.pal[i * 3 + 1] == (v >> 8 & 255) && g_disp.pal[i * 3 + 2] == (v & 255);
    }
    check(lut && g_disp.palmask == 0xff, "%s: palette at depth %u", what, depth);
    check(!g_disp.tvp_pll_running, "%s: pixel PLL written while scanning", what);
}

void check_tvp_cursor(fb::MgaDev& m, const char* what) {
    std::vector<uint32_t> img(64 * 64, 0);
    for (uint32_t i = 0; i < 64 * 64; ++i) img[i] = i % 3 == 0 ? 0 : i % 3 == 1 ? 0xff000000u : 0xffffffffu;
    g_disp.cur_ram_outside_blank = 0;
    check(m.base.hw_cursor_set(&m.base, img.data(), 3, 5), "%s: cursor image", what);
    bool ram = true;
    for (uint32_t i = 0; i < 64 * 64; ++i) {
        const uint32_t bit = 7 - i % 8, p0 = g_disp.cur_ram[i / 8] >> bit & 1, p1 = g_disp.cur_ram[512 + i / 8] >> bit & 1;
        ram &= p0 == (i % 3 == 1) && p1 == (i % 3 == 2);
    }
    const bool cols = !g_disp.cur_col[1][0] && !g_disp.cur_col[1][1] && !g_disp.cur_col[1][2] && g_disp.cur_col[2][0] == 0xff && g_disp.cur_col[2][2] == 0xff;
    check(ram && cols && !g_disp.cur_ram_outside_blank && (g_disp.tvp_reg[0x06] & 0x0c) == 0, "%s: cursor RAM %d, colours %d, %u bytes outside blanking", what, ram,
          cols, g_disp.cur_ram_outside_blank);
    check(m.base.hw_cursor_move(&m.base, 100, 50, true) && g_disp.cursor_x() == 97 && g_disp.cursor_y() == 45 && (g_disp.tvp_reg[0x06] & 3) == 1,
          "%s: cursor at %d,%d, XCURCTRL %02x", what, g_disp.cursor_x(), g_disp.cursor_y(), g_disp.tvp_reg[0x06]);
    check(m.base.hw_cursor_move(&m.base, 0, 0, false) && (g_disp.tvp_reg[0x06] & 3) == 0, "%s: cursor hidden", what);
}

void test_tvp_board(const TvpBoard& b) {
    const fb::mga::MgaChip* chip = fb::mga::mga_chip(b.device);
    char what[96];
    snprintf(what, sizeof(what), "%s, %u MiB in %u MiB%s%s", chip->name, b.vram >> 20, b.bar >> 20, b.aliasing ? "" : " without aliasing",
             b.bios_mclk ? ", BIOS MCLK" : "");
    g_where = what;
    fb::MgaDev& m = open_tvp(b, edid_with(kDtd1024));
    const size_t want_vram = std::min<size_t>({b.vram, b.bar, chip->max_vram});
    check(m.base.vram_bytes == want_vram && m.interleave == (want_vram > (2u << 20)), "%s: video memory %zu, interleave %d", what, m.base.vram_bytes, m.interleave);
    check(m.base.edid_len == 128 && m.edid.valid, "%s: EDID through the TVP3026 GENIO lines", what);
    const emu::Display::TvpClock mc = g_disp.tvp_clock(1);
    if (b.bios_mclk) check(g_disp.tvp_pll[1][0] == (0xc0 | 48) && g_disp.tvp_pll[1][1] == 40 && m.mclk_khz == static_cast<uint32_t>(mc.hz / 1000), "%s: BIOS MCLK kept", what);
    else check(mc.ok && std::fabs(mc.hz - 50e6) <= 50e6 * 0.005 && m.mclk_khz == static_cast<uint32_t>(mc.hz / 1000), "%s: MCLK %.0f Hz", what, mc.hz);
    check(fb::mga::mga_first_mode(&m) && m.base.width == 1024 && m.base.height == 768 && m.base.depth() == (want_vram >= (4u << 20) ? 32u : 16u),
          "%s: first mode %ux%ux%u", what, m.base.width, m.base.height, m.base.depth());
    check(m.base.depths == (fb::kDepth8 | fb::kDepth15 | fb::kDepth16 | fb::kDepth32), "%s: depths", what);
    check_tvp_mode(m, what);
    check_tvp_cursor(m, what);
    gpu::Vec<abi::DrmModeInfo> list;
    m.base.hw_get_modes(&m.base, list);
    bool pref = false;
    for (size_t i = 0; i < list.size(); ++i) pref |= list[i].width == 1024 && list[i].height == 768 && (list[i].flags & abi::kDrmModeFlagPreferred);
    check(list.size() >= 1 && pref, "%s: %zu modes from EDID", what, list.size());
    m.edid = fb::modes::EdidInfo{}; // the sizes of a monitor without EDID at 60 Hz
    static constexpr uint32_t kSizes[][2] = {{640, 480}, {800, 600}, {1280, 960}, {1280, 1024}, {1600, 1200}};
    for (const uint32_t depth : {8u, 15u, 16u, 32u})
        for (const auto& wh : kSizes) {
            char w2[128];
            snprintf(w2, sizeof(w2), "%s, %ux%u at depth %u", what, wh[0], wh[1], depth);
            g_where = w2;
            fb::modes::ModeTiming t;
            check(fb::modes::mode_dmt(wh[0], wh[1], 60, false, t), "%s: DMT", w2);
            const bool want = size_t{wh[0]} * wh[1] * (depth == 8 ? 1 : depth <= 16 ? 2 : 4) <= want_vram && t.clock <= chip->max_pixclk;
            std::fill(g_disp.card.vram.begin(), g_disp.card.vram.end(), 0xcc);
            const bool ok = m.base.hw_set_mode(&m.base, wh[0], wh[1], depth);
            check(ok == want, "%s: mode set %d", w2, ok);
            if (!ok) continue;
            check(m.base.depth() == depth && m.base.width == wh[0], "%s: screen", w2);
            check_tvp_mode(m, w2);
            check_2d(m, w2);
            const uint32_t unit = m.interleave ? 8u : 4u, off = m.base.pitch * 10u;
            const bool flip = m.base.hw_set_scanout(&m.base, off, true);
            const uint32_t sa = g_disp.crtc[0x0d] | g_disp.crtc[0x0c] << 8 | (g_disp.ecrt[0] & 0x0fu) << 16;
            check(flip && sa * unit == off, "%s: scanout at %u, start address %u", w2, off, sa);
            check(!m.base.hw_set_scanout(&m.base, unit / 2u, false), "%s: scanout at %u refused", w2, unit / 2u);
            (void)m.base.hw_set_scanout(&m.base, 0, false);
        }
}

// Without DDC answer: 1024x768 and the sizes the board shows at its clock limit
void test_tvp_no_monitor() {
    for (const uint16_t dev : {abi::kPciDevMatrox2064W, abi::kPciDevMatrox2164W}) {
        const fb::mga::MgaChip* chip = fb::mga::mga_chip(dev);
        char what[64];
        snprintf(what, sizeof(what), "%s without monitor", chip->name);
        g_where = what;
        fb::MgaDev& m = open_tvp({dev, 8u << 20, dev == abi::kPciDevMatrox2064W ? 8u << 20 : 16u << 20, true, false}, {});
        check(!m.edid.valid && fb::mga::mga_first_mode(&m) && m.base.width == 1024 && m.base.height == 768, "%s: init", what);
        gpu::Vec<abi::DrmModeInfo> list;
        m.base.hw_get_modes(&m.base, list);
        bool pref = false, fit = true;
        for (size_t i = 0; i < list.size(); ++i) {
            pref |= list[i].width == 1024 && list[i].height == 768 && (list[i].flags & abi::kDrmModeFlagPreferred);
            fit &= list[i].clock_khz <= chip->max_pixclk && list[i].width <= 2048;
        }
        check(list.size() >= 8 && pref && fit, "%s: %zu modes", what, list.size());
    }
}

// The memory probe of the other chips: in steps of 2 MiB up to the aperture, with and without repeated memory
void test_probe_vram() {
    struct Case {
        fb::MgaChipset chipset;
        uint32_t vram, bar;
    };
    static constexpr Case kCases[] = {{fb::MgaChipset::kG200, 8u << 20, 16u << 20}, {fb::MgaChipset::kG200, 16u << 20, 16u << 20},
                                      {fb::MgaChipset::kG400, 32u << 20, 32u << 20}, {fb::MgaChipset::kG400, 16u << 20, 32u << 20},
                                      {fb::MgaChipset::kStorm1064, 2u << 20, 8u << 20}, {fb::MgaChipset::kStorm1064, 6u << 20, 8u << 20}};
    for (const Case& c : kCases)
        for (const bool aliasing : {true, false}) {
            g_disp = emu::Display{};
            g_disp.card.vram.assign(c.vram, 0);
            g_disp.bar_bytes = c.bar, g_disp.aliasing = aliasing;
            for (size_t i = 0; i < c.vram; i += 4096) g_disp.card.vram[i] = static_cast<uint8_t>(i >> 12);
            const std::vector<uint8_t> before = g_disp.card.vram;
            fb::MgaDev& m = fb::g_mga;
            m = fb::MgaDev{};
            m.mmio = 0x1000, m.chipset = c.chipset;
            const size_t got = fb::mga::mga_probe_vram(&m, g_disp.card.vram.data(), c.bar);
            check(got == c.vram && g_disp.card.vram == before, "memory probe: %u MiB in %u MiB%s: %zu, contents kept %d", c.vram >> 20, c.bar >> 20,
                  aliasing ? "" : " without aliasing", got, g_disp.card.vram == before);
        }
}

int main() {
    test_ddc_g400();
    test_g200_ref();
    test_g100();
    test_g_cursor();
    test_pll_linux();
    test_pll_dmt();
    test_pll_sweep();
    for (const Chip& c : kChips) test_chip(c);
    test_no_monitor();
    test_bmc_timeout();
    test_limits();
    test_tvp_pll();
    static constexpr TvpBoard kTvp[] = {
        {abi::kPciDevMatrox2064W, 2u << 20, 8u << 20, true, false},   {abi::kPciDevMatrox2064W, 4u << 20, 8u << 20, true, true},
        {abi::kPciDevMatrox2064W, 8u << 20, 8u << 20, false, false},  {abi::kPciDevMatrox2064W, 4u << 20, 16u << 20, false, false},
        {abi::kPciDevMatrox2164W, 4u << 20, 16u << 20, true, false},  {abi::kPciDevMatrox2164W, 8u << 20, 16u << 20, false, true},
        {abi::kPciDevMatrox2164W, 16u << 20, 16u << 20, true, false}, {abi::kPciDevMatrox2164W_AGP, 16u << 20, 32u << 20, false, false},
    };
    for (const TvpBoard& b : kTvp) test_tvp_board(b);
    test_tvp_no_monitor();
    test_probe_vram();
    printf("MGA SERVER TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
