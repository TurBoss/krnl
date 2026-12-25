// Host test of the CRIME 3D: what the driver sends to crimesim, the bit-exact model of the O2 rendering engine, gives the
// picture the software pipe draws from the same state and triangles
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/sgi-crime/driver.cc"
#include "drivers/sgi-crime/crime_display.cc"
#include "drivers/sgi-crime/crime_2d.cc"
#include "drivers/sgi-crime/crime_3d.cc"
#include "drivers/sgi-crime/test/emu.h"
#include "drivers/sgi-crime/test/re_sim.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;
static emu::crimesim::Sim g_sim;

namespace fb::crime {
uint32_t r32(uintptr_t, uint32_t off) { return g_emu.r32(off); }
void w32(uintptr_t, uint32_t off, uint32_t v) { g_emu.w32(off, v); }
void w64(uintptr_t, uint32_t off, uint64_t v) { g_emu.w64(off, v); }
} // namespace fb::crime

namespace {

namespace C = fb::crime;
using C::g_crime;

std::vector<uint8_t> g_pool(16u << 20);
bool g_flat; // the triangles of the scene flat
// hardware draws of the state the caps flags opened to the scenes: logic ops, colour masks, polygon stipple
struct Opened {
    uint64_t logic = 0, mask = 0, stipple = 0, flat = 0;
} g_opened;
bool (*g_draw_tris)(fb::FbDev*, const P::State&, const fb::tnl::Batch&);
// CPU views of the tiled targets: gpu-srv cuts its accesses at the tiles, so none should be refused
uint64_t g_tile_views, g_tile_refused;
bool (*g_cpu_begin)(fb::FbDev*, const fb::ColorSurf&, const gpu::pipe::Rect&, bool, fb::CpuRows&);
bool count_view(fb::FbDev* self, const fb::ColorSurf& c, const gpu::pipe::Rect& r, bool keep, fb::CpuRows& out) {
    const bool ok = g_cpu_begin(self, c, r, keep, out);
    ++(ok ? g_tile_views : g_tile_refused);
    return ok;
}
bool count_draw(fb::FbDev* self, const P::State& st, const fb::tnl::Batch& b) {
    g_opened.logic += st.blend[0].logic, g_opened.mask += st.ncolor && st.blend[0].color_mask != 15;
    if (st.rs.flags & abi::kPipeRsPolyStipple) ++g_opened.stipple, g_opened.flat += g_flat;
    return g_draw_tris(self, st, b);
}

// The pool's tiles at shuffled device addresses, crimesim behind the framebuffer and texture TLBs
void open_card() {
    g_emu = emu::Card{};
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    g_emu.reset_gbe();
    std::fill(g_pool.begin(), g_pool.end(), 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    C::CrimeDev& d = g_crime;
    d = C::CrimeDev{};
    d.mmio = 0x10000000;
    const uint32_t n = static_cast<uint32_t>(g_pool.size() >> C::kTileShift);
    std::vector<uint32_t> ids(C::kTileIdMask + 1);
    for (uint32_t i = 0; i < ids.size(); ++i) ids[i] = i;
    for (uint32_t i = static_cast<uint32_t>(ids.size()) - 1; i > 1; --i) std::swap(ids[i], ids[1 + rnd(i)]);
    (void)d.tile_dev.resize(n);
    for (uint32_t t = 0; t < n; ++t) {
        d.tile_dev[t] = ids[t + 1] << C::kTileShift;
        g_emu.map_tile(d.tile_dev[t], g_pool.data() + (size_t{t} << C::kTileShift));
    }
    d.pool_bytes = g_pool.size();
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_pool.data());
    g_sim = emu::crimesim::Sim{};
    g_sim.error = [](const std::string& s) { check(false, "crimesim: %s (%s)", s.c_str(), g_where.c_str()); };
    auto lane = [](uint32_t reg, uint32_t i) -> uint8_t* {
        const uint32_t id = static_cast<uint32_t>(g_emu.tlb[reg] >> (48 - 16 * i)) & 0xffff;
        return id & C::kTlbIdValid ? g_emu.dev_ptr(uint64_t{id & C::kTileIdMask} << C::kTileShift) : nullptr;
    };
    g_sim.tile = [lane](unsigned tlb, unsigned tx, unsigned ty) { return lane(tlb * C::kReTlbFbRegs + ty * 4 + tx / 4, tx & 3); };
    g_sim.tex = [lane](unsigned slot) { return lane((C::kReTlbTex - C::kReTlbFb) / 8 + slot / 4, slot & 3); };
    g_emu.pipe = [](uint32_t off, uint64_t v, bool is64) { emu::crimesim::sim_write(&g_sim, off, v, is64); };
    check(C::setup(&d) && d.re_ok, "setup");
    d.base.mode_missing = on_missing;
    g_draw_tris = d.base.draw_tris, d.base.draw_tris = count_draw;
    g_cpu_begin = d.base.color_cpu_begin, d.base.color_cpu_begin = count_view;
    g_rig.name = "CRIME", g_rig.dev = &d.base, g_rig.vram = &g_pool;
    g_rig.caps = {}, d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.units = 1, g_rig.tiled_color = true, g_rig.lod_clamps = false, g_rig.lod_bias = false, g_rig.stipple4 = false;
    g_rig.color_fmts = {PipeFmt::kR8G8B8A8Unorm}, g_rig.window_fmt = PipeFmt::kR8G8B8A8Unorm;
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ24UnormS8Uint; };
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kBlendEnv;
    g_rig.subpixel = 64, g_rig.subpixel_bits = 6, g_rig.in_range = true;
    g_rig.color_start = true; // colour planes in 9.12 from rounded starts: a step off GL's rounding
    g_rig.open = [] { open_card(); };
    // three scenes in four without what the RE has not: the colour sum after texturing, wrapping stencil operations
    g_rig.scene = [](P::State& st, P::Fixed& f) {
        g_flat = (st.rs.flags & abi::kPipeRsPolyStipple) && !one_in(4);
        if (one_in(4)) return;
        if (fb::tnl::tex_units(st)) f.frag_flags &= ~abi::kPipeFragColorSum;
        using O = abi::PipeStencilOp;
        for (P::Stencil* s : {&st.ds.front, &st.ds.back})
            for (O* o : {&s->fail, &s->zfail, &s->zpass}) *o = *o == O::kIncrWrap ? O::kIncrSat : *o == O::kDecrWrap ? O::kDecrSat : *o;
    };
    // stippled scenes mostly of flat triangles, which the stipple spans draw
    g_rig.triangle = [](const P::State&, fb::tnl::Vertex* v) {
        if (g_flat) v[1].argb = v[2].argb = v[0].argb, v[1].spec = v[2].spec = (v[2].spec & 0xff000000u) | (v[0].spec & 0xffffffu);
    };
    g_rig.lod_error = 0.15f; // log2 as exponent and mantissa - 1 (0.086 off at most), trilinear weights in 1/16
    g_rig.lod_skew = 2; // crimesim differences to x + 1 and y + 1 of each pixel, the reference's of the 2x2 quad: two steps apart
    g_rig.fragment = [](const P::State&, uint32_t, const emu::Color&, const emu::Color*, emu::Color&) { return false; };
    g_rig.finish = [] { C::hw_wait_idle_hook(dev()); };
    g_rig.counts = [] {
        char t[160];
        snprintf(t, sizeof(t), "%lu triangles in %lu draws, %lu primitives, %lu pixels in crimesim", static_cast<unsigned long>(g_crime.tris),
                 static_cast<unsigned long>(g_crime.draws), g_sim.prims, g_sim.pixels);
        return std::string(t);
    };
}

void test_notes() {
    open_card();
    const P::Texture t = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 6, kTexAt);
    auto run = [&](const char* name, bool tex, auto&& set) { expect_note(name, tex ? &t : nullptr, [] { return g_crime.tris; }, set); };
    run("separate alpha blending", false, [](P::State& s, P::Fixed&) { s.blend[0].src_a = abi::PipeBlendFactor::kDstColor; });
    run("two-sided stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.back.ref = 3; });
    run("texture environment", true, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kSubtract); });
    run("texture environment scale", true, [](P::State&, P::Fixed& f) { f.unit[0].env.shift_rgb = 1; });
    run("texture wrap mode", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClampToBorder; });
    // without the stencil test the pattern goes to the stencil bytes; with it these stay closest modes
    run("polygon stipple with a texture or fog", true, [](P::State& s, P::Fixed&) { s.rs.flags |= abi::kPipeRsPolyStipple, s.ds.stencil = true; });
    run("polygon stipple of shaded triangles", false, [](P::State& s, P::Fixed&) { s.rs.flags |= abi::kPipeRsPolyStipple, s.ds.stencil = true; });
    printf("notes: %u states drawn in software\n", g_note_software);
}

// Depth and stencil words after the MTE clears, a clear through the pixel pipe with part of the stencil bits, a draw
void test_depth() {
    open_card();
    g_where = "depth";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kR8G8B8A8Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
    check(st->zs.driver_zs, "tiled depth");
    P::Clear c;
    c.mask = abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks, c.depth = 0.5f, c.stencil = 0x5a;
    check(dev()->pipe_clear(dev(), *st, c), "full clear");
    g_rig.finish();
    const uint32_t half = 0x5a000000u | static_cast<uint32_t>(0.5 * 16777215.0 + 0.5);
    std::vector<uint32_t> z = pixels(st->zs, true);
    check(z[0] == half && z.back() == half, "MTE clear: %08x %08x, want %08x", z[0], z.back(), half);
    c.mask = abi::kPipeClearStencil, c.stencil = 0xff, st->ds.front.writemask = 0x0f, st->scissor_en = true, st->scissor = {10, 20, 30, 40};
    check(dev()->pipe_clear(dev(), *st, c), "partial stencil clear");
    g_rig.finish();
    z = pixels(st->zs, true);
    check(z[size_t{20} * kW + 10] == (half | 0x0f000000u) && z[size_t{59} * kW + 39] == (half | 0x0f000000u) && z[size_t{60} * kW + 39] == half && z[size_t{20} * kW + 9] == half,
          "stencil clear in the pixel pipe: %08x %08x %08x %08x", z[size_t{20} * kW + 10], z[size_t{59} * kW + 39], z[size_t{60} * kW + 39], z[size_t{20} * kW + 9]);
}

// Stippled draws with a texture, fog or shaded colours and no stencil test: the pattern in the stencil bytes for the
// draw, the GL stencil (here a value per pixel) the same afterwards, pixels only where the pattern has its bits
void test_stencil_stipple() {
    open_card();
    const P::Texture t = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt);
    for (int kind = 0; kind < 3; ++kind) {
        g_where = kind == 0 ? "stencil stipple, texture" : kind == 1 ? "stencil stipple, fog" : "stencil stipple, shaded";
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(new_state(*f));
        st->ncolor = 1, st->color[0] = window(PipeFmt::kR8G8B8A8Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
        plain_env(f->unit[0].env);
        uint32_t pattern[32];
        for (uint32_t& r : pattern) r = rnd(~0u);
        st->rs.flags |= abi::kPipeRsPolyStipple, memcpy(st->rs.poly_stipple, pattern, sizeof(pattern));
        if (kind == 0) {
            f->unit[0].flags = abi::kPipeEnvEnable, st->tex[1][0].tex = t;
            P::Sampler& m = st->tex[1][0].samp;
            m.mip = abi::PipeMipFilter::kNone, m.min = m.mag = abi::PipeFilter::kNearest;
        }
        if (kind == 1) f->fog = abi::PipeFog::kLinear, f->fog_color[0] = 0.25f, f->fog_color[1] = 0.5f, f->fog_color[2] = 0.75f;
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearNoMasks, c.depth = 0.75f;
        check(clear_both(*st, c), "%s: clear", g_where.c_str());
        g_rig.finish();
        // a stencil value of its own for each pixel, depth as cleared
        std::vector<uint32_t> z = pixels(st->zs, true);
        for (uint32_t i = 0; i < z.size(); ++i) z[i] = (z[i] & 0xffffffu) | ((i * 37 + i / kW * 11) & 255u) << 24;
        P::Texture zt;
        zt.fmt = st->zs.fmt, zt.width = st->zs.width, zt.height = st->zs.height, zt.mem = st->zs.mem, zt.driver_zs = true;
        check(dev()->pipe_zs_words(dev(), zt, 0, 0, kW, kH, z.data(), true), "%s: stencil values", g_where.c_str());
        const std::vector<uint32_t> before = pixels(st->color[0], true);
        std::vector<float> d;
        const float tc[4][3] = {{0, 0, 0}, {2, 0, 0}, {0, 2, 0}, {2, 2, 0}};
        quad(d, kind == 0 ? 1 : 0, 16, 240, 180, 0.25f, 0xff40c080u, tc);
        fb::tnl::Batch b;
        b.data = d.data(), b.verts = 6, b.stride = kind == 0 ? 10 : 6, b.units = kind == 0 ? 1 : 0, b.fill = true;
        if (kind == 2) // a colour of its own at one corner
            for (uint32_t i : {2u, 3u}) reinterpret_cast<fb::tnl::Vertex*>(&d[size_t{i} * b.stride])->argb = 0xff2050f0u;
        g_notes.clear();
        const uint64_t stippled = g_crime.stencil_stipples;
        check(dev()->draw_tris(dev(), *st, b) && g_notes.empty() && g_crime.stencil_stipples == stippled + 1, "%s: drawn through the stencil", g_where.c_str());
        g_rig.finish();
        const std::vector<uint32_t> hw = pixels(st->color[0], true), hz = pixels(st->zs, true);
        uint32_t lost = 0, extra = 0, drawn = 0;
        for (uint32_t y = 1; y < 179; ++y)
            for (uint32_t x = 17; x < 239; ++x) {
                const size_t i = size_t{y} * kW + x;
                const bool bit = pattern[y & 31] >> (31 - (x & 31)) & 1;
                drawn += hw[i] != before[i];
                lost += bit && hw[i] == before[i], extra += !bit && hw[i] != before[i];
            }
        check(drawn && !lost && !extra, "%s: %u pixels drawn, %u of the pattern missing, %u outside it", g_where.c_str(), drawn, lost, extra);
        uint32_t changed = 0;
        for (size_t i = 0; i < z.size(); ++i) changed += hz[i] != z[i];
        check(!changed, "%s: %u depth and stencil words changed", g_where.c_str(), changed);
    }
    printf("stencil stipple: %lu draws, %lu pixels in their boxes\n", static_cast<unsigned long>(g_crime.stencil_stipples),
           static_cast<unsigned long>(g_crime.stencil_stipple_px));
}

// The secondary colour drawn first and the primary colour added: overlapping textured triangles without depth test, a
// saturating sum behind and in front with stencil operations, a stencil test over a value per pixel
void test_sum_pass() {
    open_card();
    const P::Texture t = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt);
    for (int kind = 0; kind < 4; ++kind) {
        static const char* const kWhere[] = {"sum pass, overlapping textured", "sum pass, saturating with depth and stencil", "sum pass, stencil test",
                                             "sum pass, apart"};
        g_where = kWhere[kind];
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(new_state(*f));
        st->ncolor = 1, st->color[0] = window(PipeFmt::kR8G8B8A8Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
        plain_env(f->unit[0].env), f->frag_flags |= abi::kPipeFragColorSum;
        const bool tex = kind != 1;
        if (tex) {
            f->unit[0].flags = abi::kPipeEnvEnable, st->tex[1][0].tex = t;
            P::Sampler& m = st->tex[1][0].samp;
            m.mip = abi::PipeMipFilter::kNone, m.min = m.mag = abi::PipeFilter::kNearest;
        }
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks, c.depth = 0.75f, c.stencil = 0x10;
        c.color[0] = 0.2f, c.color[1] = 0.4f, c.color[2] = 0.6f, c.color[3] = 0.8f;
        check(clear_both(*st, c), "%s: clear", g_where.c_str());
        g_rig.finish();
        if (kind == 1) {
            st->ds.depth_test = st->ds.depth_write = true, st->ds.depth_func = PipeCompare::kLess;
            st->ds.stencil = true;
            for (P::Stencil* sp : {&st->ds.front, &st->ds.back})
                sp->func = PipeCompare::kAlways, sp->zpass = abi::PipeStencilOp::kIncrSat, sp->zfail = abi::PipeStencilOp::kZero, sp->writemask = 0xff, sp->mask = 0xff;
        }
        if (kind == 2) {
            std::vector<uint32_t> z = pixels(st->zs, true);
            for (uint32_t i = 0; i < z.size(); ++i) z[i] = (z[i] & 0xffffffu) | (i % 3 + i / kW % 2) << 24;
            P::Texture zt;
            zt.fmt = st->zs.fmt, zt.width = st->zs.width, zt.height = st->zs.height, zt.mem = st->zs.mem, zt.driver_zs = true;
            check(dev()->pipe_zs_words(dev(), zt, 0, 0, kW, kH, z.data(), true), "%s: stencil values", g_where.c_str());
            memcpy(g_mem + soft::texels_at(st->zs.mem.vram), z.data(), z.size() * 4); // the reference's depth buffer
            st->ds.stencil = true;
            for (P::Stencil* sp : {&st->ds.front, &st->ds.back}) sp->func = PipeCompare::kEqual, sp->ref = 1, sp->mask = 0xff;
        }
        // two overlapping quads, the second behind the first; 4 pixels a texel, no pixel centre on a texel edge. Apart:
        // eight triangles in one pass pair
        std::vector<float> d;
        const float tc[4][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}};
        uint32_t verts = 12;
        if (kind == 3) {
            verts = 24;
            for (uint32_t k = 0; k < 8; ++k) {
                std::vector<float> q;
                quad(q, 1, 0, 32, 32, 0.5f, 0xffc0a080u + k * 0x081008u, tc);
                for (uint32_t v = 0; v < 3; ++v) { // the first triangle of the quad, moved to its own place
                    q[size_t{v} * 10] += static_cast<float>(k % 4 * 72 + 8), q[size_t{v} * 10 + 1] += static_cast<float>(k / 4 * 80 + 8);
                    d.insert(d.end(), q.begin() + v * 10, q.begin() + v * 10 + 10);
                }
            }
        } else {
            quad(d, tex ? 1 : 0, 16, 144, 128, 0.5f, 0xffc0a080u, tc);
            quad(d, tex ? 1 : 0, 80, 208, 128, 0.6f, 0xc0c0c0c0u, tc);
        }
        fb::tnl::Batch b;
        b.stride = tex ? 10 : 6, b.data = d.data(), b.verts = verts, b.units = tex ? 1 : 0, b.fill = true;
        for (uint32_t i = 0; i < verts; ++i) {
            fb::tnl::Vertex* v = reinterpret_cast<fb::tnl::Vertex*>(&d[size_t{i} * b.stride]);
            v->spec = 0xff000000u | (i < 6 ? 0x00406080u : 0x00805020u) + (i % 3) * 0x00101010u;
        }
        g_notes.clear();
        const uint64_t passes = g_crime.sum_passes, groups = g_crime.sum_groups;
        const bool drawn = dev()->draw_tris(dev(), *st, b);
        check(drawn && g_notes.empty() && g_crime.sum_passes == passes + verts / 3 && g_crime.sum_groups == groups + (kind == 3 ? 1 : 4),
              "%s: drawn with the secondary colour pass, %lu pass pairs", g_where.c_str(), static_cast<unsigned long>(g_crime.sum_groups - groups));
        on_reference(*st, nullptr, &b);
        g_rig.finish();
        const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false), hz = pixels(st->zs, true), sz = pixels(st->zs, false);
        uint32_t bad = 0, zbad = 0, worst = 0, at = 0;
        for (uint32_t i = 0; i < kW * kH; ++i) {
            const uint32_t dd = distance(st->color[0].fmt, hw[i], sw[i]);
            if (dd > 2) ++bad, at = i;
            worst = std::max(worst, dd);
            zbad += hz[i] >> 24 != sz[i] >> 24 || distance(st->zs.fmt, hz[i], sz[i]) > 2;
        }
        check(!bad && !zbad, "%s: %u pixels differ (up to %u at %u, %u: %08x %08x), %u depth or stencil words", g_where.c_str(), bad, worst, at % kW, at / kW,
              hw[at], sw[at], zbad);
    }
}

// A quad of 40 x 40 pixels at x 8 drawn and compared with the reference and those of its level of detail error
// (lod_check): the pixels off the reference that lie within them, within those of skewed triangles, outside
struct LodQuad {
    uint32_t narrow = 0, wide = 0, bad = 0;
    size_t tiers = 0;
};
LodQuad lod_quad(P::State& st, const P::Texture& t, const float (*tc)[3], float far) {
    std::vector<float> d;
    quad(d, 1, 8, 48, 40, 0.5f, 0xffffffffu, tc);
    fb::tnl::Batch b;
    b.data = d.data(), b.verts = 6, b.stride = 10, b.units = 1, b.fill = true;
    for (uint32_t i = 0; i < 6; ++i)
        if (d[size_t{i} * 10] > 8) d[size_t{i} * 10 + 3] = far;
    st.ncolor = 1, st.color[0] = window(PipeFmt::kR8G8B8A8Unorm, kColorAt), st.tex[1][0].tex = t;
    P::Clear c;
    c.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
    check(clear_both(st, c), "%s: clear", g_where.c_str());
    const LodCheck lod = lod_check(st, 1, b, lod_scene(b), [&] { on_reference(st, nullptr, &b); });
    g_notes.clear();
    check(dev()->draw_tris(dev(), st, b), "%s: draw", g_where.c_str());
    on_reference(st, nullptr, &b);
    g_rig.finish();
    const std::vector<uint32_t> hw = pixels(st.color[0], true), sw = pixels(st.color[0], false);
    LodQuad q;
    q.tiers = lod.tiers.size();
    for (uint32_t i = 0; i < kW * kH; ++i) {
        const auto near = [&](const LodRefs& r) { return !r.c[0].empty() && (distance(st.color[0].fmt, hw[i], sw[i], r.c[0][i]) <= 5 || distance(st.color[0].fmt, hw[i], sw[i], r.c[1][i]) <= 5); };
        if (distance(st.color[0].fmt, hw[i], sw[i]) <= 5) continue;
        if (near(lod.narrow)) { ++q.narrow; continue; }
        bool in = false;
        for (const LodTier& w : lod.tiers) in |= w.mask[i] && near(w.refs);
        in ? ++q.wide : ++q.bad;
    }
    return q;
}

// A minified mipmapped quad, affine and with 1/w from 1 to 0.3 and 0.1 over its 40 pixels, of one colour a level: crimesim's
// forward differences pass the rig's level of detail check (the narrow references, those of the skewed triangles)
void test_lod_skew() {
    open_card();
    const P::Texture t = make_texture(PipeTexTarget::k2D, 64, 64, PipeFmt::kB8G8R8A8Unorm, 7, kTexAt);
    for (uint32_t l = 0; l < 7; ++l) {
        const uint32_t n = 64 >> l;
        const std::vector<uint32_t> px(size_t{n} * n, 0xff000000u | (l * 0x2a1470u + 0x102030u));
        check(dev()->pipe_tex_write(dev(), t, l, 0, 0, 0, n, n, px.data()), "level %u of one colour", l);
        memcpy(g_mem + soft::texels_at(t.mem.vram) + P::linear_offset(t, l, 0), px.data(), px.size() * 4);
    }
    for (const float far : {1.0f, 0.3f, 0.1f}) {
        g_where = "level of detail with 1/w from 1 to " + std::to_string(far).substr(0, 3);
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(new_state(*f));
        plain_env(f->unit[0].env), f->unit[0].flags = abi::kPipeEnvEnable;
        P::Sampler& m = st->tex[1][0].samp;
        m.min = m.mag = abi::PipeFilter::kLinear, m.mip = abi::PipeMipFilter::kNearest;
        const float tc[4][3] = {{0, 0, 0}, {4, 0, 0}, {0, 4, 0}, {4, 4, 0}};
        const LodQuad q = lod_quad(*st, t, tc, far);
        printf("%s: %u pixels within the level of detail error, %u within that of %zu tiers of skewed triangles, %u off\n", g_where.c_str(), q.narrow, q.wide, q.tiers, q.bad);
        check(!q.bad && (far == 1 ? q.tiers == 0 : q.tiers > 0), "%s: %u pixels off", g_where.c_str(), q.bad);
    }
}

// Linear magnification with nearest mipmaps of a 32 x 32 texture, magnified, at a level of detail of 0.32 and minified:
// GL 4.6 magnifies up to 0 like the RE (GL 2.1 had c = 0.5 there), drawn without notes
void test_mag_nearest_mip() {
    open_card();
    const P::Texture t = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 6, kTexAt);
    struct Case {
        const char* name;
        float span;
    };
    // steps of 1.25 texels a pixel keep the samples of nearest filters 1/8 texel off the texel edges
    const Case cases[] = {{"magnified", 0.5f}, {"level of detail 0.32", 1.5625f}, {"minified", 3.125f}};
    for (const Case& k : cases)
        for (const abi::PipeMipFilter mip : {abi::PipeMipFilter::kNearest, abi::PipeMipFilter::kLinear}) {
            g_where = std::string("linear magnification with nearest mipmaps, ") + k.name + (mip == abi::PipeMipFilter::kLinear ? ", mipmaps linear" : "");
            auto f = std::make_unique<P::Fixed>();
            std::unique_ptr<P::State> st(new_state(*f));
            plain_env(f->unit[0].env), f->unit[0].flags = abi::kPipeEnvEnable;
            P::Sampler& m = st->tex[1][0].samp;
            m.min = abi::PipeFilter::kNearest, m.mag = abi::PipeFilter::kLinear, m.mip = mip;
            const float tc[4][3] = {{0, 0, 0}, {k.span, 0, 0}, {0, k.span, 0}, {k.span, k.span, 0}};
            const LodQuad q = lod_quad(*st, t, tc, 1);
            printf("%s: %u pixels within the level of detail error, %u off\n", g_where.c_str(), q.narrow, q.bad);
            check(g_notes.empty() && !q.bad, "%s: %u pixels off, %zu notes", g_where.c_str(), q.bad, g_notes.size());
        }
}

// Fogged stippled quads with the GL stencil test over a stencil value per pixel: a bit GL leaves free holds the pattern
// (orders below it, EQUAL anywhere, ALWAYS beside any compare mask, inverted for GREATER and GEQUAL); without one, with
// NOTEQUAL, a failing op other than KEEP or an op that carries into the bit the closest mode stays noted
void test_stencil_stipple_bit() {
    using C = PipeCompare;
    using O = abi::PipeStencilOp;
    struct Case {
        C func;
        uint8_t ref, mask, writemask;
        O fail, zpass;
        bool shared;
    };
    const Case cases[] = {
        {C::kLess, 0x20, 0x3f, 0x3f, O::kKeep, O::kInvert, true},           {C::kGreater, 0x30, 0x7f, 0x0f, O::kKeep, O::kReplace, true},
        {C::kEqual, 0x05, 0xf7, 0x07, O::kKeep, O::kZero, true},            {C::kAlways, 0x5a, 0xff, 0x7f, O::kKeep, O::kReplace, true},
        {C::kGreaterEqual, 0x40, 0x7f, 0x7f, O::kKeep, O::kKeep, true},      {C::kLessEqual, 0x13, 0x1f, 0x3c, O::kKeep, O::kReplace, true},
        {C::kNever, 0x13, 0xff, 0x3c, O::kKeep, O::kReplace, true},         {C::kLess, 0x25, 0x0f, 0x3f, O::kKeep, O::kReplace, true},
        {C::kLess, 0x20, 0xbf, 0x3f, O::kKeep, O::kInvert, false},
        {C::kNotEqual, 0x20, 0x3f, 0x3f, O::kKeep, O::kInvert, false},      {C::kLess, 0x20, 0x3f, 0x3f, O::kKeep, O::kIncrSat, false},
        {C::kLess, 0x20, 0x3f, 0x3f, O::kZero, O::kKeep, false},
    };
    open_card();
    for (const Case& k : cases) {
        char where[96];
        snprintf(where, sizeof(where), "stencil stipple beside the stencil test, func %u mask %02x write mask %02x", static_cast<uint32_t>(k.func), k.mask, k.writemask);
        g_where = where;
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(new_state(*f));
        st->ncolor = 1, st->color[0] = window(PipeFmt::kR8G8B8A8Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
        plain_env(f->unit[0].env);
        f->fog = abi::PipeFog::kLinear, f->fog_color[0] = 0.25f, f->fog_color[1] = 0.5f, f->fog_color[2] = 0.75f;
        uint32_t pattern[32];
        for (uint32_t& r : pattern) r = rnd(~0u);
        st->rs.flags |= abi::kPipeRsPolyStipple, memcpy(st->rs.poly_stipple, pattern, sizeof(pattern));
        P::Stencil& sf = st->ds.front;
        sf.func = k.func, sf.ref = k.ref, sf.mask = k.mask, sf.writemask = k.writemask, sf.fail = k.fail, sf.zfail = sf.zpass = k.zpass;
        st->ds.stencil = true, st->ds.back = sf;
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearNoMasks, c.depth = 0.75f;
        check(clear_both(*st, c), "%s: clear", g_where.c_str());
        g_rig.finish();
        std::vector<uint32_t> z = pixels(st->zs, true);
        for (uint32_t i = 0; i < z.size(); ++i) z[i] = (z[i] & 0xffffffu) | ((i * 37 + i / kW * 11) & 255u) << 24;
        P::Texture zt;
        zt.fmt = st->zs.fmt, zt.width = st->zs.width, zt.height = st->zs.height, zt.mem = st->zs.mem, zt.driver_zs = true;
        check(dev()->pipe_zs_words(dev(), zt, 0, 0, kW, kH, z.data(), true), "%s: stencil values", g_where.c_str());
        const std::vector<uint32_t> before = pixels(st->color[0], true);
        std::vector<float> d;
        quad(d, 0, 16, 240, 180, 0.25f, 0xff40c080u, nullptr);
        fb::tnl::Batch b;
        b.data = d.data(), b.verts = 6, b.stride = 6, b.units = 0, b.fill = true;
        g_notes.clear();
        const uint64_t shared = g_crime.stencil_stipples_shared;
        const bool drawn = dev()->draw_tris(dev(), *st, b);
        g_rig.finish();
        if (!k.shared) {
            check(drawn && g_notes.size() == 1 && g_notes.count("polygon stipple with a texture or fog") && g_crime.stencil_stipples_shared == shared, "%s: noted", g_where.c_str());
            continue;
        }
        check(drawn && g_notes.empty() && g_crime.stencil_stipples_shared == shared + 1, "%s: drawn through a stencil bit", g_where.c_str());
        const std::vector<uint32_t> hw = pixels(st->color[0], true), hz = pixels(st->zs, true);
        uint32_t colour = 0, stencil = 0, passed = 0, outside = 0;
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) {
                const size_t i = size_t{y} * kW + x;
                const bool in = x >= 17 && x < 239 && y >= 1 && y < 179;
                const uint32_t sv = z[i] >> 24;
                if (!in) { // the box's edges: GL's coverage there is the rig's, only the bits GL leaves free must be back
                    outside += ((hz[i] ^ z[i]) & ~(uint32_t{k.writemask} << 24)) != 0;
                    continue;
                }
                bool pass = pattern[y & 31] >> (31 - (x & 31)) & 1;
                const uint32_t r = k.ref & k.mask, v = sv & k.mask;
                switch (k.func) {
                case C::kNever: pass = false; break;
                case C::kLess: pass &= r < v; break;
                case C::kLessEqual: pass &= r <= v; break;
                case C::kEqual: pass &= r == v; break;
                case C::kGreater: pass &= r > v; break;
                case C::kGreaterEqual: pass &= r >= v; break;
                default: break;
                }
                uint32_t ns = sv;
                if (pass) ns = k.zpass == O::kZero ? 0 : k.zpass == O::kReplace ? k.ref : k.zpass == O::kInvert ? ~sv & 255u : sv;
                const uint32_t want = (z[i] & 0xffffffu) | ((sv & ~uint32_t{k.writemask}) | (ns & k.writemask)) << 24;
                passed += pass, colour += (hw[i] != before[i]) != pass, stencil += hz[i] != want;
            }
        printf("%s: %u pixels passed\n", g_where.c_str(), passed);
        check(!colour && !stencil && !outside && (k.func == C::kNever || passed), "%s: %u pixels passed, colour wrong at %u, stencil at %u, %u changed around", g_where.c_str(), passed, colour,
              stencil, outside);
    }
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_lod_scene();
    test_depth();
    test_notes();
    test_stencil_stipple();
    open_card();
    test_levels(), test_pictures(rounds);
    printf("hardware draws: %lu with a logic op, %lu with a colour mask, %lu stippled (%lu of flat triangles)\n", static_cast<unsigned long>(g_opened.logic),
           static_cast<unsigned long>(g_opened.mask), static_cast<unsigned long>(g_opened.stipple), static_cast<unsigned long>(g_opened.flat));
    printf("secondary colour passes: %lu triangles in %lu pass pairs\n", static_cast<unsigned long>(g_crime.sum_passes),
           static_cast<unsigned long>(g_crime.sum_groups));
    printf("stippled through the stencil: %lu draws (%lu with a bit beside the GL stencil test, %lu without a free bit), %lu pixels in their boxes\n",
           static_cast<unsigned long>(g_crime.stencil_stipples), static_cast<unsigned long>(g_crime.stencil_stipples_shared),
           static_cast<unsigned long>(g_crime.stencil_stipples_noted), static_cast<unsigned long>(g_crime.stencil_stipple_px));
    printf("CPU views of tiled targets: %lu in place, %lu refused\n", static_cast<unsigned long>(g_tile_views), static_cast<unsigned long>(g_tile_refused));
    // FIXED_CLOSEST draws the noted states on the card and opens no views
    check(!g_tile_refused && (g_tile_views || !gpusrv::g_fixed_exact_sw), "CPU views within the tiles");
    test_sum_pass(); // after the pictures, whose scenes their textures would move
    test_lod_skew();
    test_mag_nearest_mip();
    test_stencil_stipple_bit();
    printf("CRIME 3D TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
