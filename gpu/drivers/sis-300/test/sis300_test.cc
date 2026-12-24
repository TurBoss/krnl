// Host test of the SiS 300 and 6326 driver: the registers it writes to a model of the card give the picture the
// software pipe draws from the same state and triangles; mode setting through the VGA port model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/sis-300/driver.cc"
#include "drivers/sis-300/sis300_display.cc"
#include "drivers/sis-300/sis300_2d.cc"
#include "drivers/sis-300/sis300_3d.cc"
#include "drivers/sis-300/sis300_state.cc"
#include "drivers/sis-300/sis6326_3d.cc"
namespace fb { using namespace sis300; }
#include "drivers/sis-300/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Sis g_emu;

namespace fb::sis300 {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write32(static_cast<uint32_t>(off), v); }
void w16(uintptr_t, uintptr_t off, uint16_t v) { g_emu.write16(static_cast<uint32_t>(off), v); }
void w8(uintptr_t, uintptr_t off, uint8_t v) { g_emu.write8(static_cast<uint32_t>(off), v); }
} // namespace fb::sis300

namespace {

using fb::g_sis;
namespace S = fb::sis300;

enum CardKind { k300, k6326, kCards };
const char* const kName[kCards] = {"SiS 300", "SiS 6326"};
constexpr uint32_t kVram = 16u << 20;

// Straps of the cards: 16 MB 64 bit SDRAM at 100 MHz (300), 8 MB 64 bit at 66 MHz (6326)
void straps(CardKind k) {
    fb::sis::test::Ports& p = g_emu.ports;
    if (k == k300) {
        p.sr[0x14] = 0x40 | 15, p.sr[0x28] = 13, p.sr[0x29] = 1;
    } else {
        p.sr[0x0c] = 0x16, p.sr[0x0e] = 0;
    }
}

void open_card(CardKind k) {
    g_emu = emu::Sis{};
    g_emu.gen = k == k300 ? emu::Sis::k300 : emu::Sis::k6326;
    g_emu.vram.assign(kVram, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.reach = kVram;
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    straps(k);
    fb::SisDev& d = g_sis;
    d = fb::SisDev{};
    d.gen = k == k300 ? fb::sis::Gen::k300 : fb::sis::Gen::k6326, d.rev = 0xd2;
    d.mmio = 0x1000, d.io = fb::sis::test::io_for(g_emu.ports);
    d.base.name = "sis-300";
    check(fb::sis::unlock(d.io), "%s: unlock", kName[k]);
    const bool ok = k == k300 ? S::init_300(&d, kVram) : S::init_6326(&d, 8u << 20, 0xe0000000u);
    check(ok, "%s: engine setup", kName[k]);
    // The surfaces of the tests lie past the 4 MB the 6326 engines reach: test_reach checks the limit itself
    if (k == k6326) d.engine_end = kVram - (1u << 20);
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), d.base.vram_bytes = d.engine_end;
    d.base.width = kW, d.base.height = kH, d.base.mode_missing = on_missing;
    const uint32_t depth = k == k300 ? 32 : 16;
    d.base.set_depth(depth), d.base.pitch = kW * fb::depth_bpp(depth) / 8;
    if (k == k6326) g_emu.ports.sr[0x06] = 0x88; // 16 bpp, what sis_mode_6326 sets
    fb::sis_init_hooks(&d);
    g_rig = {};
    g_rig.name = kName[k], g_rig.dev = &d.base, g_rig.vram = &g_emu.vram;
    g_rig.caps = {}, d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.units = k == k300 ? 2 : 1;
    g_rig.bias_below = g_rig.bias_above = 32;
    // LOD clamps, the bias of the 6326, mixed clamps and two environment colours are drawn in software; test_env takes
    // the environments the card has
    g_rig.stipple4 = false;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | (k == k300 ? 1u << kBlendEnv : 0u);
    if (k == k6326) g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ16Unorm; };
    g_rig.open = [k] { open_card(k); };
    g_rig.finish = [] { fb::sis_wait_idle(dev()); };
    g_rig.counts = [] {
        char s[160];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu fills, %lu blits, %lu register writes", n(g_emu.triangles), n(g_emu.fills), n(g_emu.blits), n(g_emu.writes));
        return std::string(s);
    };
}

// The classic environments of each unit against the GL formulas, with and without texture alpha
void test_classic_env(CardKind k) {
    open_card(k);
    g_where = std::string(kName[k]) + ", texture environments";
    const uint32_t units = g_rig.units;
    uint32_t n = 0;
    for (uint32_t round = 0; round < 400; ++round) {
        abi::PipeTexEnv env[2];
        Classic kind[2] = {kModulateEnv, kModulateEnv};
        const bool alpha[2] = {rnd(2) != 0, rnd(2) != 0};
        const uint32_t stages = 1 + rnd(units);
        for (uint32_t s = 0; s < stages; ++s) {
            do kind[s] = static_cast<Classic>(rnd(kClassics));
            while (!(g_rig.classics >> kind[s] & 1));
            classic_env(env[s], kind[s], (1u << stages) - 1);
        }
        emu::Color primary = random_color(), tex[2] = {random_color(), random_color()};
        for (uint32_t s = 0; s < stages; ++s)
            if (!alpha[s]) tex[s].c[3] = 1;
        // GL
        emu::Color want = primary;
        for (uint32_t s = 0; s < stages; ++s) {
            emu::Color src[4] = {tex[s], emu::unpack(argb(env[s].constant)), primary, want}, o;
            for (int c = 0; c < 4; ++c) o.c[c] = env_gl(env[s], c, src);
            want = o;
        }
        // card
        emu::Sis m;
        m.gen = k == k300 ? emu::Sis::k300 : emu::Sis::k6326, m.stages = stages;
        m.error = [&](const std::string& e) { check(false, "%s: %s", g_where.c_str(), e.c_str()); };
        emu::Color got;
        bool ok = true, one = false;
        if (k == k300) {
            for (uint32_t s = 0; s < stages; ++s) {
                S::Stage300 st;
                ok &= S::env_300(env[s], s, s, s == 0, alpha[s], st);
                one |= st.alpha_one;
                m.reg[(0x8b40 + 4 * s) / 4] = st.color, m.reg[(0x8b48 + 4 * s) / 4] = st.alpha;
                if (st.factor) m.reg[0x8b3c / 4] = argb(env[s].constant);
            }
            if (stages == 2 && kind[0] == kBlendEnv && kind[1] == kBlendEnv && argb(env[0].constant) != argb(env[1].constant)) continue;
            emu::Color p = primary;
            if (one) p.c[3] = 1;
            got = m.combine300(p, tex);
        } else {
            uint32_t b;
            ok = S::env_6326(env[0], 0, alpha[0], b, one);
            m.reg[0x8a3c / 4] = b, m.tex[0].fmt = alpha[0] ? 0x53 : 0x51;
            emu::Color p = primary;
            if (one) p.c[3] = 1;
            got = m.blend6326(p, tex[0]);
        }
        double err = 0;
        for (int c = 0; c < 4; ++c) err = std::max(err, std::fabs(got.c[c] - want.c[c]));
        ++n;
        if (!check(ok && err < 1e-6, "%s: kinds %d %d, alpha %d %d, stages %u: error %g", g_where.c_str(), kind[0], kind[1], alpha[0], alpha[1], stages, err)) return;
    }
    printf("%s: %u classic environments\n", kName[k], n);
    // GL_ADD and the like are named
    abi::PipeTexEnv e;
    classic_env(e, kAddEnv, 1);
    S::Stage300 st;
    uint32_t b;
    bool one;
    check(k == k300 ? !S::env_300(e, 0, 0, true, true, st) : !S::env_6326(e, 0, true, b, one), "%s: GL_ADD is not a classic of the card", g_where.c_str());
}

void test_notes(CardKind k) {
    open_card(k);
    const P::Texture t = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt);
    auto run = [&](const char* name, bool tex, auto&& set) { expect_note(name, tex ? &t : nullptr, [] { return g_emu.triangles; }, set); };
    run("blend factor", false, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = s.blend[0].src_a = abi::PipeBlendFactor::kConstColor; });
    run("blend equation", false, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kMin; });
    run("separate alpha blending", false, [](P::State& s, P::Fixed&) { s.blend[0].src_a = abi::PipeBlendFactor::kDstAlpha; });
    run("polygon stipple", false, [](P::State& s, P::Fixed&) { s.rs.flags |= abi::kPipeRsPolyStipple; });
    run("texture environment", true, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kAdd); });
    run("texture swizzle", true, [](P::State& s, P::Fixed&) { s.tex[1][0].tex.swizzle[0] = abi::kPipeSwzG; });
    run("mirrored texture clamp", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kMirrorClampToEdge; });
    if (k == k300) {
        run("two-sided stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.back.ref = 3; });
        run("texture level of detail clamp", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mip = abi::PipeMipFilter::kNearest, s.tex[1][0].samp.min_lod = 0.5f; });
    } else {
        run("stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true; });
        run("colour mask", false, [](P::State& s, P::Fixed&) { s.blend[0].color_mask = 5; });
        run("edge and border clamps of one texture", true, [](P::State& s, P::Fixed&) {
            s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClampToEdge, s.tex[1][0].samp.wrap[1] = abi::PipeWrap::kClampToBorder;
        });
    }
    printf("notes: %u states drawn in software\n", g_note_software);
}

// 2D hooks at 16 bpp on the 6326: fills, copies in one surface or between two
void test_2d_6326(uint32_t rounds) {
    open_card(k6326);
    std::vector<uint8_t> want = vram();
    for (uint32_t round = 0; round < rounds; ++round) {
        const uint32_t op = rnd(3), pitch = 8 * (8 + rnd(200)), at = 2 * rnd(1500000), from = one_in(2) ? at : 2 * rnd(1500000);
        const uint32_t w = 1 + rnd(pitch - 1), h = 1 + rnd(150), c = rnd(0x10000);
        const uint32_t x = op == 2 ? 0 : rnd(pitch - w + 1), y = op == 2 ? 0 : rnd(50), sx = rnd(pitch - w + 1), sy = rnd(50);
        auto row = [&](std::vector<uint8_t>& v, uint32_t base, uint32_t l) { return &v[base + l * pitch * 2]; };
        std::vector<uint16_t> px(size_t{w} * h, static_cast<uint16_t>(c));
        g_where = std::string(kName[k6326]) + ", 16 bpp 2D hook " + std::to_string(op);
        // Op 2 was the depth clear hook, gone with the old 3D commands; the random sequence stays
        if (op == 2) continue;
        bool ok;
        if (op == 0) {
            ok = dev()->hw_fill_rect(dev(), at, pitch, x, y, w, h, c);
        } else {
            if (at != from && at < from + (sy + h) * pitch * 2 && from < at + (y + h) * pitch * 2) continue;
            for (uint32_t i = 0; i < 4096; ++i) want[from + rnd((sy + h) * pitch * 2)] = static_cast<uint8_t>(rnd(256));
            vram() = want;
            for (uint32_t l = 0; l < h; ++l) memcpy(&px[l * w], row(want, from, sy + l) + sx * 2, w * 2);
            ok = dev()->hw_blit_2d(dev(), at, from, pitch, x, y, sx, sy, w, h);
        }
        for (uint32_t l = 0; l < h; ++l) memcpy(row(want, at, y + l) + x * 2, &px[l * w], w * 2);
        g_rig.finish();
        check(ok && same_memory(want), "%s, %ux%u at %u,%u of %x, pitch %u", g_where.c_str(), w, h, x, y, at, pitch);
        want = vram();
    }
}

// Masked colour clears of the 6326, which has no colour mask: two logic operations, 2D at the screen's pixel size
void test_masked_clear_6326() {
    for (const PipeFmt fmt : {PipeFmt::kB5G6R5Unorm, PipeFmt::kB8G8R8A8Unorm})
        for (uint32_t mask = 1; mask < 15; ++mask) {
            if (fmt == PipeFmt::kB5G6R5Unorm && ((mask & 7) == 0 || (mask & 7) == 7)) continue;
            open_card(k6326);
            g_where = std::string(kName[k6326]) + ", masked clear";
            auto f = std::make_unique<P::Fixed>();
            std::unique_ptr<P::State> st(new_state(*f));
            st->ncolor = 1, st->color[0] = window(fmt, kColorAt);
            for (uint32_t i = 0; i < kW * kH * P::fmt_info(fmt).bytes; ++i) vram()[kColorAt + i] = g_mem[kColorAt + i] = static_cast<uint8_t>(rnd(256));
            P::Clear c;
            c.mask = abi::kPipeClearColor, rand4(c.color, 0, 1);
            st->blend[0].color_mask = static_cast<uint8_t>(mask), st->scissor_en = true, st->scissor = {rnd(100), rnd(80), 1 + rnd(200), 1 + rnd(100)};
            g_notes.clear();
            const uint64_t fills = g_emu.fills, tris = g_emu.triangles;
            const bool ok = clear_both(*st, c);
            g_rig.finish();
            const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false);
            uint32_t bad = 0;
            for (size_t i = 0; i < hw.size(); ++i) bad += distance(fmt, hw[i], sw[i]) > 1;
            const bool by2d = fmt == PipeFmt::kB5G6R5Unorm;
            check(ok && !bad && g_notes.empty() && (by2d ? g_emu.fills == fills + 2 : g_emu.triangles == tris + 4), "%s: format %u mask %x: %u pixels, %lu fills, %lu triangles, %zu notes",
                  g_where.c_str(), static_cast<uint32_t>(fmt), mask, bad, static_cast<unsigned long>(g_emu.fills - fills), static_cast<unsigned long>(g_emu.triangles - tris), g_notes.size());
        }
}

// The 6326 engines reach 4 MB: what lies above is declined, not drawn
void test_reach_6326() {
    open_card(k6326);
    fb::SisDev& d = g_sis;
    check(S::init_6326(&d, 8u << 20, 0xe0000000u) && d.engine_end == (4u << 20) - (64u << 10), "6326: engine reach %x", d.engine_end);
    d.base.vram_bytes = d.engine_end, g_emu.reach = 4u << 20;
    g_where = "6326 reach";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, 12u << 20);
    Triangles tri;
    random_triangles(tri, 4, 0, *st, false, false, false);
    const uint64_t before = g_emu.triangles;
    check(!dev()->draw_tris(dev(), *st, tri.b) && g_emu.triangles == before, "6326: draw above the reach of the engines");
    check(!dev()->hw_fill_rect(dev(), 5u << 20, 256, 0, 0, 16, 16, 0), "6326: fill above the reach of the engines");
    st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt);
    check(dev()->draw_tris(dev(), *st, tri.b), "6326: draw below");
    g_rig.finish();
}

// Mode setting with no monitor answering on DDC: the fallback mode at the first depth, then the others
void test_modes(CardKind k) {
    open_card(k);
    g_where = std::string(kName[k]) + ", modes";
    fb::SisDev& d = g_sis;
    fb::sis::test::Ports& p = g_emu.ports;
    check(fb::sis_display_init(&d), "%s: display", kName[k]);
    const uint32_t first = k == k300 ? 32 : 16;
    check(d.base.width == 1024 && d.base.height == 768 && d.base.depth() == first && d.mode_clock == 65000, "%s: %ux%u depth %u clock %u", g_where.c_str(),
          d.base.width, d.base.height, d.base.depth(), d.mode_clock);
    fb::sis::Vclk clk;
    const uint8_t vr = k == k300 ? 0x2b : 0x2a; // the 300 keeps SR2A for VCLK 0
    check(fb::sis::vclk_compute(65000, clk) && p.sr[vr] == fb::sis::vclk_num(clk) && p.sr[vr + 1] == fb::sis::vclk_den(clk, k == k300), "%s: VCLK %02x %02x",
          g_where.c_str(), p.sr[vr], p.sr[vr + 1]);
    check(p.cr[0x01] == 1024 / 8 - 1 && p.cr[0x12] == (767 & 0xff), "%s: CRTC display end %02x %02x", g_where.c_str(), p.cr[0x01], p.cr[0x12]);
    check(d.base.hw_set_scanout(dev(), 3 * 4096, false) && p.cr[0x0d] == (3 * 4096 >> 2 & 0xff) && p.cr[0x0c] == (3 * 4096 >> 10 & 0xff), "%s: scanout", g_where.c_str());
    if (k == k6326) {
        check((p.sr[0x06] & 0x1c) == 0x08 && (p.sr[0x27] & 0x30) == 0x10 && (p.sr[0x39] & 0x04) && (p.sr[0x3c] & 0x03) == 0x03 && d.base.pitch == 2048,
              "%s: SR06 %02x SR27 %02x SR39 %02x pitch %u", g_where.c_str(), p.sr[0x06], p.sr[0x27], p.sr[0x39], d.base.pitch);
        check(!d.base.hw_set_mode(dev(), 800, 600, 32), "%s: no 32 bpp scanout", g_where.c_str());
        check(d.base.hw_set_mode(dev(), 800, 600, 24) && (p.sr[0x06] & 0x10) && (p.sr[0x0b] & 0x90) == 0x90 && d.base.pitch == 2400, "%s: 24 bpp", g_where.c_str());
        check(!(p.sr[0x07] & 0x04), "%s: 8 bit DAC for direct colour", g_where.c_str());
    } else {
        check(d.base.pitch == 4096, "%s: pitch %u", g_where.c_str(), d.base.pitch);
        check(d.base.hw_set_mode(dev(), 800, 600, 15) && d.base.depth() == 15 && d.base.pitch == 1600, "%s: 15 bpp", g_where.c_str());
    }
    // 8 bpp TrueColor: RGB 332 through the palette
    check(d.base.hw_set_mode(dev(), 640, 480, 8) && d.base.depth() == 8 && d.base.pitch == 640, "%s: 8 bpp", g_where.c_str());
    const uint32_t c = gpu::fmt2d_expand_rgb(abi::Fmt2d::kRgb332, 0xb5);
    check(p.dac[0xb5 * 3] == (c >> 16 & 0xff) >> 2 && p.dac[0xb5 * 3 + 2] == (c & 0xff) >> 2, "%s: RGB 332 palette", g_where.c_str());
    if (k == k6326) check(p.sr[0x07] & 0x04, "%s: 6 bit DAC data at 8 bpp", g_where.c_str());
    check(!d.base.hw_set_mode(dev(), 4096, 4096, 16), "%s: a mode larger than the memory", g_where.c_str());
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    for (int i = 0; i < kCards; ++i) {
        const auto k = static_cast<CardKind>(i);
        test_modes(k), test_classic_env(k), test_notes(k);
        open_card(k);
        test_upload(), test_levels(), test_render_to_texture(rounds), test_pictures(rounds), test_max_lod();
        if (k == k300) test_2d(rounds);
    }
    test_2d_6326(rounds), test_masked_clear_6326(), test_reach_6326();
    printf("SIS300 TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
