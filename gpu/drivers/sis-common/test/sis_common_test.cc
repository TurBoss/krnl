// Host test of the SiS shared pieces: VCLK, CRT1 values against the vendor tables, mode set, DDC lines, 2D lists
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// g++ -O2 -g -std=c++20 -Wall -Wextra -fsanitize=address,undefined -Igpu -Ii2c -Iinclude -Iuser gpu/drivers/sis-common/test/sis_common_test.cc gpu/drivers/sis-common/sis.cc gpu/drivers/common/mode.cc -o objs/sis_common_test
#include "drivers/sis-common/sis.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace usr { // the allocator of mode.cc
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

using namespace fb;

namespace {

int g_fail = 0;
void check(bool ok, const char* what, long got = 0, long want = 0) {
    if (ok) return;
    ++g_fail;
    std::printf("FAIL %s: got 0x%lx want 0x%lx\n", what, got, want);
}

// Relocated VGA port file: SR/CR/GR/attribute arrays, DAC, misc, the SR05 password and SR11 DDC lines
struct Ports {
    uint8_t sr[256]{}, cr[256]{}, gr[256]{}, ar[32]{}, dac[256 * 3]{}, misc = 0;
    uint8_t sr_i = 0, cr_i = 0, gr_i = 0, ar_i = 0, dac_i = 0, dac_c = 0;
    bool ar_flip = false, unlocked = false, retrace = false;
    bool sda_in = true; // what the monitor drives
    uint32_t writes = 0;
};

uint8_t port_in(void* ctx, uintptr_t a) {
    auto& p = *static_cast<Ports*>(ctx);
    switch (a - 0x1040) {
    case vga::kSrIdx + 1:
        if (p.sr_i == 0x05) return p.unlocked ? sis::kUnlocked : 0x21;
        if (p.sr_i == 0x11) return static_cast<uint8_t>((p.sr[0x11] & ~2u) | ((p.sr[0x11] & 2u) && p.sda_in ? 2u : 0u));
        return p.unlocked ? p.sr[p.sr_i] : 0;
    case vga::kCrIdx + 1: return p.cr[p.cr_i];
    case vga::kGrIdx + 1: return p.gr[p.gr_i];
    case vga::kAttrR: return p.ar[p.ar_i & 0x1f];
    case vga::kMiscR: return p.misc;
    case vga::kInStat:
        p.ar_flip = false;
        p.retrace = !p.retrace;
        return p.retrace ? 8 : 0;
    }
    return 0xff;
}

void port_out(void* ctx, uintptr_t a, uint8_t v) {
    auto& p = *static_cast<Ports*>(ctx);
    ++p.writes;
    switch (a - 0x1040) {
    case vga::kSrIdx: p.sr_i = v; break;
    case vga::kSrIdx + 1:
        if (p.sr_i == 0x05) p.unlocked = v == sis::kUnlockKey;
        else if (p.unlocked) p.sr[p.sr_i] = v;
        break;
    case vga::kCrIdx: p.cr_i = v; break;
    case vga::kCrIdx + 1:
        if (p.cr_i <= 7 && (p.cr[0x11] & 0x80)) break; // CR0-7 protected
        p.cr[p.cr_i] = v;
        break;
    case vga::kGrIdx: p.gr_i = v; break;
    case vga::kGrIdx + 1: p.gr[p.gr_i] = v; break;
    case vga::kAttr:
        if (!p.ar_flip) p.ar_i = v;
        else p.ar[p.ar_i & 0x1f] = v;
        p.ar_flip = !p.ar_flip;
        break;
    case vga::kMiscW: p.misc = v; break;
    case vga::kDacWIdx: p.dac_i = v, p.dac_c = 0; break;
    case vga::kDacData:
        p.dac[p.dac_i * 3 + p.dac_c] = v;
        if (++p.dac_c == 3) p.dac_c = 0, ++p.dac_i;
        break;
    }
}

vga::Io io_for(Ports& p) {
    vga::Io io;
    io.ctx = &p, io.base = 0x1000 + sis::kRelIo3c0, io.in = port_in, io.out = port_out;
    return io;
}

void test_vclk() {
    for (uint32_t khz : {25175u, 31500u, 40000u, 49500u, 65000u, 78750u, 108000u, 135000u, 157500u, 229500u}) {
        sis::Vclk v;
        const bool ok = sis::vclk_compute(khz, v);
        const long err = static_cast<long>(v.khz) - static_cast<long>(khz);
        check(ok && (err < 0 ? -err : err) * 200 <= static_cast<long>(khz), "vclk within 0.5%", v.khz, khz);
        // Rule a: VCO between 125 and 250 MHz
        const double vco = 14.318 * v.n / v.dn; // before the divider and post scaler
        check(vco >= 120.0 && vco <= 251.0, "vclk VCO range", static_cast<long>(vco), khz / 1000);
        check(v.scale >= 1 && v.scale <= 4 && v.dn >= 2 && v.dn <= 32 && v.n >= 1 && v.n <= 128, "vclk fields");
    }
    sis::Vclk v;
    check(!sis::vclk_compute(18000, v) && !sis::vclk_compute(260000, v), "vclk range refused");
    // 25.175 MHz: x = 25.175 * 8 = 201.4 MHz VCO, post scaler 8 = 4 with SR2C bit 7
    sis::vclk_compute(25175, v);
    check(v.sbit && v.scale == 4 && v.div == 1, "vclk 25.175 post scaler", v.scale, 4);
    check((sis::vclk_den(v, true) & 0xe0) == 0xe0 && (sis::vclk_den(v, false) & 0x80) == 0, "vclk post scaler encoding");
}

modes::ModeTiming dmt(uint32_t w, uint32_t h, uint32_t hz) {
    modes::ModeTiming m;
    if (!modes::mode_dmt(w, h, hz, false, m)) std::printf("FAIL no DMT %ux%u@%u\n", w, h, hz), ++g_fail;
    return m;
}

void test_crt1() {
    // 300vtbl.h SiS300_CRT1Table entry 0x05, "corrected 640x480-60": CR0-7, CR10-12, CR16, SR0A-0C
    const auto m = dmt(640, 480, 60);
    sis::Crt1 c;
    check(sis::crt1_compute(sis::Gen::k300, m, 16, 1280, c), "crt1 640x480 300");
    static constexpr uint8_t kCr[8] = {0x5f, 0x4f, 0x4f, 0x83, 0x55, 0x81, 0x0b, 0x3e};
    for (int i = 0; i < 8; ++i) check(c.cr[i] == kCr[i], "crt1 640x480 CR00-07", c.cr[i], kCr[i]);
    check(c.cr[0x10] == 0xe9 && (c.cr[0x11] & 0x0f) == 0x0b && c.cr[0x12] == 0xdf && c.cr[0x16] == 0x0c, "crt1 640x480 CR10-16");
    check(c.sr0a == 0x00 && c.sr0b == 0x00 && c.sr0c == 0x05, "crt1 640x480 SR0A-0C", c.sr0c, 0x05);
    check(c.offset == 160 && c.cr[0x13] == 160 && c.sr0e == 0x40 && c.sr10 == 0x15 + 0x0, "crt1 640x480 offset/fetch", c.sr10, 0x15);
    check((c.misc & 0xc0) == 0xc0 && (c.misc & 0x0c) == 0x0c, "crt1 640x480 negative syncs, VCLK select", c.misc, 0xef);
    check(c.sr06 == 0x0a, "crt1 16 bpp SR06", c.sr06, 0x0a);

    // 1280x1024: horizontal fields past 8 bits go to SR0B
    const auto big = dmt(1280, 1024, 60);
    check(sis::crt1_compute(sis::Gen::k315, big, 32, 5120, c), "crt1 1280x1024 315");
    check(c.sr0b == ((((big.htotal >> 3) - 5) >> 8 & 3) | ((big.hdisplay / 8 - 1) >> 8 & 3) << 2 |
                     (((big.hsync_start >> 3) + 3) >> 8 & 3) << 6 | ((big.hdisplay / 8 - 1) >> 8 & 3) << 4),
          "crt1 1280x1024 SR0B", c.sr0b);
    check((c.sr0e & 0x0f) == (5120 / 8) >> 8 && c.cr[0x13] == ((5120 / 8) & 0xff), "crt1 1280x1024 offset high bits", c.sr0e);
    // vtotal - 2 = 1064 and vsync start - 1 = 1024 have bit 10 set, vdisplay - 1 = 1023 bits 8 and 9
    check(c.sr0a == 0x09 && c.cr[0x07] == 0x5a, "crt1 1280x1024 vertical overflow", c.sr0a, 0x09);
    // The 6326 takes the vgaHW fixsync convention: sync start - 1 and no 32 bpp scanout
    check(sis::crt1_compute(sis::Gen::k6326, m, 16, 1280, c) && c.cr[0x04] == 656 / 8 - 1 && c.cr[0x10] == 0xe9,
          "crt1 6326 sync convention", c.cr[0x04], 656 / 8 - 1);
    check(c.sr0a == ((1280 / 8) & 0xf00) >> 4 && c.sr12 == 0x10, "crt1 6326 overflow (hblank end bit 6)", c.sr12, 0x10);
    check(!sis::crt1_compute(sis::Gen::k6326, m, 32, 2560, c) && !sis::crt1_compute(sis::Gen::k300, m, 24, 1920, c),
          "crt1 unsupported depths refused");
}

void test_mode_set() {
    for (const sis::Gen g : {sis::Gen::k300, sis::Gen::k315}) {
        Ports p;
        const vga::Io io = io_for(p);
        p.cr[0x11] = 0x80; // protected like after the BIOS
        p.cr[0x31] = 0x40;
        check(sis::unlock(io), "unlock");
        const auto m = dmt(1024, 768, 60);
        check(sis::crt1_set_mode(io, g, m, 32, 4096), "crt1_set_mode");
        sis::Crt1 c;
        sis::crt1_compute(g, m, 32, 4096, c);
        for (int i = 0; i <= 7; ++i) check(p.cr[i] == c.cr[i], "mode set CR00-07 past the protection", p.cr[i], c.cr[i]);
        check(p.sr[0x0b] == c.sr0b && p.sr[0x0a] == c.sr0a && p.sr[0x0e] == c.sr0e, "mode set overflow", p.sr[0x0e], c.sr0e);
        check((p.sr[0x06] & 0x3f) == 0x12 && (p.sr[0x01] & 0x20) == 0, "mode set depth, display on", p.sr[0x06]);
        sis::Vclk v;
        sis::vclk_compute(m.clock, v);
        check(p.sr[0x2b] == sis::vclk_num(v) && p.sr[0x2c] == sis::vclk_den(v, true), "mode set VCLK", p.sr[0x2c]);
        check(p.sr[0x2d] == (g == sis::Gen::k315 ? 0x01 : 0x80), "mode set SR2D", p.sr[0x2d]);
        check(!(p.sr[0x07] & 0x04) && p.dac[255 * 3] == 0, "direct colour bypasses the LUT", p.sr[0x07]);
        check(sis::crt1_set_mode(io, g, m, 8, 1024), "crt1_set_mode 8 bpp");
        check(p.dac[0xe0 * 3] == 63 && p.dac[0xe0 * 3 + 1] == 0 && p.dac[0x1c * 3 + 1] == 63 && p.dac[0x03 * 3 + 2] == 63 &&
                  p.dac[0x24 * 3] == 9, "RGB332 palette, 6 bit", p.dac[0x24 * 3], 9);
        if (g == sis::Gen::k315) check(p.sr[0x08] == 0x34 && (p.sr[0x3d] & 1) && p.cr[0x52] == 0x2c, "315 FIFO and CR52");
        else check((p.sr[0x08] & 0x0f) == 0x0f && p.sr[0x3b] == 0x09 && (p.sr[0x0f] & 0x40), "300 FIFO", p.sr[0x08]);
        sis::crt1_set_start(io, g, 0x123450);
        check(p.cr[0x0d] == 0x14 && p.cr[0x0c] == 0x8d && p.sr[0x0d] == 0x04, "scanout start in dwords", p.cr[0x0c], 0x8d);
    }
    Ports p;
    const vga::Io io = io_for(p);
    sis::unlock(io);
    p.sr[0x27] = 0xc0;
    sis::crt1_set_start(io, sis::Gen::k6326, 0x123450);
    check(p.sr[0x27] == 0xc4, "6326 scanout start bits 19:16 in SR27", p.sr[0x27], 0xc4);
    check(!sis::crt1_set_mode(io, sis::Gen::k6326, dmt(640, 480, 60), 16, 1280), "6326 not set by the 300/315 path");
    p.sr[0x07] = 0x04;
    sis::dac_load(io, sis::Gen::k6326, 16);
    check(!(p.sr[0x07] & 0x04) && p.dac[200 * 3 + 1] == 200, "6326 direct colour: 8 bit identity LUT", p.dac[200 * 3 + 1], 200);
    sis::dac_load(io, sis::Gen::k6326, 8);
    check((p.sr[0x07] & 0x04) && p.dac[0xff * 3] == 63, "6326 8 bpp: 6 bit palette", p.sr[0x07]);
}

void test_ddc() {
    Ports p;
    vga::Io io = io_for(p);
    sis::unlock(io);
    p.sr[0x11] = 0xf0; // power bits must stay
    sis::kDdcOps.set_lines(&io, false, true);
    check(p.sr[0x11] == 0xf1 && !sis::kDdcOps.get_sda(&io) && sis::kDdcOps.get_scl(&io), "DDC SDA low", p.sr[0x11], 0xf1);
    sis::kDdcOps.set_lines(&io, true, true);
    p.sda_in = false;
    check(!sis::kDdcOps.get_sda(&io), "DDC monitor pulls SDA");
    p.sda_in = true;
    check(sis::kDdcOps.get_sda(&io) && p.sr[0x11] == 0xf3, "DDC released", p.sr[0x11], 0xf3);
}

uint32_t find(const sis::Op2d& o, uint32_t reg) {
    for (uint32_t i = 0; i < o.n; ++i)
        if (o.reg[i] == reg) return o.val[i];
    return 0xdeadbeef;
}

void test_2d() {
    sis::Op2d o;
    const sis::Surf2d fb{0x10000, 4096, 4};
    check(sis::op2d_fill(sis::Gen::k300, fb, 10, 20, 30, 40, 0xff00ff, o), "300 fill");
    check(o.reg[o.n - 1] == sis::k2dFire300 && find(o, sis::k2dSrcPitch) == 0xc0000000u &&
          find(o, sis::k2dCommand) == (sis::k2dRopPat | sis::k2dXInc | sis::k2dYInc) && find(o, sis::k2dDstXY) == (10u << 16 | 20) &&
          find(o, sis::k2dDstPitch) == (0xffff0000u | 4096) && find(o, sis::k2dRect) == (40u << 16 | 30),
          "300 fill registers (sis_pkt_fill)");
    check(sis::op2d_fill(sis::Gen::k315, fb, 10, 20, 30, 40, 0xff00ff, o), "315 fill");
    check(find(o, sis::k2dCommand) == (0x20000u | sis::k2dRopPat) && find(o, sis::k2dDstAddr) == 0x10000u + 20 * 4096 &&
              find(o, sis::k2dDstXY) == 10u << 16 && find(o, sis::k2dDstPitch) == (0xfffu << 16 | 4096) && find(o, sis::k2dFire300) == 0xdeadbeef,
          "315 fill registers, rows rebased (sis315_kpkt_fill)");
    // 300: rows past 4096 move into the base at 16 byte aligned rows
    const sis::Surf2d tall{0, 1288, 2};
    check(sis::op2d_fill(sis::Gen::k300, tall, 0, 4093, 8, 8, 0, o) && find(o, sis::k2dDstAddr) == 4092u * 1288 &&
              find(o, sis::k2dDstXY) == 1,
          "300 rebase past 4096 rows", find(o, sis::k2dDstAddr), 4092u * 1288);
    // Overlapping copy down runs bottom up on the 300, the 315 picks the direction itself
    check(sis::op2d_copy(sis::Gen::k300, fb, 0, 0, fb, 0, 4, 16, 16, o), "300 overlap copy");
    check(!(find(o, sis::k2dCommand) & sis::k2dYInc) && find(o, sis::k2dSrcXY) == 15 && find(o, sis::k2dDstXY) == 19,
          "300 overlap copy bottom up", find(o, sis::k2dDstXY), 19);
    check(sis::op2d_copy(sis::Gen::k300, fb, 0, 4, fb, 8, 4, 16, 16, o) && !(find(o, sis::k2dCommand) & sis::k2dXInc) &&
              find(o, sis::k2dSrcXY) == (15u << 16 | 4),
          "300 overlap copy right to left");
    check(sis::op2d_copy(sis::Gen::k315, fb, 0, 100, fb, 0, 104, 16, 16, o) && find(o, sis::k2dSrcAddr) == find(o, sis::k2dDstAddr) &&
              find(o, sis::k2dSrcXY) == 0 && find(o, sis::k2dDstXY) == 4 && find(o, sis::k2dSrcAddr) == 0x10000u + 100 * 4096,
          "315 overlap copy on one base (sis315_kpkt_blit)");
    // Refusals: 6326 (other engine), misaligned base, too wide, cpp mismatch
    check(!sis::op2d_fill(sis::Gen::k6326, fb, 0, 0, 1, 1, 0, o) && !sis::op2d_fill(sis::Gen::k300, {8, 4096, 4}, 0, 0, 1, 1, 0, o) &&
              !sis::op2d_fill(sis::Gen::k300, fb, 4000, 0, 200, 1, 0, o) &&
              !sis::op2d_copy(sis::Gen::k315, fb, 0, 0, {0x20000, 4096, 2}, 0, 0, 1, 1, o),
          "2D refusals");
}

} // namespace

int main() {
    test_vclk();
    test_crt1();
    test_mode_set();
    test_ddc();
    test_2d();
    std::printf("%s: sis-common\n", g_fail ? "FAIL" : "ok");
    return g_fail ? 1 : 0;
}
