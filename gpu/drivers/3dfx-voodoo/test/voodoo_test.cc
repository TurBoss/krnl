// Host test of the 3dfx Voodoo driver: the command FIFO it writes drives a model of Banshee, Voodoo3 and VSA-100, whose
// pictures are compared with the software pipe drawing the same state and triangles; Voodoo Graphics and Voodoo2 setup,
// 2D and 3D against their model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/3dfx-voodoo/driver.cc"
#include "drivers/3dfx-voodoo/voodoo_display.cc"
#include "drivers/3dfx-voodoo/voodoo_2d.cc"
#include "drivers/3dfx-voodoo/voodoo_3d.cc"
#include "drivers/3dfx-voodoo/voodoo_tiles.cc"
#include "drivers/3dfx-voodoo/sst_init.cc"
#include "drivers/3dfx-voodoo/sst_display.cc"
#include "drivers/3dfx-voodoo/sst_2d.cc"
#include "drivers/3dfx-voodoo/sst_3d.cc"
namespace fb { using namespace voodoo; }
#include "drivers/3dfx-voodoo/test/sst_emu.h"
#include "drivers/common/test/fixed_driver.h"

static emu::Card g_emu;
static emu::SstCard g_sst;
static emu::Card* g_model = &g_emu;

namespace fb::voodoo {
uint32_t r32(uintptr_t, uintptr_t off) { return g_model->read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_model->write(static_cast<uint32_t>(off), v); }
uint16_t r16(uintptr_t, uintptr_t off) { return g_sst.read16(static_cast<uint32_t>(off)); }
void w16(uintptr_t, uintptr_t off, uint16_t v) { g_sst.write16(static_cast<uint32_t>(off), v); }
uint32_t cfg_r32(abi::IoRing*, uint32_t, uint16_t off) { return g_sst.cfg_read(off); }
void cfg_w32(abi::IoRing*, uint32_t, uint16_t off, uint32_t v) { g_sst.cfg_write(off, v); }
void delay_us(uint32_t) {}
} // namespace fb::voodoo

namespace {

using fb::g_voodoo;
namespace V = fb::voodoo;

enum CardKind { kBanshee, kVoodoo3, kVsa100, kCards };
const char* const kName[kCards] = {"Banshee", "Voodoo3", "VSA-100"};
constexpr uint32_t kRing = 256u << 10;

bool vsa() { return g_voodoo.chip == V::Chip::kVsa100; }
bool g_linear = false; // colour and depth of windows in linear rows, the fallback

// Turns what the card does not have into what it has, for the pictures to compare: the notes are in test_notes
// One scene in four keeps the noted modes that are not closest modes for the software draws: the colour sum after
// texturing and border colours.
void scene(P::State& st, P::Fixed& f) {
    const bool soft = !V::is_sst(&g_voodoo) && one_in(4); // the CPU cannot read Voodoo2 textures for the software
    for (uint32_t u = 0; u < 2; ++u) {
        if ((f.unit[u].flags & abi::kPipeEnvEnable) && !V::sampled(&g_voodoo, st.tex[1][u].tex)) f.unit[u].flags = 0; // render targets only
        P::Sampler& s = st.tex[1][u].samp;
        if (s.mip == abi::PipeMipFilter::kLinear) s.mip = abi::PipeMipFilter::kNearest;
        if (s.mip != abi::PipeMipFilter::kNone && s.max_lod > 0 && s.min_lod <= 0) s.mag = s.min;
        const bool linear = s.min == abi::PipeFilter::kLinear || s.mag == abi::PipeFilter::kLinear;
        for (abi::PipeWrap& w : s.wrap)
            if ((w == abi::PipeWrap::kClampToBorder && !soft) || (w == abi::PipeWrap::kClamp && linear)) w = abi::PipeWrap::kClampToEdge;
    }
    // the card sums at the vertices: exact without clamping only
    if (!soft || !fb::tnl::tex_units(st)) f.frag_flags &= ~abi::kPipeFragColorSum;
}

void open_card(CardKind k) {
    g_model = &g_emu;
    g_emu = emu::Card{};
    g_emu.chip = k == kBanshee ? emu::Card::kBanshee : k == kVoodoo3 ? emu::Card::kVoodoo3 : emu::Card::kVsa100;
    g_emu.tmus = k == kBanshee ? 1 : 2;
    g_emu.vram.assign(k == kVsa100 ? 32u << 20 : 16u << 20, 0), g_emu.reset();
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    std::fill(g_vram.begin(), g_vram.end(), 0);
    V::VoodooDev& d = g_voodoo;
    d = V::VoodooDev{};
    d.chip = k == kBanshee ? V::Chip::kBanshee : k == kVoodoo3 ? V::Chip::kVoodoo3 : V::Chip::kVsa100;
    d.base.name = kName[k], d.mmio = 0x1000, d.tmus = g_emu.tmus, d.vram_size = g_emu.vram.size();
    // as the probe places them
    d.ring_dw = kRing / 4, d.ring_off = static_cast<uint32_t>(d.vram_size - kRing), d.cur_off = d.ring_off - 4096, d.null_tex = d.cur_off + 1024;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), d.base.vram_bytes = d.cur_off;
    d.base.width = kW, d.base.height = kH, d.base.pitch = kW * 4, d.base.mode_missing = on_missing;
    d.base.depths = fb::kDepth8 | fb::kDepth16 | fb::kDepth24 | fb::kDepth32;
    (void)d.base.set_depth(32);
    d.base.hw_wait_idle = V::vd_wait_idle, d.base.hw_fill_area = V::vd_fill_area, d.base.hw_copy_area = V::vd_copy_area;
    d.base.hw_fill_rect = V::vd_fill_rect, d.base.hw_blit_2d = V::vd_blit_2d, d.base.hw_set_scanout = V::vd_set_scanout;
    V::init_pipe(&d);
    g_rig = Rig{};
    g_rig.name = kName[k], g_rig.dev = &d.base, g_rig.vram = &g_emu.vram, g_rig.units = d.tmus;
    g_rig.caps = {}, d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.bias_below = g_rig.bias_above = 4; // 4.2 fixed point
    g_rig.cube_border = false, g_rig.mixed_clamps = true, g_rig.stipple4 = true, g_rig.tiled_color = !g_linear;
    d.tile_zs = !g_linear;
    // the combine units have the texture environments of one unit; two units: modulate and replace in any order
    g_rig.classics = d.tmus > 1 ? 1u << kModulateEnv | 1u << kReplaceEnv : 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kBlendEnv | 1u << kAddEnv;
    g_rig.color_fmts = vsa() ? std::vector<PipeFmt>{PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB5G6R5Unorm} : std::vector<PipeFmt>{PipeFmt::kB5G6R5Unorm};
    g_rig.depth_for = [](PipeFmt c) { return c == PipeFmt::kB5G6R5Unorm ? PipeFmt::kZ16Unorm : PipeFmt::kZ24UnormS8Uint; };
    g_rig.trunc8 = true; // without dither the colour is truncated to 565 (emu.h shade)
    g_rig.scene = scene;
    g_rig.open = [k] { open_card(k); };
    g_rig.finish = [] { V::vd_wait_idle(dev()); };
    g_rig.counts = [] {
        char s[160];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu pixels, %lu bumps, %lu fastfills, %lu fills, %lu blits, %lu texel cache flushes, %lu accesses in tiles",
                 n(g_emu.triangles), n(g_emu.pixels), n(g_emu.bumps), n(g_emu.fastfills), n(g_emu.fills), n(g_emu.blits), n(g_emu.flushes), n(g_emu.tiled_px));
        return std::string(s);
    };
}

// --- the combine units against GL texture environments ---

void test_combine(CardKind k, uint32_t rounds) {
    open_card(k);
    auto f = std::make_unique<P::Fixed>();
    uint32_t drawn = 0, noted = 0, wrong_note = 0;
    for (uint32_t round = 0; round < rounds; ++round) {
        *f = {};
        const uint32_t units = 1 + rnd((1u << g_rig.units) - 1);
        bool classic = true;
        for (uint32_t u = 0; u < g_rig.units; ++u) {
            Classic c;
            do c = static_cast<Classic>(rnd(kClassics));
            while (one_in(4) ? false : !(g_rig.classics >> c & 1));
            classic &= (g_rig.classics >> c & 1) != 0;
            classic_env(f->unit[u].env, c, units);
            f->unit[u].flags = abi::kPipeEnvEnable;
        }
        g_notes.clear();
        const V::Combine c = V::combine(dev(), *f, units, g_voodoo.tmus);
        g_emu.r3d[0][0x41] = V::color_path(c), g_emu.r3d[0][0x51] = 0, g_emu.r3d[0][0x52] = c.color1;
        for (uint32_t t = 0; t < 2; ++t) g_emu.r3d[1 + t][0xc0] = V::tex_combine(c.tc[t], c.tca[t]);
        for (uint32_t i = 0; i < 20; ++i) {
            emu::Color tex[2] = {random_color(), random_color()}, src[8 + soft::kUnits] = {}, want = random_color();
            src[8] = tex[0], src[9] = tex[1];
            const emu::Color primary = want;
            for (uint32_t s = 0; s < g_rig.units; ++s) {
                if (!(units >> s & 1)) continue;
                src[0] = tex[s], src[1] = emu::unpack(argb(f->unit[s].env.constant)), src[2] = primary, src[3] = want;
                emu::Color o;
                for (int ch = 0; ch < 4; ++ch) o.c[ch] = env_gl(f->unit[s].env, ch, src);
                want = o;
            }
            emu::Color up{};
            for (int t = static_cast<int>(g_voodoo.tmus) - 1; t >= 0; --t)
                up = g_emu.tmu_combine(static_cast<uint32_t>(t), c.unit[t] >= 0 ? tex[c.unit[t]] : emu::Color{}, up);
            const emu::Color got = g_emu.color_path(primary, up);
            double err = 0;
            for (int ch = 0; ch < 4; ++ch) err = std::max(err, std::fabs(got.c[ch] - want.c[ch]));
            if (g_notes.empty() && !check(err < 1e-9, "%s: units %u environments %u %u: error %g", kName[k], units, f->unit[0].env.op_rgb, f->unit[1].env.op_rgb, err)) return;
        }
        noted += !g_notes.empty(), drawn += g_notes.empty();
        if (classic && !g_notes.empty()) ++wrong_note;
    }
    check(!wrong_note, "%s: %u environments of the pictures reported missing", kName[k], wrong_note);
    printf("%-18s %u environments exact, %u reported missing\n", kName[k], drawn, noted);
}

// --- what Banshee and Voodoo3 draw to: RGB565 ---

// A 565 texture written between two draws of the same state: the texel cache is flushed
void test_upload565() {
    g_where = g_rig.name + ", upload 565";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt);
    f->unit[0].flags = abi::kPipeEnvEnable;
    plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
    P::TexBinding& b = st->tex[1][0];
    b.tex = make_texture(PipeTexTarget::k2D, 8, 8, PipeFmt::kB5G6R5Unorm, 1, kTexAt), b.samp.mip = abi::PipeMipFilter::kNone;
    Triangles tri;
    random_triangles(tri, 1, 1, *st, false, false, false);
    const float at[3][2] = {{-1, -1}, {3 * kW, -1}, {-1, 3 * kH}};
    for (uint32_t i = 0; i < 3; ++i) memcpy(&tri.data[i * tri.b.stride], at[i], 8);
    for (uint32_t i = 0; i < 4; ++i) {
        const std::vector<uint16_t> px(64, static_cast<uint16_t>(rnd(0x10000)));
        const bool ok = dev()->pipe_tex_write(dev(), b.tex, 0, 0, 0, 0, 8, 8, px.data()) && dev()->draw_tris(dev(), *st, tri.b);
        g_rig.finish();
        check(ok && pixels(st->color[0], true) == std::vector<uint32_t>(size_t{kW} * kH, px[0]), "%s %u", g_where.c_str(), i);
    }
}

// An 8-bit 3-3-2 texture (tformat 0) replaces the colour: the 565 window gets its texel
void test_tex332() {
    g_where = g_rig.name + ", 3-3-2 texture";
    check(dev()->pipe_fmt_caps(dev(), PipeFmt::kB2G3R3Unorm) & abi::kFmtCapTexture, "%s: caps", g_where.c_str());
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt);
    f->unit[0].flags = abi::kPipeEnvEnable;
    plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
    P::TexBinding& b = st->tex[1][0];
    b.tex = make_texture(PipeTexTarget::k2D, 8, 8, PipeFmt::kB2G3R3Unorm, 1, kTexAt), b.samp.mip = abi::PipeMipFilter::kNone;
    Triangles tri;
    random_triangles(tri, 1, 1, *st, false, false, false);
    const float at[3][2] = {{-1, -1}, {3 * kW, -1}, {-1, 3 * kH}};
    for (uint32_t i = 0; i < 3; ++i) memcpy(&tri.data[i * tri.b.stride], at[i], 8);
    for (uint32_t i = 0; i < 4; ++i) {
        const uint8_t v = static_cast<uint8_t>(rnd(256));
        const std::vector<uint8_t> px(64, v);
        const bool ok = dev()->pipe_tex_write(dev(), b.tex, 0, 0, 0, 0, 8, 8, px.data()) && dev()->draw_tris(dev(), *st, tri.b);
        g_rig.finish();
        const uint32_t r = v >> 5, g = v >> 2 & 7, bl = v & 3; // replicated to 8 bits, cut to 5-6-5
        const uint32_t r8 = r << 5 | r << 2 | r >> 1, g8 = g << 5 | g << 2 | g >> 1, b8 = bl * 0x55u;
        const uint32_t want = (r8 >> 3) << 11 | (g8 >> 2) << 5 | b8 >> 3;
        size_t bad = 0;
        for (const uint32_t p : pixels(st->color[0], true)) bad += distance(PipeFmt::kB5G6R5Unorm, p, want) > 1;
        check(ok && !bad, "%s %u: %zu pixels", g_where.c_str(), i, bad);
    }
}

// Drawn to a level of a 565 texture and sampled by the next draw without a wait
void test_rtt565(uint32_t rounds) {
    const P::Texture t = make_texture(PipeTexTarget::k2D, 128, 64, PipeFmt::kB5G6R5Unorm, 8, kTexAt);
    auto f = std::make_unique<P::Fixed>();
    for (uint32_t round = 0; round < rounds; ++round) {
        g_where = g_rig.name + ", render to a 565 texture " + std::to_string(round);
        std::unique_ptr<P::State> st(new_state(*f));
        *f = {};
        const uint32_t level = rnd(3);
        st->ncolor = 1, st->color[0] = level_of(t, level, 0);
        const float w = static_cast<float>(st->color[0].width), h = static_cast<float>(st->color[0].height);
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
        uint32_t want[2];
        auto color = [&](float* o, uint32_t& px) {
            const uint32_t bits = rnd(8);
            for (int i = 0; i < 4; ++i) o[i] = static_cast<float>(i == 3 ? 1 : bits >> i & 1);
            px = argb(o);
        };
        color(c.color, want[0]);
        bool ok = dev()->pipe_clear(dev(), *st, c);
        float top[4];
        color(top, want[1]);
        std::vector<float> data;
        quad(data, 0, w / 2, w, h, 0.5f, want[1], nullptr);
        fb::tnl::Batch b;
        b.data = data.data(), b.verts = 6, b.stride = 6;
        ok &= dev()->draw_tris(dev(), *st, b);

        st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt);
        f->unit[0].flags = abi::kPipeEnvEnable;
        plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
        P::TexBinding& tb = st->tex[1][0];
        tb.tex = t, tb.tex.base_level = level, tb.samp.mip = abi::PipeMipFilter::kNone, tb.samp.mag = tb.samp.min = abi::PipeFilter::kNearest;
        float tc[4][3] = {};
        corners(t, level, 0, tc);
        std::vector<float> show;
        quad(show, 1, 0, w, h, 0, ~0u, tc);
        b.data = show.data(), b.verts = 6, b.stride = 10, b.units = 1;
        ok &= dev()->draw_tris(dev(), *st, b);
        g_rig.finish();
        const std::vector<uint32_t> px = pixels(st->color[0], true);
        uint32_t bad = 0;
        auto to565 = [](uint32_t v) { return (v >> 19 & 31) << 11 | (v >> 10 & 63) << 5 | (v >> 3 & 31); };
        for (uint32_t y = 0; y < static_cast<uint32_t>(h); ++y)
            for (uint32_t x = 0; x < static_cast<uint32_t>(w); ++x) bad += px[y * kW + x] != to565(want[x >= static_cast<uint32_t>(w) / 2]);
        check(ok && !bad, "%s: level %u, %u wrong pixels", g_where.c_str(), level, bad);
    }
}

// Masked clears of 565 colour and Z16 depth: the hardware has no channel masks at 16 bpp
void test_clear565(uint32_t rounds) {
    g_rig.open();
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt), st->zs = window(PipeFmt::kZ16Unorm, kDepthAt);
    for (uint32_t round = 0; round < rounds; ++round) {
        g_where = g_rig.name + ", 565 clear " + std::to_string(round);
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | (rnd(2) ? abi::kPipeClearNoMasks : 0u);
        rand4(c.color, 0, 1), c.depth = frnd(0, 1);
        st->blend[0].color_mask = rnd(2) ? 15 : 0, st->ds.depth_write = rnd(2);
        st->scissor_en = rnd(2), st->scissor = {rnd(kW), rnd(kH), 1 + rnd(kW), 1 + rnd(kH)};
        g_notes.clear();
        const bool ok = clear_both(*st, c);
        g_rig.finish();
        const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false), hz = pixels(st->zs, true), sz = pixels(st->zs, false);
        uint32_t bad = 0, at = 0;
        for (size_t i = 0; i < hw.size(); ++i)
            if (distance(PipeFmt::kB5G6R5Unorm, hw[i], sw[i]) > 8 || distance(PipeFmt::kZ16Unorm, hz[i], sz[i]) > 1) ++bad, at = static_cast<uint32_t>(i);
        check(ok && !bad && g_notes.empty(), "%s: %u pixels differ, colour %04x %04x depth %04x %04x at %u, %u", g_where.c_str(), bad, hw[at], sw[at], hz[at], sz[at], at % kW, at / kW);
    }
}

// The colour sum at the vertices: exact while no sum clamps, a note where one does
void test_color_sum() {
    g_rig.open();
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt), f->frag_flags = abi::kPipeFragColorSum;
    for (const bool clamp : {false, true}) {
        g_where = g_rig.name + (clamp ? ", colour sum beyond 1" : ", colour sum");
        Triangles tri;
        random_triangles(tri, 8, 0, *st, false, true, false);
        for (uint32_t i = 0; i < tri.b.verts; ++i) {
            auto* v = reinterpret_cast<fb::tnl::Vertex*>(&tri.data[size_t{i} * tri.b.stride]);
            if (!clamp) v->argb &= 0xff7f7f7fu, v->spec &= 0xff7f7f7fu;
            else v->argb |= 0x00800000u, v->spec |= 0x00800000u;
        }
        g_notes.clear();
        const bool ok = dev()->draw_tris(dev(), *st, tri.b);
        on_reference(*st, nullptr, &tri.b);
        g_rig.finish();
        const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false);
        uint32_t bad = 0;
        for (size_t i = 0; i < hw.size(); ++i) bad += distance(PipeFmt::kB5G6R5Unorm, hw[i], sw[i]) > 18;
        if (!clamp) check(ok && !bad && g_notes.empty(), "%s: %u pixels differ", g_where.c_str(), bad);
        else check(ok && g_notes == std::set<std::string>{"colour sum beyond full intensity"}, "%s: note", g_where.c_str());
        if (clamp) note_in_software("colour sum beyond full intensity", *st, tri);
    }
}

// --- buffers in tiles ---

// Colour buffers in tiles: CPU views, reads and the 2D engine, also with linear rows, against a linear copy
void test_tiles(uint32_t rounds) {
    g_rig.open();
    const uint64_t before = g_emu.tiled_px;
    for (const PipeFmt fmt : g_rig.color_fmts) {
        g_where = g_rig.name + ", tiles";
        const uint32_t n = P::fmt_info(fmt).bytes, w = 200 + rnd(300), h = 50 + rnd(200), lpitch = w * n, lin = 10u << 20;
        fb::ColorSurf c, l;
        c.fmt = l.fmt = fmt, c.width = l.width = w, c.height = l.height = h, c.use = abi::kTexUseTarget;
        check(dev()->color_layout(dev(), c) && c.tiling && c.bytes >= uint64_t{c.pitch} * h && !(c.align % 8192) && c.shows, "%s: layout", g_where.c_str());
        c.vram_off = 6u << 20, l.vram_off = lin, l.pitch = lpitch, l.bytes = uint64_t{lpitch} * h;
        std::vector<uint8_t> want(size_t{w} * h * n);
        for (uint8_t& b : want) b = static_cast<uint8_t>(rnd(256));
        for (uint32_t i = 0; i < lpitch * h; ++i) vram()[lin + i] = static_cast<uint8_t>(rnd(256));
        fb::CpuRows v;
        const P::Rect all{0, 0, w, h};
        check(dev()->color_cpu_begin(dev(), c, all, false, v), "%s: view", g_where.c_str());
        for (uint32_t y = 0; y < h; ++y) memcpy(v.at + size_t{y} * v.pitch, &want[size_t{y} * w * n], w * n);
        dev()->color_cpu_end(dev(), c, all, true);
        for (uint32_t round = 0; round < rounds; ++round) {
            const uint32_t op = rnd(5), rw = 1 + rnd(w / 2), rh = 1 + rnd(h / 2), x = rnd(w - rw), y = rnd(h - rh), sx = rnd(w - rw), sy = rnd(h - rh);
            const uint32_t px = rnd(~0u) & (n == 4 ? 0xffffffu : 0xffffu);
            fb::ColorOp o;
            o.bytes = n, o.dst = &c, o.src = &c, o.x = x, o.y = y, o.w = rw, o.h = rh, o.sx = sx, o.sy = sy, o.pixel = px;
            const std::vector<uint8_t> old = want;
            std::vector<uint8_t> lwant(vram().begin() + lin, vram().begin() + lin + lpitch * h);
            if (op == 0) {
                o.kind = fb::ColorOpKind::kFill;
                for (uint32_t j = 0; j < rh; ++j)
                    for (uint32_t i = 0; i < rw; ++i) memcpy(&want[(size_t{y + j} * w + x + i) * n], &px, n);
            } else if (op == 1 || op == 3) { // from itself or from linear rows
                o.kind = fb::ColorOpKind::kCopy, o.src = op == 1 ? &c : &l;
                for (uint32_t j = 0; j < rh; ++j)
                    memcpy(&want[(size_t{y + j} * w + x) * n], op == 1 ? &old[(size_t{sy + j} * w + sx) * n] : &lwant[(sy + j) * lpitch + sx * n], rw * n);
            } else if (op == 4) { // to linear rows
                o.kind = fb::ColorOpKind::kCopy, o.dst = &l;
                for (uint32_t j = 0; j < rh; ++j) memcpy(&lwant[(y + j) * lpitch + x * n], &old[(size_t{sy + j} * w + sx) * n], rw * n);
            } else { // a part of the CPU view
                const P::Rect r{x, y, rw, rh};
                check(dev()->color_cpu_begin(dev(), c, r, true, v), "%s: view of a part", g_where.c_str());
                for (uint32_t j = 0; j < rh; ++j) {
                    check(!memcmp(v.at + size_t{j} * v.pitch, &want[(size_t{y + j} * w + x) * n], rw * n), "%s: view row %u", g_where.c_str(), j);
                    for (uint32_t i = 0; i < rw * n; ++i) v.at[size_t{j} * v.pitch + i] = want[(size_t{y + j} * w + x) * n + i] = static_cast<uint8_t>(rnd(256));
                }
                dev()->color_cpu_end(dev(), c, r, true);
            }
            if (op != 2) check(dev()->color_2d(dev(), o), "%s: 2D operation %u", g_where.c_str(), op);
            g_rig.finish();
            std::vector<uint8_t> got(want.size());
            const bool same = dev()->color_read(dev(), c, all, got.data(), w * n) && got == want && std::equal(lwant.begin(), lwant.end(), vram().begin() + lin);
            if (!check(same, "%s: operation %u, %ux%u at %u,%u from %u,%u", g_where.c_str(), op, rw, rh, x, y, sx, sy)) return;
        }
    }
    check(g_emu.tiled_px > before, "%s: no access in tiles", g_where.c_str());
}

// A buffer in tiles on the desktop, then the linear screen again
void test_show() {
    g_rig.open();
    g_where = g_rig.name + ", desktop in tiles";
    const PipeFmt fmt = vsa() ? PipeFmt::kB8G8R8A8Unorm : PipeFmt::kB5G6R5Unorm;
    const uint32_t n = P::fmt_info(fmt).bytes;
    (void)dev()->set_depth(n * 8), g_voodoo.base.pitch = kW * n;
    fb::ColorSurf c;
    c.fmt = fmt, c.width = kW, c.height = kH, c.use = abi::kTexUseTarget | abi::kTexUseScanout;
    check(dev()->color_layout(dev(), c) && c.shows, "%s: layout", g_where.c_str());
    c.vram_off = 6u << 20;
    std::vector<uint8_t> want(size_t{kW} * kH * n);
    for (uint8_t& b : want) b = static_cast<uint8_t>(rnd(256));
    fb::CpuRows v;
    const P::Rect all{0, 0, kW, kH};
    check(dev()->color_cpu_begin(dev(), c, all, false, v), "%s: view", g_where.c_str());
    for (uint32_t y = 0; y < kH; ++y) memcpy(v.at + size_t{y} * v.pitch, &want[size_t{y} * kW * n], kW * n);
    dev()->color_cpu_end(dev(), c, all, true);
    auto bad = [&](uint64_t at, uint32_t pitch) {
        uint32_t k = 0;
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) {
                uint32_t p = 0;
                memcpy(&p, at == ~uint64_t{0} ? &want[(size_t{y} * kW + x) * n] : &vram()[at + y * pitch + x * n], n);
                k += g_emu.shown(x, y, n) != p;
            }
        return k;
    };
    uint32_t wrong = dev()->color_show(dev(), c, false) && (g_emu.vid_cfg >> 24 & 1) ? bad(~uint64_t{0}, 0) : kW * kH;
    check(!wrong, "%s: %u pixels shown wrong", g_where.c_str(), wrong);
    wrong = dev()->hw_set_scanout(dev(), 0, false) && !(g_emu.vid_cfg >> 24 & 1) && (g_emu.vid_stride & 0x7fff) == kW * n ? bad(0, kW * n) : kW * kH;
    check(!wrong, "%s: linear screen after the tiles, %u pixels wrong", g_where.c_str(), wrong);
}

// The depth buffer of a window: gpu-srv sizes it and reads it back through the driver; its tiles start on an odd page
void test_window_depth() {
    g_rig.open();
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    gpusrv::PipeClient* pc = gpusrv::pipe_client_create();
    check(gpusrv::pipe_set_fixed(dev(), *pc), "%s: fixed level", g_rig.name.c_str());
    for (const PipeFmt fmt : {PipeFmt::kZ16Unorm, PipeFmt::kZ24UnormS8Uint}) {
        if (fmt == PipeFmt::kZ24UnormS8Uint && !vsa()) continue;
        g_where = g_rig.name + ", depth of a window";
        const uint32_t cpp = P::fmt_info(fmt).bytes, pitch = kW * cpp;
        gpusrv::BoView v;
        v.in_vram = true, v.vram = kDepthAt, v.width = kW, v.height = kH, v.pitch = pitch, v.bpp = cpp * 8;
        v.flags = cpp == 2 ? abi::kGemFlagDepth : abi::kGemFlagDepth24S8;
        const uint64_t bytes = gpusrv::zs_layout_bytes(dev(), fmt, kW, kH, pitch, pc);
        v.size = std::max(bytes, uint64_t{pitch} * kH);
        check(bytes && gpusrv::bo_driver_zs(dev(), v, pc), "%s: in tiles", g_where.c_str());
        st->zs = window(fmt, kDepthAt), st->scissor_en = true;
        P::Clear c;
        c.mask = abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
        std::vector<uint32_t> want(size_t{kW} * kH), got(want.size());
        for (uint32_t i = 0; i < 40; ++i) {
            st->scissor = {i ? rnd(kW) : 0, i ? rnd(kH) : 0, i ? 1 + rnd(150) : kW, i ? 1 + rnd(100) : kH};
            const uint32_t z = rnd(0x10000);
            c.depth = static_cast<float>(z) / 65535, c.stencil = static_cast<uint8_t>(i);
            dev()->pipe_clear(dev(), *st, c);
            for (uint32_t y = st->scissor.y; y < std::min(kH, st->scissor.y + st->scissor.h); ++y)
                for (uint32_t x = st->scissor.x; x < std::min(kW, st->scissor.x + st->scissor.w); ++x) want[y * kW + x] = cpp == 2 ? z : (z << 8 | z >> 8) | i << 24;
        }
        g_rig.finish();
        check((g_emu.r3d[0][0x7b] & 0x1000) && (g_emu.r3d[0][0x7c] & 0x8000), "%s: tiles at %x stride %x", g_where.c_str(), g_emu.r3d[0][0x7b], g_emu.r3d[0][0x7c]);
        const bool ok = gpusrv::bo_read_zs(dev(), v, {0, 0, kW, kH}, got.data());
        uint32_t bad = 0;
        for (size_t i = 0; i < want.size(); ++i) bad += distance(fmt, got[i], want[i]) > 1;
        check(ok && !bad, "%s: %u pixels", g_where.c_str(), bad);
    }
    gpusrv::pipe_client_destroy(dev(), pc);
}

// --- what the hardware has not is named ---

void test_notes() {
    open_card(kVsa100);
    const P::Texture tex = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 6, kTexAt);
    auto run = [&](const char* name, bool textured, auto&& set) { expect_note(name, textured ? &tex : nullptr, [] { return g_emu.triangles; }, set); };
    run("blend factor", false, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = s.blend[0].src_a = abi::PipeBlendFactor::kConstColor; });
    run("blend equation", false, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kMin; });
    run("logic operation", false, [](P::State& s, P::Fixed&) { s.blend[0].logic = true, s.blend[0].logic_op = abi::PipeLogicOp::kXor; });
    run("two-sided stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.back.ref = 3; });
    run("colour sum after texturing", true, [](P::State&, P::Fixed& f) { f.frag_flags |= abi::kPipeFragColorSum; });

    run("trilinear filtering", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mip = abi::PipeMipFilter::kLinear; });
    run("mipmaps with other filters for minification and magnification", true, [](P::State& s, P::Fixed&) {
        P::Sampler& m = s.tex[1][0].samp;
        m.mip = abi::PipeMipFilter::kNearest, m.min = abi::PipeFilter::kLinear, m.mag = abi::PipeFilter::kNearest;
    });
    run("texture border", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClampToBorder; });
    run("texture environment", true, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kDot3Rgb); });
    run("polygon stipple beyond 8x4 pixels", false, [](P::State& s, P::Fixed&) {
        s.rs.flags |= abi::kPipeRsPolyStipple;
        for (uint32_t y = 0; y < 32; ++y) s.rs.poly_stipple[y] = 0x80000000u >> y;
    });
    printf("notes: %u states drawn in software\n", g_note_software);
}

// --- display ---

void test_pll() {
    uint32_t worst = 0;
    for (uint32_t khz = 20000; khz <= 350000; khz += 250) {
        uint32_t got;
        const uint32_t v = V::pll_value(khz, &got), n = v >> 8 & 255, m = v >> 2 & 63, k = v & 3;
        const double f = 14318.18 * (n + 2) / (m + 2) / (1 << k); // spec 9.1
        const uint32_t err = static_cast<uint32_t>(std::fabs(f - khz) * 1000 / khz);
        worst = std::max(worst, err);
        if (!check(!(v >> 16) && m < 57 && err <= 5 && std::fabs(f - got) < 2, "pll %u kHz: n %u m %u k %u is %g kHz", khz, n, m, k, f)) return;
    }
    printf("pixel clocks within %u per mille\n", worst);
}

void test_edid() {
    open_card(kVoodoo3);
    std::vector<uint8_t>& e = g_emu.ddc.edid;
    e.assign(128, 0);
    memset(&e[1], 255, 6);
    e[18] = 1, e[19] = 3, e[20] = 0x80, e[24] = 2, e[35] = 0x21;
    constexpr uint8_t kXga[] = {0x64, 0x19, 0, 0x40, 0x41, 0, 0x26, 0x30, 24, 136, 0x36, 0, 64, 240, 16, 0, 0, 0x18}; // 1024x768 at 60 Hz
    memcpy(&e[54], kXga, sizeof(kXga));
    for (int i = 0; i < 127; ++i) e[127] = static_cast<uint8_t>(e[127] - e[i]);
    V::read_edid(&g_voodoo);
    fb::modes::ModeTiming m;
    const bool pref = g_voodoo.edid.valid && fb::modes::mode_preferred(g_voodoo.edid, 300000, m);
    check(g_voodoo.base.edid_len == 128 && pref && m.hdisplay == 1024 && m.vdisplay == 768, "EDID over DDC: %u bytes", static_cast<uint32_t>(g_voodoo.base.edid_len));
}

// --- Voodoo Graphics and Voodoo2 ---

struct SstBoard {
    const char* name;
    emu::Card::Chip chip;
    emu::SstCard::Dac dac;
    uint32_t fb_mb, tmus, tmu_mb[2];
    uint16_t width; // of the mode taken, 0: none
};

void sst_power_on(const SstBoard& b) {
    g_sst = emu::SstCard{};
    g_sst.chip = b.chip, g_sst.dac = b.dac, g_sst.tmus = b.tmus, g_sst.fb_size = b.fb_mb << 20;
    for (uint32_t t = 0; t < 2; ++t) g_sst.tmu_size[t] = (t < b.tmus ? b.tmu_mb[t] : 1) << 20;
    g_sst.power_on();
    g_sst.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    std::fill(g_sst.vram.begin(), g_sst.vram.end(), 0xa5);
    g_model = &g_sst;
}

// As the probe with voodoo=1 makes it: the Voodoo keeps the monitor from the first mode set
V::VoodooDev& sst_dev(const SstBoard& b) {
    V::VoodooDev& d = g_voodoo;
    d = V::VoodooDev{};
    d.chip = b.chip == emu::Card::kCvg ? V::Chip::kCvg : V::Chip::kSst1, d.base.name = b.name, d.rev = 2, d.sst.console = true;
    d.mmio = reinterpret_cast<uintptr_t>(g_sst.view.data()) - fb::kSstLfb; // the LFB is the model's view of the screen
    return d;
}

void test_sst_pll() {
    uint32_t worst = 0;
    for (uint32_t khz = 16000; khz <= 135000; khz += 125) {
        uint32_t m, n, p;
        const int32_t got = V::sst_calc_pll(khz, m, n, p);
        const double f = 14318.18 * (m + 2) / (n + 2) / (1 << p); // sstfb, the ICS5342 and ATT20C409 data sheets
        const uint32_t err = static_cast<uint32_t>(std::fabs(f - khz) * 1000 / khz);
        worst = std::max(worst, err);
        if (!check(got > 0 && m < 128 && n < 32 && p < 4 && khz * (1u << p) <= 260000 && err <= 5 && std::fabs(f - got) < 3, "Voodoo pll %u kHz: m %u n %u p %u is %g kHz", khz, m, n, p, f))
            return;
    }
    printf("Voodoo pixel clocks within %u per mille\n", worst);
}

// The screen as the front buffer of the mode in the model
uint32_t sst_screen_diff(const std::vector<uint16_t>& want, uint32_t w, uint32_t h) {
    uint32_t bad = 0;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const bool b = g_sst.pixel(0, x, y) != want[y * 1024 + x];
            if (b && bad < 4) printf("  pixel %u,%u: %04x, want %04x\n", x, y, g_sst.pixel(0, x, y), want[y * 1024 + x]);
            bad += b;
        }
    return bad;
}

// Voodoo2: blitter fills and copies through the command FIFO against a copy of the screen, the ring wrapping, lfbMode
// through the FIFO, a lockup the reset repairs and one it does not
void test_sst_2d(const SstBoard& b, V::VoodooDev& d) {
    fb::FbDev* dv = &d.base;
    const uint32_t w = d.sst.mode.hdisplay, h = d.sst.mode.vdisplay;
    std::vector<uint16_t> want(size_t{1024} * h, 0);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) want[y * 1024 + x] = static_cast<uint16_t>(g_sst.pixel(0, x, y));
    const uint32_t ring_kb = d.ring_dw / 256u;
    uint32_t refused = 0;
    for (uint32_t i = 0; i < 20000; ++i) {
        const uint32_t rw = 1 + rnd(i % 50 ? 24 : w), rh = 1 + rnd(i % 50 ? 24 : h), x = rnd(w - rw + 1), y = rnd(h - rh + 1);
        if (rnd(3)) {
            const auto px = static_cast<uint16_t>(rnd(0x10000));
            refused += !dv->hw_fill_area(dv, {0, 2048, x, y}, rw, rh, 2, px);
            for (uint32_t j = 0; j < rh; ++j)
                for (uint32_t k = 0; k < rw; ++k) want[(y + j) * 1024 + x + k] = px;
        } else {
            const uint32_t sx = rnd(w - rw + 1), sy = rnd(h - rh + 1);
            refused += !dv->hw_copy_area(dv, {0, 2048, x, y}, {0, 2048, sx, sy}, rw, rh, 2);
            std::vector<uint16_t> t(size_t{rw} * rh);
            for (uint32_t j = 0; j < rh; ++j)
                for (uint32_t k = 0; k < rw; ++k) t[j * rw + k] = want[(sy + j) * 1024 + sx + k];
            for (uint32_t j = 0; j < rh; ++j)
                for (uint32_t k = 0; k < rw; ++k) want[(y + j) * 1024 + x + k] = t[j * rw + k];
        }
    }
    // the LFB view moved by a row and a column: rows of 2048 bytes
    refused += !dv->hw_fill_area(dv, {2048 * 3 + 2 * 5, 2048, 1, 2}, 7, 4, 2, 0x1234);
    for (uint32_t j = 0; j < 4; ++j)
        for (uint32_t k = 0; k < 7; ++k) want[(5 + j) * 1024 + 6 + k] = 0x1234;
    dv->hw_wait_idle(dv);
    const uint32_t bad = sst_screen_diff(want, w, h);
    check(!refused && !bad && g_sst.jumps >= 2 && d.seq_retired == d.seq_queued, "%s: blits %u refused, %u pixels wrong, %lu ring wraps of %u KiB", b.name, refused, bad,
          static_cast<unsigned long>(g_sst.jumps), ring_kb);
    check(!dv->hw_fill_area(dv, {0, 2048, w - 3, 0}, 4, 1, 2, 0) && !dv->hw_fill_area(dv, {0, 4096, 0, 0}, 4, 1, 2, 0) &&
              !dv->hw_copy_area(dv, {0, 2048, 0, 0}, {0, 2048, 0, h - 1}, 1, 2, 2) && !dv->hw_fill_area(dv, {0, 2048, 0, 0}, 4, 1, 4, 0),
          "%s: blit outside of the screen taken", b.name);

    // lfbMode while the FIFO runs: direct writes would be dropped
    V::sst_lfb_mode(&d, fb::kSstLfb565 | fb::kSstBufBack << fb::kSstLfbWrBufShift);
    V::sst_lfb_mode(&d, fb::kSstLfb565);
    check((g_sst.reg(0x114) & 0x3f) == 0, "%s: lfbMode %x", b.name, g_sst.reg(0x114));

    // a lockup the graphics reset clears: the mode comes back with cleared buffers
    g_sst.hang = true;
    dv->hw_fill_area(dv, {0, 2048, 0, 0}, 8, 8, 2, 0xffff);
    dv->hw_wait_idle(dv);
    std::fill(want.begin(), want.end(), 0);
    refused = !dv->hw_fill_area(dv, {0, 2048, 10, 10}, 30, 20, 2, 0x7e0);
    for (uint32_t j = 0; j < 20; ++j)
        for (uint32_t k = 0; k < 30; ++k) want[(10 + j) * 1024 + 10 + k] = 0x7e0;
    dv->hw_wait_idle(dv);
    check(!dv->hw_lost && !g_sst.hang && g_sst.shown() && d.sst.mode.hdisplay == w && !refused && !sst_screen_diff(want, w, h), "%s: after a lockup lost %d, shown %d",
          b.name, dv->hw_lost, g_sst.shown());
}

// Memory, TMUs and DAC as the driver finds them; the mode it takes, its registers and the buffers it clears
void test_sst_board(const SstBoard& b) {
    g_where = b.name;
    sst_power_on(b);
    V::VoodooDev& d = sst_dev(b);
    fb::FbDev* dv = V::sst_open(d);
    if (!b.width) {
        check(!dv && !g_sst.shown(), "%s: taken without a usable configuration", b.name);
        return;
    }
    if (!check(dv, "%s: not opened", b.name)) return;
    const uint32_t want_dac = b.dac == emu::SstCard::kIcs ? 1 : b.dac == emu::SstCard::kAtt ? 2 : 3;
    check(static_cast<uint32_t>(d.sst.dac) == want_dac && d.sst.fb_size == g_sst.fb_size && d.tmus == b.tmus && d.sst.tmu_size[0] == g_sst.tmu_size[0] &&
              (b.tmus < 2 || d.sst.tmu_size[1] == g_sst.tmu_size[1]),
          "%s: DAC %u, %u KiB, %u TMUs of %u and %u KiB", b.name, static_cast<uint32_t>(d.sst.dac), d.sst.fb_size >> 10, d.tmus, d.sst.tmu_size[0] >> 10,
          d.sst.tmu_size[1] >> 10);
    const fb::modes::ModeTiming m = d.sst.mode;
    if (!check(dv->width == b.width && m.hdisplay == b.width && dv->pitch == 2048 && dv->bpp == 16, "%s: mode %ux%u pitch %u", b.name, dv->width, dv->height, dv->pitch)) return;
    const uint32_t tiles = (b.width + 63) / 64 * 2, offset = tiles * ((m.vdisplay + 31) / 32) / 2;
    check(g_sst.tiles_x() == tiles && (g_sst.reg(0x218) >> 11 & 0x1ff) == offset && (g_sst.reg(0x20c) & 0xfff) == m.hdisplay - 1u &&
              (g_sst.reg(0x20c) >> 16 & 0xfff) == m.vdisplay,
          "%s: %u tiles, buffer offset %u, dimensions %x", b.name, g_sst.tiles_x(), g_sst.reg(0x218) >> 11 & 0x1ff, g_sst.reg(0x20c));
    const uint32_t hs = m.hsync_end - m.hsync_start, vs = m.vsync_end - m.vsync_start;
    check(g_sst.reg(0x220) == ((m.htotal - hs - 1u) << 16 | (hs - 1u)) && g_sst.reg(0x224) == ((m.vtotal - vs) << 16 | vs) &&
              g_sst.reg(0x208) == ((m.vtotal - m.vsync_end) << 16 | (m.htotal - m.hsync_end - 2u)),
          "%s: sync %x %x, back porch %x", b.name, g_sst.reg(0x220), g_sst.reg(0x224), g_sst.reg(0x208));
    const uint32_t vk = g_sst.video_khz, gk = g_sst.gfx_khz, want_gfx = b.chip == emu::Card::kCvg ? d.sst.grxclk * 1000 : 50000;
    check(std::abs(static_cast<int32_t>(vk - m.clock)) * 200 <= static_cast<int32_t>(m.clock) && std::abs(static_cast<int32_t>(gk - want_gfx)) * 200 <= static_cast<int32_t>(want_gfx) &&
              d.sst.grxclk >= 50,
          "%s: pixel clock %u kHz of %u, graphics clock %u kHz of %u", b.name, vk, m.clock, gk, want_gfx);
    const bool bpp16 = b.dac == emu::SstCard::kIcs ? g_sst.ics_cmd == 0x50 : (g_sst.cr0 & 0xf0) == 0x30 && !(g_sst.cr0 & 9);
    check(bpp16 && g_sst.shown() && d.sst.relay, "%s: DAC 16 bpp %d, relay %d", b.name, bpp16, g_sst.shown());
    check(g_sst.gamma[32] == 0xffffff && g_sst.gamma[16] == 0x808080, "%s: gamma %x %x", b.name, g_sst.gamma[16], g_sst.gamma[32]);

    // all three buffers of the mode cleared
    uint32_t dirty = 0;
    for (uint32_t buf = 0; buf < 3; ++buf)
        for (uint32_t y = 0; y < m.vdisplay; ++y)
            for (uint32_t x = 0; x < m.hdisplay; ++x) dirty += g_sst.mem_get(g_sst.phys(buf, x, y)) != 0;
    check(!dirty, "%s: %u pixels of the buffers not cleared", b.name, dirty);

    // the screen through the LFB: CPU rows of 2048 bytes land in the front buffer's tiles
    g_sst.viewing = true, g_sst.view_out();
    volatile uint16_t* px = reinterpret_cast<volatile uint16_t*>(dv->pixels);
    for (uint32_t y = 0; y < m.vdisplay; y += 7)
        for (uint32_t x = 0; x < m.hdisplay; x += 3) px[y * 1024 + x] = static_cast<uint16_t>(x * 31 + y);
    g_sst.view_in();
    uint32_t wrong = 0;
    for (uint32_t y = 0; y < m.vdisplay; y += 7)
        for (uint32_t x = 0; x < m.hdisplay; x += 3) wrong += g_sst.pixel(0, x, y) != static_cast<uint16_t>(x * 31 + y);
    check(!wrong, "%s: %u pixels written through the LFB are wrong", b.name, wrong);
    g_sst.viewing = false;

    // the modes the memory and the chip carry
    gpu::Vec<abi::DrmModeInfo> modes;
    dv->hw_get_modes(dv, modes);
    uint32_t largest = 0, preferred = 0;
    for (const abi::DrmModeInfo& o : modes) largest = std::max(largest, o.width), preferred += (o.flags & abi::kDrmModeFlagPreferred) != 0;
    check(largest == b.width && preferred == 1 && !dv->hw_set_mode(dv, 1024, 768, 16) && !dv->hw_set_mode(dv, 640, 480, 32), "%s: largest mode %u, %u preferred", b.name,
          largest, preferred);
    fb::modes::ModeTiming il;
    check(fb::modes::mode_dmt(640, 480, 60, false, il) && (il.flags |= fb::modes::kModeInterlace, !V::sst_mode_fits(&d, il)), "%s: interlaced mode taken", b.name);
    if (b.width > 640) check(dv->hw_set_mode(dv, 640, 480, 16) && d.sst.mode.hdisplay == 640 && g_sst.tiles_x() == 20 && g_sst.shown(), "%s: 640x480 after %u", b.name, b.width);

    if (b.chip == emu::Card::kCvg) test_sst_2d(b, d);
    else check(!dv->hw_fill_area && !dv->hw_copy_area && !dv->hw_2d_accel, "%s: 2D without a blitter", b.name);

    // gpu-srv ends: the monitor back to the VGA card
    dv->hw_stop(dv);
    check(!g_sst.shown() && !d.sst.relay, "%s: relay still on the Voodoo", b.name);
    printf("%s: %u KiB, %u TMUs, %ux%u at %u kHz, graphics clock %u MHz, %lu triangles\n", b.name, d.sst.fb_size >> 10, d.tmus, b.width, m.vdisplay, m.clock, d.sst.grxclk,
           static_cast<unsigned long>(g_sst.triangles));
}

// --- Voodoo Graphics and Voodoo2 3D ---

std::vector<uint8_t> g_scratch; // the rig's linear memory: the cards have none outside their buffers

// At 640x480, the rig on it: windows on the buffers of the mode, textures in TMU memory. A Voodoo2 of 4 MiB with TMUs of
// 4 MiB, a Voodoo Graphics of 2 MiB with TMUs of 2 MiB
void open_sst3d(bool cvg, uint32_t tmus, bool console = true) {
    static const SstBoard kBoards[2][2] = {
        {{"Voodoo Graphics 3D, 1 TMU", emu::Card::kSst1, emu::SstCard::kAtt, 2, 1, {2, 0}, 640},
         {"Voodoo Graphics 3D, 2 TMUs", emu::Card::kSst1, emu::SstCard::kAtt, 2, 2, {2, 2}, 640}},
        {{"Voodoo2 3D, 1 TMU", emu::Card::kCvg, emu::SstCard::kTi, 4, 1, {4, 0}, 640}, {"Voodoo2 3D, 2 TMUs", emu::Card::kCvg, emu::SstCard::kTi, 4, 2, {4, 4}, 640}}};
    const SstBoard& b = kBoards[cvg][tmus > 1];
    sst_power_on(b);
    V::VoodooDev& d = sst_dev(b);
    d.sst.console = console;
    fb::FbDev* dv = V::sst_open(d);
    check(dv && dv->hw_set_mode(dv, 640, 480, 16) && dv->draw_tris, "%s: not opened", b.name);
    d.base.mode_missing = on_missing;
    g_sst.viewing = true, g_sst.stale = true;
    g_scratch.assign(16u << 20, 0);
    g_rig = Rig{};
    g_rig.name = b.name, g_rig.dev = &d.base, g_rig.vram = &g_scratch, g_rig.units = d.tmus;
    g_rig.caps = {}, d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.bias_below = g_rig.bias_above = 4;
    g_rig.cube_border = false, g_rig.mixed_clamps = true, g_rig.stipple4 = true, g_rig.tiled_color = true;
    g_rig.classics = d.tmus > 1 ? 1u << kModulateEnv | 1u << kReplaceEnv : 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kBlendEnv | 1u << kAddEnv;
    g_rig.color_fmts = {PipeFmt::kB5G6R5Unorm};
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ16Unorm; };
    g_rig.tex_at = static_cast<uint32_t>(V::kSstTexBase) + kTexRoom;
    g_rig.second_at = static_cast<uint32_t>(V::sst_slot(2)); // aux is the one depth buffer: copies stay in it
    g_rig.trunc8 = true;
    // the window's colour on the back buffer, its depth on aux, as gpu-srv's BOs are placed
    g_rig.place = [](P::Surface& s) {
        fb::FbDev* dv = dev();
        const bool depth = P::fmt_info(s.fmt).kind == P::kDepth;
        dv->hw_bo_unplace(dv, V::sst_slot(depth ? 2 : 0), 0), dv->hw_bo_unplace(dv, V::sst_slot(depth ? 2 : 1), 0);
        fb::ColorSurf c = color_surf(s);
        fb::BoPlace q;
        q.kind = depth ? fb::BoKind::kDepth : fb::BoKind::kColor, q.color = depth ? nullptr : &c, q.width = s.width, q.height = s.height, q.bytes = s.mem.size;
        uint64_t off = 0;
        check(dv->hw_bo_place(dv, q, off), "%s: placing a window buffer", g_where.c_str());
        s.mem.vram = off;
    };
    // the texels of each TMU where the driver's registers put the level, stretched levels at every repeat
    g_rig.tex_pixels = [](const P::Texture& t, uint32_t level, uint32_t, uint8_t* out) {
        V::TexLayout o;
        uint64_t at;
        if (!V::sst_tex_layout(t, o) || !V::tex_address(&g_voodoo, t, o, at)) return false;
        const V::LevelGeom g = V::level_geom(t, o, level);
        const uint32_t gw = g.width / g.rep_x, gh = g.height / g.rep_y;
        const int64_t lod = 8 - (o.large - level);
        bool same = true;
        for (uint32_t tmu = 0; tmu < g_voodoo.tmus; ++tmu)
            for (uint32_t y = 0; y < g.height; ++y)
                for (uint32_t x = 0; x < g.width; ++x) {
                    const int64_t a = static_cast<int64_t>(at) + o.base + emu::SstCard::level_offset(static_cast<uint32_t>(lod), o.aspect, o.cpp == 1) + (int64_t{y} * g.width + x) * o.cpp;
                    uint8_t* px = out + (size_t{y / g.rep_y} * gw + x / g.rep_x) * o.cpp;
                    for (uint32_t i = 0; i < o.cpp; ++i) {
                        const uint8_t v = g_sst.tmem[tmu][static_cast<uint64_t>(a + i) & (g_sst.tmem[tmu].size() - 1u)];
                        if (!tmu && !(x % g.rep_x) && !(y % g.rep_y)) px[i] = v;
                        else same &= px[i] == v;
                    }
                }
        return same && gh;
    };
    g_rig.scene = scene;
    g_rig.open = [cvg, tmus] { open_sst3d(cvg, tmus); };
    g_rig.finish = [] { V::vd_wait_idle(dev()); };
    g_rig.counts = [] {
        char t[160];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(t, sizeof(t), "%lu triangles, %lu fastfills, %lu FIFO words, %lu texture writes, %lu LFB reads", n(g_sst.triangles), n(g_sst.fastfills),
                 n(g_sst.fifo_words), n(g_sst.tex_writes), n(g_sst.lfb_reads + g_sst.lfb_writes));
        return std::string(t);
    };
}

// Two BOs of the screen's size as libGL makes them for double buffering, cleared
void cvg_screen_bos(fb::ColorSurf (&c)[2], uint64_t (&off)[2]) {
    fb::FbDev* dv = dev();
    for (uint32_t i = 0; i < 2; ++i) {
        c[i] = {}, c[i].fmt = PipeFmt::kB5G6R5Unorm, c[i].width = 640, c[i].height = 480, c[i].use = abi::kTexUseTarget | abi::kTexUseScanout;
        fb::BoPlace q;
        q.kind = fb::BoKind::kColor, q.color = &c[i], q.width = 640, q.height = 480, q.scanout = true;
        check(dv->color_layout(dv, c[i]) && c[i].shows && (q.bytes = c[i].bytes, dv->hw_bo_place(dv, q, off[i])), "%s: BO %u", g_where.c_str(), i);
        c[i].vram_off = off[i];
        check(dv->hw_vram_clear(dv, off[i], c[i].bytes), "%s: clear of BO %u", g_where.c_str(), i);
    }
}

// glClear of a colour surface of the screen's size
bool cvg_clear(const fb::ColorSurf& c, float r, float g, float b) {
    fb::FbDev* dv = dev();
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0].fmt = PipeFmt::kB5G6R5Unorm, st->color[0].width = st->color[0].tex_width = 640, st->color[0].height = st->color[0].tex_height = 480;
    st->color[0].tiling = c.tiling, st->color[0].pitch = c.tiling ? c.pitch : fb::kSstLfbStride, st->color[0].mem = {c.vram_off, c.bytes};
    P::Clear cl{};
    cl.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks, cl.color[0] = r, cl.color[1] = g, cl.color[2] = b, cl.color[3] = 1;
    return dv->pipe_clear(dv, *st, cl);
}

// GL's double buffering on the buffers: two BOs of the screen, the second drawn and shown by a swap, the first next;
// the screen (the LFB at 0) stays buffer 0, the console's view
void test_sst3d_buffers(bool cvg) {
    open_sst3d(cvg, 2);
    g_where = std::string(cvg ? "Voodoo2" : "Voodoo Graphics") + " buffers";
    fb::FbDev* dv = dev();
    V::VoodooDev& d = g_voodoo;
    fb::ColorSurf c[2];
    uint64_t off[2] = {};
    cvg_screen_bos(c, off);
    fb::BoPlace q3;
    q3.kind = fb::BoKind::kColor, q3.color = &c[0], q3.width = 640, q3.height = 480, q3.bytes = c[0].bytes;
    uint64_t extra = 0;
    check(off[0] == V::sst_slot(0) && off[1] == V::sst_slot(1) && !dv->hw_bo_place(dv, q3, extra), "%s: placed at %lx %lx", g_where.c_str(),
          static_cast<unsigned long>(off[0]), static_cast<unsigned long>(off[1]));
    auto fill = [&](uint32_t i, float r, float gr, float bl) { return cvg_clear(c[i], r, gr, bl); };
    const uint16_t console = 0x1234;
    reinterpret_cast<volatile uint16_t*>(dv->pixels)[5 * 1024 + 7] = console;
    bool ok = fill(1, 1, 0, 0) && dv->color_show(dv, c[1], true) && fill(0, 0, 0, 1);
    dv->hw_wait_idle(dv);
    const uint16_t shown = static_cast<uint16_t>(g_sst.pixel(0, 100, 100)), hidden = static_cast<uint16_t>(g_sst.pixel(1, 100, 100));
    check(ok && g_sst.front == 1 && d.sst.front == 1 && g_sst.swaps == 1 && shown == 0xf800 && hidden == 0x001f, "%s: front %u, shown %04x, hidden %04x",
          g_where.c_str(), g_sst.front, shown, hidden);
    // the console's view reads buffer 0 after the swap, the CPU view of BO 1 the shown buffer
    check(reinterpret_cast<volatile uint16_t*>(dv->pixels)[100 * 1024 + 100] == 0x001f, "%s: the LFB view after the swap", g_where.c_str());
    fb::CpuRows v;
    const P::Rect r{100, 100, 1, 1};
    ok = dv->color_cpu_begin(dv, c[1], r, true, v);
    const uint16_t through = ok ? *reinterpret_cast<uint16_t*>(v.at) : 0;
    if (ok) dv->color_cpu_end(dv, c[1], r, false);
    check(ok && through == 0xf800 && reinterpret_cast<volatile uint16_t*>(dv->pixels)[100 * 1024 + 100] == 0x001f, "%s: CPU view of the shown BO %04x", g_where.c_str(), through);
    check(dv->hw_set_scanout(dv, 0, true) && g_sst.front == 0 && g_sst.swaps == 2, "%s: back to the screen", g_where.c_str());
    dv->hw_bo_unplace(dv, off[1], c[1].bytes);
    check(dv->hw_bo_place(dv, q3, extra) && extra == V::sst_slot(1), "%s: the buffer given back", g_where.c_str());
}

// One gpu-srv per GPU: the monitor goes to the Voodoo at a client's first show or draw and back to the VGA card when
// it shows the framebuffer again, gives its buffers back or closes its last file; with voodoo=1 the Voodoo keeps it
void test_sst3d_relay(bool cvg) {
    g_where = std::string(cvg ? "Voodoo2" : "Voodoo Graphics") + " relay";
    for (bool console : {false, true}) {
        open_sst3d(cvg, 1, console);
        fb::FbDev* dv = dev();
        V::VoodooDev& d = g_voodoo;
        auto on = [&] { return d.sst.relay && g_sst.shown(); };
        auto off_vga = [&] { return !d.sst.relay && !g_sst.shown(); };
        const char* how = console ? "voodoo=1" : "per GPU";
        check(console ? on() : off_vga(), "%s, %s: the mode set", g_where.c_str(), how);
        fb::ColorSurf c[2];
        uint64_t off[2] = {};
        cvg_screen_bos(c, off);
        check(console ? on() : off_vga(), "%s, %s: placed and cleared BOs", g_where.c_str(), how);
        check(cvg_clear(c[1], 1, 0, 0) && on(), "%s, %s: the first draw", g_where.c_str(), how);
        check(dv->hw_set_mode(dv, 640, 480, 16) && on(), "%s, %s: a mode set while a client draws", g_where.c_str(), how);
        check(dv->hw_set_scanout(dv, 0, true) && (console ? on() : off_vga()), "%s, %s: the framebuffer shown again", g_where.c_str(), how);
        check(dv->color_show(dv, c[1], true) && on(), "%s, %s: a show", g_where.c_str(), how);
        dv->hw_bo_unplace(dv, off[1], c[1].bytes);
        check(on(), "%s, %s: one buffer given back", g_where.c_str(), how);
        dv->hw_bo_unplace(dv, off[0], c[0].bytes);
        check(console ? on() : off_vga(), "%s, %s: the last buffer given back", g_where.c_str(), how);
        if (cvg) check(dv->hw_fill_rect(dv, 0, 1024, 8, 8, 16, 16, 0xffff) && on(), "%s, %s: 2D of a client", g_where.c_str(), how);
        else check(cvg_clear(c[0], 0, 0, 1) && on(), "%s, %s: a draw", g_where.c_str(), how);
        dv->hw_last_client(dv);
        check(console ? on() : off_vga(), "%s, %s: the last file closed", g_where.c_str(), how);
        fb::ColorSurf screen;
        screen.fmt = PipeFmt::kB5G6R5Unorm, screen.width = 640, screen.height = 480, screen.bytes = size_t{fb::kSstLfbStride} * 480;
        check(cvg_clear(screen, 0, 1, 0) && on(), "%s, %s: a draw into the framebuffer", g_where.c_str(), how);
        dv->hw_stop(dv);
        check(off_vga(), "%s, %s: stopped", g_where.c_str(), how);
    }
}

// Texture writes of parts of levels land in every TMU where the spec's level table puts them, on the Voodoo2 at any texel
// (byte disables), on Voodoo Graphics in whole words; the GPU-only heap clears ranges
void test_sst3d_upload(bool cvg) {
    open_sst3d(cvg, 2);
    g_where = std::string(cvg ? "Voodoo2" : "Voodoo Graphics") + " texture writes";
    const uint32_t tmu_bytes = cvg ? 4u << 20 : 2u << 20;
    fb::FbDev* dv = dev();
    for (PipeFmt f : {PipeFmt::kB5G6R5Unorm, PipeFmt::kB2G3R3Unorm}) {
        const uint32_t cpp = P::fmt_info(f).bytes;
        P::Texture t;
        t.target = PipeTexTarget::k2D, t.fmt = f, t.width = 64, t.height = 8, t.depth = 1, t.levels = 7, t.driver_layout = true;
        const uint64_t size = dv->pipe_tex_size(dv, t);
        t.mem = {V::kSstTexBase + (1u << 20), size};
        check(size && dv->high_write(dv, t.mem.vram, nullptr, 64u << 10), "%s: size %lu", g_where.c_str(), static_cast<unsigned long>(size));
        // the GL levels and what the card stores: 64x8 is 8:1, its smaller levels stretched to 8:1
        uint32_t wrong = 0, writes = 0, refused = 0, expected = 0;
        for (uint32_t level = 0; level < 7; ++level) {
            const uint32_t gw = std::max(64u >> level, 1u), gh = std::max(8u >> level, 1u);
            // the level as stored: 2^l by 2^(l-3)
            const uint32_t l = 6 - level, sw = 1u << l, sh = 1u << (l > 3 ? l - 3 : 0), rx = sw / gw, ry = sh / gh, per = 4 / cpp;
            std::vector<uint8_t> want(size_t{gw} * gh * cpp);
            for (uint32_t k = 0; k < 6; ++k) {
                const uint32_t w = 1 + rnd(gw), h = 1 + rnd(gh), x = rnd(gw - w + 1), y = rnd(gh - h + 1);
                const bool whole = x * rx % per == 0 && ((x + w) * rx % per == 0 || (x + w) * rx >= sw);
                std::vector<uint8_t> px(size_t{w} * h * cpp);
                for (uint8_t& b : px) b = static_cast<uint8_t>(rnd(256));
                const bool ok = dv->pipe_tex_write(dv, t, level, 0, x, y, w, h, px.data());
                writes += ok, refused += !ok, expected += cvg || whole;
                if (ok) for (uint32_t j = 0; j < h; ++j) memcpy(&want[((y + j) * gw + x) * cpp], &px[j * w * cpp], w * cpp);
            }
            dv->hw_wait_idle(dv);
            for (uint32_t tmu = 0; tmu < 2; ++tmu)
                for (uint32_t y = 0; y < sh; ++y)
                    for (uint32_t x = 0; x < sw; ++x) {
                        const uint32_t base = static_cast<uint32_t>(g_sst.r3d[1 + tmu][0xc3] & 0x7ffff) * 8u;
                        const uint32_t a = (base + emu::SstCard::level_offset(8 - l, 3, cpp == 1) + (y * sw + x) * cpp) & (tmu_bytes - 1u);
                        uint32_t got = 0, exp = 0;
                        for (uint32_t i = 0; i < cpp; ++i) got |= uint32_t{g_sst.tmem[tmu][a + i]} << 8 * i;
                        memcpy(&exp, &want[((y / ry) * gw + x / rx) * cpp], cpp);
                        wrong += got != exp;
                    }
        }
        check(writes == expected && writes + refused == 42 && !wrong, "%s: format %u, %u writes of %u, %u refused, %u texels wrong", g_where.c_str(),
              static_cast<uint32_t>(f), writes, expected, refused, wrong);
    }
    // a heap range cleared, its neighbours kept
    for (uint32_t tmu = 0; tmu < 2; ++tmu) std::fill(g_sst.tmem[tmu].begin(), g_sst.tmem[tmu].end(), 0x5a);
    check(dv->high_write(dv, V::kSstTexBase + 0x1f000, nullptr, 0x3000), "%s: heap clear", g_where.c_str());
    dv->hw_wait_idle(dv);
    uint32_t bad = 0;
    for (uint32_t tmu = 0; tmu < 2; ++tmu)
        for (uint32_t a = 0x1e000; a < 0x23000; ++a) bad += g_sst.tmem[tmu][a] != (a >= 0x1f000 && a < 0x22000 ? 0 : 0x5a);
    check(!bad && !dv->high_write(dv, V::kSstTexBase, &bad, 4096), "%s: %u bytes of the heap clear wrong", g_where.c_str(), bad);
}

// A lockup the reset does not repair: no more GPU work, the monitor back to the VGA card
void test_sst_lost() {
    const SstBoard b{"Voodoo2 locked up", emu::Card::kCvg, emu::SstCard::kIcs, 4, 1, {2, 0}, 800};
    g_where = b.name;
    sst_power_on(b);
    V::VoodooDev& d = sst_dev(b);
    fb::FbDev* dv = V::sst_open(d);
    if (!check(dv, "%s: not opened", b.name)) return;
    g_sst.error = [](const std::string&) {}; // the reset finds the chip busy
    g_sst.hang = g_sst.hang_forever = true;
    dv->hw_fill_area(dv, {0, 2048, 0, 0}, 8, 8, 2, 0xffff);
    dv->hw_wait_idle(dv);
    check(dv->hw_lost && !g_sst.shown() && !d.sst.relay && !dv->hw_fill_area(dv, {0, 2048, 0, 0}, 8, 8, 2, 0), "%s: lost %d, relay %d", b.name, dv->hw_lost, g_sst.shown());
    dv->hw_stop(dv);
}

void test_sst() {
    test_sst_pll();
    static const SstBoard kBoards[] = {
        {"Voodoo Graphics ICS5342 2 MiB, 1 TMU", emu::Card::kSst1, emu::SstCard::kIcs, 2, 1, {1, 0}, 640},
        {"Voodoo Graphics ATT20C409 4 MiB, 2 TMUs", emu::Card::kSst1, emu::SstCard::kAtt, 4, 2, {2, 4}, 800},
        {"Voodoo Graphics 1 MiB", emu::Card::kSst1, emu::SstCard::kIcs, 1, 1, {2, 0}, 0},
        {"Voodoo Graphics without DAC", emu::Card::kSst1, emu::SstCard::kNoDac, 4, 1, {2, 0}, 0},
        {"Voodoo2 TVP3409 4 MiB, 2 TMUs", emu::Card::kCvg, emu::SstCard::kTi, 4, 2, {4, 4}, 800},
        {"Voodoo2 ICS5342 2 MiB, 1 TMU", emu::Card::kCvg, emu::SstCard::kIcs, 2, 1, {2, 0}, 640},
    };
    for (const SstBoard& b : kBoards) test_sst_board(b);
    test_sst_lost();
}

void test_sst3d(uint32_t rounds) {
    for (bool cvg : {true, false}) {
        test_sst3d_buffers(cvg), test_sst3d_relay(cvg), test_sst3d_upload(cvg);
        for (uint32_t tmus = 1; tmus <= 2; ++tmus) {
            open_sst3d(cvg, tmus);
            test_pictures(rounds);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_pll(), test_edid(), test_notes();
    for (int i = 0; i < kCards; ++i) {
        const auto k = static_cast<CardKind>(i);
        test_combine(k, 2000);
        open_card(k), test_upload565(), test_tex332(), test_rtt565(rounds / 4 + 1), test_clear565(rounds / 4 + 1), test_color_sum();
        test_2d(rounds), test_pictures(rounds), test_tiles(rounds), test_show(), test_window_depth();
        g_linear = true, test_pictures(rounds / 4 + 1), g_linear = false; // the fallback in linear rows
        if (k == kVsa100) test_upload(), test_levels(), test_render_to_texture(rounds), test_max_lod(); // they draw to ARGB8888
    }
    test_sst(), test_sst3d(rounds); // after the others, which keep their random scenes
    printf("VOODOO TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
