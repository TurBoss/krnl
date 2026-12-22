// Host test of the S3 shared code: extended CRTC against the X drivers, the PLL search, the DDC port bits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// sh gpu/drivers/s3-common/test/run_s3_common.sh
#include "drivers/s3-common/s3_crtc.h"
#include "drivers/s3-common/s3_ddc.h"
#include "drivers/s3-common/s3_pll.h"
#include "drivers/common/test/ddc_eeprom.h"
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace usr { // the allocator of mode.cc and gpu::Vec
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

namespace i2c {
uint64_t g_now;
uint64_t now_us() { return g_now; }
void udelay(uint32_t us) { g_now += us; }
void msleep(abi::IoRing*, uint32_t ms) { g_now += ms * 1000ull; }
} // namespace i2c

namespace {

int g_fail;

void check(bool ok, const char* what, ...) {
    if (ok) return;
    va_list ap;
    va_start(ap, what);
    printf("FAIL ");
    vprintf(what, ap);
    printf("\n");
    va_end(ap);
    ++g_fail;
}

// VGA register file; CRB1 is the Savage4 serial port
struct Card {
    uint8_t cr[256] = {}, sr[256] = {}, idx_cr = 0, idx_sr = 0, misc = 0, port = 0;
    emu::DdcSlave edid;

    uint8_t port_in() const { return static_cast<uint8_t>((port & 0x13) | (edid.scl ? 4 : 0) | (edid.line_sda() ? 8 : 0)); }
    void port_out(uint8_t v) {
        port = v;
        const bool on = v & 0x10;
        edid.update(!on || (v & 1), !on || (v & 2));
    }
};

Card g_card;

uint8_t card_in(void*, uintptr_t a) {
    switch (a - fb::vga::kLegacyBase) {
    case fb::vga::kCrIdx + 1: return g_card.idx_cr == 0xb1 ? g_card.port_in() : g_card.cr[g_card.idx_cr];
    case fb::vga::kSrIdx + 1: return g_card.sr[g_card.idx_sr];
    case fb::vga::kMiscR: return g_card.misc;
    default: return 0;
    }
}

void card_out(void*, uintptr_t a, uint8_t v) {
    switch (a - fb::vga::kLegacyBase) {
    case fb::vga::kCrIdx: g_card.idx_cr = v; break;
    case fb::vga::kCrIdx + 1:
        if (g_card.idx_cr == 0xb1) g_card.port_out(v);
        else g_card.cr[g_card.idx_cr] = v;
        break;
    case fb::vga::kSrIdx: g_card.idx_sr = v; break;
    case fb::vga::kSrIdx + 1: g_card.sr[g_card.idx_sr] = v; break;
    case fb::vga::kMiscW: g_card.misc = v; break;
    default: break;
    }
}

fb::vga::Io card_io() {
    fb::vga::Io io;
    io.base = fb::vga::kLegacyBase, io.in = card_in, io.out = card_out;
    return io;
}

// CR3B/CR3C, CR5D bits 0, 1, 4, 6 and CR5E bits 0, 1, 4 as SavageModeInit and S3VModeInit compute them
void ddx_ext(const fb::modes::ModeTiming& m, const fb::vga::Crtc& c, uint8_t& cr3b, uint8_t& cr3c, uint8_t& cr5d, uint8_t& cr5e) {
    int i = ((((m.htotal >> 3) - 5) & 0x100) >> 8) | ((((m.hdisplay >> 3) - 1) & 0x100) >> 7) | ((m.hsync_start & 0x800) >> 7);
    const int crtc0 = c.r[0], crtc4 = c.r[4];
    int j = (crtc0 + ((i & 0x01) << 8) + crtc4 + ((i & 0x10) << 4) + 1) / 2;
    if (j - (crtc4 + ((i & 0x10) << 4)) < 4) {
        if (crtc4 + ((i & 0x10) << 4) + 4 <= crtc0 + ((i & 0x01) << 8)) j = crtc4 + ((i & 0x10) << 4) + 4;
        else j = crtc0 + ((i & 0x01) << 8) + 1;
    }
    cr3b = static_cast<uint8_t>(j & 0xff);
    i |= (j & 0x100) >> 2;
    cr3c = static_cast<uint8_t>((crtc0 + ((i & 0x01) << 8)) / 2);
    cr5d = static_cast<uint8_t>(i);
    cr5e = static_cast<uint8_t>((((m.vtotal - 2) & 0x400) >> 10) | (((m.vdisplay - 1) & 0x400) >> 9) | ((m.vsync_start & 0x400) >> 6) | 0x40);
}

void crtc_modes() {
    struct M {
        uint32_t w, h, hz;
        bool rb, cvt;
    };
    static constexpr M kModes[] = {{640, 480, 60, false, false},  {800, 600, 60, false, false},   {1024, 768, 60, false, false},
                                   {1024, 768, 85, false, false}, {1280, 1024, 60, false, false}, {1600, 1200, 60, false, false},
                                   {1920, 1440, 60, false, false}, {1920, 1200, 60, true, false}, {1920, 2160, 30, false, true},
                                   {2048, 1536, 60, false, true}};
    uint32_t wide_h = 0, tall_v = 0;
    for (const M& t : kModes) {
        fb::modes::ModeTiming m;
        if (!(t.cvt ? fb::modes::mode_cvt(t.w, t.h, t.hz, t.rb, m) : fb::modes::mode_dmt(t.w, t.h, t.hz, t.rb, m))) {
            check(false, "%ux%u@%u: no timing", t.w, t.h, t.hz);
            continue;
        }
        const uint32_t pitch = (t.w * 2 + 127) & ~127u;
        fb::s3::ExtCrtc e;
        if (!fb::s3::ext_crtc(m, pitch, t.w * 2, e)) {
            check(m.vtotal - 2u > 0x7ffu, "%ux%u@%u refused", t.w, t.h, t.hz); // beyond the 11 vertical bits
            continue;
        }
        uint8_t cr3b, cr3c, cr5d, cr5e;
        ddx_ext(m, e.vga, cr3b, cr3c, cr5d, cr5e);
        wide_h += (e.cr5d & 1) != 0, tall_v += (e.cr5e & 1) != 0;
        check(e.cr3b == cr3b && e.cr3c == cr3c, "%ux%u: CR3B/CR3C %02x %02x, X drivers %02x %02x", t.w, t.h, e.cr3b, e.cr3c, cr3b, cr3c);
        check((e.cr5d & 0x53) == (cr5d & 0x53), "%ux%u: CR5D %02x, X drivers %02x", t.w, t.h, e.cr5d, cr5d);
        check((e.cr5e & 0x53) == (cr5e & 0x53), "%ux%u: CR5E %02x, X drivers %02x", t.w, t.h, e.cr5e, cr5e);
        const auto& c = e.vga; // the bits the X drivers approximate, as RE046-B defines them
        check(((e.cr5d >> 2) & 1u) == ((c.hblank_start >> 8) & 1u) && ((e.cr5d >> 3) & 1u) == (c.hblank_end - c.hblank_start > 64u) &&
                  ((e.cr5d >> 5) & 1u) == (c.hsync_end - c.hsync_start > 32u) && ((e.cr5e >> 2) & 1u) == ((c.vblank_start >> 10) & 1u),
              "%ux%u: blank and sync extension bits %02x %02x", t.w, t.h, e.cr5d, e.cr5e);
        check(e.vga.r[0x13] == static_cast<uint8_t>(pitch / 8) && e.cr51 == ((pitch / 8 >> 8) << 4), "%ux%u: offset", t.w, t.h);
        const uint32_t l1 = t.w * 2 / 8 - 1;
        check(e.cr91 == (l1 & 0xff) && e.cr90 == (0x80 | l1 >> 8), "%ux%u: fetch length %02x%02x", t.w, t.h, e.cr90, e.cr91);
        check((e.vga.misc & 0x0c) == 0x0c, "%ux%u: clock select", t.w, t.h);
    }
    check(wide_h && tall_v, "modes with horizontal bit 8 (%u) and vertical bit 10 (%u)", wide_h, tall_v);
    fb::modes::ModeTiming m;
    fb::s3::ExtCrtc e;
    fb::modes::mode_dmt(1024, 768, 60, false, m);
    check(!fb::s3::ext_crtc(m, 2052, 2048, e) && !fb::s3::ext_crtc(m, fb::s3::kMaxPitch + 8, 2048, e), "odd and oversized pitches refused");
    m.flags |= fb::modes::kModeInterlace;
    check(!fb::s3::ext_crtc(m, 2048, 2048, e), "interlace refused");
    m.flags &= static_cast<uint16_t>(~fb::modes::kModeInterlace);

    // Written: the protection bit only after CR00-CR07, the extension registers, the start address
    g_card.cr[0x51] = 0x0f, g_card.cr[0x69] = 0x80, g_card.cr[0x38] = 0x11, g_card.cr[0x39] = 0x22, g_card.sr[0x08] = 0x33;
    check(fb::s3::ext_crtc(m, 2048, 2048, e), "1024x768");
    const auto io = card_io();
    const auto lock = fb::s3::unlock_ext(io);
    check(g_card.cr[0x38] == 0x48 && g_card.cr[0x39] == 0xa5 && g_card.sr[0x08] == 0x06, "extension registers unlocked");
    fb::s3::write_ext_crtc(io, e, true);
    fb::s3::set_start(io, 0x123458u);
    check(!memcmp(g_card.cr, e.vga.r, 0x0c) && g_card.cr[0x11] == e.vga.r[0x11] && g_card.cr[0x5d] == e.cr5d && g_card.cr[0x5e] == e.cr5e &&
              g_card.cr[0x3b] == e.cr3b && g_card.cr[0x51] == 0x10 && g_card.cr[0x91] == 0xff && g_card.cr[0x90] == 0x80 && g_card.misc == e.vga.misc,
          "CRTC written");
    check(g_card.cr[0x0d] == 0x16 && g_card.cr[0x0c] == 0x8d && g_card.cr[0x69] == 0x84, "start address %02x%02x%02x", g_card.cr[0x69], g_card.cr[0x0c],
          g_card.cr[0x0d]);
    fb::s3::relock_ext(io, lock);
    check(g_card.cr[0x38] == 0x11 && g_card.cr[0x39] == 0x22 && g_card.sr[0x08] == 0x33, "extension locks restored");
}

// The double-precision search of S3VCommonCalcClock and SavageCalcClock
bool ddx_pll(long freq, const fb::s3::PllLimits& l, uint32_t& mo, uint32_t& no, uint32_t& ro) {
    const double base = 14.31818;
    const double ffreq = freq / 1000.0 / base, fmin = l.vco_min_khz / 1000.0 / base, fmax = l.vco_max_khz / 1000.0 / base;
    if (ffreq < fmin / (1 << l.max_r) || ffreq > fmax / (1 << l.min_r)) return false;
    double best = ffreq;
    bool found = false;
    for (uint32_t n2 = l.min_r; n2 <= l.max_r; ++n2)
        for (uint32_t n1 = l.min_n + 2; n1 <= l.max_n + 2; ++n1) {
            const uint32_t m = static_cast<uint32_t>(ffreq * n1 * (1 << n2) + 0.5);
            if (m < l.min_m + 2 || m > l.max_m + 2) continue;
            const double div = static_cast<double>(m) / n1;
            if (div < fmin || div > fmax) continue;
            const double diff = std::fabs(ffreq - div / (1 << n2));
            if (diff < best) best = diff, mo = m - 2, no = n1 - 2, ro = n2, found = true;
        }
    return found;
}

void plls() {
    struct L {
        const char* name;
        const fb::s3::PllLimits& l;
    };
    const L kLimits[] = {{"ViRGE", fb::s3::kPllVirge}, {"VX", fb::s3::kPllVirgeVx}, {"GX2", fb::s3::kPllVirgeGx2},
                         {"Trio3D", fb::s3::kPllTrio3d}, {"Savage", fb::s3::kPllSavage}};
    uint32_t same = 0, total = 0;
    for (const L& t : kLimits)
        for (uint32_t khz = 20000; khz <= 250000; khz += 137) {
            fb::s3::Pll p;
            uint32_t m = 0, n = 0, r = 0;
            const bool ddx = ddx_pll(khz, t.l, m, n, r), ok = fb::s3::pll_calc(khz, t.l, p);
            if (!ddx) {
                check(!ok, "%s %u kHz: outside of the X driver range", t.name, khz);
                continue;
            }
            ++total;
            if (!ok) {
                check(false, "%s %u kHz: no setting, X driver %u/%u/%u", t.name, khz, m, n, r);
                continue;
            }
            const double want = 14318.18 * (m + 2) / (n + 2) / (1 << r), got = 14318.18 * (p.m + 2) / (p.n + 2) / (1 << p.r);
            same += p.m == m && p.n == n && p.r == r;
            // Ties may resolve to another setting of the same error, never to a worse one
            check(std::fabs(got - khz) <= std::fabs(want - khz) + 0.01 && std::abs(static_cast<int>(p.khz) - static_cast<int>(got + 0.5)) <= 1,
                  "%s %u kHz: %u/%u/%u gives %.1f, X driver %u/%u/%u %.1f", t.name, khz, p.m, p.n, p.r, got, m, n, r, want);
        }
    check(same * 100 >= total * 99, "PLL settings equal to the X drivers: %u of %u", same, total);
    printf("PLL: %u of %u clocks with the settings of the X drivers\n", same, total);
    fb::s3::Pll p;
    check(fb::s3::pll_calc(65000, fb::s3::kPllSavage, p) && std::abs(static_cast<int>(p.khz) - 65000) < 100, "65 MHz on the Savage: %u", p.khz);
    check(!fb::s3::pll_calc(600000, fb::s3::kPllSavage, p) && !fb::s3::pll_calc(1000, fb::s3::kPllVirge, p), "out of range clocks refused");
}

void ddc() {
    std::vector<uint8_t>& mem = g_card.edid.edid;
    mem.resize(256);
    for (int i = 0; i < 256; ++i) mem[i] = static_cast<uint8_t>(i * 7 + 3);
    static constexpr uint8_t kHdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    memcpy(mem.data(), kHdr, 8);
    mem[126] = 1;
    g_card.port = 0x03;
    const auto io = card_io();
    fb::s3::Ddc d;
    d.io = &io, d.cr = 0xb1;
    gpu::Vec<uint8_t> out;
    const bool ok = fb::s3::ddc_read_edid(d, out, "test DDC");
    check(ok && out.size() == 256 && !memcmp(out.data(), mem.data(), 256), "EDID over CRB1: %zu bytes", out.size());
    check(g_card.port == 0x0f, "serial port restored: %02x", g_card.port);
    mem[1] = 0; // no header: the base block alone does not count
    check(!fb::s3::ddc_read_edid(d, out, "test DDC"), "EDID without header refused");
}

} // namespace

int main() {
    crtc_modes();
    plls();
    ddc();
    printf("S3 COMMON TEST %s\n", g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
