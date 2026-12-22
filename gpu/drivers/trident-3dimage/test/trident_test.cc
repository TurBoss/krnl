// Host test of the Trident 3DImage driver against a model of the card: PLL, DDC, mode setting at every depth, the FIFO
// room checks of both chips, 2D fills and copies, flips and lockups
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/trident-3dimage/driver.cc"
#include "drivers/trident-3dimage/trident_display.cc"
#include "drivers/trident-3dimage/trident_2d.cc"
namespace fb { using namespace trident; }
#include "drivers/trident-3dimage/test/emu.h"
#include "drivers/common/test/fixed_driver.h"
#include "drivers/common/vga_crtc.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;
static bool g_stuck = false; // the engine stays busy until CR3A bit 2 is pulsed

namespace fb::trident {
uint32_t r32(uintptr_t mmio, uintptr_t off) {
    if (mmio != g_tr.mmio) return check(false, "register BAR %lx", static_cast<unsigned long>(mmio)), 0u;
    if (g_stuck && off == kStatus) return g_emu.read(static_cast<uint32_t>(off)) | 0x10000000u;
    return g_emu.read(static_cast<uint32_t>(off));
}
void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    if (mmio != g_tr.mmio) return (void)check(false, "register BAR %lx", static_cast<unsigned long>(mmio));
    g_emu.write(static_cast<uint32_t>(off), v);
}
} // namespace fb::trident

namespace {

using fb::g_tr;

constexpr uint32_t kVram = 16u << 20; // the tests of fixed_driver.h place surfaces up to 13 MB

uint8_t vga_in(void*, uintptr_t a) { return g_emu.vga_in(static_cast<uint32_t>(a - g_tr.mmio)); }
void vga_out(void*, uintptr_t a, uint8_t v) {
    const uint32_t port = static_cast<uint32_t>(a - g_tr.mmio);
    if (port == 0x3d5 && g_emu.cr_idx == fb::kCrDramCtl && (g_emu.cr[fb::kCrDramCtl] & 0x04) && !(v & 0x04)) g_stuck = false;
    g_emu.vga_out(port, v);
}

void open_card(uint16_t device = fb::kDev9750) {
    g_emu = emu::Card{};
    g_emu.device = device;
    g_emu.cr[fb::kCrPci] = 0x01; // the MMIO window as the probe enabled it
    g_emu.vram.assign(kVram, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    g_stuck = false;
    fb::TrDev& d = g_tr;
    d = fb::TrDev{};
    d.mmio = 0x10000, d.device = device, d.vram = kVram;
    d.io = fb::vga::mmio_io(d.mmio + fb::kVgaBase), d.io.in = vga_in, d.io.out = vga_out;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), d.base.vram_bytes = kVram;
    d.base.width = kW, d.base.height = kH, d.base.pitch = kW * 4, d.base.mode_missing = on_missing;
    d.base.hw_flush = [](fb::FbDev*) {}, d.base.hw_wait_idle = fb::tr_wait_idle;
    fb::init_display(d.base), fb::init_2d(d.base);
    g_rig.name = device == fb::kDev9750 ? "3DImage 9750" : "3DImage 9850";
    g_rig.dev = &d.base, g_rig.vram = &g_emu.vram, g_rig.units = 1;
    g_rig.open = [device] { open_card(device); };
    g_rig.finish = [] {
        fb::wait_idle(&g_tr);
        check(!g_emu.busy && !g_tr.dead, "%s: engine not idle", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[160];
        snprintf(s, sizeof(s), "%lu writes, %lu FIFO checks, %lu fills, %lu copies", static_cast<unsigned long>(g_emu.writes),
                 static_cast<unsigned long>(g_tr.fifo_waits), static_cast<unsigned long>(g_emu.fills), static_cast<unsigned long>(g_emu.copies));
        return std::string(s);
    };
}

// Every clock the X driver allows has PLL settings within its 750 kHz
void test_pll() {
    g_where = "PLL";
    uint32_t bad = 0, worst = 0;
    for (uint32_t khz = 12000; khz <= 230000; khz += 125) {
        uint32_t n, m, k, got;
        const uint32_t startk = khz >= 100000 ? 0 : khz >= 50000 ? 1 : 2;
        if (!fb::pll_values(khz, n, m, k, got) || n > 255 || m < 1 || m > 63 || k < startk || k > 2) {
            ++bad;
            continue;
        }
        const uint32_t f = (n + 8) * 14318 / ((m + 2) << k), e = f > khz ? f - khz : khz - f;
        bad += f != got || e >= 750;
        worst = std::max(worst, e);
    }
    check(!bad, "PLL: %u clocks without settings, largest error %u kHz", bad, worst);
}

std::vector<uint8_t> edid_1024x768() {
    std::vector<uint8_t> e(128);
    const uint8_t head[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x52, 0x62, 0x01, 0x00, 0, 0, 0, 0, 1, 20, 1, 3, 0x0e, 30, 23, 0x78, 0x0a};
    memcpy(e.data(), head, sizeof(head));
    const uint8_t dtd[18] = {0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 0x18, 0x88, 0x36, 0x00, 0x2c, 0x01, 0x11, 0x00, 0x00, 0x18};
    memcpy(&e[54], dtd, sizeof(dtd));
    for (int i = 72; i < 126; i += 18) e[i + 3] = 0x10;
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}

// The EDID through CR37, the preferred mode, then 1024x768 at every depth: CRTC, the extension registers, PLL, palette
void test_display() {
    open_card();
    g_where = "display";
    g_emu.cr[fb::kCrSpr] = 0x04; // 8 MB
    g_tr.base.vram_bytes = g_tr.vram = fb::vram_size(g_tr.io);
    check(g_tr.vram == 8u << 20, "video memory from CR1F: %u KB", g_tr.vram >> 10);
    g_emu.ddc = emu::DdcSlave{}, g_emu.ddc.edid = edid_1024x768();
    check(fb::display_init(&g_tr), "display init");
    fb::FbDev& b = g_tr.base;
    check(b.edid_len == 128 && !memcmp(b.edid_data, g_emu.ddc.edid.data(), 128), "EDID through DDC: %u bytes", static_cast<uint32_t>(b.edid_len));
    check(b.width == 1024 && b.height == 768 && b.bpp == 16, "preferred mode %ux%u at %u bpp (32 leaves too little of 8 MB)", b.width, b.height, b.bpp);
    for (const uint32_t depth : {8u, 15u, 16u, 24u, 32u}) {
        check(fb::tr_set_mode(&b, 1024, 768, depth), "mode at depth %u", depth);
        const uint32_t cpp = fb::depth_bpp(depth) / 8, pitch = 1024 * cpp, offset = pitch / 8;
        check(b.depth() == depth && b.pitch == pitch && b.fb_bytes == size_t{pitch} * 768, "depth %u: screen format", depth);
        fb::modes::ModeTiming m;
        check(fb::modes::mode_pick(&g_tr.edid_info, 1024, 768, fb::max_clock(depth), m) && m.clock == 65000, "depth %u: the EDID mode", depth);
        fb::vga::Crtc c;
        fb::vga::crtc_from_mode(m, offset, c);
        uint32_t crtc_bad = 0;
        for (uint32_t i = 0; i < 25; ++i) crtc_bad += i != 0x11 && i != 0x0c && i != 0x0d && g_emu.cr[i] != c.r[i];
        check(!crtc_bad && (g_emu.cr[0x11] & 0x7f) == (c.r[0x11] & 0x7f), "depth %u: %u CRTC registers", depth, crtc_bad);
        check(g_emu.cr[0x13] == (offset & 0xff) && (g_emu.cr[fb::kCrAddCol] & 0x30) == ((offset >> 4) & 0x30), "depth %u: offset %u", depth, offset);
        static constexpr uint8_t kBus[5] = {0x00, 0x05, 0x05, 0x29, 0x09}, kDac[5] = {0x00, 0x10, 0x30, 0xd0, 0xd0};
        const uint32_t i = depth == 8 ? 0 : depth == 15 ? 1 : depth == 16 ? 2 : depth == 24 ? 3 : 4;
        check(g_emu.cr[fb::kCrPixelBus] == kBus[i] && g_emu.dac_hidden == kDac[i], "depth %u: pixel bus %x, DAC %x", depth, g_emu.cr[fb::kCrPixelBus], g_emu.dac_hidden);
        check((g_emu.gr[fb::kGrMiscExt] & 0x0f) == (depth == 32 ? 0x0a : 0x02) && (g_emu.gr[fb::kGrMiscExt] & 0x10), "depth %u: GR0F %x", depth, g_emu.gr[fb::kGrMiscExt]);
        uint32_t n, pm, k, got;
        check(fb::pll_values(depth == 32 ? 130000 : 65000, n, pm, k, got) && g_emu.sr[fb::kSrClockLow] == n && g_emu.sr[fb::kSrClockHigh] == ((pm & 0x3f) | k << 6) &&
                  (g_emu.misc & 0x0c) == 0x08, "depth %u: pixel clock", depth);
        check(g_emu.cr[fb::kCrGraphEng] == 0x80 && (g_emu.cr[fb::kCrPci] & 0x07) == 0x07 && g_emu.cr[fb::kCrLinear] == 0x20, "depth %u: engine, MMIO, aperture", depth);
        check(!g_emu.cr[0x0c] && !g_emu.cr[0x0d] && !(g_emu.cr[fb::kCrCrtcStartHi] & 0x20) && !(g_emu.cr[fb::kCrHiOrd] & 7), "depth %u: start 0", depth);
        uint32_t pal_bad = 0;
        for (uint32_t p = 0; p < 256; ++p) {
            const uint32_t want = depth == 8 ? fb::rgb332_palette(p) : p * 0x010101u;
            pal_bad += g_emu.pal[p][0] != (want >> 18 & 63) || g_emu.pal[p][1] != (want >> 10 & 63) || g_emu.pal[p][2] != (want >> 2 & 63);
        }
        check(!pal_bad, "depth %u: %u palette entries", depth, pal_bad);
        // the 2D hooks take the screen's pixel size; none at 24 bits per pixel
        const uint32_t px = depth == 8 ? 0x5a : depth == 32 ? 0x123456 : 0x7bcd;
        const bool filled = b.hw_fill_rect(&b, 4096, 1024, 3, 2, 5, 4, px);
        fb::wait_idle(&g_tr);
        if (depth == 24) {
            check(!filled, "no 2D at 24 bits per pixel");
            continue;
        }
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 12; ++x) {
                uint32_t v = 0;
                memcpy(&v, &g_emu.vram[4096 + (y * 1024 + x) * cpp], cpp);
                wrong += v != (x >= 3 && x < 8 && y >= 2 && y < 6 ? px : 0u);
            }
        check(filled && !wrong, "depth %u: %u pixels of a fill", depth, wrong);
        std::fill(g_emu.vram.begin(), g_emu.vram.begin() + (1 << 20), 0);
    }
    check(!fb::tr_set_mode(&b, 1024, 768, 12) && b.depth() == 32, "no 12 bit depth");
    check(fb::tr_set_scanout(&b, 0x300000, true) && g_emu.start == 0x300000 && !g_emu.flip_reads, "scanout with the retrace");
    check(b.hw_queue_scanout(&b, 0x100000) && b.hw_scanout_pending(&b), "queued flip pending");
    for (uint32_t i = 0; i < 4 && b.hw_scanout_pending(&b); ++i) {}
    check(!b.hw_scanout_pending(&b) && g_emu.start == 0x100000, "queued flip latched");
}

// Raw fills and copies of 1, 2 and 4 byte pixels with masks, past the 2048 rows and columns of the engine, and overlapping
void test_areas(uint32_t rounds) {
    g_rig.open();
    g_where = g_rig.name + ", areas";
    std::vector<uint8_t> want = g_emu.vram;
    for (uint32_t round = 0; round < rounds; ++round) {
        const uint32_t cpp = 1u << rnd(3), px = 8 * (1 + rnd(one_in(8) ? 511 : 40)), pitch = px * cpp;
        const uint32_t base = cpp * (1 + rnd(200000)), w = 1 + rnd(std::min(px, one_in(6) ? 4096u : 64u)), h = 1 + rnd(one_in(8) ? 2600 : 40);
        const uint32_t x = rnd(px - w + 1), y = rnd(40);
        const fb::Surf2d s{base, pitch, cpp};
        if (uint64_t{base} + uint64_t{y + h + 40} * pitch > kVram) continue;
        bool ok;
        if (rnd(2)) {
            const uint32_t value = rnd(~0u), mask = one_in(3) ? rnd(~0u) : ~0u, all = cpp == 4 ? ~0u : (1u << 8 * cpp) - 1;
            ok = fb::fill_2d(&g_tr, s, x, y, w, h, value, mask);
            for (uint32_t r = 0; r < h; ++r)
                for (uint32_t c = 0; c < w; ++c) {
                    uint8_t* p = &want[base + (y + r) * pitch + (x + c) * cpp];
                    uint32_t v = 0;
                    memcpy(&v, p, cpp);
                    v = (v & ~mask & all) | (value & mask & all);
                    memcpy(p, &v, cpp);
                }
        } else {
            const uint32_t sx = rnd(px - w + 1), sy = one_in(2) ? y + rnd(3) - std::min(y, 1u) : rnd(40);
            for (uint32_t i = 0; i < 2048; ++i) want[base + rnd((sy + h) * pitch)] = static_cast<uint8_t>(rnd(256));
            g_emu.vram = want;
            std::vector<uint8_t> rows(size_t{w} * cpp * h);
            for (uint32_t r = 0; r < h; ++r) memcpy(&rows[size_t{r} * w * cpp], &want[base + (sy + r) * pitch + sx * cpp], w * cpp);
            for (uint32_t r = 0; r < h; ++r) memcpy(&want[base + (y + r) * pitch + x * cpp], &rows[size_t{r} * w * cpp], w * cpp);
            ok = fb::copy_2d(&g_tr, s, x, y, s, sx, sy, w, h);
        }
        g_rig.finish();
        if (!check(ok && g_emu.vram == want, "%s %u: %u bytes per pixel, %ux%u at %u,%u, pitch %u", g_where.c_str(), round, cpp, w, h, x, y, px)) return;
    }
    check(!fb::fill_2d(&g_tr, {0, 1004 * 4, 4}, 0, 0, 8, 8, 0, ~0u) && !fb::fill_2d(&g_tr, {0, 8200 * 2, 2}, 0, 0, 8, 8, 0, ~0u), "pitches of 1004 and 8200 pixels refused");
}

// The pixel word and the texture key of a 3D state are switched off before 2D
void test_2d_after_3d() {
    g_rig.open();
    g_where = "2D after 3D";
    g_emu.pixel = fb::kOpPixelFog, g_emu.tex_key = true, g_tr.state_3d = true;
    check(fb::fill_2d(&g_tr, {0, 64, 4}, 0, 0, 4, 4, 1, ~0u), "fill");
    g_rig.finish();
    check(g_emu.pixel == fb::kOpPixelPlain && !g_emu.tex_key && !g_tr.state_3d, "plain pixel word, key off");
}

// A busy engine that a reset brings back, and one that stays busy
void test_lockup() {
    for (const bool recovers : {true, false}) {
        g_rig.open();
        g_where = recovers ? "lockup, reset" : "lockup";
        static bool reset_ok;
        static uint32_t resets;
        resets = 0;
        g_tr.base.gpu_reset = [](fb::FbDev*, const fb::GpuReset& r) { reset_ok = r.ok, ++resets; };
        check(fb::fill_2d(&g_tr, {0, 64, 4}, 0, 0, 4, 4, 1, ~0u), "fill");
        g_stuck = true;
        if (!recovers) g_emu.error = [](const std::string&) {};
        if (!recovers) g_tr.io.out = [](void*, uintptr_t a, uint8_t v) { g_emu.vga_out(static_cast<uint32_t>(a - g_tr.mmio), v); };
        const bool idle = fb::wait_idle(&g_tr);
        check(resets == 1 && reset_ok == recovers && idle == recovers && g_tr.dead == !recovers && g_tr.base.hw_lost == !recovers, "%s: reset reported", g_where.c_str());
        g_stuck = false;
    }
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_pll(), test_display(), test_2d_after_3d(), test_lockup();
    for (const uint16_t device : {fb::kDev9750, fb::kDev9850}) {
        open_card(device);
        test_areas(rounds), test_2d(rounds);
    }
    printf("TRIDENT TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
