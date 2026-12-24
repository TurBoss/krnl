// Host test of the VIA UniChrome driver: the commands it sends to a model of the chip give the pictures the software
// pipe draws from the same state and triangles; texture stages against GL's environments, notes, the depth of
// windows, modes, LUT, icon and DDC against the model's registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/via-unichrome/driver.cc"
#include "drivers/via-unichrome/unichrome_display.cc"
#include "drivers/via-unichrome/unichrome_2d.cc"
#include "drivers/via-unichrome/unichrome_3d.cc"
#include "drivers/via-unichrome/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;

namespace fb::unichrome {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write(static_cast<uint32_t>(off), v); }
} // namespace fb::unichrome

namespace {

namespace U = fb::unichrome;
using U::g_uc;

constexpr uint32_t kCardVram = 32u << 20;

P::Surface g_trace_col;

// UC_TRACE="<chip>, scene <n>" prints the triangles of that scene and where model and software differ
void trace_map() {
    const auto hw = pixels(g_trace_col, true), sw = pixels(g_trace_col, false);
    for (uint32_t y = 0; y < kH; y += 2) {
        bool any = false;
        std::string row;
        for (uint32_t x = 0; x < kW; x += 2) {
            const uint32_t i = y * kW + x;
            row += hw[i] != sw[i] ? 'C' : hw[i] ? '#' : '.';
            any |= hw[i] || hw[i] != sw[i];
        }
        if (any) printf("%3u %s\n", y, row.c_str());
    }
}

// Sources of a stage: the texture of its own unit, no other one; the combiner has no DOT3. A 4x scale is drawn in
// software.
void stage_env(abi::PipeTexEnv& e, uint32_t u) {
    auto fix = [u](uint32_t& s) {
        if (s >= static_cast<uint32_t>(PipeEnvSrc::kTexture0))
            s = s == static_cast<uint32_t>(PipeEnvSrc::kTexture0) + u ? static_cast<uint32_t>(PipeEnvSrc::kTexture) : static_cast<uint32_t>(PipeEnvSrc::kPrevious);
    };
    for (int i = 0; i < 3; ++i) fix(e.src_rgb[i]), fix(e.src_a[i]);
    if (e.op_rgb >= static_cast<uint32_t>(PipeEnvOp::kDot3Rgb)) e.op_rgb = static_cast<uint32_t>(PipeEnvOp::kModulate);
}

// A random scene the chip draws without notes (see the notes of prepare())
void scene(P::State& st, P::Fixed& f) {
    const char* tr = getenv("UC_TRACE");
    g_emu.trace = tr && g_where == tr;
    g_trace_col = st.color[0];
    for (uint32_t u = 0; u < 2; ++u) {
        stage_env(f.unit[u].env, u);
        P::Sampler& s = st.tex[1][u].samp;
        for (abi::PipeWrap& w : s.wrap)
            if (w == abi::PipeWrap::kClamp && (s.min == abi::PipeFilter::kLinear || s.mag == abi::PipeFilter::kLinear)) w = abi::PipeWrap::kClampToEdge;
    }
    // -0.5 of ADD_SIGNED is a register in steps of 2/255: alpha tests at the step of the reference would differ
    if (f.alpha_func != PipeCompare::kAlways && f.alpha_func != PipeCompare::kNever)
        for (uint32_t u = 0; u < 2; ++u)
            if (f.unit[u].env.op_a == static_cast<uint32_t>(PipeEnvOp::kAddSigned)) f.unit[u].env.op_a = static_cast<uint32_t>(PipeEnvOp::kAdd);
    st.ds.front.writemask = 0xff, st.ds.back = st.ds.front;
}

bool fragment(const P::State&, uint32_t, const emu::Color&, const emu::Color*, emu::Color&) { return false; }

void open_card(uint16_t device = 0x3108) {
    g_emu = emu::Card{};
    g_emu.vram.assign(kCardVram, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.error = [](const std::string& s) { check(false, "chip: %s (%s)", s.c_str(), g_where.c_str()); };
    U::UniDev& d = g_uc;
    d = U::UniDev{};
    d.mmio = 0x1000, d.device_id = device, d.info = U::chip_info(device), d.vga = g_emu.vga.io(), d.mem_clk = 6, d.rev = 0x10;
    d.reserved = kCardVram - U::kReservedBytes;
    fb::FbDev& b = d.base;
    b.name = d.info->name, b.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), b.vram_bytes = d.reserved;
    b.mode_missing = [](const fb::FbDev* dev, const char* s) { // UC_NOTES=1 lists them
        if (getenv("UC_NOTES")) printf("note: %s (%s)\n", s, g_where.c_str());
        on_missing(dev, s);
    };
    U::engine_init(&d), U::init_hooks(d);
    b.width = kW, b.height = kH, b.pitch = kW * 4, b.fb_bytes = size_t{kW} * 4 * kH, (void)b.set_depth(32);
    b.draw_tris = [](fb::FbDev* dev, const P::State& st, const fb::tnl::Batch& bt) {
        if (g_emu.trace)
            for (uint32_t i = 0; i < bt.verts; ++i) {
                const fb::tnl::Vertex& v = bt.vertex(i);
                printf("  batch %u: %.4f %.4f z %.7f rhw %g\n", i, v.x, v.y, v.z, v.rhw);
            }
        return U::draw_tris(dev, st, bt);
    };
    g_rig.name = d.info->name, g_rig.dev = &b, g_rig.vram = &g_emu.vram;
    g_rig.caps = {}, b.pipe_caps(dev(), g_rig.caps);
    g_rig.units = U::kTexStages, g_rig.cube_levels = false, g_rig.stipple4 = false; // LOD clamps and bias in software
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kBlendEnv | 1u << kAddEnv | 1u << kCombine;
    g_rig.in_range = true, g_rig.scene = scene;
    g_rig.open = [device] { open_card(device); }, g_rig.fragment = fragment, g_rig.old_hooks = nullptr;
    g_rig.finish = [] {
        U::hw_wait_idle(dev());
        if (g_emu.trace) trace_map(), g_emu.trace = false;
        check(!g_emu.mono.left, "%s: mono expansion without all its data", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[160];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu primitives, %lu sections, %lu cache clears, %lu fills, %lu copies, %lu expansions", n(g_emu.triangles), n(g_emu.prims),
                 n(g_emu.sections), n(g_emu.cache_clears), n(g_emu.fills), n(g_emu.blits), n(g_emu.expands));
        return std::string(s);
    };
}

// Environments the driver takes as exact give what GL gives through the model's stages; constants read through the
// bias register (0x1 == 2) are off by their lowest bit, the -0.5 of ADD_SIGNED by 2.5/255
void test_combine(uint32_t rounds) {
    open_card();
    g_where = "texture environments";
    uint32_t exact = 0, seen = 0, ops_exact[2][6] = {};
    double worst = 0;
    for (uint32_t round = 0; round < rounds; ++round) {
        abi::PipeTexEnv env[2];
        const uint32_t units = 1 + rnd(3);
        for (uint32_t u = 0; u < 2; ++u) {
            abi::PipeTexEnv& e = env[u];
            plain_env(e);
            e.op_rgb = rnd(8), e.op_a = rnd(6), e.shift_rgb = rnd(3), e.shift_a = rnd(3);
            for (int i = 0; i < 3; ++i) e.src_rgb[i] = rand_src(units), e.src_a[i] = rand_src(units), e.operand_rgb[i] = rnd(4), e.operand_a[i] = 2 + rnd(2);
            if (one_in(2)) e.shift_rgb = e.shift_a = 0;
        }
        ++seen;
        U::Stage g[2];
        uint32_t n = 0, unit[2] = {};
        bool ok = true;
        for (uint32_t u = 0; u < 2; ++u)
            if (units >> u & 1) g[n] = U::combine(env[u], n, u), ok &= g[n].exact, unit[n++] = u;
        if (!ok) continue;
        ++exact;
        const emu::Color primary = random_color();
        emu::Color t[2] = {random_color(), random_color()}, want = primary, got = primary;
        for (uint32_t s = 0; s < n; ++s) {
            const abi::PipeTexEnv& e = env[unit[s]];
            ++ops_exact[e.op_rgb == e.op_a][e.op_rgb];
            emu::Color src[8 + soft::kUnits] = {t[unit[s]], emu::unpack(argb(e.constant)), primary, want};
            src[8] = t[0], src[9] = t[1];
            emu::Color o;
            for (int k = 0; k < 4; ++k) o.c[k] = env_gl(e, k, src);
            want = o;
        }
        // an error of the bias register goes on through later stages, which take the previous colour up to twice
        bool bad = false;
        double tol = 1e-6;
        for (uint32_t s = 0; s < n; ++s) {
            uint32_t r[256] = {};
            r[0x80] = g[s].csat, r[0x81] = g[s].cop, r[0x83] = g[s].asat, r[0x85] = g[s].rca, r[0x86] = g[s].rcb, r[0x87] = g[s].rcc;
            r[0x88] = g[s].rcbias, r[0x89] = g[s].raa, r[0x8a] = g[s].rfog;
            const emu::Card::Inputs in{primary, {}, t[unit[s]], got, 0, s == 0};
            bool biased = false;
            got = emu::Card::stage(r, in, bad, biased);
            tol = (2 * tol + (biased ? 3.0 / 255 : 0)) * (1u << std::max(env[unit[s]].shift_rgb, env[unit[s]].shift_a));
        }
        double err = bad ? 9 : 0;
        for (int k = 0; k < 4; ++k) err = std::max(err, std::fabs(got.c[k] - want.c[k]));
        worst = std::max(worst, err);
        if (!check(err <= tol, "units %u: error %g", units, err))
            for (uint32_t s = 0; s < n; ++s) {
                const abi::PipeTexEnv& e = env[unit[s]];
                printf("  unit %u: rgb %u (%u %u %u / %u %u %u) alpha %u (%u %u %u / %u %u %u) shift %u %u\n", unit[s], e.op_rgb, e.src_rgb[0], e.src_rgb[1], e.src_rgb[2],
                       e.operand_rgb[0], e.operand_rgb[1], e.operand_rgb[2], e.op_a, e.src_a[0], e.src_a[1], e.src_a[2], e.operand_a[0], e.operand_a[1], e.operand_a[2],
                       e.shift_rgb, e.shift_a);
            }
    }
    for (uint32_t op = 0; op < 6; ++op) check(ops_exact[0][op] + ops_exact[1][op] > 0, "environment operation %u exact", op);
    printf("%u of %u texture environments exact, largest error %.3g\n", exact, seen, worst);
}

// What the chip has not is named and the triangles are drawn
void test_notes() {
    open_card();
    const P::Texture npot = make_texture(PipeTexTarget::k2D, 24, 20, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt);
    const P::Texture small = make_texture(PipeTexTarget::k2D, 16, 16, PipeFmt::kB8G8R8A8Unorm, 5, kTexAt + kTexRoom);
    const P::Texture line = make_texture(PipeTexTarget::k1D, 2048, 1, PipeFmt::kB5G6R5Unorm, 12, kTexAt + 2 * kTexRoom);
    auto run = [&](const char* name, const P::Texture* tex, auto&& set) { expect_note(name, tex, [] { return g_emu.triangles; }, set); };
    using W = abi::PipeWrap;
    run("two-sided stencil", nullptr, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.back.ref = 3; });
    run("stencil write mask", nullptr, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.front.writemask = s.ds.back.writemask = 0x0f; });
    run("polygon stipple", nullptr, [](P::State& s, P::Fixed&) { s.rs.flags |= abi::kPipeRsPolyStipple; });
    run("texture of this size or format", &npot, [](P::State&, P::Fixed&) {});
    run("texture wrap mode", &small, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = W::kClampToBorder; });
    run("GL_CLAMP with linear filtering", &small, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[1] = W::kClamp, s.tex[1][0].samp.mag = s.tex[1][0].samp.min = abi::PipeFilter::kLinear; });
    run("LOD bias", &small, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.lod_bias = 1; });
    run("LOD clamps", &small, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mip = abi::PipeMipFilter::kNearest, s.tex[1][0].samp.min_lod = 1; });
    run("texture swizzle", &small, [](P::State& s, P::Fixed&) { s.tex[1][0].tex.swizzle[0] = 2; });
    run("texture environment", &small, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kDot3Rgb); });
    run("mipmap levels past the tenth", &line, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mip = abi::PipeMipFilter::kNearest; });
    // three units and two of a different q need the batch of their own
    for (const bool third : {true, false}) {
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(new_state(*f));
        st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt);
        const uint32_t n = third ? 3 : 2;
        for (uint32_t u = 0; u < n; ++u) {
            plain_env(f->unit[u].env), f->unit[u].flags = abi::kPipeEnvEnable, st->tex[1][u].tex = small;
            st->tex[1][u].samp.mip = abi::PipeMipFilter::kNone;
        }
        Triangles tri;
        random_triangles(tri, 1, (1u << n) - 1, *st, false, false, false);
        if (!third) tri.data[6 + 4 + 3] = 2; // q of unit 1 at the first vertex
        g_notes.clear(), g_where = third ? "a third texture unit" : "projective texture coordinates of two units";
        const uint64_t before = g_emu.triangles;
        const bool ok = dev()->draw_tris(dev(), *st, tri.b);
        g_rig.finish();
        check(ok && g_notes.size() == 1 && g_notes.count(g_where) && g_emu.triangles == before + 1, "note \"%s\"", g_where.c_str());
        note_in_software(g_where.c_str(), *st, tri);
    }
    printf("notes: %u states drawn in software\n", g_note_software);
}

// The depth buffer of a window in the engine's Z24S8: gpu-srv sizes it and reads it back through the driver
void test_window_depth() {
    open_card();
    g_where = "window depth";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    gpusrv::PipeClient* pc = gpusrv::pipe_client_create();
    check(gpusrv::pipe_set_fixed(dev(), *pc), "fixed level");
    for (const PipeFmt fmt : {PipeFmt::kZ16Unorm, PipeFmt::kZ24UnormS8Uint}) {
        const uint32_t cpp = P::fmt_info(fmt).bytes, pitch = kW * cpp;
        gpusrv::BoView v;
        v.in_vram = true, v.vram = kDepthAt, v.width = kW, v.height = kH, v.pitch = pitch, v.bpp = cpp * 8;
        v.flags = cpp == 2 ? abi::kGemFlagDepth : abi::kGemFlagDepth24S8;
        const uint64_t bytes = gpusrv::zs_layout_bytes(dev(), fmt, kW, kH, pitch, pc);
        v.size = std::max(bytes, uint64_t{pitch} * kH);
        check((bytes != 0) == (cpp == 4) && gpusrv::bo_driver_zs(dev(), v, pc) == (bytes != 0), "depth of a window in format %u", static_cast<uint32_t>(fmt));
        st->zs = window(fmt, kDepthAt), st->scissor_en = true;
        P::Clear c;
        c.mask = abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
        std::vector<uint32_t> want(size_t{kW} * kH), got(want.size());
        for (uint32_t i = 0; i < 60; ++i) {
            st->scissor = {i ? rnd(kW) : 0, i ? rnd(kH) : 0, i ? 1 + rnd(150) : kW, i ? 1 + rnd(100) : kH};
            const uint32_t z = rnd(0x10000);
            c.depth = static_cast<float>(z) / 65535, c.stencil = static_cast<uint8_t>(i);
            check(dev()->pipe_clear(dev(), *st, c), "clear of a window's depth");
            for (uint32_t y = st->scissor.y; y < std::min(kH, st->scissor.y + st->scissor.h); ++y)
                for (uint32_t x = st->scissor.x; x < std::min(kW, st->scissor.x + st->scissor.w); ++x) want[y * kW + x] = cpp == 2 ? z : z << 8 | z >> 8 | i << 24;
        }
        g_rig.finish();
        uint32_t bad = 0;
        if (bytes) {
            bool ok = gpusrv::bo_read_zs(dev(), v, {0, 0, kW, kH}, got.data());
            for (size_t i = 0; i < want.size(); ++i) bad += distance(fmt, got[i], want[i]) > 1;
            check(ok && !bad, "%u pixels of the depth of a window", bad);
            // the engine's own layout: stencil in the low byte
            uint32_t raw;
            memcpy(&raw, &g_emu.vram[kDepthAt], 4);
            check((raw & 255) == want[0] >> 24 && distance(fmt, raw >> 8, want[0] & 0xffffff) <= 1, "Z24S8 of the engine %x for %x", raw, want[0]);
        } else {
            for (size_t i = 0; i < want.size(); ++i) {
                uint16_t z;
                memcpy(&z, &g_emu.vram[kDepthAt + i * 2], 2);
                bad += distance(fmt, z, want[i]) > 1;
            }
            check(!bad, "%u pixels of a Z16 window depth", bad);
        }
    }
}

// Screen depths of the 2D hooks: pixel values of the screen format
void test_2d_depths(uint32_t rounds) {
    for (const uint32_t depth : {8u, 15u, 16u}) {
        open_card();
        U::UniDev& m = g_uc;
        const uint32_t bpp = fb::depth_bpp(depth), n = bpp / 8;
        (void)m.base.set_depth(depth);
        g_where = "2D at depth " + std::to_string(depth);
        std::vector<uint8_t> want = g_emu.vram;
        for (uint32_t round = 0; round < rounds; ++round) {
            const uint32_t op = rnd(3), pitch = 8 * (8 + rnd(60)), at = 8 * (1 + rnd(100000)), w = op == 2 ? 8 * (1 + rnd(pitch / 8 - 1)) : 1 + rnd(pitch - 1);
            const uint32_t h = 1 + rnd(60), x = rnd(pitch - w + 1), y = rnd(40), c = rnd(1u << bpp), c2 = rnd(1u << bpp);
            auto px = [&](std::vector<uint8_t>& v, uint32_t px_x, uint32_t px_y) { return &v[at + (size_t{px_y} * pitch + px_x) * n]; };
            bool ok;
            if (op == 0) {
                ok = dev()->hw_fill_rect(dev(), at, pitch, x, y, w, h, c);
                for (uint32_t j = 0; j < h; ++j)
                    for (uint32_t i = 0; i < w; ++i) memcpy(px(want, x + i, y + j), &c, n);
            } else if (op == 1) {
                const uint32_t sx = rnd(pitch - w + 1), sy = rnd(40);
                for (uint32_t i = 0; i < 2048; ++i) want[at + rnd((60 + 40) * pitch * n)] = static_cast<uint8_t>(rnd(256));
                g_emu.vram = want;
                std::vector<uint8_t> rows(size_t{w} * h * n);
                for (uint32_t j = 0; j < h; ++j) memcpy(&rows[size_t{j} * w * n], px(want, sx, sy + j), size_t{w} * n);
                ok = dev()->hw_blit_2d(dev(), at, at, pitch, x, y, sx, sy, w, h);
                for (uint32_t j = 0; j < h; ++j) memcpy(px(want, x, y + j), &rows[size_t{j} * w * n], size_t{w} * n);
            } else {
                std::vector<uint8_t> bits(w / 8 * h);
                for (uint8_t& v : bits) v = static_cast<uint8_t>(rnd(256));
                ok = dev()->hw_blit_mono1bpp(dev(), at, pitch, x, y, w, h, c, c2, bits.data(), bits.size());
                for (uint32_t i = 0; i < w * h; ++i) memcpy(px(want, x + i % w, y + i / w), bits[i / 8] >> (7 - i % 8) & 1 ? &c : &c2, n);
            }
            g_rig.finish();
            if (!check(ok && same_memory(want), "%s, operation %u of %ux%u at %u,%u, pitch %u", g_where.c_str(), op, w, h, x, y, pitch)) break;
            want = g_emu.vram;
        }
    }
}

// An EDID with 1024x768 at 60 Hz preferred, the established VGA and SVGA modes, 1280x1024 and 1600x1200 at 60 Hz
std::vector<uint8_t> make_edid() {
    std::vector<uint8_t> e(128, 0);
    const uint8_t head[] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0x04, 0x43, 0x01, 0x00, 0, 0, 0, 0, 1, 20, 1, 3, 0x08, 32, 24, 120, 0x0a};
    memcpy(e.data(), head, sizeof(head));
    e[35] = 0x21, e[36] = 0x08;
    for (int i = 38; i < 54; ++i) e[i] = 1;
    e[38] = 0x81, e[39] = 0x80, e[40] = 0xa9, e[41] = 0x40;
    const uint8_t dtd[18] = {0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 24, 136, 0x36, 0, 0, 0, 0, 0, 0, 0x18};
    memcpy(&e[54], dtd, sizeof(dtd));
    for (int d = 72; d < 126; d += 18) e[d + 3] = 0x10;
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}

// openchrome ViaSetPrimaryFIFO and ViaSetPrimaryExpireNumber for one display, as ViaSeqMask steps
struct SeqWant {
    uint8_t val[256] = {}, mask[256] = {};
    void set(uint8_t i, uint8_t v, uint8_t m) { val[i] = static_cast<uint8_t>((val[i] & ~m) | (v & m)), mask[i] |= m; }
};

SeqWant want_fifo(const U::UniDev& d, uint32_t w, uint32_t h, uint32_t bpp) {
    struct Expire {
        uint16_t w, h;
        uint8_t bpp, mem, value;
    };
    static constexpr Expire kA[] = {{1280, 768, 32, 3, 3},   {1280, 1024, 32, 3, 4}, {1280, 1024, 32, 4, 3}, {1600, 1200, 16, 3, 4}, {1600, 1200, 32, 4, 4},
                                    {1024, 768, 32, 3, 0xa}, {1400, 1050, 16, 3, 3}, {1400, 1050, 32, 3, 4}, {1400, 1050, 32, 4, 4}, {800, 600, 32, 3, 0xa}};
    static constexpr Expire kC[] = {{1280, 768, 32, 3, 3},  {1280, 1024, 32, 3, 4}, {1280, 1024, 32, 4, 4}, {1600, 1200, 32, 3, 3}, {1600, 1200, 32, 4, 4},
                                    {1024, 768, 32, 3, 0xa}, {1400, 1050, 32, 3, 4}, {1400, 1050, 32, 4, 4}, {800, 600, 32, 3, 0xa}};
    static constexpr Expire kKm[] = {{1280, 1024, 32, 3, 3}, {1280, 1024, 32, 4, 9}, {1280, 768, 32, 3, 3}, {1280, 768, 32, 4, 9},
                                     {1400, 1050, 32, 3, 3}, {1400, 1050, 32, 4, 9}, {1600, 1200, 32, 3, 4}, {1600, 1200, 32, 4, 0xa}};
    SeqWant s;
    auto expire = [&](const Expire* t, size_t n) {
        for (size_t i = 0; i < n; ++i)
            if (t[i].w == w && t[i].h == h && t[i].bpp == bpp && t[i].mem == d.mem_clk) return s.set(0x22, t[i].value, 0x1f);
    };
    s.set(0x17, 0x1f, 0xff);
    s.set(0x16, w >= 1600 ? 0x0f : w >= 1024 ? 0x0c : 0x08, 0xbf);
    s.set(0x18, w >= 1600 ? 0x4f : w >= 1024 ? 0x4c : 0x4e, 0xff);
    const bool wide32 = w >= 1400 && bpp == 32;
    switch (d.info->chip) {
    case U::Chip::kCle266:
        if (d.rev < 0x10) expire(kA, sizeof(kA) / sizeof(kA[0]));
        else expire(kC, sizeof(kC) / sizeof(kC[0]));
        break;
    case U::Chip::kKm400:
        s.set(0x16, w > 1280 ? 0x1c : w > 1024 ? 0x17 : 0x10, 0x3f), s.set(0x17, 0x3f, 0xff), s.set(0x18, 0x57, 0xff);
        expire(kKm, sizeof(kKm) / sizeof(kKm[0]));
        break;
    case U::Chip::kK8m800: s.set(0x17, 0xbf, 0xff), s.set(0x16, 0x92, 0xbf), s.set(0x18, 0x8a, 0xbf), s.set(0x22, wide32 ? 0x10 : 0x00, 0x1f); break;
    case U::Chip::kPm800: s.set(0x17, 0x5f, 0xff), s.set(0x16, 0x20, 0xbf), s.set(0x18, 0x10, 0xbf), s.set(0x22, wide32 ? 0x10 : 0x1f, 0x1f); break;
    case U::Chip::kCn700: s.set(0x17, 0x2f, 0xff), s.set(0x16, 0x14, 0xbf), s.set(0x18, 0x08, 0xbf), s.set(0x22, wide32 ? 0x10 : 0x00, 0x1f); break;
    case U::Chip::kP4m890: s.set(0x17, 0x2f, 0xff), s.set(0x16, 0x13, 0xbf), s.set(0x18, 0x10, 0xbf), s.set(0x22, 0x08, 0x1f); break;
    case U::Chip::kCx700: s.set(0x17, 0x5f, 0xff), s.set(0x16, 0x20, 0xbf), s.set(0x18, 0x20, 0xbf), s.set(0x22, 0x1f, 0x1f); break;
    }
    return s;
}

bool fifo_ok(const emu::ViaVga& v, const SeqWant& s) {
    for (uint32_t i = 0; i < 256; ++i)
        if ((v.sr[i] & s.mask[i]) != (s.val[i] & s.mask[i])) return false;
    return true;
}

// Mode setting as the VGA registers of the model hold it: depth, offset, PLL, LUT, start address; the icon and DDC
void test_display(uint16_t device) {
    open_card(device);
    U::UniDev& m = g_uc;
    g_where = std::string(m.info->name) + ", display";
    g_emu.vga.ddc31.edid = make_edid();
    check(U::read_edid(&m) && m.edid.size() == 128 && m.edid_info.valid && m.edid_info.modes.size() && m.edid_info.modes[0].hdisplay == 1024, "%s: EDID over SR31",
          g_where.c_str());
    struct Mode {
        uint32_t w, h, depth;
    };
    for (const Mode& md : {Mode{640, 480, 8}, Mode{800, 600, 15}, Mode{1024, 768, 16}, Mode{1024, 768, 32}, Mode{640, 480, 32}, Mode{1280, 1024, 32}, Mode{1600, 1200, 32}}) {
        g_where = std::string(m.info->name) + ", mode " + std::to_string(md.w) + "x" + std::to_string(md.h) + "x" + std::to_string(md.depth);
        memset(g_emu.vram.data(), 0x5a, size_t{md.w} * md.h * 4);
        if (!check(dev()->hw_set_mode(dev(), md.w, md.h, md.depth), "%s: set", g_where.c_str())) continue;
        const emu::ViaVga& v = g_emu.vga;
        const uint32_t bpp = fb::depth_bpp(md.depth), pitch = (md.w * bpp / 8 + 31) & ~31u;
        check((v.sr[0x15] & 0x1c) == U::sr15_depth(md.depth), "%s: SR15 %x", g_where.c_str(), v.sr[0x15]);
        check(fifo_ok(v, want_fifo(m, md.w, md.h, bpp)), "%s: FIFO SR16 %x SR17 %x SR18 %x SR22 %x", g_where.c_str(), v.sr[0x16], v.sr[0x17], v.sr[0x18], v.sr[0x22]);
        check((v.cr[0x13] | (v.cr[0x35] >> 5 & 7u) << 8) * 8 == pitch, "%s: offset %x", g_where.c_str(), v.cr[0x13]);
        check((v.cr[0x01] + 1u) * 8 == md.w && (v.cr[0x12] | (v.cr[0x07] & 2u) << 7 | (v.cr[0x07] & 0x40u) << 3 | (v.cr[0x35] & 4u) << 8) + 1 == md.h,
              "%s: display end", g_where.c_str());
        uint32_t mul, div, rs;
        if (m.info->pll == fb::via::PllFamily::kCle266) mul = v.sr[0x47], div = v.sr[0x46] & 0x3fu, rs = v.sr[0x46] >> 6;
        else mul = (v.sr[0x44] | (v.sr[0x45] & 3u) << 8) + 2, div = v.sr[0x46] + 2u, rs = v.sr[0x45] >> 2 & 7u;
        const double khz = 14318.18 * mul / div / (1u << rs);
        check(std::fabs(khz - m.disp.mode.clock) < m.disp.mode.clock * 0.01 && (v.misc & 0x0c) == 0x0c, "%s: pixel clock %u kHz for %u", g_where.c_str(),
              static_cast<uint32_t>(khz), m.disp.mode.clock);
        check(m.base.bpp == bpp && m.base.pitch == pitch && m.base.depth() == md.depth, "%s: screen format", g_where.c_str());
        bool dac = true;
        for (uint32_t i = 0; i < 256; ++i) dac &= (uint32_t{v.dac[i][0]} << 16 | uint32_t{v.dac[i][1]} << 8 | v.dac[i][2]) == fb::dac_ramp(md.depth, i);
        check(dac, "%s: LUT", g_where.c_str());
        const size_t frame = size_t{pitch} * md.h;
        check(std::all_of(g_emu.vram.begin(), g_emu.vram.begin() + static_cast<ptrdiff_t>(frame), [](uint8_t b) { return b == 0; }), "%s: cleared", g_where.c_str());
        const uint32_t at = static_cast<uint32_t>(frame + 4095) & ~4095u;
        check(dev()->hw_set_scanout(dev(), at, true) && U::read_start(&m) == at, "%s: scanout", g_where.c_str());
    }
    g_where = std::string(m.info->name) + ", display limits";
    check(!dev()->hw_set_mode(dev(), 1024, 768, 12), "%s: depth 12", g_where.c_str());
    m.mem_clk = 4; // DDR266: the expire tables of CLE266 and KM400
    for (const uint8_t rev : {uint8_t{0x10}, uint8_t{0x02}}) {
        m.rev = rev;
        check(dev()->hw_set_mode(dev(), 1280, 1024, 32) && fifo_ok(g_emu.vga, want_fifo(m, 1280, 1024, 32)), "%s: FIFO of 1280x1024x32 on DDR266, revision %x, SR22 %x",
              g_where.c_str(), rev, g_emu.vga.sr[0x22]);
    }
    m.rev = 0x10;
    m.mem_clk = 0; // SDR66: 74 MB/s
    check(!dev()->hw_set_mode(dev(), 1024, 768, 32) && dev()->hw_set_mode(dev(), 640, 480, 8), "%s: memory bandwidth of SDR", g_where.c_str());
    m.mem_clk = 6;
    m.base.vram_bytes = 2u << 20;
    check(!dev()->hw_set_mode(dev(), 1024, 768, 32), "%s: 1024x768x32 in 2 MB", g_where.c_str());
    m.base.vram_bytes = m.reserved;

    g_where = std::string(m.info->name) + ", cursor";
    std::vector<uint32_t> img(64 * 64);
    for (uint32_t i = 0; i < img.size(); ++i) img[i] = i * 0x01020305u;
    check(dev()->hw_cursor_set(dev(), img.data(), 3, 4) && !memcmp(&g_emu.vram[m.reserved], img.data(), img.size() * 4), "%s: image", g_where.c_str());
    const bool prim = m.info->chip == U::Chip::kCx700 || m.info->chip == U::Chip::kP4m890;
    const uint32_t ctrl = prim ? U::kRegPrimHiCtrl : U::kRegHiControl, pos = prim ? U::kRegPrimHiPosStart : U::kRegHiPosStart;
    const uint32_t off = prim ? U::kRegPrimHiCenterOffset : U::kRegHiCenterOffset, fbo = prim ? U::kRegPrimHiFbOffset : U::kRegHiFbOffset;
    check(g_emu.R(fbo) == m.reserved && (g_emu.R(ctrl) & ~1u) == (prim ? U::kPrimHiCtrlArgb : U::kHiControlArgb), "%s: icon registers", g_where.c_str());
    check(dev()->hw_cursor_move(dev(), 103, 54, true) && g_emu.R(pos) == (100u << 16 | 50u) && g_emu.R(off) == 0 && (g_emu.R(ctrl) & 1), "%s: position", g_where.c_str());
    check(dev()->hw_cursor_move(dev(), 0, 1, true) && g_emu.R(pos) == 0 && g_emu.R(off) == (2u << 16 | 2u), "%s: at the corner", g_where.c_str());
    check(dev()->hw_cursor_move(dev(), 0, 0, false) && !(g_emu.R(ctrl) & 1), "%s: hidden", g_where.c_str());
}

} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_combine(20000);
    test_notes();
    for (const uint16_t id : {0x3122, 0x3022, 0x7205, 0x3108, 0x3118, 0x3344, 0x3157, 0x3343}) test_display(id);
    test_2d_depths(rounds / 3 + 1);
    test_window_depth();
    test_upload(), test_levels(), test_2d(rounds), test_render_to_texture(rounds), test_pictures(rounds), test_max_lod();
    printf("UNICHROME TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
