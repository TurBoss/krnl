// Host test of the ATI Mach64 driver: the register streams it sends to a model of the card give the pictures the
// software pipe draws from the same state and triangles; modes, DAC, cursor and DDC against the model's registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/ati-mach64/driver.cc"
#include "drivers/ati-mach64/mach64_display.cc"
#include "drivers/ati-mach64/mach64_2d.cc"
#include "drivers/ati-mach64/mach64_3d.cc"
#include "drivers/ati-mach64/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;

namespace fb::mach64 {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write(static_cast<uint32_t>(off), v); }
uint8_t r8(uintptr_t, uintptr_t off) { return g_emu.read8(static_cast<uint32_t>(off)); }
void w8(uintptr_t, uintptr_t off, uint8_t v) { g_emu.write8(static_cast<uint32_t>(off), v); }
} // namespace fb::mach64

namespace {

namespace M = fb::mach64;
using M::g_mach64;

enum CardKind { kBusMaster, kRegisters, kCards };
const char* const kName[kCards] = {"Rage Pro, DMA", "Rage Pro, registers"};
constexpr uint32_t kDmaPa = 0x01000000, kVram = 8u << 20;
alignas(16384) uint8_t g_dma[abi::kDmaAllocMaxPages * 4096];

bool alpha_fmt(PipeFmt f) { return f != PipeFmt::kB5G6R5Unorm; }

P::Surface g_trace_col, g_trace_z;

// M64_TRACE="<card>, scene <n>" prints the triangles of that scene and where card and software differ
void trace_map() {
    const auto hw = pixels(g_trace_col, true), sw = pixels(g_trace_col, false);
    const auto hz = pixels(g_trace_z, true), sz = pixels(g_trace_z, false);
    for (uint32_t y = 0; y < kH; y += 2) {
        bool any = false;
        std::string row;
        for (uint32_t x = 0; x < kW; x += 2) {
            const uint32_t i = y * kW + x;
            const bool dc = hw[i] != sw[i], dz = !hz.empty() && hz[i] != sz[i];
            row += dc && dz ? 'B' : dc ? 'C' : dz ? 'Z' : hw[i] ? '#' : '.';
            any |= hw[i] || dc || dz;
        }
        if (any) printf("%3u %s\n", y, row.c_str());
    }
    for (uint32_t i = 0; i < kW * kH; ++i)
        if (hw[i] != sw[i] || (!hz.empty() && hz[i] != sz[i])) printf("  %u,%u: %08x %08x z %04x %04x\n", i % kW, i / kW, hw[i], sw[i], hz.empty() ? 0 : hz[i], hz.empty() ? 0 : sz[i]);
}

// A random scene the card draws without notes (see the notes of prepare())
void scene(P::State& st, P::Fixed& f) {
    const char* tr = getenv("M64_TRACE");
    g_emu.trace = tr && g_where == tr;
    g_trace_col = st.color[0], g_trace_z = st.zs;
    if (g_emu.trace) M::hw_wait_idle(dev()), printf("before: scissor %d %u %u %u %u\n", st.scissor_en, st.scissor.x, st.scissor.y, st.scissor.w, st.scissor.h), trace_map();
    const uint32_t units = fb::tnl::tex_units(st);
    P::Blend& b = st.blend[0];
    bool tex_alpha = false;
    for (uint32_t u = 0; u < 2; ++u) {
        if (!(units >> u & 1)) continue;
        P::TexBinding& tb = st.tex[1][u];
        abi::PipeTexEnv& e = f.unit[u].env;
        tex_alpha |= alpha_fmt(tb.tex.fmt);
        // REPLACE of a texture without alpha gives one, the light function the fragment's alpha
        if (!alpha_fmt(tb.tex.fmt) && e.op_a == static_cast<uint32_t>(PipeEnvOp::kReplace) && e.src_a[0] == static_cast<uint32_t>(PipeEnvSrc::kTexture))
            e.src_a[0] = static_cast<uint32_t>(PipeEnvSrc::kPrevious);
        P::Sampler& s = tb.samp;
        if (s.mip == abi::PipeMipFilter::kLinear && s.min == abi::PipeFilter::kNearest) s.min = abi::PipeFilter::kLinear;
    }
    if (units == 3) { // the second texture modulates the first, the fragment's alpha stays; nearest level, bilinear
        for (uint32_t u = 0; u < 2; ++u) {
            abi::PipeTexEnv& e = f.unit[u].env;
            if (u || e.op_rgb != static_cast<uint32_t>(PipeEnvOp::kReplace)) classic_env(e, kModulateEnv, units);
            e.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace), e.src_a[0] = static_cast<uint32_t>(PipeEnvSrc::kPrevious);
            e.operand_a[0] = static_cast<uint32_t>(PipeEnvOperand::kAlpha);
        }
        P::Sampler &s0 = st.tex[1][0].samp, &s1 = st.tex[1][1].samp;
        if (s0.mip == abi::PipeMipFilter::kLinear) s0.mip = abi::PipeMipFilter::kNearest;
        s0.min = abi::PipeFilter::kLinear, s1.mip = abi::PipeMipFilter::kNone;
        tex_alpha = false;
    }
    for (uint32_t u = 0; u < 2; ++u) {
        P::Sampler& s = st.tex[1][u].samp;
        for (abi::PipeWrap& w : s.wrap)
            if (w == abi::PipeWrap::kClamp && (s.min == abi::PipeFilter::kLinear || s.mag == abi::PipeFilter::kLinear)) w = abi::PipeWrap::kClampToEdge;
    }
    // fog or blending; fog writes 1 - f as alpha and leaves out the texture's alpha
    if (f.fog != abi::PipeFog::kOff && (b.enable || alpha_fmt(st.color[0].fmt) || tex_alpha)) f.fog = abi::PipeFog::kOff;
    if (b.enable) b.src_a = abi::PipeBlendFactor::kOne, b.dst_a = abi::PipeBlendFactor::kZero, b.color_mask = 15;
}

bool fragment(const P::State&, uint32_t, const emu::Color&, const emu::Color*, emu::Color&) { return false; }

void open_card(CardKind k) {
    g_emu = emu::Card{};
    g_emu.vram.assign(kVram, 0), std::fill(g_vram.begin(), g_vram.end(), 0), memset(g_dma, 0, sizeof(g_dma));
    g_emu.dma = g_dma, g_emu.dma_pa = kDmaPa, g_emu.dma_bytes = sizeof(g_dma);
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    M::Mach64Dev& m = g_mach64;
    m = M::Mach64Dev{};
    m.mmio = 0x1000, m.device_id = 0x4750;
    m.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), m.base.vram_bytes = kVram - 4096, m.cursor_off = kVram - 4096;
    m.base.width = kW, m.base.height = kH, m.base.pitch = kW * 4;
    m.base.mode_missing = [](const fb::FbDev* d, const char* s) { // M64_NOTES=1 lists them
        if (getenv("M64_NOTES")) printf("note: %s (%s)\n", s, g_where.c_str());
        on_missing(d, s);
    };
    (void)m.base.set_depth(32);
    if (k == kBusMaster) {
        m.dma_va = reinterpret_cast<uintptr_t>(g_dma), m.dma_pa = kDmaPa, m.dma_bytes = sizeof(g_dma);
        check(M::dma_layout(m), "bus master layout");
    } else {
        check(M::mmio_stream_init(m), "register stream");
    }
    M::engine_init(&m), M::init_hooks(m), M::init_2d(&m);
    m.base.draw_tris = [](fb::FbDev* d, const P::State& st, const fb::tnl::Batch& b) {
        if (g_emu.trace)
            for (uint32_t i = 0; i < b.verts; ++i) {
                const float* v = b.data + size_t{i} * b.stride;
                printf("  batch %u: %.4f %.4f z %.7f rhw %g\n", i, v[0], v[1], v[2], v[3]);
            }
        return M::draw_tris(d, st, b);
    };
    g_rig.name = kName[k], g_rig.dev = &m.base, g_rig.vram = &g_emu.vram;
    g_rig.caps = {}, m.base.pipe_caps(dev(), g_rig.caps);
    g_rig.units = 2, g_rig.cube_levels = false, g_rig.lod_clamps = g_rig.lod_bias = false, g_rig.stipple4 = false;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal;
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ16Unorm; };
    g_rig.second_at = 6 << 20, g_rig.subpixel = 4, g_rig.in_range = true, g_rig.scene = scene;
    g_rig.open = [k] { open_card(k); }, g_rig.fragment = fragment, g_rig.old_hooks = nullptr;
    g_rig.finish = [] {
        M::hw_wait_idle(dev());
        if (g_emu.trace) trace_map(), g_emu.trace = false;
        check(g_emu.clean(), "%s: the read-back cache was not invalidated", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[120];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu batches, %lu fills, %lu copies, %lu expansions", n(g_emu.triangles), n(g_emu.kicks), n(g_emu.fills),
                 n(g_emu.blits), n(g_emu.expands));
        return std::string(s);
    };
}

// Texture environments the driver takes as exact give what GL gives, through the model's texture and light functions
void test_combine(uint32_t rounds) {
    open_card(kBusMaster);
    g_where = "texture environments";
    static constexpr PipeFmt kFmts[4] = {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB5G6R5Unorm, PipeFmt::kB4G4R4A4Unorm, PipeFmt::kB5G5R5A1Unorm};
    P::Texture tex[4];
    for (uint32_t i = 0; i < 4; ++i) tex[i] = make_texture(PipeTexTarget::k2D, 8, 8, kFmts[i], 1, kTexAt + i * kTexRoom);
    auto f = std::make_unique<P::Fixed>();
    uint32_t exact = 0, seen = 0, classic_exact[2][kClassics] = {};
    for (uint32_t round = 0; round < rounds; ++round) {
        std::unique_ptr<P::State> st(new_state(*f));
        *f = {};
        st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt);
        const uint32_t units = 1 + rnd(3);
        Classic kinds[2] = {kModulateEnv, kModulateEnv};
        for (uint32_t u = 0; u < 2; ++u) {
            if (!(units >> u & 1)) continue;
            f->unit[u].flags = abi::kPipeEnvEnable;
            kinds[u] = static_cast<Classic>(rnd(kClassics));
            classic_env(f->unit[u].env, kinds[u], units);
            if (one_in(3)) f->unit[u].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace), f->unit[u].env.src_a[0] = rnd(4);
            st->tex[1][u].tex = tex[rnd(4)], st->tex[1][u].samp.mip = abi::PipeMipFilter::kNone;
            st->tex[1][u].samp.min = st->tex[1][u].samp.mag = abi::PipeFilter::kLinear;
        }
        M::Draw d;
        bool failed;
        fb::tnl::Batch b{};
        g_notes.clear();
        const bool drawn = M::prepare(&g_mach64, *st, b, d, failed);
        ++seen;
        if (!drawn || !g_notes.empty()) continue;
        ++exact;
        if (units != 2) ++classic_exact[units == 3][kinds[0]];
        // colours through GL's environments and through the light function of the card
        const emu::Color primary = random_color();
        emu::Color t[2] = {random_color(), random_color()}, want = primary;
        for (uint32_t u = 0; u < 2; ++u) {
            if (!alpha_fmt(st->tex[1][u].tex.fmt)) t[u].c[3] = 1;
            if (!(units >> u & 1)) continue;
            emu::Color src[8 + soft::kUnits] = {t[u], emu::unpack(argb(f->unit[u].env.constant)), primary, want};
            src[8] = t[0], src[9] = t[1];
            emu::Color o;
            for (int k = 0; k < 4; ++k) o.c[k] = env_gl(f->unit[u].env, k, src);
            want = o;
        }
        emu::Color got = primary;
        const uint32_t sc = d.r[M::kScale3d], tc = d.r[M::kTexCntl];
        if ((sc >> 6 & 3) == 2) {
            emu::Color tx = t[d.prim];
            if (tc & 1u << 8) {
                for (int k = 0; k < 3; ++k) tx.c[k] *= t[d.sec].c[k];
                if (tc & 1u << 13) tx.c[3] *= t[d.sec].c[3];
            }
            got = emu::Card::light(sc, primary, tx);
        }
        if ((d.r[M::kAlphaTst] >> 8 & 7) == 1) got.c[3] = 1; // ALPHA_DST_ONE
        double err = 0;
        for (int k = 0; k < 4; ++k) err = std::max(err, std::fabs(got.c[k] - want.c[k]));
        if (!check(err < 1e-6, "units %u, environments %u %u, formats %u %u: error %g", units, kinds[0], kinds[1], static_cast<uint32_t>(st->tex[1][0].tex.fmt),
                   static_cast<uint32_t>(st->tex[1][1].tex.fmt), err))
            for (uint32_t u = 0; u < 2; ++u) {
                const abi::PipeTexEnv& e = f->unit[u].env;
                printf("  unit %u: rgb %u (%u %u %u / %u %u %u) alpha %u (%u %u %u / %u %u %u) shift %u %u\n", u, e.op_rgb, e.src_rgb[0], e.src_rgb[1], e.src_rgb[2], e.operand_rgb[0],
                       e.operand_rgb[1], e.operand_rgb[2], e.op_a, e.src_a[0], e.src_a[1], e.src_a[2], e.operand_a[0], e.operand_a[1], e.operand_a[2], e.shift_rgb, e.shift_a);
            }
    }
    // the classic environments of one unit and modulated pairs are what the hardware has
    check(classic_exact[0][kModulateEnv] && classic_exact[0][kReplaceEnv] && classic_exact[0][kDecal], "single texture environments exact");
    check(classic_exact[1][kModulateEnv] && classic_exact[1][kReplaceEnv], "two texture environments exact");
    printf("%u of %u texture environments exact\n", exact, seen);
}

uint32_t g_software; // notes test_notes() saw drawn in software

// Notes for what the card has not, the triangles drawn nearest to it
void test_notes() {
    open_card(kBusMaster);
    const P::Texture mip = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 6, kTexAt);
    // expect_note() of fixed_driver.h with the 16-bit depth buffer of the card
    auto run = [&](const char* name, bool tex, auto&& set) {
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(new_state(*f));
        st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->zs = window(PipeFmt::kZ16Unorm, kDepthAt);
        plain_env(f->unit[0].env), st->blend[0].enable = true;
        if (tex) {
            f->unit[0].flags = abi::kPipeEnvEnable, st->tex[1][0].tex = mip;
            P::Sampler& m = st->tex[1][0].samp;
            m.mip = abi::PipeMipFilter::kNone, m.min = m.mag;
        }
        set(*st, *f);
        Triangles tri;
        random_triangles(tri, 1, tex ? 1 : 0, *st, false, false, false);
        tri.b.fill = true;
        g_notes.clear(), g_where = name;
        const uint64_t before = g_emu.triangles;
        const bool ok = dev()->draw_tris(dev(), *st, tri.b);
        g_rig.finish();
        check(ok && g_notes.size() == 1 && g_notes.count(name) && g_emu.triangles <= before + 1, "note \"%s\"", name);
        // gpu-srv draws what the driver does not keep as a deviation in software: the picture of the reference
        const bool exact = dev()->fixed_exact(dev(), *st), kept = !strcmp(name, "GL_CLAMP with linear filtering");
        check(exact == kept, "fixed_exact of \"%s\"", name);
        if (exact) return;
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearNoMasks, c.depth = 1, rand4(c.color, 0, 1);
        bool drawn = clear_both(*st, c);
        const uint64_t sw = gpusrv::g_pipe_sw_draws;
        drawn &= gpusrv::pipe_fixed_tris(dev(), *st, tri.b, color_surf(st->color[0])) && gpusrv::g_pipe_sw_draws > sw;
        on_reference(*st, nullptr, &tri.b);
        g_rig.finish();
        const std::vector<uint32_t> hw = pixels(st->color[0], true), ref = pixels(st->color[0], false);
        uint32_t differ = 0;
        for (size_t i = 0; i < hw.size(); ++i) differ += distance(st->color[0].fmt, hw[i], ref[i]) > 2;
        check(drawn && differ <= 4, "\"%s\" in software: %u pixels differ", name, differ);
        ++g_software;
    };
    run("blend equation", false, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = abi::PipeBlendEq::kMin; });
    run("blend factor", false, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = abi::PipeBlendFactor::kConstColor; });
    run("stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true; });
    run("LOD bias", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.lod_bias = 1; });
    run("mipmaps without the whole chain or with LOD clamps", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mip = abi::PipeMipFilter::kNearest, s.tex[1][0].samp.max_lod = 2; });
    run("GL_CLAMP with linear filtering", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClamp, s.tex[1][0].samp.mag = abi::PipeFilter::kLinear; });
    run("texture environment", true, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kAdd); });
    printf("notes: %u states drawn in software\n", g_software);
}

// Screen depths of the 2D hooks: pixel values of the screen format, 24 bpp as three bytes
void test_2d_depths(uint32_t rounds) {
    for (const uint32_t depth : {8u, 15u, 16u, 24u}) {
        open_card(rnd(2) ? kBusMaster : kRegisters);
        M::Mach64Dev& m = g_mach64;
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

// An EDID with 1024x768 at 60 Hz preferred and the established VGA and SVGA modes
std::vector<uint8_t> make_edid() {
    std::vector<uint8_t> e(128, 0);
    const uint8_t head[] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0x04, 0x43, 0x01, 0x00, 0, 0, 0, 0, 1, 20, 1, 3, 0x08, 32, 24, 120, 0x0a};
    memcpy(e.data(), head, sizeof(head));
    e[35] = 0x21, e[36] = 0x08;
    for (int i = 38; i < 54; ++i) e[i] = 1;
    const uint8_t dtd[18] = {0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 24, 136, 0x36, 0, 0, 0, 0, 0, 0, 0x18};
    memcpy(&e[54], dtd, sizeof(dtd));
    for (int d = 72; d < 126; d += 18) e[d + 3] = 0x10;
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}

// Mode setting: CRTC, PLL, DSP and DAC as the registers of the model hold them; the cursor and DDC
void test_display() {
    open_card(kBusMaster);
    g_where = "display";
    M::Mach64Dev& m = g_mach64;
    constexpr uint32_t kRefDiv = 36;
    g_emu.pll[2] = kRefDiv, g_emu.pll[4] = 126, g_emu.pll[0xb] = 0;
    g_emu.reg[M::kRegMemCntl / 4] = 7 | 1u << 8 | 1u << 10 | 2u << 16, g_emu.reg[M::kRegCnfgStat0 / 4] = 5;
    m.mem_cntl = g_emu.reg[M::kRegMemCntl / 4], m.ram_type = 5;
    check(M::vram_size(m) == 4u << 20, "memory size of MEM_CNTL");
    M::clocks_init(&m);
    check(m.pll.ref_khz == 14318 && m.pll.mclk_fb_div == 126, "reference and memory clock");
    g_emu.ddc.edid = make_edid();
    check(M::read_edid(&m) && m.edid.size() == 128 && m.edid_info.valid && m.edid_info.modes.size() && m.edid_info.modes[0].hdisplay == 1024, "EDID over DDC");
    static constexpr uint8_t kPost[8] = {1, 2, 4, 8, 3, 5, 6, 12};
    struct Mode {
        uint32_t w, h, depth;
    };
    for (const Mode& md : {Mode{640, 480, 8}, Mode{800, 600, 15}, Mode{1024, 768, 16}, Mode{1024, 768, 24}, Mode{1024, 768, 32}, Mode{640, 480, 32}}) {
        g_where = "mode " + std::to_string(md.w) + "x" + std::to_string(md.h) + "x" + std::to_string(md.depth);
        memset(g_emu.vram.data(), 0x5a, size_t{md.w} * md.h * 4);
        if (!check(dev()->hw_set_mode(dev(), md.w, md.h, md.depth), "%s: set", g_where.c_str())) continue;
        const uint32_t bpp = fb::depth_bpp(md.depth), pitch_px = (md.w + 7) & ~7u;
        const uint32_t ht = g_emu.reg[M::kRegCrtcHTotalDisp / 4], vt = g_emu.reg[M::kRegCrtcVTotalDisp / 4], gen = g_emu.reg[M::kRegCrtcGenCntl / 4];
        check(((ht >> 16 & 0xff) + 1) * 8 == md.w && (vt >> 16 & 0x7ff) + 1 == md.h, "%s: CRTC display %x %x", g_where.c_str(), ht, vt);
        check((gen >> 8 & 7) == M::pix_width_of(md.depth) && (gen & (M::kCrtcEn | M::kCrtcExtDisp)) == (M::kCrtcEn | M::kCrtcExtDisp), "%s: CRTC_GEN_CNTL %x", g_where.c_str(), gen);
        const uint32_t sel = g_emu.reg[M::kRegClockCntl / 4] & 3, post = (g_emu.pll[6] >> (sel * 2) & 3) | (g_emu.pll[0xb] >> (4 + sel) & 1) << 2;
        const double khz = 2.0 * 14318 * g_emu.pll[7 + sel] / (kRefDiv * kPost[post]);
        check(sel == 3 && std::fabs(khz - m.disp.mode.clock) < m.disp.mode.clock * 0.01, "%s: pixel clock %u kHz for %u", g_where.c_str(), static_cast<uint32_t>(khz), m.disp.mode.clock);
        const uint32_t dsp = g_emu.reg[M::kRegDspConfig / 4], on_off = g_emu.reg[M::kRegDspOnOff / 4];
        check((dsp & 0x3fff) && (on_off >> 16 & 0x7ff) < (on_off & 0x7ff), "%s: DSP_CONFIG %x, DSP_ON_OFF %x", g_where.c_str(), dsp, on_off);
        check(g_emu.reg[M::kRegCrtcOffPitch / 4] == (pitch_px / 8) << 22, "%s: CRTC_OFF_PITCH %x", g_where.c_str(), g_emu.reg[M::kRegCrtcOffPitch / 4]);
        check(m.base.bpp == bpp && m.base.pitch == pitch_px * bpp / 8 && m.base.depth() == md.depth, "%s: screen format", g_where.c_str());
        check((g_emu.reg[M::kRegMemCntl / 4] >> 26 & 3) == (bpp == 32 ? 2u : bpp == 16 ? 1u : 0u), "%s: byte order of the upper aperture", g_where.c_str());
        bool dac = true;
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t want = i * 0x010101u;
            if (md.depth == 8) want = fb::rgb332_palette(i);
            if (md.depth == 15) want = ((i & 0xf8u) | i >> 5) * 0x010101u;
            if (md.depth == 16) want = ((i & 0xf8u) | i >> 5) << 16 | ((i & 0xfcu) | i >> 6) << 8 | ((i & 0xf8u) | i >> 5);
            dac &= (uint32_t{g_emu.dac[i][0]} << 16 | uint32_t{g_emu.dac[i][1]} << 8 | g_emu.dac[i][2]) == want;
        }
        check(dac, "%s: DAC", g_where.c_str());
        const size_t frame = size_t{m.base.pitch} * md.h;
        check(std::all_of(g_emu.vram.begin(), g_emu.vram.begin() + static_cast<ptrdiff_t>(frame), [](uint8_t v) { return v == 0; }), "%s: cleared", g_where.c_str());
        check(dev()->hw_set_scanout(dev(), static_cast<uint32_t>(frame + 4095) & ~4095u, true) &&
                  (g_emu.reg[M::kRegCrtcOffPitch / 4] & 0xfffff) * 8 == ((frame + 4095) & ~size_t{4095}), "%s: scanout", g_where.c_str());
    }
    g_where = "display limits";
    m.base.vram_bytes = (4u << 20) - 4096;
    check(!dev()->hw_set_mode(dev(), 1280, 1024, 32), "%s: 1280x1024x32 in 4 MB", g_where.c_str());
    check(!dev()->hw_set_mode(dev(), 1024, 768, 12), "%s: depth 12", g_where.c_str());

    g_where = "cursor";
    std::vector<uint32_t> img(64 * 64, 0);
    for (uint32_t i = 0; i < img.size(); ++i) img[i] = i % 3 == 0 ? 0 : i % 3 == 1 ? 0xff000000u : 0xffffffffu;
    check(dev()->hw_cursor_set(dev(), img.data(), 3, 4), "%s: image", g_where.c_str());
    bool same = true;
    for (uint32_t i = 0; i < img.size(); ++i) {
        const uint32_t code = g_emu.vram[m.cursor_off + i / 4] >> (i % 4 * 2) & 3;
        same &= code == (i % 3 == 0 ? 2u : i % 3 == 1 ? 0u : 1u);
    }
    check(same, "%s: 2 bpp image, first pixel in the low bits", g_where.c_str());
    check(dev()->hw_cursor_move(dev(), 103, 54, true) && g_emu.reg[M::kRegCurHorzVertPosn / 4] == (50u << 16 | 100u) && g_emu.reg[M::kRegCurHorzVertOff / 4] == 0 &&
              (g_emu.reg[M::kRegGenTestCntl / 4] & M::kHwCursorEnable), "%s: position", g_where.c_str());
    check(dev()->hw_cursor_move(dev(), 0, 1, true) && g_emu.reg[M::kRegCurHorzVertOff / 4] == (3u << 16 | 3u) &&
              g_emu.reg[M::kRegCurOffset / 4] == (m.cursor_off >> 3) + 6, "%s: at the corner", g_where.c_str());
    check(dev()->hw_cursor_move(dev(), 0, 0, false) && !(g_emu.reg[M::kRegGenTestCntl / 4] & M::kHwCursorEnable), "%s: hidden", g_where.c_str());
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_combine(20000);
    test_notes();
    test_display();
    test_2d_depths(rounds / 3 + 1);
    for (int i = 0; i < kCards; ++i) {
        g_rig.open = [i] { open_card(static_cast<CardKind>(i)); };
        test_upload(), test_levels(), test_2d(rounds), test_render_to_texture(rounds), test_pictures(rounds), test_max_lod();
    }
    printf("MACH64 TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
