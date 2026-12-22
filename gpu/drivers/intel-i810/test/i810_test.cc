// Host test of the Intel i810 driver: the LP ring it writes drives a model of the i810 and i815, whose pictures are
// compared with the software pipe drawing the same state and triangles
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/intel-i810/driver.cc"
#include "drivers/intel-i810/i810_display.cc"
#include "drivers/intel-i810/i810_2d.cc"
#include "drivers/intel-i810/i810_3d.cc"
#include "drivers/intel-i810/i810_tiles.cc"
#include "drivers/intel-i810/test/emu.h"
#include "drivers/common/test/fixed_driver.h"
#include <memory>

static emu::Card g_emu;

namespace {

// Host memory for the driver's system pages, at made-up bus addresses
struct HostPages {
    std::unique_ptr<uint8_t[]> mem;
    uint64_t bus = 0;
    uint32_t pages = 0;
};
std::map<uint32_t, HostPages> g_host;
uint32_t g_handles = 0;
uint64_t g_next_bus = 0x40000000;

} // namespace

namespace fb::i810 {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read32(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write32(static_cast<uint32_t>(off), v); }
uint16_t r16(uintptr_t, uintptr_t off) { return g_emu.read16(static_cast<uint32_t>(off)); }
void w16(uintptr_t, uintptr_t off, uint16_t v) { g_emu.write16(static_cast<uint32_t>(off), v); }
uint8_t r8(uintptr_t, uintptr_t off) { return g_emu.read8(static_cast<uint32_t>(off)); }
void w8(uintptr_t, uintptr_t off, uint8_t v) { g_emu.write8(static_cast<uint32_t>(off), v); }
bool sys_contig(abi::IoRing*, uint32_t bytes, uint64_t, uint64_t& pa, uintptr_t& va) {
    const uint32_t pages = (bytes + kPage - 1) / kPage;
    HostPages& h = g_host[++g_handles];
    h.mem.reset(new uint8_t[size_t{pages} * kPage]()), h.bus = g_next_bus, h.pages = pages, g_next_bus += uint64_t{pages} * kPage;
    pa = h.bus, va = reinterpret_cast<uintptr_t>(h.mem.get());
    return true;
}
uint8_t* sys_pages(abi::IoRing*, uint32_t pages, uint64_t* bus, uint32_t& handle) {
    HostPages& h = g_host[handle = ++g_handles];
    h.mem.reset(new uint8_t[size_t{pages} * kPage]()), h.pages = pages;
    for (uint32_t i = 0; i < pages; ++i) bus[i] = g_next_bus + uint64_t{(pages - 1 - i)} * kPage; // not in order
    g_next_bus += uint64_t{pages} * kPage;
    return h.mem.get();
}
void sys_free(abi::IoRing*, uint32_t handle) { g_host.erase(handle); }
} // namespace fb::i810

namespace {

using fb::i810::g_i810;
namespace I = fb::i810;

enum CardKind { kI810, kI815, kCards };
const char* const kName[kCards] = {"i810", "i815"};
constexpr uint32_t kPool = 16u << 20, kAperture = 32u << 20;

bool i815() { return g_i810.chip == I::Chip::kI815; }

// Turns what the card does not have into what it has, for the pictures to compare: the notes are in test_notes
void scene(P::State& st, P::Fixed& f) {
    if (!i815()) f.frag_flags &= ~abi::kPipeFragColorSum; // the i810 sums at the vertices: test_color_sum
    if (f.alpha_func != PipeCompare::kAlways && f.alpha_func != PipeCompare::kNever && (I::fm::iround(f.alpha_ref * 255) & 7)) f.alpha_func = PipeCompare::kAlways;
    for (uint32_t u = 0; u < 2; ++u) {
        P::Sampler& s = st.tex[1][u].samp;
        if (s.mip == abi::PipeMipFilter::kLinear && !i815()) s.mip = abi::PipeMipFilter::kNearest;
        s.lod_bias = std::clamp(s.lod_bias, -4.75f, 3.1875f);
        const bool linear = s.min == abi::PipeFilter::kLinear || s.mag == abi::PipeFilter::kLinear;
        for (abi::PipeWrap& w : s.wrap)
            if (w == abi::PipeWrap::kClamp && linear) w = abi::PipeWrap::kClampToEdge;
    }
}

std::vector<uint8_t> g_cursor_page;

void open_card(CardKind k) {
    g_emu = emu::Card{};
    g_host.clear();
    g_emu.i815 = k == kI815;
    g_emu.mem.assign(kAperture, 0);
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    std::fill(g_vram.begin(), g_vram.end(), 0);
    I::I810Dev& d = g_i810;
    d = I::I810Dev{};
    d.chip = k == kI815 ? I::Chip::kI815 : I::Chip::kI810, d.device_id = k == kI815 ? 0x1132 : 0x7121;
    d.base.name = kName[k], d.mmio = 0x1000, d.aperture = kAperture;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.mem.data());
    // as the probe places them: the table on 64 KiB, the scratch, status and cursor pages
    uint64_t pa = 0;
    uintptr_t va = 0;
    g_next_bus = (g_next_bus + 0xffff) & ~uint64_t{0xffff};
    I::sys_contig(nullptr, I::kGttBytes, 0, d.gtt_pa, d.gtt_cpu);
    I::sys_contig(nullptr, I::kPage, 0, d.scratch_pa, va), I::sys_contig(nullptr, I::kPage, 0, d.hws_pa, d.hws_cpu);
    I::sys_contig(nullptr, I::kPage, 0, d.cursor_pa, d.cursor_cpu);
    (void)pa;
    g_emu.gtt_pa = d.gtt_pa, g_emu.scratch_pa = d.scratch_pa, g_emu.hws_pa = d.hws_pa, g_emu.hws = reinterpret_cast<uint8_t*>(d.hws_cpu);
    g_emu.pool_pa = g_next_bus, g_emu.pool_pages = kPool / I::kPage;
    std::vector<uint64_t> pool(kPool / I::kPage);
    for (uint32_t i = 0; i < pool.size(); ++i) pool[i] = g_next_bus + uint64_t{i} * I::kPage;
    g_next_bus += kPool;
    check(I::gtt_layout(&d, pool.data(), static_cast<uint32_t>(pool.size())), "%s: GTT", kName[k]);
    I::ring_start(&d);
    I::init_hooks(&d);
    d.base.sys_limit = 8u << 20;
    d.base.mode_missing = on_missing;
    d.base.width = kW, d.base.height = kH, d.base.pitch = 1024;
    (void)d.base.set_depth(16);
    g_rig = Rig{};
    g_rig.name = kName[k], g_rig.dev = &d.base, g_rig.vram = &g_emu.mem, g_rig.units = 2;
    g_rig.caps = {}, d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.bias_below = g_rig.bias_above = 16; // S2.4
    g_rig.cube_border = false, g_rig.stipple4 = true, g_rig.one_env_color = true, g_rig.tiled_color = true, g_rig.in_range = true;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kBlendEnv | 1u << kAddEnv;
    g_rig.color_fmts = {PipeFmt::kB5G6R5Unorm};
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ16Unorm; };
    g_rig.scene = scene;
    g_rig.open = [k] { open_card(k); };
    g_rig.finish = [] { I::hw_wait_idle(dev()); };
    g_rig.counts = [] {
        char s[200];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu pixels, %lu fills, %lu copies, %lu expansions, %lu kicks, %lu flushes, %lu fence changes",
                 n(g_emu.triangles), n(g_emu.pixels), n(g_emu.fills), n(g_emu.blits), n(g_emu.expands), n(g_emu.kicks), n(g_emu.flushes), n(g_emu.fence_moves));
        return std::string(s);
    };
}

// --- the combiner against GL texture environments ---

void test_combine(CardKind k, uint32_t rounds) {
    open_card(k);
    auto f = std::make_unique<P::Fixed>();
    uint32_t drawn = 0, noted = 0, wrong_note = 0;
    for (uint32_t round = 0; round < rounds; ++round) {
        *f = {};
        std::unique_ptr<P::State> st(new_state(*f));
        const uint32_t units = 1 + rnd(3);
        bool classic = true;
        I::Maps maps;
        for (uint32_t u = 0; u < 2; ++u) {
            Classic c;
            do c = static_cast<Classic>(rnd(kClassics));
            while (one_in(4) ? false : !(g_rig.classics >> c & 1));
            classic &= (g_rig.classics >> c & 1) != 0;
            classic_env(f->unit[u].env, c, units);
            if (u) memcpy(f->unit[u].env.constant, f->unit[0].env.constant, sizeof(f->unit[0].env.constant)); // one factor colour
            if (units >> u & 1) f->unit[u].flags = abi::kPipeEnvEnable, maps.of_unit[u] = static_cast<int32_t>(maps.n), maps.unit[maps.n++] = u;
        }
        g_notes.clear();
        I::Combiner comb;
        for (uint32_t m = 0; m < maps.n; ++m)
            if (!I::env_stages(dev(), *st, maps, m, comb)) on_missing(dev(), "texture environment");
        I::finish_stages(comb);
        for (uint32_t s = 0; s < 3; ++s) g_emu.cstage[s] = 0, g_emu.astage[s] = 0;
        uint32_t words[7];
        for (uint32_t s = 0; s < 3; ++s) words[s] = comb.color[s], words[3 + s] = comb.alpha[s];
        words[6] = I::kOpColorFactor;
        for (uint32_t s = 0; s < 6; ++s) g_emu.gfx(&words[s], 1);
        for (uint32_t i = 0; i < 20 && g_notes.empty(); ++i) {
            emu::Color tex[2] = {random_color(), random_color()}, src[8 + soft::kUnits] = {}, want = random_color(), hw[8] = {};
            src[8] = tex[0], src[9] = tex[1];
            const emu::Color primary = want;
            for (uint32_t s = 0; s < 2; ++s) {
                if (!(units >> s & 1)) continue;
                src[0] = tex[s], src[1] = emu::unpack(argb(f->unit[s].env.constant)), src[2] = primary, src[3] = want;
                emu::Color o;
                for (int ch = 0; ch < 4; ++ch) o.c[ch] = env_gl(f->unit[s].env, ch, src);
                want = o;
            }
            hw[0] = {{1, 1, 1, 1}}, hw[1] = emu::unpack(comb.factor), hw[3] = primary, hw[5] = primary;
            for (uint32_t m = 0; m < maps.n; ++m) hw[6 + m] = tex[maps.unit[m]];
            const emu::Color got = g_emu.stages(hw);
            double err = 0;
            for (int ch = 0; ch < 4; ++ch) err = std::max(err, std::fabs(got.c[ch] - want.c[ch]));
            if (!check(err < 1e-9, "%s: units %u environments %u %u: error %g", kName[k], units, f->unit[0].env.op_rgb, f->unit[1].env.op_rgb, err)) return;
        }
        noted += !g_notes.empty(), drawn += g_notes.empty();
        if (classic && !g_notes.empty()) ++wrong_note;
    }
    check(!wrong_note, "%s: %u environments of the pictures reported missing", kName[k], wrong_note);
    printf("%-18s %u environments exact, %u reported missing\n", kName[k], drawn, noted);
}

// --- RGB565, the one format the card draws to ---

void replace_unit0(P::State& st, P::Fixed& f, const P::Texture& t) {
    f.unit[0].flags = abi::kPipeEnvEnable;
    plain_env(f.unit[0].env), f.unit[0].env.op_rgb = f.unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
    P::TexBinding& b = st.tex[1][0];
    b.tex = t, b.samp.mip = abi::PipeMipFilter::kNone, b.samp.mag = b.samp.min = abi::PipeFilter::kNearest;
}

// A 565 texture written between two draws of the same state: the map cache is flushed
void test_upload565() {
    g_rig.open();
    g_where = g_rig.name + ", upload 565";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt);
    replace_unit0(*st, *f, make_texture(PipeTexTarget::k2D, 8, 8, PipeFmt::kB5G6R5Unorm, 1, kTexAt));
    P::TexBinding& b = st->tex[1][0];
    Triangles tri;
    random_triangles(tri, 1, 1, *st, false, false, false);
    const float at[3][2] = {{0, 0}, {2 * kW, 0}, {0, 2 * kH}};
    for (uint32_t i = 0; i < 3; ++i) memcpy(&tri.data[i * tri.b.stride], at[i], 8);
    for (uint32_t i = 0; i < 4; ++i) {
        const std::vector<uint16_t> px(64, static_cast<uint16_t>(rnd(0x10000)));
        const bool ok = dev()->pipe_tex_write(dev(), b.tex, 0, 0, 0, 0, 8, 8, px.data()) && dev()->draw_tris(dev(), *st, tri.b);
        g_rig.finish();
        check(ok && pixels(st->color[0], true) == std::vector<uint32_t>(size_t{kW} * kH, px[0]), "%s %u", g_where.c_str(), i);
    }
}

// Texels written while a draw that samples the old ones is queued: the left half shows the first, the right the second
void test_upload_queued() {
    g_rig.open();
    g_where = g_rig.name + ", upload behind a queued draw";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt);
    replace_unit0(*st, *f, make_texture(PipeTexTarget::k2D, 8, 8, PipeFmt::kB5G6R5Unorm, 1, kTexAt));
    const P::Texture& t = st->tex[1][0].tex;
    const uint16_t c[2] = {static_cast<uint16_t>(rnd(0x8000)), static_cast<uint16_t>(0x8000 | rnd(0x8000))};
    bool ok = true;
    for (uint32_t i = 0; i < 2; ++i) {
        const std::vector<uint16_t> px(64, c[i]);
        ok &= dev()->pipe_tex_write(dev(), t, 0, 0, 0, 0, 8, 8, px.data());
        std::vector<float> data;
        const float tc[4][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}};
        quad(data, 1, i * kW / 2.0f, (i + 1) * kW / 2.0f, kH, 0, ~0u, tc);
        fb::tnl::Batch b;
        b.data = data.data(), b.verts = 6, b.stride = 10, b.units = 1;
        ok &= dev()->draw_tris(dev(), *st, b);
    }
    g_rig.finish();
    const std::vector<uint32_t> px = pixels(st->color[0], true);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < px.size(); ++i) bad += px[i] != c[i % kW >= kW / 2];
    check(ok && !bad, "%s: %u pixels", g_where.c_str(), bad);
}

// Drawn to a level of a 565 texture and sampled by the next draw without a wait
// A texture hinted as a target: X tiles behind a fence of its size, on a boundary of it, for the 3D engine and the sampler
P::Texture tiled_texture(uint32_t w, uint32_t h, uint32_t levels, uint32_t at) {
    P::Texture t;
    t.fmt = PipeFmt::kB5G6R5Unorm, t.target = PipeTexTarget::k2D, t.width = w, t.height = h, t.levels = levels, t.driver_layout = true;
    t.use = abi::kTexUseTarget | abi::kTexUseSampled;
    const uint64_t size = dev()->pipe_tex_size(dev(), t), align = dev()->pipe_tex_align(dev(), t);
    check(size >= (512u << 10) && !(size & (size - 1)) && align == size && !(at % align), "%s: tiled texture %lu bytes, aligned to %lu",
          g_rig.name.c_str(), static_cast<unsigned long>(size), static_cast<unsigned long>(align));
    t.mem = {at, size};
    return t;
}

// Rows written through the driver land in 128 x 16 byte tiles of the pages: row 1 starts 128 bytes in
void check_tiled(const P::Texture& t, const char* what) {
    uint16_t rows[2][64];
    for (uint32_t i = 0; i < 128; ++i) rows[i / 64][i % 64] = static_cast<uint16_t>(0x1000 * (i / 64) + i % 64 + 1);
    I::fence_drop(&g_i810, t.mem.vram, t.mem.size); // as if another buffer took the fence
    bool ok = dev()->pipe_tex_write(dev(), t, 0, 0, 0, 0, 64, 2, rows);
    for (uint32_t i = 0; i < 128; ++i) ok &= g_emu.physical(t.mem.vram + (i / 64) * 128 + (i % 64) * 2, 2) == rows[i / 64][i % 64];
    check(ok, "%s: %s not in tiles", g_where.c_str(), what);
}

void test_rtt565(uint32_t rounds, bool tiled) {
    g_rig.open();
    const P::Texture t = tiled ? tiled_texture(128, 64, 8, kTexAt) : make_texture(PipeTexTarget::k2D, 128, 64, PipeFmt::kB5G6R5Unorm, 8, kTexAt);
    auto f = std::make_unique<P::Fixed>();
    for (uint32_t round = 0; round < rounds; ++round) {
        g_where = g_rig.name + ", render to a " + (tiled ? "tiled " : "") + "565 texture " + std::to_string(round);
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
        replace_unit0(*st, *f, t);
        st->tex[1][0].tex.base_level = level;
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
        if (tiled) check_tiled(t, "texture");
    }
}

// Clears of 565 colour and Z16 depth by the blitter, with the scissor; channel masks are noted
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
    const uint64_t zb = st->zs.mem.size;
    check(st->zs.driver_zs && zb >= (512u << 10) && !(zb & (zb - 1)) && dev()->pipe_zs_align(dev(), PipeFmt::kZ16Unorm, kW, kH, kW * 2) == zb,
          "%s: depth in tiles, %lu bytes", g_rig.name.c_str(), static_cast<unsigned long>(zb));
    P::Texture z;
    z.fmt = PipeFmt::kZ16Unorm, z.width = kW, z.height = kH, z.driver_zs = true, z.mem = st->zs.mem;
    check_tiled(z, "depth");
}

// --- what the hardware has not is named ---

void expect_note565(const char* name, const P::Texture* tex, const std::function<void(P::State&, P::Fixed&)>& set) {
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt), st->zs = window(PipeFmt::kZ16Unorm, kDepthAt);
    plain_env(f->unit[0].env), st->blend[0].enable = true;
    if (tex) {
        f->unit[0].flags = abi::kPipeEnvEnable, st->tex[1][0].tex = *tex;
        P::Sampler& m = st->tex[1][0].samp;
        m.mip = abi::PipeMipFilter::kNone, m.min = m.mag;
    }
    set(*st, *f);
    Triangles tri;
    random_triangles(tri, 1, tex ? 1 : 0, *st, false, false, false);
    tri.b.fill = true;
    g_notes.clear(), g_where = name;
    const uint64_t before = (g_rig.finish(), g_emu.triangles);
    const bool ok = dev()->draw_tris(dev(), *st, tri.b);
    g_rig.finish();
    check(ok && g_notes.size() == 1 && g_notes.count(name) && g_emu.triangles == before + 1, "%s: note \"%s\" (%zu notes)", g_rig.name.c_str(), name, g_notes.size());
}

void test_notes(CardKind k) {
    open_card(k);
    const P::Texture tex = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB5G6R5Unorm, 6, kTexAt);
    auto run = [&](const char* name, bool textured, auto&& set) { expect_note565(name, textured ? &tex : nullptr, set); };
    run("blend equation", false, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kMin; });
    run("logic operation", false, [](P::State& s, P::Fixed&) { s.blend[0].enable = false, s.blend[0].logic = true, s.blend[0].logic_op = abi::PipeLogicOp::kXor; });
    run("colour mask of some channels", false, [](P::State& s, P::Fixed&) { s.blend[0].color_mask = 0xb; });
    run("alpha test reference of 5 bits", false, [](P::State&, P::Fixed& f) { f.alpha_func = PipeCompare::kGreater, f.alpha_ref = 3.0f / 255; });
    run("texture wrap mode without a border", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClampToBorder; });
    run("GL_CLAMP with linear filtering", true, [](P::State& s, P::Fixed&) {
        s.tex[1][0].samp.wrap[1] = abi::PipeWrap::kClamp, s.tex[1][0].samp.mag = s.tex[1][0].samp.min = abi::PipeFilter::kLinear;
    });
    run("texture LOD bias outside of -4.75 to 3.1875", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.lod_bias = 5; });
    run("texture environment", true, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kDot3Rgb); });
    run("polygon stipple of more than 4x4 pixels", false, [](P::State& s, P::Fixed&) {
        s.rs.flags |= abi::kPipeRsPolyStipple;
        for (uint32_t y = 0; y < 32; ++y) s.rs.poly_stipple[y] = 0x80000000u >> y;
    });
    if (k == kI810) {
        run("linear mipmap filter, the i810 dithers between levels", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mip = abi::PipeMipFilter::kLinear; });
        run("colour sum after texturing on the i810", true, [](P::State&, P::Fixed& f) { f.frag_flags |= abi::kPipeFragColorSum; });
    }
    g_where = g_rig.name + ", texture formats";
    check(!supported(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1) && !supported(PipeTexTarget::kCube, 32, 32, PipeFmt::kB5G6R5Unorm, 1) &&
              supported(PipeTexTarget::kRect, 75, 51, PipeFmt::kB4G4R4A4Unorm, 1) && !supported(PipeTexTarget::k2D, 33, 18, PipeFmt::kB5G6R5Unorm, 3),
          "%s", g_where.c_str());
}

// --- the 2D engine at the depths of the screen ---

// The hooks of the screen at 8, 16 and 24 bpp and the raw areas of 1, 2 and 4 byte pixels: every byte of the memory
void test_2d_depths(uint32_t rounds) {
    g_rig.open();
    for (const uint32_t depth : {8u, 16u, 24u}) {
        (void)dev()->set_depth(depth);
        const uint32_t cpp = depth / 8;
        g_where = g_rig.name + ", 2D at " + std::to_string(depth) + " bpp";
        std::vector<uint8_t> want = vram();
        for (uint32_t round = 0; round < rounds; ++round) {
            const uint32_t op = rnd(5), area = op >= 3 ? (rnd(3) == 2 ? 4 : 1 + rnd(2)) : cpp, ppx = 40 + rnd(400), pitch = ppx * area;
            const uint32_t at = 16 * rnd(100000), from = one_in(3) ? at : 16 * rnd(100000);
            uint32_t w = 1 + rnd(std::min(ppx, 600u)), h = 1 + rnd(120);
            if (op == 2) w = 8 * (1 + rnd(std::min(ppx, 600u) / 8));
            const uint32_t x = rnd(ppx - w + 1), y = rnd(40);
            uint32_t sx = rnd(ppx - w + 1), sy = rnd(40);
            if (at == from && rnd(2)) // moves by a few pixels and rows, where the strips of the blitter matter
                sx = std::min(ppx - w, static_cast<uint32_t>(std::max(0, static_cast<int>(x) + static_cast<int>(rnd(41)) - 20))), sy = static_cast<uint32_t>(std::clamp(static_cast<int>(y + rnd(5)) - 2, 0, 39));
            const uint32_t mask = area == 4 ? ~0u : (1u << 8 * area) - 1, c = rnd(~0u) & mask, c2 = rnd(~0u) & mask;
            auto px_at = [&](std::vector<uint8_t>& v, uint32_t base, uint32_t xx, uint32_t yy) { return &v[base + yy * pitch + xx * area]; };
            const uint64_t d0 = at + uint64_t{y} * pitch, d1 = at + uint64_t{y + h} * pitch, s0 = from + uint64_t{sy} * pitch, s1 = from + uint64_t{sy + h} * pitch;
            if ((op == 1 || op == 4) && at != from && d0 < s1 && s0 < d1) continue; // other surfaces that overlap are refused
            const std::vector<uint8_t> src = want;
            bool ok = false;
            const fb::Area dst{at, pitch, x, y}, sa{from, pitch, sx, sy};
            if (op == 0 || op == 3) {
                const uint32_t fillc = area == 4 && !rnd(2) ? (c & 0xffff) * 0x10001u : c;
                ok = op == 0 ? dev()->hw_fill_rect(dev(), at, ppx, x, y, w, h, fillc) : dev()->hw_fill_area(dev(), dst, w, h, area, fillc);
                if (area == 4 && fillc >> 16 != (fillc & 0xffff)) { // the engine has no 32 bpp
                    check(!ok, "%s: fill of 32 bpp", g_where.c_str());
                    continue;
                }
                for (uint32_t j = 0; j < h; ++j)
                    for (uint32_t i = 0; i < w; ++i) memcpy(px_at(want, at, x + i, y + j), &fillc, area);
            } else if (op == 1 || op == 4) {
                ok = op == 1 ? dev()->hw_blit_2d(dev(), at, from, ppx, x, y, sx, sy, w, h) : dev()->hw_copy_area(dev(), dst, sa, w, h, area);
                for (uint32_t j = 0; j < h; ++j) memcpy(px_at(want, at, x, y + j), &src[from + (sy + j) * pitch + sx * area], w * area);
            } else {
                std::vector<uint8_t> bits(size_t{w / 8} * h);
                for (uint8_t& b : bits) b = static_cast<uint8_t>(rnd(256));
                ok = dev()->hw_blit_mono1bpp(dev(), at, ppx, x, y, w, h, c, c2, bits.data(), bits.size());
                for (uint32_t j = 0; j < h; ++j)
                    for (uint32_t i = 0; i < w; ++i) memcpy(px_at(want, at, x + i, y + j), bits[j * (w / 8) + i / 8] >> (7 - i % 8) & 1 ? &c : &c2, area);
            }
            g_rig.finish();
            if (!check(ok && same_memory(want), "%s: operation %u of %u bytes, %ux%u at %u,%u of %x from %u,%u of %x, pitch %u", g_where.c_str(), op, area, w, h, x, y, at, sx, sy,
                       from, pitch))
                return;
            want = vram();
        }
    }
    (void)dev()->set_depth(16);
}

// --- buffers in tiles ---

// Colour buffers in tiles: CPU views, reads and the 2D engine, also with linear rows, against a linear copy
void test_tiles(uint32_t rounds) {
    g_rig.open();
    const uint64_t before = g_emu.fence_moves;
    g_where = g_rig.name + ", tiles";
    const uint32_t n = 2, w = 200 + rnd(500), h = 50 + rnd(400), lpitch = w * n, lin = 10u << 20;
    fb::ColorSurf c, l;
    c.fmt = l.fmt = PipeFmt::kB5G6R5Unorm, c.width = l.width = w, c.height = l.height = h, c.use = abi::kTexUseTarget;
    check(dev()->color_layout(dev(), c) && c.tiling && c.bytes >= uint64_t{c.pitch} * h && c.align == c.bytes && !c.shows, "%s: layout", g_where.c_str());
    c.vram_off = 4u << 20, l.vram_off = lin, l.pitch = lpitch, l.bytes = uint64_t{lpitch} * h;
    std::vector<uint8_t> want(size_t{w} * h * n);
    for (uint8_t& b : want) b = static_cast<uint8_t>(rnd(256));
    for (uint32_t i = 0; i < lpitch * h; ++i) vram()[lin + i] = static_cast<uint8_t>(rnd(256));
    fb::CpuRows v;
    const P::Rect all{0, 0, w, h};
    check(dev()->color_cpu_begin(dev(), c, all, false, v), "%s: view", g_where.c_str());
    for (uint32_t y = 0; y < h; ++y) memcpy(v.at + size_t{y} * v.pitch, &want[size_t{y} * w * n], w * n);
    dev()->color_cpu_end(dev(), c, all, true);
    for (uint32_t round = 0; round < rounds; ++round) {
        const uint32_t op = rnd(6), rw = 1 + rnd(w / 2), rh = 1 + rnd(h / 2), x = rnd(w - rw), y = rnd(h - rh), sx = rnd(w - rw), sy = rnd(h - rh);
        const uint32_t px = rnd(0x10000), bg = rnd(0x10000);
        fb::ColorOp o;
        o.bytes = n, o.dst = &c, o.src = &c, o.x = x, o.y = y, o.w = rw, o.h = rh, o.sx = sx, o.sy = sy, o.pixel = px, o.back = bg;
        const std::vector<uint8_t> old = want;
        std::vector<uint8_t> lwant(vram().begin() + lin, vram().begin() + lin + lpitch * h), bits;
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
        } else if (op == 5) { // text
            o.w = rw & ~7u;
            if (!o.w) continue;
            const uint32_t row = o.w / 8;
            bits.resize(size_t{row} * rh);
            for (uint8_t& b : bits) b = static_cast<uint8_t>(rnd(256));
            o.kind = fb::ColorOpKind::kMono, o.bits = bits.data(), o.bits_len = bits.size();
            for (uint32_t j = 0; j < rh; ++j)
                for (uint32_t i = 0; i < o.w; ++i) memcpy(&want[(size_t{y + j} * w + x + i) * n], bits[j * row + i / 8] >> (7 - i % 8) & 1 ? &px : &bg, n);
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
        if (rnd(2)) g_rig.finish(); // else the read waits for the work through the fence
        std::vector<uint8_t> got(want.size());
        const bool read = dev()->color_read(dev(), c, all, got.data(), w * n);
        g_rig.finish();
        const bool same = read && got == want && std::equal(lwant.begin(), lwant.end(), vram().begin() + lin);
        if (!check(same, "%s: operation %u, %ux%u at %u,%u from %u,%u", g_where.c_str(), op, rw, rh, x, y, sx, sy)) return;
    }
    // the pages hold tiles: what the display reads without the fence differs
    uint32_t differ = 0;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) differ += g_emu.physical(c.vram_off + uint64_t{y} * c.pitch + x * 2, 2) != (want[(size_t{y} * w + x) * 2] | uint32_t{want[(size_t{y} * w + x) * 2 + 1]} << 8);
    check(g_emu.fence_moves > before && differ, "%s: no tiles in the pages", g_where.c_str());
}

// Eight fences for more tiled buffers: the least recently used one moves, a pinned one stays
void test_fences() {
    g_rig.open();
    g_where = g_rig.name + ", fences";
    std::vector<fb::ColorSurf> s(11);
    std::vector<uint16_t> px(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        fb::ColorSurf& c = s[i];
        c.fmt = PipeFmt::kB5G6R5Unorm, c.width = 256, c.height = 64, c.use = abi::kTexUseTarget;
        check(dev()->color_layout(dev(), c) && c.bytes == I::kFenceMin, "%s: layout", g_where.c_str());
        c.vram_off = (1u << 20) + i * c.bytes;
    }
    fb::CpuRows pin;
    const P::Rect all{0, 0, 256, 64};
    check(dev()->color_cpu_begin(dev(), s[0], all, false, pin), "%s: pinned view", g_where.c_str());
    for (uint32_t round = 0; round < 60; ++round) {
        const size_t i = 1 + rnd(static_cast<uint32_t>(s.size() - 1));
        fb::ColorOp o;
        o.kind = fb::ColorOpKind::kFill, o.bytes = 2, o.dst = &s[i], o.w = 256, o.h = 64, o.pixel = px[i] = static_cast<uint16_t>(rnd(0x10000));
        check(dev()->color_2d(dev(), o), "%s: fill %zu", g_where.c_str(), i);
        reinterpret_cast<uint16_t*>(pin.at)[round] = static_cast<uint16_t>(round);
    }
    dev()->color_cpu_end(dev(), s[0], all, true);
    for (size_t i = 1; i < s.size(); ++i) {
        std::vector<uint16_t> got(256 * 64);
        const bool ok = dev()->color_read(dev(), s[i], all, reinterpret_cast<uint8_t*>(got.data()), 512);
        uint32_t bad = 0, first = 0;
        for (uint32_t j = 0; j < got.size(); ++j) if (got[j] != px[i] && !bad++) first = j;
        if (!check(ok && !bad, "%s: buffer %zu: %u wrong from %u, %04x for %04x", g_where.c_str(), i, bad, first, got[first], px[i])) return;
    }
    std::vector<uint16_t> got(256 * 64);
    check(dev()->color_read(dev(), s[0], all, reinterpret_cast<uint8_t*>(got.data()), 512) && got[59] == 59 && got[0] == 0, "%s: the pinned buffer", g_where.c_str());
    check(g_i810.fence_steals > 0, "%s: no fence moved", g_where.c_str());
}

// The screen and the buffers flipped to it: linear rows, what the display reads; buffers in tiles are not shown
void test_show() {
    g_rig.open();
    g_where = g_rig.name + ", flips";
    check(dev()->hw_set_mode(dev(), 640, 480, 16), "%s: mode", g_where.c_str());
    const uint32_t pitch = dev()->pitch, fb = pitch * 480;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t at = i ? (i * 2u << 20) : 0;
        fb::ColorSurf c;
        c.fmt = PipeFmt::kB5G6R5Unorm, c.width = 640, c.height = 480, c.pitch = pitch, c.bytes = fb, c.vram_off = at, c.use = abi::kTexUseScanout;
        fb::ColorOp o;
        o.kind = fb::ColorOpKind::kFill, o.bytes = 2, o.dst = &c, o.w = 640, o.h = 480, o.pixel = 0x1234u + i;
        check(dev()->color_2d(dev(), o) && dev()->color_show(dev(), c, i & 1), "%s: show %u", g_where.c_str(), i);
        g_rig.finish();
        uint32_t bad = 0;
        for (uint32_t y = 0; y < 480; y += 7)
            for (uint32_t x = 0; x < 640; x += 3) bad += g_emu.shown(x, y, 2) != 0x1234u + i;
        check(!bad && g_emu.front == at && g_emu.front_pitch == pitch, "%s: buffer %u at %x: %u pixels, front %x", g_where.c_str(), i, at, bad, g_emu.front);
    }
    fb::ColorSurf t;
    t.fmt = PipeFmt::kB5G6R5Unorm, t.width = 640, t.height = 480, t.use = abi::kTexUseTarget | abi::kTexUseScanout;
    check(dev()->color_layout(dev(), t) && !t.shows, "%s: tiles are not shown", g_where.c_str());
    t.vram_off = 8u << 20;
    check(!dev()->color_show(dev(), t, false), "%s: show of tiles", g_where.c_str());
    check(!dev()->hw_set_scanout(dev(), static_cast<uint32_t>(kPool), false), "%s: scanout outside of the pool", g_where.c_str());
}

// --- display ---

// The colour sum of the i810 at the vertices: exact while no sum clamps, a note where one does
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
        if (!clamp || i815()) check(ok && !bad && g_notes.empty(), "%s: %u pixels differ", g_where.c_str(), bad);
        else check(ok && g_notes == std::set<std::string>{"colour sum beyond full intensity"}, "%s: note", g_where.c_str());
    }
}

void test_vclk() {
    uint32_t worst = 0;
    for (uint32_t khz = 20000; khz <= I::kMaxDotKhz; khz += 250) {
        uint32_t m, n, p;
        if (!check(I::calc_vclk(khz, m, n, p), "VCLK %u kHz", khz)) return;
        const double f = 24000.0 * 4 * m / (n << p), vco = f * (1 << p);
        const uint32_t err = static_cast<uint32_t>(std::fabs(f - khz) * 1000 / khz);
        worst = std::max(worst, err);
        if (!check(m >= 3 && m <= 0x401 && n >= 3 && n <= 0x401 && p <= 5 && err < 5 && vco <= 600000, "VCLK %u kHz: m %u n %u p %u is %g kHz", khz, m, n, p, f)) return;
    }
    printf("pixel clocks within %u per mille\n", worst);
}

void test_display(CardKind k) {
    open_card(k);
    struct M {
        uint32_t w, h, depth;
    };
    for (const M m : {M{640, 480, 8}, M{800, 600, 16}, M{1024, 768, 16}, M{1024, 768, 24}, M{1280, 1024, 15}, M{640, 480, 24}}) {
        g_where = g_rig.name + ", mode " + std::to_string(m.w) + "x" + std::to_string(m.h) + "x" + std::to_string(m.depth);
        if (!check(dev()->hw_set_mode(dev(), m.w, m.h, m.depth), "%s", g_where.c_str())) continue;
        const uint32_t cpp = (m.depth + 7) / 8, pitch = dev()->pitch;
        const uint32_t hdisp = (g_emu.cr[1] + 1u) * 8, vdisp = (g_emu.cr[0x12] | (g_emu.cr[7] & 2) << 7 | (g_emu.cr[7] & 0x40) << 3 | (g_emu.cr[0x31] & 0xf) << 8) + 1u;
        const uint32_t htotal = (g_emu.cr[0] | g_emu.cr[0x35] << 8) + 5u, vtotal = (g_emu.cr[6] | (g_emu.cr[0x30] & 0xf) << 8) + 2u;
        const double hz = g_emu.vclk_khz() * 1000.0 / (htotal * 8.0 * vtotal);
        check(hdisp == m.w && vdisp == m.h && pitch == g_emu.pitch_of_crtc() && pitch >= m.w * cpp && (m.depth != 16 || !(pitch & (pitch - 1))) && hz > 55 && hz < 90,
              "%s: CRTC %ux%u pitch %u/%u, %g Hz", g_where.c_str(), hdisp, vdisp, pitch, g_emu.pitch_of_crtc(), hz);
        const uint8_t mode = m.depth == 8 ? 2 : m.depth == 15 ? 4 : m.depth == 16 ? 5 : 6;
        check((g_emu.regs[emu::Card::kPixConf1] & 15) == mode && (g_emu.misc & 0x0c) == 0x0c && (g_emu.cr[0x40] & 0x80) && (g_emu.regs[emu::Card::kPixConf0] & 0x80),
              "%s: pixel pipe %x misc %x", g_where.c_str(), g_emu.regs[emu::Card::kPixConf1], g_emu.misc);
        uint32_t bad = 0; // cleared, shown from 0
        for (uint32_t y = 0; y < m.h; y += 13)
            for (uint32_t x = 0; x < m.w; x += 11) bad += g_emu.shown(x, y, cpp) != 0;
        check(!bad && g_emu.base() == 0, "%s: %u pixels not cleared", g_where.c_str(), bad);
        if (m.depth == 16) check(g_emu.dac[0xff][0] == 0xff && g_emu.dac[0x08][1] == (fb::dac_ramp(16, 8) >> 8 & 255), "%s: gamma ramps", g_where.c_str());
    }
    g_where = g_rig.name + ", start address";
    g_i810.ring_on = false; // without the ring the CRTC start
    const uint32_t start = 48u * 100000u; // 24 bpp: on 16 pixels
    check(dev()->hw_set_scanout(dev(), start, false) && g_emu.start_of_crtc() == start && !dev()->hw_set_scanout(dev(), start + 16, false), "%s: %x", g_where.c_str(), g_emu.start_of_crtc());
    g_i810.ring_on = true;
}

void test_cursor() {
    open_card(kI815);
    g_where = "cursor";
    std::vector<uint32_t> img(64 * 64, 0);
    for (uint32_t i = 0; i < 64; ++i) img[i * 64 + i] = 0xffffffffu, img[i * 64 + (63 - i)] = 0xff000000u;
    check(dev()->hw_cursor_set(dev(), img.data(), 3, 5) && dev()->hw_cursor_move(dev(), 1, 100, true), "%s: set", g_where.c_str());
    const uint8_t* p = reinterpret_cast<const uint8_t*>(g_i810.cursor_cpu);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t x = 0; x < 64; ++x) {
            const bool and_bit = p[y * 16 + x / 8] >> (7 - x % 8) & 1, xor_bit = p[y * 16 + 8 + x / 8] >> (7 - x % 8) & 1;
            const uint32_t v = img[y * 64 + x];
            bad += v == 0xffffffffu ? (and_bit || !xor_bit) : v == 0xff000000u ? (and_bit || xor_bit) : !and_bit;
        }
    const uint32_t pos = g_emu.R(emu::Card::kCurPos);
    check(!bad && pos == (95u << 16 | 0x8000u | 2u) && g_emu.R(emu::Card::kCurBase) == g_i810.cursor_pa && (g_emu.regs[emu::Card::kPixConf0] & 0x10) &&
              g_emu.cursor_dac[5][0] == 0xff && g_emu.cursor_dac[4][0] == 0 && !(g_emu.regs[emu::Card::kPixConf0] & 1),
          "%s: %u pixels, position %x", g_where.c_str(), bad, pos);
    check(dev()->hw_cursor_move(dev(), 0, 0, false) && !(g_emu.regs[emu::Card::kPixConf0] & 0x10), "%s: hidden", g_where.c_str());
}

void test_edid() {
    open_card(kI810);
    std::vector<uint8_t>& e = g_emu.ddc.edid;
    e.assign(128, 0);
    memset(&e[1], 255, 6);
    e[18] = 1, e[19] = 3, e[20] = 0x80, e[24] = 2, e[35] = 0x21;
    constexpr uint8_t kXga[] = {0x64, 0x19, 0, 0x40, 0x41, 0, 0x26, 0x30, 24, 136, 0x36, 0, 64, 240, 16, 0, 0, 0x18}; // 1024x768 at 60 Hz
    memcpy(&e[54], kXga, sizeof(kXga));
    for (int i = 0; i < 127; ++i) e[127] = static_cast<uint8_t>(e[127] - e[i]);
    const bool read = I::read_edid(&g_i810);
    fb::modes::ModeTiming m;
    const bool pref = g_i810.edid_info.valid && fb::modes::mode_preferred(g_i810.edid_info, I::kMaxDotKhz, m);
    check(read && g_i810.edid.size() == 128 && pref && m.hdisplay == 1024 && m.vdisplay == 768, "EDID over GPIOA: %zu bytes", g_i810.edid.size());
}

// System pages behind the pool: aligned for fences, in the GTT and given back to the scratch page
void test_sys_take() {
    g_rig.open();
    g_where = g_rig.name + ", system pages";
    struct Taken {
        uint64_t off, size;
    };
    std::vector<Taken> taken;
    for (uint32_t i = 0; i < 40; ++i) {
        if (!taken.empty() && rnd(3) == 0) {
            const size_t j = rnd(static_cast<uint32_t>(taken.size()));
            dev()->hw_sys_give(dev(), taken[j].off);
            for (uint64_t a = 0; a < taken[j].size; a += I::kPage)
                check(g_emu.R(emu::Card::kPte + static_cast<uint32_t>((taken[j].off + a) / I::kPage) * 4) == (g_i810.scratch_pa | 1), "%s: page given back", g_where.c_str());
            taken.erase(taken.begin() + static_cast<ptrdiff_t>(j));
            continue;
        }
        const uint64_t bytes = rnd(4) ? 1 + rnd(300000) : (512u << 10) * (1 + rnd(3));
        uint64_t off = 0;
        uint8_t* cpu = nullptr;
        if (!dev()->hw_sys_take(dev(), bytes, off, cpu)) {
            check(dev()->sys_used + bytes > dev()->sys_limit - 2 * I::kFenceMin, "%s: %lu bytes refused", g_where.c_str(), static_cast<unsigned long>(bytes));
            continue;
        }
        const uint64_t size = (bytes + I::kPage - 1) & ~uint64_t{I::kPage - 1};
        const uint64_t align = size < I::kFenceMin ? I::kPage : I::pow2_ceil(static_cast<uint32_t>(size));
        check(cpu && off >= kPool && off + size <= kAperture && !(off % align) && I::mapped(&g_i810, off, size), "%s: %lu bytes at %lx", g_where.c_str(),
              static_cast<unsigned long>(bytes), static_cast<unsigned long>(off));
        for (const Taken& t : taken) check(off + size <= t.off || t.off + t.size <= off, "%s: overlap", g_where.c_str());
        for (uint64_t a = 0; a < size; a += I::kPage) {
            const uint32_t pte = g_emu.R(emu::Card::kPte + static_cast<uint32_t>((off + a) / I::kPage) * 4);
            check((pte & 1) && (pte & ~0xfffu) != g_i810.scratch_pa, "%s: entry %x", g_where.c_str(), pte);
        }
        taken.push_back({off, size});
    }
    // a tiled buffer in system pages: its fence goes with them
    uint64_t off = 0;
    uint8_t* cpu = nullptr;
    fb::ColorSurf c;
    c.fmt = PipeFmt::kB5G6R5Unorm, c.width = 300, c.height = 100, c.use = abi::kTexUseTarget;
    for (const Taken& t : taken) dev()->hw_sys_give(dev(), t.off);
    check(dev()->color_layout(dev(), c) && dev()->hw_sys_take(dev(), c.bytes, off, cpu) && !(off % c.align), "%s: tiled buffer", g_where.c_str());
    c.vram_off = off;
    fb::ColorOp o;
    o.kind = fb::ColorOpKind::kFill, o.bytes = 2, o.dst = &c, o.w = 300, o.h = 100, o.pixel = 0x5555;
    check(dev()->color_2d(dev(), o), "%s: fill", g_where.c_str());
    g_rig.finish();
    dev()->hw_sys_give(dev(), off);
    bool fenced = false;
    for (const I::Fence& f : g_i810.fence) fenced |= f.bytes && f.start == off;
    check(!fenced && !g_emu.fenced(off, off + c.bytes) && !dev()->sys_used, "%s: fence after the pages went back", g_where.c_str());
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_vclk(), test_edid(), test_cursor();
    for (int i = 0; i < kCards; ++i) {
        const auto k = static_cast<CardKind>(i);
        test_display(k), test_notes(k), test_combine(k, 2000);
        open_card(k), test_upload565(), test_upload_queued(), test_color_sum(), test_rtt565(rounds / 4 + 1, false), test_rtt565(rounds / 4 + 1, true), test_clear565(rounds / 4 + 1);
        test_2d_depths(rounds), test_tiles(rounds), test_fences(), test_show(), test_sys_take();
        test_pictures(rounds);
    }
    printf("I810 TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
