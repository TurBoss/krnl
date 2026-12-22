// Host test of the TGA / TGA2 driver: what it writes to a model of each board gives the picture the software pipe draws
// from the same state and triangles; mode setting, clocks, RAMDACs and the 2D engine against the registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/dec-tga/driver.cc"
#include "drivers/dec-tga/tga_display.cc"
#include "drivers/dec-tga/tga_2d.cc"
#include "drivers/dec-tga/tga_3d.cc"
#include "drivers/dec-tga/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static tgaemu::Card g_emu;

namespace fb::tga {
// The card space: ROM, clock, RAMDAC and registers below the video memory, which is the model's memory
uint32_t r32(uintptr_t base, uintptr_t off) {
    const uintptr_t a = base + off - g_tga.card;
    if (a >= g_emu.vram && a < 2 * uintptr_t{g_emu.vram}) return g_emu.fb_read(static_cast<uint32_t>(a - g_emu.vram));
    if (a >= kRegsOff && a < kRegsOff + kRegsSize) return g_emu.read(static_cast<uint32_t>(a - kRegsOff));
    if (a < 0x10000) return g_emu.rom_word;
    g_emu.fail("read at card offset 0x%lx", static_cast<unsigned long>(a));
    return 0;
}
void w32(uintptr_t base, uintptr_t off, uint32_t v) {
    const uintptr_t a = base + off - g_tga.card;
    if (a >= g_emu.vram && a < 2 * uintptr_t{g_emu.vram}) return g_emu.fb_write(static_cast<uint32_t>(a - g_emu.vram), v);
    if (a >= kRegsOff && a < kRegsOff + kRegsSize) return g_emu.write(static_cast<uint32_t>(a - kRegsOff), v);
    if (a >= kClockOff && a < kClockOff + 0x10000 && g_emu.tga2) return g_emu.av9110(static_cast<uint32_t>(a - kClockOff), v);
    if (a >= kDacOff && a < kDacOff + 0x10000 && g_emu.tga2) return g_emu.dac_tga2(static_cast<uint32_t>(a - kDacOff), v);
    g_emu.fail("store at card offset 0x%lx", static_cast<unsigned long>(a));
}
} // namespace fb::tga

namespace {

using fb::tga::g_tga;
namespace T = fb::tga;

struct BoardCfg {
    const char* name;
    bool tga2;
    uint32_t board, vram, revision, srm_deep;
};
constexpr BoardCfg kBoards[] = {
    {"PowerStorm 3D30", true, 0, 2u << 20, 0x22, 0},        // the reference board: no console, DEEP reads 0
    {"PowerStorm 4D20", true, 3, 16u << 20, 0x22, 0x10401}, // DEEP as an SRM console sets it
    {"ZLXp-E1", false, 0, 2u << 20, 0x02, 0},
    {"ZLXp-E2", false, 1, 8u << 20, 0x02, 0},
    {"ZLXp-E3", false, 3, 16u << 20, 0x02, 0},
};
const BoardCfg* g_cfg = &kBoards[0];
constexpr uint32_t kRefAt = 8u << 20; // the software's colour buffer of 3/3/2 boards

PipeFmt color_fmt() { return g_tga.cpp == 1 ? PipeFmt::kB2G3R3Unorm : PipeFmt::kB8G8R8A8Unorm; }

void open_card() {
    g_emu = tgaemu::Card{};
    g_emu.tga2 = g_cfg->tga2, g_emu.board = g_cfg->board, g_emu.vram = g_cfg->vram, g_emu.revision = g_cfg->revision;
    g_emu.srm_deep = g_cfg->srm_deep, g_emu.rom_word = g_cfg->board << 12;
    g_emu.init();
    std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.error = [](const std::string& s) { check(false, "%s: card: %s (%s)", g_cfg->name, s.c_str(), g_where.c_str()); };
    T::TgaDev& d = g_tga;
    T::tga_reset(&d);
    d.card = reinterpret_cast<uintptr_t>(g_emu.mem.data()) - g_emu.vram, d.regs = d.card + T::kRegsOff;
    T::tga_detect(&d, g_cfg->tga2, g_cfg->revision);
    check(static_cast<uint32_t>(d.board) == g_cfg->board && d.vram == g_cfg->vram && d.revision == g_cfg->revision, "%s: board %u, %u bytes, revision %x",
          g_cfg->name, static_cast<uint32_t>(d.board), d.vram, d.revision);
    T::tga_hooks(&d);
    d.base.mode_missing = on_missing;
    T::simple_mode(&d);
    check(T::tga_display_init(&d), "%s: display init", g_cfg->name);
    g_rig.name = g_cfg->name, g_rig.dev = &d.base, g_rig.vram = &g_emu.mem;
    g_rig.caps = {}, d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.open = [] { open_card(); };
    g_rig.finish = [] {
        dev()->hw_wait_idle(dev());
        check(!g_emu.span_on && !g_tga.dead && (g_emu.mode() & 0x7f) == 0, "%s: engine not idle in simple mode", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[200];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu spans (%lu masked), %lu fills, %lu copy chunks, %lu CPU stores", n(g_tga.triangles), n(g_emu.spans),
                 n(g_emu.masked_spans), n(g_emu.fills), n(g_emu.copies), n(g_emu.simple_stores));
        return std::string(s);
    };
}

// --- clocks ---

// The vendor's table entries decode to their clocks; every clock the chips have a setting for within 0.5 or 1 %
void test_clocks() {
    g_where = "clocks";
    g_emu = tgaemu::Card{};
    g_emu.tga2 = true, g_emu.vram = 2u << 20, g_emu.init();
    g_emu.error = [](const std::string& s) { check(false, "clock model: %s", s.c_str()); };
    auto av = [](uint32_t word) {
        g_emu.av9110(0xf000, 0);
        for (uint32_t k = 0; k < 6; ++k) {
            uint32_t v = 0;
            for (uint32_t j = 0; j < 4; ++j) v |= (word >> (4 * k + j) & 1u) << (8 * j);
            g_emu.av9110(0, v);
        }
        return g_emu.av_khz;
    };
    auto word = [](uint32_t n, uint32_t m, uint32_t v, uint32_t r) { return n | m << 7 | v << 14 | 1u << 15 | r << 17 | 1u << 19 | 1u << 20 | 1u << 23; };
    check(av(word(102, 29, 0, 2)) == 25180, "AV9110 vendor entry 640x480: %u kHz", g_emu.av_khz);
    check(av(word(66, 7, 0, 1)) == 135000, "AV9110 vendor entry 1280x1024: %u kHz", g_emu.av_khz);
    uint32_t bad = 0, worst = 0;
    for (uint32_t khz = 16250; khz <= 170000; khz += 250) {
        uint32_t w = 0, got = 0;
        if (!T::av9110_word(khz, w, got)) {
            ++bad;
            continue;
        }
        const uint32_t f = av(w);
        worst = std::max(worst, static_cast<uint32_t>(std::abs(static_cast<int>(f) - static_cast<int>(khz)) * 10000ull / khz));
        bad += std::abs(static_cast<int>(f) - static_cast<int>(got)) > 1;
    }
    check(!bad && worst <= 50, "AV9110: %u clocks without settings or decoding differently, largest error %u/10000", bad, worst);

    auto ibm = [](uint32_t vd, uint32_t ref) {
        g_emu.ibm.assign(0x5000, 0), g_emu.ibm561(0, 0x21), g_emu.ibm561(0x100, 0), g_emu.ibm561(0x200, vd), g_emu.ibm561(0x200, ref);
        return g_emu.ibm_khz;
    };
    check(ibm(0x9a, 0x0a) == 65148 && ibm(0xc1, 0x07) == 135000 && ibm(0xe2, 0x07) == 202500, "IBM561 vendor entries");
    bad = worst = 0;
    for (uint32_t khz = 16250; khz <= 170000; khz += 250) {
        uint32_t vd = 0, ref = 0, got = 0;
        if (!T::ibm561_pll(khz, vd, ref, got)) {
            bool reach = false; // between the VCO ranges of two post dividers there are no settings
            for (uint32_t pfr = 0; pfr < 4; ++pfr) reach |= khz * (16u >> pfr) >= 260000 && khz * (16u >> pfr) <= 505000;
            if (!reach) continue;
            if (!bad++) printf("  IBM561: no settings for %u kHz\n", khz);
            continue;
        }
        const uint32_t f = ibm(vd, ref);
        const double vco = 28.63636 * ((vd & 63) + 65) / ref;
        if ((vco < 260 || vco > 505) && !bad) printf("  IBM561: %u kHz with a VCO of %.1f MHz\n", khz, vco);
        worst = std::max(worst, static_cast<uint32_t>(std::abs(static_cast<int>(f) - static_cast<int>(khz)) * 10000ull / khz));
        bad += vco < 260 || vco > 505;
    }
    check(!bad && worst <= 50, "IBM561: %u clocks without settings, largest error %u/10000", bad, worst);

    g_emu.tga2 = false;
    bad = worst = 0;
    for (uint32_t khz = 16250; khz <= 135000; khz += 250) {
        uint8_t bits[56];
        const uint32_t got = T::ics1562_bits(khz, bits);
        for (uint32_t i = 0; i < 56; ++i) g_emu.clock_bit(bits[i] | (i == 55 ? 2u : 0u));
        worst = std::max(worst, static_cast<uint32_t>(std::abs(static_cast<int>(g_emu.ics_khz) - static_cast<int>(khz)) * 10000ull / khz));
        if (std::abs(static_cast<int>(g_emu.ics_khz) - static_cast<int>(got)) > 2 && !bad++) printf("  ICS1562: %u kHz: %u, decoded %u\n", khz, got, g_emu.ics_khz);
    }
    check(!bad && worst <= 150, "ICS1562: %u clocks decode differently, largest error %u/10000", bad, worst);
}

// --- display ---

void test_display() {
    open_card();
    g_where = std::string(g_cfg->name) + ", display";
    fb::FbDev& b = g_tga.base;
    const uint32_t depth = g_tga.cpp == 1 ? 8 : 32;
    check(b.width == 640 && b.height == 480 && b.depth() == depth, "%s: first mode %ux%u depth %u", g_where.c_str(), b.width, b.height, b.depth());
    for (const uint32_t w : {640u, 800u, 1024u, 1152u, 1280u}) {
        const uint32_t h = w * 3 / 4 + (w == 1280 ? 64 : 0);
        fb::modes::ModeTiming m;
        if (!fb::modes::mode_pick(nullptr, w, h, g_tga.max_clock, m) || uint64_t{w} * h * g_tga.cpp > g_tga.vram) continue;
        g_where = std::string(g_cfg->name) + ", mode " + std::to_string(w) + "x" + std::to_string(h);
        const bool ok = b.hw_set_mode(&b, w, h, depth);
        const uint32_t hfp = m.hsync_start - m.hdisplay, hs = m.hsync_end - m.hsync_start, hbp = m.htotal - m.hsync_end;
        if (hfp % 4 || hs % 4 || hbp % 4) {
            check(!ok, "%s: timing not in units of 4 pixels taken", g_where.c_str());
            continue;
        }
        check(ok && b.width == w && b.height == h && b.pitch == w * g_tga.cpp, "%s: set", g_where.c_str());
        const uint32_t hz = g_emu.R(0x64), vt = g_emu.R(0x68);
        const uint32_t act = ((hz & 0x1ff) | (hz >> 19 & 0x600)) * 4;
        check(act == w && (hz >> 9 & 31) * 4 == hfp && (hz >> 14 & 127) * 4 == hs && (hz >> 21 & 127) * 4 == hbp &&
                  !(hz >> 30 & 1) == !(m.flags & fb::modes::kModePHSync),
              "%s: HORIZ 0x%08x", g_where.c_str(), hz);
        check((vt & 0x7ff) == h && (vt >> 11 & 31) == static_cast<uint32_t>(m.vsync_start - m.vdisplay) &&
                  (vt >> 16 & 63) == static_cast<uint32_t>(m.vsync_end - m.vsync_start) && (vt >> 22 & 63) == static_cast<uint32_t>(m.vtotal - m.vsync_end) &&
                  !(vt >> 30 & 1) == !(m.flags & fb::modes::kModePVSync),
              "%s: VERT 0x%08x", g_where.c_str(), vt);
        const uint32_t clk = !g_emu.tga2 ? g_emu.ics_khz : g_emu.board ? g_emu.ibm_khz : g_emu.av_khz;
        check(std::abs(static_cast<int>(clk) - static_cast<int>(m.clock)) * 100 <= static_cast<int>(m.clock), "%s: clock %u kHz for %u", g_where.c_str(), clk,
              m.clock);
        check(g_emu.R(0x70) == (g_emu.tga2 ? 0x41u : 0x01u) && g_emu.R(0x6c) == 0, "%s: VALID 0x%x, base %u", g_where.c_str(), g_emu.R(0x70), g_emu.R(0x6c));
        if (g_emu.board == 0) {
            uint32_t pal = 0;
            for (uint32_t i = 0; i < 256; ++i) pal += g_emu.palette[i] != fb::rgb332_palette(i);
            check(!pal && g_emu.bt[6] == 0xa2 && g_emu.bt[8] == 0x40 && g_emu.bt[9] == 0x20 && g_emu.bt[2] == 0xff && g_emu.bt_cmd3,
                  "%s: Bt485: %u palette entries, command 0x%x 0x%x 0x%x", g_where.c_str(), pal, g_emu.bt[6], g_emu.bt[8], g_emu.bt[9]);
        } else if (!g_emu.tga2) {
            uint32_t bad = 0;
            for (uint32_t i = 0; i < 16; ++i) bad += g_emu.bt463_wt[i] != 0x000100;
            for (uint32_t i = 0; i < 256; ++i) bad += g_emu.bt463_pal[i] != i * 0x010101u;
            check(!bad && g_emu.bt463_regs[0x201] == 0x40 && g_emu.bt463_regs[0x202] == 0x08, "%s: Bt463: %u window types or ramp entries", g_where.c_str(), bad);
        } else {
            uint32_t bad = 0;
            for (uint32_t i = 0; i < 16; ++i) bad += g_emu.ibm_wat(0x1000, i) != 0x36;
            for (uint32_t i = 0; i < 1024; ++i) bad += g_emu.ibm[0x4000 + i] != (i & 255) * 0x010101u;
            check(!bad, "%s: IBM561: %u window tags or ramp entries", g_where.c_str(), bad);
        }
    }
    g_where = std::string(g_cfg->name) + ", display";
    check(!b.hw_set_mode(&b, 642, 480, depth) && !b.hw_set_mode(&b, 640, 480, depth == 8 ? 32 : 8), "%s: widths not in units of 4 pixels, other depths", g_where.c_str());
    check(b.hw_set_mode(&b, 640, 480, depth), "%s: 640x480", g_where.c_str());
    const uint32_t unit = (g_emu.R(0x50) & 0x200 ? 2048 : 4096) * g_tga.cpp;
    check(b.hw_set_scanout(&b, 3 * unit, true) && g_emu.R(0x6c) == 3 && !b.hw_set_scanout(&b, 3 * unit + 8, true) && b.scanout_align >= unit,
          "%s: scanout in units of %u bytes", g_where.c_str(), unit);
    check(b.hw_set_scanout(&b, 0, true), "%s: scanout back", g_where.c_str());
}

// --- 2D ---

// Fills and copies of 3/3/2 pixels: every byte of the card's memory after each, overlapping copies as memmove, and
// destinations below 8 bytes that need the CPU
void test_2d8(uint32_t rounds) {
    open_card();
    fb::FbDev* d = dev();
    std::vector<uint8_t> want = vram();
    for (uint32_t round = 0; round < rounds; ++round) {
        const bool fill = one_in(3), low = one_in(8);
        const uint32_t pitch = 8 * (8 + rnd(200)), w = 1 + rnd(std::min(pitch, 400u)), h = 1 + rnd(40);
        const uint32_t at = low ? 0 : rnd(1u << 20), x = low ? rnd(4) : rnd(pitch - w + 1), y = low ? 0 : rnd(20);
        if (x + w > pitch) continue;
        g_where = std::string(g_cfg->name) + ", 2D " + (fill ? "fill " : "copy ") + std::to_string(round);
        bool ok;
        if (fill) {
            const uint8_t c = static_cast<uint8_t>(rnd(256));
            ok = d->hw_fill_area(d, {at, pitch, x, y}, w, h, 1, c);
            for (uint32_t l = 0; l < h; ++l) memset(&want[at + (y + l) * pitch + x], c, w);
        } else {
            const bool same = low || rnd(2);
            const uint32_t from = same ? at : rnd(1u << 20), sx = low ? x + rnd(8) : rnd(pitch - w + 1), sy = low ? 0 : same && rnd(2) ? y + rnd(3) : rnd(20);
            if (sx + w > pitch) continue;
            for (uint32_t i = 0; i < 4096; ++i) want[from + rnd((sy + h) * pitch)] = static_cast<uint8_t>(rnd(256));
            vram() = want;
            std::vector<uint8_t> tmp(size_t{w} * h);
            for (uint32_t l = 0; l < h; ++l) memcpy(&tmp[l * w], &want[from + (sy + l) * pitch + sx], w);
            ok = d->hw_copy_area(d, {at, pitch, x, y}, {from, pitch, sx, sy}, w, h, 1);
            if (!ok && !same && at < from + (sy + h) * pitch && from < at + (y + h) * pitch) continue; // two overlapping surfaces
            for (uint32_t l = 0; l < h; ++l) memcpy(&want[at + (y + l) * pitch + x], &tmp[l * w], w);
        }
        g_rig.finish();
        check(ok && vram() == want, "%s: %ux%u at %u,%u of 0x%x pitch %u", g_where.c_str(), w, h, x, y, at, pitch);
        want = vram();
    }
}

// --- 3D ---

uint32_t px_distance(uint32_t card, uint32_t ref) {
    if (g_tga.cpp == 4) return distance(PipeFmt::kB8G8R8A8Unorm, card & 0xffffff, ref & 0xffffff);
    const uint32_t c[3] = {(card >> 5 & 7) * 255 / 7, (card >> 2 & 7) * 255 / 7, (card & 3) * 255 / 3};
    uint32_t d = 0;
    for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t r = ref >> (16 - 8 * k) & 255u, diff = static_cast<uint32_t>(std::abs(static_cast<int>(c[k]) - static_cast<int>(r)));
        d = std::max(d, k == 2 ? diff * 37 / 86 : diff); // a step of blue is 85, of red and green 36
    }
    return d;
}

// Random state the boards draw without notes: depth, stencil on the Z planes, logic operations, colour masks,
// scissors, polygon stipple, the alpha test, flat and smooth triangles, lines and points
void test_scenes(uint32_t rounds) {
    open_card();
    const abi::PipeCaps& caps = g_rig.caps;
    const bool c8 = g_tga.cpp == 1;
    Totals t;
    auto f = std::make_unique<P::Fixed>();
    for (uint32_t round = 0; round < rounds; ++round) {
        g_where = std::string(g_cfg->name) + ", scene " + std::to_string(round);
        std::unique_ptr<P::State> st(new_state(*f));
        *f = {};
        const PipeFmt zf = rnd(3) ? PipeFmt::kZ24UnormS8Uint : PipeFmt::kZ16Unorm;
        st->ncolor = 1, st->color[0] = window(color_fmt(), kColorAt), st->zs = window(zf, kDepthAt);
        auto ref = std::make_unique<P::State>(*st);
        if (c8) ref->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kRefAt);

        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
        rand4(c.color, 0, 1), c.depth = frnd(0.4f, 1), c.stencil = static_cast<uint8_t>(caps.stencil_ops && zf == PipeFmt::kZ24UnormS8Uint ? rnd(256) : 0);
        if (c8) { // the software keeps 3/3/2 clear colours exactly
            const uint32_t q = T::rgb332(argb(c.color));
            c.color[0] = (q >> 5) / 7.0f, c.color[1] = (q >> 2 & 7) / 7.0f, c.color[2] = (q & 3) / 3.0f;
        }
        bool ok = dev()->pipe_clear(dev(), *st, c);
        on_reference(*ref, &c, nullptr);
        if (one_in(3)) {
            c.mask &= ~abi::kPipeClearNoMasks, c.depth = frnd(0.4f, 1);
            st->scissor_en = true, st->scissor = {rnd(kW - 20), rnd(kH - 20), 20 + rnd(200), 20 + rnd(150)};
            st->blend[0].color_mask = static_cast<uint8_t>(c8 ? 15 : rnd(16) | 8), st->ds.depth_write = rnd(2);
            ref->scissor_en = true, ref->scissor = st->scissor, ref->blend[0].color_mask = st->blend[0].color_mask, ref->ds.depth_write = st->ds.depth_write;
            ok &= dev()->pipe_clear(dev(), *st, c);
            on_reference(*ref, &c, nullptr);
            st->blend[0].color_mask = 15, st->scissor_en = false;
        }

        // the secondary colour is added per vertex: exact for triangles of one colour
        const bool one_color = one_in(4);
        if (one_color && rnd(2)) f->frag_flags = abi::kPipeFragColorSum;
        if (one_in(4)) f->alpha_func = static_cast<PipeCompare>(rnd(8));
        const uint32_t aref = f->alpha_func == PipeCompare::kEqual || f->alpha_func == PipeCompare::kNotEqual ? rnd(2) * 255 : rnd(256);
        f->alpha_ref = static_cast<float>(aref) / 255;
        P::Blend& b = st->blend[0];
        const bool logic = !c8 && one_in(4);
        if (logic) b.logic = true, b.logic_op = static_cast<abi::PipeLogicOp>(rnd(16));
        if (!c8 && one_in(4)) b.color_mask = static_cast<uint8_t>(rnd(16) | 8);
        static constexpr PipeCompare kFuncs[] = {PipeCompare::kLess,   PipeCompare::kLessEqual, PipeCompare::kGreater, PipeCompare::kGreaterEqual,
                                                 PipeCompare::kAlways, PipeCompare::kNever,     PipeCompare::kNotEqual};
        st->ds.depth_test = rnd(4), st->ds.depth_write = rnd(3), st->ds.depth_func = rnd(2) ? PipeCompare::kLessEqual : kFuncs[rnd(7)];
        const bool stipple = one_in(4);
        if (stipple) {
            st->rs.flags |= abi::kPipeRsPolyStipple | (rnd(2) ? abi::kPipeRsFragCoordLowerLeft : 0u);
            for (uint32_t& r : st->rs.poly_stipple) r = rnd(0x10000) | rnd(0x10000) << 16;
        }
        const bool masks = stipple || f->alpha_func != PipeCompare::kAlways;
        if (caps.stencil_ops && zf == PipeFmt::kZ24UnormS8Uint && st->ds.depth_test && st->ds.depth_write && !masks && rnd(2)) {
            P::Stencil& s = st->ds.front;
            s.func = static_cast<PipeCompare>(rnd(8)), s.fail = static_cast<abi::PipeStencilOp>(rnd(6)), s.zfail = static_cast<abi::PipeStencilOp>(rnd(6));
            s.zpass = static_cast<abi::PipeStencilOp>(rnd(6)), s.ref = static_cast<uint8_t>(rnd(256)), s.mask = static_cast<uint8_t>(rnd(256));
            s.writemask = static_cast<uint8_t>(rnd(256));
            st->ds.stencil = true, st->ds.back = s;
        }
        if (one_in(3)) st->scissor_en = true, st->scissor = {rnd(kW), rnd(kH), 1 + rnd(kW), 1 + rnd(kH)};

        Triangles tri;
        random_triangles(tri, one_in(6) ? 300 : 1 + rnd(12), 0, *st, false, f->frag_flags != 0, one_color);
        tri.b.fill = stipple || rnd(2);
        const P::Surface rc = ref->color[0];
        const std::vector<uint32_t> before[2] = {pixels(rc, false), pixels(st->zs, false)};
        g_notes.clear();
        ok &= dev()->draw_tris(dev(), *st, tri.b);
        check(ok, "%s: draw: %s", g_where.c_str(), dev()->pipe_reason ? dev()->pipe_reason : "");
        for (const std::string& n : g_notes) check(false, "%s: %s reported missing", g_where.c_str(), n.c_str());
        // thresholds between two steps of alpha make the software compare as the card does
        if (f->alpha_func != PipeCompare::kAlways && f->alpha_func != PipeCompare::kNever) {
            if (f->alpha_func == PipeCompare::kEqual) f->alpha_func = aref ? PipeCompare::kGreaterEqual : PipeCompare::kLessEqual;
            if (f->alpha_func == PipeCompare::kNotEqual) f->alpha_func = aref ? PipeCompare::kLess : PipeCompare::kGreater;
            const bool below = f->alpha_func == PipeCompare::kLess || f->alpha_func == PipeCompare::kGreaterEqual;
            f->alpha_ref = (static_cast<float>(aref) + (below ? -0.5f : 0.5f)) / 255;
        }
        ref->blend[0] = st->blend[0], ref->ds = st->ds, ref->rs = st->rs, ref->scissor_en = st->scissor_en, ref->scissor = st->scissor, ref->ff = f.get();
        on_reference(*ref, nullptr, &tri.b);
        g_rig.finish();

        const std::vector<uint32_t> hw = pixels(st->color[0], true), hz = pixels(st->zs, true);
        std::vector<uint32_t> sw = pixels(rc, false), sz = pixels(st->zs, false);
        uint64_t differ = 0, drawn = 0;
        uint32_t worst = 0, at = 0;
        const uint32_t tol = c8 ? 37 : 3;
        for (uint32_t i = 0; i < kW * kH; ++i) {
            const uint32_t y = i / kW, row = st->rs.flags & abi::kPipeRsFragCoordLowerLeft ? kH - 1 - y : y;
            if (stipple && !(st->rs.poly_stipple[row & 31] >> (31 - (i % kW & 31)) & 1)) sw[i] = before[0][i], sz[i] = before[1][i];
            drawn += sw[i] != before[0][i] || sz[i] != before[1][i];
            const uint32_t dd = px_distance(hw[i], sw[i]);
            if (dd > tol || distance(zf, hz[i], sz[i]) > (zf == PipeFmt::kZ16Unorm ? 2u : 8u)) ++differ, worst = std::max(worst, dd), at = i;
        }
        if (const char* e = getenv("TGA_DUMP"); e && static_cast<uint32_t>(atoi(e)) == round) { // card, software and before as PPM
            FILE* fp = fopen("tmp/tga-dump.ppm", "wb");
            fprintf(fp, "P6 %u %u 255\n", kW, kH * 3);
            for (const std::vector<uint32_t>* img : {&hw, static_cast<const std::vector<uint32_t>*>(&sw), &before[0]})
                for (uint32_t i = 0; i < kW * kH; ++i) {
                    uint32_t p = (*img)[i];
                    if (c8 && img == &hw) p = ((p >> 5) * 255 / 7) << 16 | ((p >> 2 & 7) * 255 / 7) << 8 | (p & 3) * 85;
                    const uint8_t rgb[3] = {static_cast<uint8_t>(p >> 16), static_cast<uint8_t>(p >> 8), static_cast<uint8_t>(p)};
                    fwrite(rgb, 1, 3, fp);
                }
            fclose(fp);
            printf("  dumped: f %x sum %u flat-colour tris\n", f->frag_flags, f->frag_flags != 0);
        }
        ++t.scenes, t.drawn += drawn, t.differ += differ;
        // logic operations turn one step of colour interpolation (12 fraction bits on the card) into large differences
        if (!check(differ <= 12 + drawn / (logic ? 50 : 400), "%s: %lu of %lu pixels differ, by up to %u (%u, %u)", g_where.c_str(), static_cast<unsigned long>(differ),
                   static_cast<unsigned long>(drawn), worst, at % kW, at / kW) &&
            g_fail < 12)
            printf("  card %08x software %08x, depth %08x %08x; alpha %u logic %d %u mask %x depth %d %d %u stencil %d stipple %d tris %u fill %d\n", hw[at], sw[at],
                   hz[at], sz[at], static_cast<uint32_t>(f->alpha_func), b.logic, static_cast<uint32_t>(b.logic_op), b.color_mask, st->ds.depth_test,
                   st->ds.depth_write, static_cast<uint32_t>(st->ds.depth_func), st->ds.stencil, stipple, tri.b.verts / 3, tri.b.fill);
        if (one_in(4)) {
            g_where += ", blit";
            const P::Surface s = st->color[0];
            const uint32_t w = 1 + rnd(200), h = 1 + rnd(120);
            const P::Rect sr{rnd(kW - w), rnd(kH - h), w, h};
            P::Rect dr{rnd(kW - w), rnd(kH - h), w, h};
            if (rnd(2)) dr.x = std::min(sr.x + rnd(8), kW - w), dr.y = std::min(sr.y + rnd(3), kH - h);
            std::vector<uint8_t> want = vram();
            const uint32_t n = g_tga.cpp;
            std::vector<uint8_t> tmp(size_t{w} * h * n);
            for (uint32_t l = 0; l < h; ++l) memcpy(&tmp[l * w * n], &want[s.mem.vram + (sr.y + l) * s.pitch + sr.x * n], w * n);
            for (uint32_t l = 0; l < h; ++l) memcpy(&want[s.mem.vram + (dr.y + l) * s.pitch + dr.x * n], &tmp[l * w * n], w * n);
            const bool bok = dev()->pipe_blit(dev(), s, dr, s, sr, abi::PipeFilter::kNearest, false, false);
            g_rig.finish();
            check(bok && vram() == want, "%s of %ux%u from %u,%u to %u,%u", g_where.c_str(), w, h, sr.x, sr.y, dr.x, dr.y);
        }
    }
    printf("%-18s %lu scenes, %lu pixels drawn, %lu differ; %s\n", g_rig.name.c_str(), static_cast<unsigned long>(t.scenes), static_cast<unsigned long>(t.drawn),
           static_cast<unsigned long>(t.differ), g_rig.counts().c_str());
}

// Blending as a screen door: of every 4x4 pixels as many as the alpha covers in sixteenths
void test_door() {
    open_card();
    for (const uint32_t alpha : {0u, 64u, 128u, 200u, 255u})
        for (const bool inv : {false, true}) {
            g_where = std::string(g_cfg->name) + ", screen door " + std::to_string(alpha) + (inv ? " inverse" : "");
            auto f = std::make_unique<P::Fixed>();
            std::unique_ptr<P::State> st(new_state(*f));
            st->ncolor = 1, st->color[0] = window(color_fmt(), kColorAt);
            P::Clear c;
            c.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
            check(dev()->pipe_clear(dev(), *st, c), "%s: clear", g_where.c_str());
            P::Blend& b = st->blend[0];
            b.enable = true, b.src_rgb = b.src_a = inv ? abi::PipeBlendFactor::kOneMinusSrcAlpha : abi::PipeBlendFactor::kSrcAlpha;
            b.dst_rgb = b.dst_a = inv ? abi::PipeBlendFactor::kSrcAlpha : abi::PipeBlendFactor::kOneMinusSrcAlpha;
            const uint32_t col = alpha << 24 | 0xffffffu;
            const float w = kW + 1.0f, h = kH + 1.0f;
            const fb::tnl::Vertex v[6] = {{-1, -1, 0, 1, col, 0xff000000u}, {w, -1, 0, 1, col, 0xff000000u}, {-1, h, 0, 1, col, 0xff000000u},
                                          {w, -1, 0, 1, col, 0xff000000u},  {w, h, 0, 1, col, 0xff000000u},  {-1, h, 0, 1, col, 0xff000000u}};
            fb::tnl::Batch tb;
            tb.data = reinterpret_cast<const float*>(v), tb.stride = 6, tb.verts = 6;
            g_notes.clear();
            const bool ok = dev()->draw_tris(dev(), *st, tb);
            g_rig.finish();
            const std::vector<uint32_t> px = pixels(st->color[0], true);
            const uint32_t cover = inv ? 255 - alpha : alpha;
            uint32_t want = 0;
            for (uint32_t i = 0; i < 16; ++i) want += cover * 16 > (tgaemu::kBayer[i / 4][i % 4] + 0.5) * 255;
            uint32_t bad = 0;
            for (uint32_t by = 0; by + 4 <= kH; by += 4)
                for (uint32_t bx = 0; bx + 4 <= kW; bx += 4) {
                    uint32_t n = 0;
                    for (uint32_t i = 0; i < 16; ++i) n += (px[(by + i / 4) * kW + bx + i % 4] & 0xffffff) != 0;
                    bad += n != want;
                }
            check(ok && g_notes.empty() && !bad, "%s: %u blocks without %u of 16 pixels", g_where.c_str(), bad, want);
        }
}

// What the hardware has not is named once and the triangle drawn
void note_case(const char* name, const std::function<void(P::State&, P::Fixed&)>& set) {
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(color_fmt(), kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
    set(*st, *f);
    Triangles tri;
    random_triangles(tri, 1, 0, *st, false, false, false);
    const float at[3][2] = {{10, 10}, {200, 20}, {50, 150}};
    for (uint32_t i = 0; i < 3; ++i) memcpy(&tri.data[i * tri.b.stride], at[i], 8);
    tri.b.fill = true;
    g_notes.clear(), g_where = std::string(g_cfg->name) + ", note " + name;
    const uint64_t before = g_tga.triangles;
    const bool ok = dev()->draw_tris(dev(), *st, tri.b);
    g_rig.finish();
    check(ok && g_notes.size() == 1 && g_notes.count(name) && g_tga.triangles == before + 1, "%s: %zu notes, %s", g_where.c_str(), g_notes.size(),
          g_notes.empty() ? "" : g_notes.begin()->c_str());
}

void test_notes() {
    open_card();
    note_case("textures", [](P::State& s, P::Fixed& f) {
        f.unit[0].flags = abi::kPipeEnvEnable, s.tex[1][0].tex.fmt = PipeFmt::kB8G8R8A8Unorm, s.tex[1][0].tex.width = s.tex[1][0].tex.height = 8;
    });
    note_case("blend factors other than a screen door", [](P::State& s, P::Fixed&) {
        s.blend[0].enable = true, s.blend[0].src_rgb = s.blend[0].dst_rgb = abi::PipeBlendFactor::kOne;
    });
    note_case("blend equation", [](P::State& s, P::Fixed&) {
        P::Blend& b = s.blend[0];
        b.enable = true, b.src_rgb = abi::PipeBlendFactor::kSrcAlpha, b.dst_rgb = abi::PipeBlendFactor::kOneMinusSrcAlpha, b.eq_rgb = abi::PipeBlendEq::kSubtract;
    });
    auto stencil = [](P::State& s) { s.ds.depth_test = s.ds.depth_write = s.ds.stencil = true, s.ds.depth_func = PipeCompare::kAlways; };
    if (!T::hw_z(&g_tga)) {
        note_case("stencil without the Z planes", [&](P::State& s, P::Fixed&) { stencil(s); });
        return;
    }
    note_case("stencil without depth writes", [&](P::State& s, P::Fixed&) { stencil(s), s.ds.depth_write = false; });
    note_case("stencil with masked spans", [&](P::State& s, P::Fixed&) {
        stencil(s), s.ds.front.func = s.ds.back.func = PipeCompare::kLess, s.rs.flags |= abi::kPipeRsPolyStipple;
        for (uint32_t& r : s.rs.poly_stipple) r = 0x55555555u;
    });
    note_case("two-sided stencil", [&](P::State& s, P::Fixed&) { stencil(s), s.ds.back.ref = 3; });
    note_case("stencil wrap", [&](P::State& s, P::Fixed&) { stencil(s), s.ds.front.zpass = s.ds.back.zpass = abi::PipeStencilOp::kIncrWrap; });
}

// Depth copies of the CPU: written and read back as Z16 and Z24S8, gone with their memory
void test_zstore() {
    open_card();
    g_where = std::string(g_cfg->name) + ", depth store";
    for (const PipeFmt zf : {PipeFmt::kZ16Unorm, PipeFmt::kZ24UnormS8Uint}) {
        if (!dev()->pipe_zs_size(dev(), zf, 64, 32, 64 * P::fmt_info(zf).bytes)) continue;
        P::Texture t;
        t.fmt = zf, t.width = 64, t.height = 32, t.driver_zs = true, t.mem = {kDepthAt, 64 * 32 * 4};
        const uint32_t n = P::fmt_info(zf).bytes;
        std::vector<uint8_t> px(64 * 32 * n), back(px.size());
        for (uint8_t& b : px) b = static_cast<uint8_t>(rnd(256));
        check(dev()->pipe_tex_write(dev(), t, 0, 0, 0, 0, 64, 32, px.data()) && dev()->pipe_tex_read(dev(), t, 0, 0, 0, 0, 64, 32, back.data()) && back == px,
              "%s: format %u read back", g_where.c_str(), static_cast<uint32_t>(zf));
        check(g_tga.zs.size() == 1, "%s: one store", g_where.c_str());
        dev()->hw_vram_free(dev(), kDepthAt, 64 * 32 * 4);
        check(g_tga.zs.empty(), "%s: store freed", g_where.c_str());
    }
}

// The model takes what the mesa-remeber engine test's masked span takes (tools/tga-engine-test.c t_mask) and rejects
// frame buffer stores in command modes
void test_model() {
    open_card();
    g_where = std::string(g_cfg->name) + ", model";
    const uint32_t cpp = g_tga.cpp, fg = cpp == 1 ? 0x5a5a5a5au : 0x00123456u, bpp = cpp == 4 ? 0x300u : 0u;
    g_emu.write(0x30, 0x2006 | bpp);
    g_emu.write(0x34, 3 | bpp), g_emu.write(0x28, ~0u), g_emu.write(0x20, fg), g_emu.write(0x80, 0xffff);
    g_emu.write(0xac, 4096);
    g_emu.write(0x11c, 40);
    for (const uint32_t m : {0x55u, 0x5555u, 0x5555u}) g_emu.write(0x4c, 0xffff0000u | m);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < 42; ++i) bad += (g_emu.load(4096 + i * cpp, cpp) != 0) != (i < 40 && !(i & 1));
    check(!bad && !g_emu.span_on, "%s: masked span of 40 pixels, every other one: %u wrong", g_where.c_str(), bad);
    uint32_t errors = 0;
    auto saved = g_emu.error;
    g_emu.error = [&](const std::string&) { ++errors; };
    g_emu.write(0x30, 0x2d | bpp);
    g_emu.fb_write(64, 0);          // a store in block fill mode
    g_emu.write(0x30, 0x16 | bpp);  // Z mode without Z planes
    g_emu.write(0x30, bpp);
    g_emu.error = saved;
    check(errors == (g_emu.board == 3 ? 1u : 2u), "%s: %u rejected commands", g_where.c_str(), errors);
}

// An engine that never goes idle: the device is lost and draws decline
void test_lockup() {
    open_card();
    g_where = std::string(g_cfg->name) + ", lockup";
    g_emu.stuck = true;
    dev()->hw_wait_idle(dev());
    check(g_tga.dead && dev()->hw_lost && g_tga.lockups == 1, "%s: lost", g_where.c_str());
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(color_fmt(), kColorAt);
    Triangles tri;
    random_triangles(tri, 2, 0, *st, false, false, false);
    check(!dev()->draw_tris(dev(), *st, tri.b) && !dev()->hw_fill_area(dev(), {0, 64, 0, 0}, 4, 4, g_tga.cpp, 0), "%s: no drawing", g_where.c_str());
}

} // namespace

int main(int argc, char** argv) {
    const char* only = getenv("TGA_BOARD");
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 200;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_clocks();
    for (const BoardCfg& b : kBoards) {
        if (only && !strstr(b.name, only)) continue;
        g_cfg = &b;
        test_model(), test_display();
        if (g_tga.cpp == 4) test_2d(rounds);
        else test_2d8(rounds);
        test_scenes(rounds), test_door(), test_notes(), test_zstore(), test_lockup();
    }
    printf("TGA TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
