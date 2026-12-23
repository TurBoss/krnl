// Host test of the Radeon driver's fixed-function hooks: the packets and registers it sends to an emulated card give the
// picture the software pipe draws from the same state and triangles
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/ati-radeon/driver.cc"
#include "drivers/ati-radeon/radeon_display.cc"
#include "drivers/ati-radeon/radeon_2d.cc"
#include "drivers/ati-radeon/radeon_3d.cc"
#include "drivers/ati-radeon/r200_3d.cc"
namespace fb { using namespace radeon; }
#include "drivers/ati-radeon/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;

namespace fb::radeon {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write(static_cast<uint32_t>(off), v); }
} // namespace fb::radeon

namespace {

using fb::g_radeon;

enum CardKind { kR100Cp, kRv100Cp, kRv200Cp, kRv100Mmio, kRv200Mmio, kR200Cp, kRv250Cp, kRv280Cp, kRv280Mmio, kRs300Mmio, kCards };
using Chip = emu::Card::Chip;
const struct {
    const char* name;
    Chip chip;
    bool ring;
} kCard[kCards] = {{"R100, ring", Chip::kR100, true},       {"RV100, ring", Chip::kRv100, true},     {"RV200, ring", Chip::kRv200, true},
                   {"RV100, registers", Chip::kRv100, false}, {"RV200, registers", Chip::kRv200, false}, {"R200, ring", Chip::kR200, true},
                   {"RV250, ring", Chip::kRv250, true},     {"RV280, ring", Chip::kRv280, true},     {"RV280, registers", Chip::kRv280, false},
                   {"RS300, registers", Chip::kRs300, false}};
const char* const kName[kCards] = {kCard[0].name, kCard[1].name, kCard[2].name, kCard[3].name, kCard[4].name, kCard[5].name, kCard[6].name, kCard[7].name, kCard[8].name, kCard[9].name};
bool has_ring(CardKind k) { return kCard[k].ring; }
bool r200_card(CardKind k) { return kCard[k].chip >= Chip::kR200; }

constexpr uint32_t kMcBase = 0xd0000000;
alignas(4096) uint32_t g_ring_mem[4096];

bool fragment(const P::State& st, uint32_t units, const emu::Color& primary, const emu::Color* tex, emu::Color& out) {
    namespace R = fb::radeon;
    R::Regs r;
    R::combiner_regs(dev(), st, units, r);
    emu::Color hw[8] = {{}, primary, primary, random_color(), {}, tex[0], tex[1], tex[2]};
    for (uint32_t s = 0; s < 3; ++s)
        if (r[R::kPpCntl] & 0x1000u << s) hw[4] = emu::unpack(r.unit(s, R::kTxFactor)), hw[1] = emu::combine(r.unit(s, R::kTxColorBlend), r.unit(s, R::kTxAlphaBlend), hw);
    out = hw[1];
    return (r[R::kPpCntl] & 0x70) == units << 4;
}

// The R200 combiners: textures in the registers of their units, the stages in turn, the result in R0
bool fragment_r200(const P::State& st, uint32_t units, const emu::Color& primary, const emu::Color* tex, emu::Color& out) {
    namespace R = fb::radeon::r200;
    R::Regs r;
    R::combiner_regs(dev(), st, units, r);
    emu::Color reg[R::kUnits];
    uint32_t defined = 0;
    for (uint32_t u = 0; u < R::kUnits; ++u)
        if (units >> u & 1) reg[u] = tex[u], defined |= 1u << u;
    const emu::Color spec = random_color();
    bool ok = true;
    for (uint32_t k = 0; k < R::kUnits && ok; ++k)
        if (r[R::kPpCntl] & 0x1000u << k)
            ok = emu::combine_r200(&r.unit(k, R::kTxCBlend), primary, spec, emu::unpack(r.unit(r.unit(k, R::kTxCBlend2) & 7, R::kTxFactor)), reg, defined,
                                   [](const char* f, uint32_t a) { check(false, f, a); });
    out = reg[0];
    return ok && (defined & 1) && (r[R::kPpCntl] & 0x3f0) == units << 4;
}

// Six registers hold the textures and the result of a stage: later stages that read all six textures leave none for
// it (Mesa draws those in software). Such scenes read their own texture in place of one of another unit.
void scene_r200(P::State& st, P::Fixed& f) {
    namespace R = fb::radeon::r200;
    const uint32_t units = fb::tnl::tex_units(st);
    auto fits = [&] {
        uint32_t busy = 0;
        for (uint32_t u = R::kUnits; u-- > 0;) {
            if (!(units >> u & 1)) continue;
            if (!(~busy & ((1u << R::kUnits) - 1u))) return false;
            busy |= R::env_reads(f.unit[u].env, u);
        }
        return true;
    };
    for (uint32_t u = R::kUnits; u-- > 1 && !fits();)
        for (uint32_t* src : {f.unit[u].env.src_rgb, f.unit[u].env.src_a})
            for (uint32_t i = 0; i < 3; ++i)
                if (src[i] >= static_cast<uint32_t>(PipeEnvSrc::kTexture0)) src[i] = static_cast<uint32_t>(PipeEnvSrc::kTexture);
}

uint64_t old_hooks();
void open_card(CardKind k) {
    g_emu = emu::Card{};
    g_emu.chip = kCard[k].chip;
    g_emu.vram.assign(16u << 20, 0), std::fill(g_vram.begin(), g_vram.end(), 0), std::fill(std::begin(g_ring_mem), std::end(g_ring_mem), 0);
    g_emu.base = kMcBase, g_emu.ring = reinterpret_cast<uint8_t*>(g_ring_mem), g_emu.ring_pa = 0x01000000, g_emu.ring_dwords = fb::kCpRingDwords;
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    fb::RadeonDev& r = g_radeon;
    r = fb::RadeonDev{};
    r.mmio = 0x1000, r.mc_fb_base = kMcBase;
    r.chipset = static_cast<fb::RadeonChipset>(g_emu.chip);
    r.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), r.base.vram_bytes = g_emu.vram.size();
    r.base.width = kW, r.base.height = kH, r.base.pitch = kW * 4, r.base.mode_missing = on_missing;
    r.cp_dma_va = reinterpret_cast<uintptr_t>(g_ring_mem), r.cp_dma_pa = g_emu.ring_pa, r.cp_enabled = has_ring(k);
    // of the probe, which is not part of this test
    r.base.hw_fill_rect = fb::radeon_hw_fill_rect, r.base.hw_blit_2d = fb::radeon_hw_blit_2d, r.base.hw_blit_mono1bpp = fb::radeon_hw_blit_mono1bpp;
    r.base.hw_clear_z16 = fb::radeon_hw_clear_z16, r.base.hw_clear_z24s8 = fb::radeon_hw_clear_z24s8;
    r.base.hw_set_3d_state = fb::amd_common::amd_set_3d_state<fb::RadeonDev>;
    fb::radeon_init_2d(&r);
    const bool r200 = fb::radeon_is_r200(r.chipset);
    r200 ? fb::r200_init_pipe(r.base) : fb::radeon_init_pipe(r.base);
    g_rig.name = kName[k], g_rig.dev = &r.base, g_rig.vram = &g_emu.vram;
    g_rig.caps = {};
    r.base.pipe_caps(dev(), g_rig.caps);
    g_rig.open = [k] { open_card(k); };
    if (r200) {
        g_rig.units = 6, g_rig.bias_below = g_rig.bias_above = 256, g_rig.cube_levels = true, g_rig.fragment = fragment_r200, g_rig.old_hooks = nullptr;
        g_rig.color_fmts = {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB5G6R5Unorm, PipeFmt::kB5G5R5A1Unorm, PipeFmt::kB4G4R4A4Unorm}, g_rig.scene = scene_r200;
    } else {
        g_rig.units = 3, g_rig.bias_below = 127.5f, g_rig.bias_above = 31.875f, g_rig.cube_levels = false, g_rig.fragment = fragment, g_rig.old_hooks = old_hooks;
        g_rig.color_fmts = {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB5G6R5Unorm}, g_rig.scene = nullptr;
    }
    g_rig.finish = [] {
        fb::radeon_wait_idle(dev());
        check(g_emu.clean(), "%s: caches not written back", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[120];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu packets, %lu ring writes, %lu fills, %lu blits", n(g_emu.triangles), n(g_emu.packets), n(g_emu.kicks), n(g_emu.fills), n(g_emu.blits));
        return std::string(s);
    };
}

// Draws with the hooks of today's libGL in between, which have to work from any state
uint64_t old_hooks() {
    uint32_t tex[32 * 32];
    for (uint32_t i = 0; i < 1024; ++i) tex[i] = 0xff000000u | i * 0x3779b1u;
    constexpr uint32_t kAt = 12 << 20, kZ = 13 << 20, kT = 14 << 20;
    memcpy(&g_emu.vram[kT], tex, sizeof(tex));
    dev()->hw_set_3d_state(dev(), 0, 0, 0, 0, 0), fb::radeon_hw_set_tex_meta(dev(), 0, 0, 1, nullptr);
    fb::radeon_hw_fill_rect(dev(), kAt, kW, 0, 0, kW, kH, 0x102030), fb::radeon_hw_clear_z16(dev(), kZ, kW, kW, kH, 0xffff);
    fb::radeon_hw_draw_gouraud_tri(dev(), kAt, kW, kZ, true, 10, 10, 20000, 0xffff0000, 300, 50, 30000, 0xff00ff00, 120, 190, 10000, 0xff0000ff);
    abi::GpuWarpVtx1F v[3] = {};
    for (int i = 0; i < 3; ++i) {
        const float f[4] = {i == 1 ? 310.0f : 20.0f, i == 2 ? 180.0f : 5.0f, 0.3f, 1.0f}, uv[2] = {i == 1 ? 3.0f : 0.0f, i == 2 ? 3.0f : 0.0f};
        const uint32_t c[2] = {0xff80c0ff, 0xff000000};
        auto* o = reinterpret_cast<uint8_t*>(&v[i]);
        memcpy(o, f, 16), memcpy(o + 16, c, 8), memcpy(o + 24, uv, 8);
    }
    static_assert(sizeof(abi::GpuWarpVtx1F) == 32);
    const uint64_t before = g_emu.triangles;
    fb::radeon_hw_draw_tex_tris_f(dev(), kAt, kW, kZ, true, kT, 32, 32, v, 1), fb::radeon_wait_idle(dev());
    check(g_emu.triangles > before, "the old hooks draw");
    uint64_t h = 1469598103934665603ull;
    for (const uint32_t at : {kAt, kZ})
        for (uint32_t i = 0; i < kW * kH * (at == kAt ? 4 : 2); ++i) h = (h ^ g_emu.vram[at + i]) * 1099511628211ull;
    return h;
}

// Old and new draws in turn with nothing in between, against the same ones with all registers sent again
void test_mixed(CardKind kind) {
    std::vector<uint8_t> seen[2];
    const uint64_t seed = g_seed;
    for (const bool apart : {true, false}) {
        g_seed = seed, open_card(kind);
        g_where = std::string(kName[kind]) + ", old and new draws";
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(new_state(*f));
        st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
        st->ds.depth_test = st->ds.depth_write = true, st->ds.depth_func = PipeCompare::kGreaterEqual, st->blend[0].color_mask = 5;
        f->fog = abi::PipeFog::kLinear, f->fog_color[0] = 1, f->alpha_func = PipeCompare::kGreater, f->alpha_ref = 0.25f;
        dev()->hw_set_3d_state(dev(), abi::k3dStateAlphaTest, 0, 0, 0, 0), fb::radeon_hw_set_tex_meta(dev(), 0, 0, 1, nullptr);
        for (uint32_t i = 0; i < 6; ++i) {
            auto at = [] { return static_cast<int32_t>(rnd(kH)); };
            fb::radeon_hw_draw_gouraud_tri(dev(), 12 << 20, kW, 13 << 20, true, at(), at(), 20000, 0xffff0000, at(), at(), 30000, 0xff00ff00, at(), at(), 10000, 0xff0000ff);
            if (apart) fb::radeon_invalidate_cache(&g_radeon);
            Triangles tri;
            random_triangles(tri, 2, 0, *st, false, false, false);
            fb::radeon_draw_tris(dev(), *st, tri.b);
            if (apart) fb::radeon_invalidate_cache(&g_radeon);
        }
        g_rig.finish();
        seen[apart] = g_emu.vram;
    }
    check(seen[0] == seen[1], "%s: registers of one are left for the other", g_where.c_str());
}

// The depth buffer of a window: gpu-srv sizes it and reads it back through the driver

void test_window_depth(CardKind kind) {
    open_card(kind);
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    gpusrv::PipeClient* pc = gpusrv::pipe_client_create();
    const bool fixed = gpusrv::pipe_set_fixed(dev(), *pc);
    check(fixed, "%s: fixed level", kName[kind]);
    for (const PipeFmt fmt : {PipeFmt::kZ16Unorm, PipeFmt::kZ24UnormS8Uint}) {
        const uint32_t cpp = P::fmt_info(fmt).bytes, pitch = kW * cpp;
        gpusrv::BoView v;
        v.in_vram = true, v.vram = kDepthAt, v.width = kW, v.height = kH, v.pitch = pitch, v.bpp = cpp * 8;
        v.flags = cpp == 2 ? abi::kGemFlagDepth : abi::kGemFlagDepth24S8;
        const uint64_t bytes = gpusrv::zs_layout_bytes(dev(), fmt, kW, kH, pitch, pc);
        v.size = std::max(bytes, uint64_t{pitch} * kH);
        check((bytes != 0) == (g_emu.chip != emu::Card::kRv100 && (!g_emu.r200() || pitch % 128 == 0)) && gpusrv::bo_driver_zs(dev(), v, pc) == (bytes != 0), "%s: depth of a window", kName[kind]);
        check(!gpusrv::bo_driver_zs(dev(), v), "%s: depth of a client of the old commands is linear", kName[kind]);
        if (!bytes) continue;
        st->zs = window(fmt, kDepthAt), st->scissor_en = true;
        P::Clear c;
        c.mask = abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
        std::vector<uint32_t> want(size_t{kW} * kH), got(want.size());
        for (uint32_t i = 0; i < 60; ++i) {
            st->scissor = {i ? rnd(kW) : 0, i ? rnd(kH) : 0, i ? 1 + rnd(150) : kW, i ? 1 + rnd(100) : kH};
            const uint32_t z = rnd(0x10000);
            c.depth = static_cast<float>(z) / 65535, c.stencil = static_cast<uint8_t>(i);
            dev()->pipe_clear(dev(), *st, c);
            for (uint32_t y = st->scissor.y; y < std::min(kH, st->scissor.y + st->scissor.h); ++y)
                for (uint32_t x = st->scissor.x; x < std::min(kW, st->scissor.x + st->scissor.w); ++x) want[y * kW + x] = cpp == 2 ? z : z << 8 | z >> 8 | i << 24;
        }
        bool ok = gpusrv::bo_read_zs(dev(), v, {0, 0, kW, kH}, got.data());
        uint32_t bad = 0;
        for (size_t i = 0; i < want.size(); ++i) bad += distance(fmt, got[i], want[i]) > 1;
        check(ok && !bad, "%s: %u pixels of the depth of a window", kName[kind], bad);
        const P::Rect part{33, 17, 100, 50};
        ok = gpusrv::bo_read_zs(dev(), v, part, got.data());
        for (uint32_t y = 0; y < part.h; ++y)
            for (uint32_t x = 0; x < part.w; ++x) bad += distance(fmt, got[y * part.w + x], want[(part.y + y) * kW + part.x + x]) > 1;
        check(ok && !bad, "%s: part of the depth of a window", kName[kind]);
    }
}

// What the probe finds of an R200 family card: the chip of each ID, the memory the CPU sees, and the pixel clock of the modes
void test_probe(CardKind kind) {
    using fb::RadeonChipset;
    static const struct {
        uint16_t id;
        RadeonChipset chip;
    } kIds[] = {{abi::kPciDevAtiRv200, RadeonChipset::kRv200},      {abi::kPciDevAtiR200Bb, RadeonChipset::kR200},     {abi::kPciDevAtiR200Qh, RadeonChipset::kR200},
                {abi::kPciDevAtiR200Ql, RadeonChipset::kR200},      {abi::kPciDevAtiR200Qm, RadeonChipset::kR200},     {abi::kPciDevAtiRv250If, RadeonChipset::kRv250},
                {abi::kPciDevAtiRv250Ig, RadeonChipset::kRv250},    {abi::kPciDevAtiM9Ld, RadeonChipset::kRv250},      {abi::kPciDevAtiM9Lf, RadeonChipset::kRv250},
                {abi::kPciDevAtiM9Lg, RadeonChipset::kRv250},       {abi::kPciDevAtiRv2805960, RadeonChipset::kRv280}, {abi::kPciDevAtiRv2805961, RadeonChipset::kRv280},
                {abi::kPciDevAtiRv2805962, RadeonChipset::kRv280},  {abi::kPciDevAtiRv2805964, RadeonChipset::kRv280}, {abi::kPciDevAtiRv2805965, RadeonChipset::kRv280},
                {abi::kPciDevAtiM9p5c61, RadeonChipset::kRv280},    {abi::kPciDevAtiM9p5c63, RadeonChipset::kRv280},   {abi::kPciDevAtiRs3005834, RadeonChipset::kRs300},
                {abi::kPciDevAtiRs3005835, RadeonChipset::kRs300},  {abi::kPciDevAtiRs3507834, RadeonChipset::kRs300}, {abi::kPciDevAtiRs3507835, RadeonChipset::kRs300}};
    for (const auto& i : kIds) check(fb::radeon_classify(i.id) == i.chip && fb::radeon_chip_name(i.chip) != fb::radeon_chip_name(RadeonChipset::kRv100), "chip of %x", i.id);
    open_card(kind);
    fb::RadeonDev& r = g_radeon;
    const bool igp = r.chipset == RadeonChipset::kRs300, gen2 = r.chipset == RadeonChipset::kRv280;
    constexpr uint32_t kM = 1u << 20;
    const struct {
        uint32_t mem, aper, tom, want;
    } kMem[] = {{64 * kM, 64 * kM, 0x1fff1c00, igp ? 64 * kM : 64 * kM}, {128 * kM, 64 * kM, 0x1fff1e00, igp ? 32 * kM : gen2 ? 128 * kM : 64 * kM},
                {0, 128 * kM, 0x0fff0800, igp ? 128 * kM : 8 * kM}, {32 * kM, 0, 0x0fff0e00, igp ? 32 * kM : 32 * kM}};
    for (const auto& m : kMem) {
        g_emu.reg[0xf8 / 4] = m.mem, g_emu.reg[0x108 / 4] = m.aper, g_emu.reg[0x15c / 4] = m.tom, g_emu.reg[0x130 / 4] = 0;
        const size_t got = fb::radeon::r200_vram_bytes(r);
        const uint32_t mem = igp ? ((m.tom >> 16) - (m.tom & 0xffff) + 1) << 16 : m.mem ? m.mem : 8 * kM;
        check(got == m.want && g_emu.R(0xf8) == mem && ((g_emu.R(0x130) & 1u << 23) != 0) == gen2, "%s: %zu bytes of memory, want %u", kName[kind], got, m.want);
    }
    for (const fb::VesaModeTiming& m : fb::kVesaModes) {
        open_card(kind);
        g_emu.pll[3] = igp ? 7u << 18 | 0x155 : 0;
        const bool ok = fb::radeon_hw_set_mode(dev(), m.w, m.h, 32);
        static constexpr uint32_t kPost[8] = {1, 2, 4, 8, 3, 0, 6, 12};
        const uint32_t ref = igp ? g_emu.pll[3] >> 18 & 0x3ff : g_emu.pll[3] & 0x3ff, fbd = g_emu.pll[7] & 0x7ff, post = kPost[g_emu.pll[7] >> 16 & 7];
        const double khz = (igp ? 14318.0 : 27000.0) * fbd / (ref * std::max(post, 1u)), vco = khz * post;
        check(ok && ref == (igp ? 7 : 12) && (!igp || (g_emu.pll[3] & 0x3ff) == 0x155) && std::fabs(khz - m.dotclk_khz) < m.dotclk_khz * 0.005 && vco >= 125000 && vco <= 350000,
              "%s: %ux%u at %.0f kHz, VCO %.0f kHz", kName[kind], m.w, m.h, khz, vco);
    }
}

void test_notes() {
    open_card(kRv100Cp);
    const P::Texture cube = make_texture(PipeTexTarget::kCube, 32, 32, PipeFmt::kB8G8R8A8Unorm, 6, kTexAt);
    auto run = [&](const char* name, bool tex, auto&& set) { expect_note(name, tex ? &cube : nullptr, [] { return g_emu.triangles; }, set); };
    run("blend factor", false, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = s.blend[0].src_a = abi::PipeBlendFactor::kConstColor; });
    run("blend equation", false, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kMin; });
    run("separate alpha blending", false, [](P::State& s, P::Fixed&) { s.blend[0].src_a = abi::PipeBlendFactor::kDstColor; });
    run("two-sided stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.back.ref = 3; });
    run("cube map levels", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mip = abi::PipeMipFilter::kNearest; });
    run("filter across cube map edges", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.cube_faces = false; });
    run("scale of a dot product", true, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kDot3Rgb), f.unit[0].env.shift_rgb = 1; });
}

void test_notes_r200() {
    open_card(kRv280Cp);
    const P::Texture t = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt);
    auto run = [&](const char* name, bool tex, auto&& set) { expect_note(name, tex ? &t : nullptr, [] { return g_emu.triangles; }, set); };
    run("two-sided stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.back.ref = 3; });
    run("texture environment registers", true, [&t](P::State& s, P::Fixed& f) { // the first stage's result and six textures for the others
        for (uint32_t u = 1; u < 6; ++u) f.unit[u] = f.unit[0], s.tex[1][u] = s.tex[1][0];
        f.unit[5].env.src_rgb[2] = static_cast<uint32_t>(PipeEnvSrc::kTexture0), f.unit[5].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kInterpolate);
        (void)t;
    });
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    open_card(kRv100Cp), test_env(20);
    test_notes();
    for (int i = 0; i < kCards; ++i) {
        const auto k = static_cast<CardKind>(i);
        if (r200_card(k)) test_probe(k);
        test_window_depth(k), test_upload(), test_levels();
        if (!r200_card(k)) test_mixed(k);
        test_2d(rounds), test_render_to_texture(rounds), test_pictures(rounds), test_max_lod();
    }
    test_notes_r200();
    printf("RADEON TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0); // the shader cache of card_draw stays
}
