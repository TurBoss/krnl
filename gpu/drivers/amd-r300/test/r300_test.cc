// Host test of the R300 to R500 driver's fixed-function hooks: the packets and registers it sends to an emulated card
// give the picture the software pipe draws from the same state and triangles.
// r300_test [scenes [seed [env rounds [card]]]]
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/amd-r300/driver.cc"
#include "drivers/amd-r300/r300_display.cc"
#include "drivers/amd-r300/r300_2d.cc"
#include "drivers/amd-r300/r300_3d.cc"
#include "drivers/amd-r300/r300_us.cc"
namespace fb { using namespace r300; }
#include "drivers/amd-r300/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;

namespace fb::r300 {
uint32_t mmio_rd(uintptr_t, uintptr_t off) { return g_emu.read(static_cast<uint32_t>(off)); }
void mmio_wr(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write(static_cast<uint32_t>(off), v); }
} // namespace fb::r300

namespace {

using fb::g_r300;
using fb::r300::R300Family;

enum CardKind { kR300, kRv350, kRs480, kR420, kRv515, kR520, kCards };
const struct {
    const char* name;
    emu::Card::Chip chip;
    R300Family family;
    uint16_t id;
} kCard[kCards] = {{"R300", emu::Card::kR300, R300Family::kR300, 0x4e44},     {"RV350", emu::Card::kRv350, R300Family::kRV350, 0x4150},
                   {"RS480 IGP", emu::Card::kRs480, R300Family::kRS480, 0x5954}, {"R420", emu::Card::kR420, R300Family::kR420, 0x4a49},
                   {"RV515", emu::Card::kRv515, R300Family::kRV515, 0x7142},   {"R520", emu::Card::kR520, R300Family::kR520, 0x7100}};

constexpr uint32_t kMcBase = 0xd0000000, kVram = 16u << 20;

// CP microcode as the firmware file has it: pairs of big-endian words
std::vector<uint8_t> microcode() {
    std::vector<uint8_t> fw(256 * 8);
    for (size_t i = 0; i < fw.size(); ++i) fw[i] = static_cast<uint8_t>(i * 7 + 3);
    return fw;
}

// The program of the state on the card's unit, with the colours and texels in the registers the TEX instructions write
bool fragment(const P::State& st, uint32_t units, const emu::Color& primary, const emu::Color* tex, emu::Color& out) {
    namespace us = fb::r300::us;
    const P::Fixed& ff = *st.ff;
    const bool r500 = g_emu.r500(), fog = ff.fog != abi::PipeFog::kOff;
    us::Program p;
    us::fixed_program({&ff, units, units, P::color_sum(ff), fog, ff.fog_color, r500}, p);
    emu::UsQuad& q = g_emu.quad;
    const emu::Color spec = random_color();
    for (int l = 0; l < emu::kLanes; ++l) {
        std::fill(std::begin(q.t[l]), std::end(q.t[l]), emu::Vec4{});
        for (int k = 0; k < 4; ++k) q.t[l][us::kPrimary].v[k] = primary.c[k], q.t[l][us::kSecondary].v[k] = spec.c[k];
    }
    q.written = 0;
    bool ok = true;
    q.fail = [&ok](const std::string& s) { ok = false, check(false, "fragment program: %s", s.c_str()); };
    q.sample = [&](uint32_t u, uint32_t, const emu::Vec4*, emu::Vec4* o) {
        ok &= (units >> u & 1) != 0;
        for (int l = 0; l < emu::kLanes; ++l)
            for (int k = 0; k < 4; ++k) o[l].v[k] = tex[u].c[k];
    };
    if (r500) {
        gpu::Vec<uint32_t> words;
        if (!us::encode_r500(p, words)) return false;
        std::vector<float> consts(p.consts.data(), p.consts.data() + p.consts.size());
        emu::us_r500({words.data(), 0, static_cast<uint32_t>(words.size() / 6) - 1, consts.data(), static_cast<uint32_t>(consts.size() / 4)}, q);
    } else {
        us::R300Code c;
        if (!us::encode_r300(p, c)) return false;
        std::vector<uint32_t> consts(p.consts.size());
        for (size_t i = 0; i < consts.size(); ++i) consts[i] = us::float24(p.consts[i]);
        emu::us_r300({c.tex, c.rgb_addr, c.alpha_addr, c.rgb_inst, c.alpha_inst, c.ntex, c.nalu, consts.data(), static_cast<uint32_t>(consts.size() / 4)}, q);
    }
    for (int k = 0; k < 4; ++k) out.c[k] = q.out[0].v[k];
    return ok;
}

void open_card(CardKind k) {
    g_emu = emu::Card{};
    g_emu.chip = kCard[k].chip;
    g_emu.vram.assign(kVram + fb::r300::kTailReserveBytes, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.base = kMcBase;
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    fb::R300Dev& d = g_r300;
    d = fb::R300Dev{};
    d.mmio = 0x1000, d.mc_fb_base = kMcBase, d.device_id = kCard[k].id;
    d.chip = &fb::r300::r300_chip(d.device_id), d.gen = d.chip->gen, d.is_r500 = d.gen == fb::r300::R300Gen::kR500;
    check(d.chip->family == kCard[k].family, "%s: chip of %x", kCard[k].name, d.device_id);
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), d.base.vram_bytes = kVram;
    d.base.width = kW, d.base.height = kH, d.base.pitch = kW * 4, d.base.mode_missing = on_missing;
    d.ring_vram_off = kVram, d.ring_va = reinterpret_cast<uintptr_t>(g_emu.vram.data() + kVram);
    // of the probe, which is not part of this test
    d.base.hw_fill_rect = fb::r300_hw_fill_rect, d.base.hw_blit_2d = fb::r300_hw_blit_2d, d.base.hw_blit_mono1bpp = fb::r300_hw_blit_mono1bpp;
    d.base.hw_wait_idle = fb::r300_hw_wait_idle;
    fb::r300_init_2d(&d);
    const std::vector<uint8_t> fw = microcode();
    check(fb::r300_cp_load(&d, fw.data(), fw.size()), "%s: microcode", kCard[k].name);
    bool same = g_emu.me_ram.size() == fw.size() / 8;
    for (size_t i = 0; same && i < g_emu.me_ram.size(); ++i) same = g_emu.me_ram[i] == (uint64_t{abi::rd_be32(&fw[i * 8])} << 32 | abi::rd_be32(&fw[i * 8 + 4]));
    check(same, "%s: microcode in the ME RAM", kCard[k].name);
    fb::r300_gpu_init(&d), fb::r300_cp_init(&d);
    check(d.cp_enabled, "%s: CP", kCard[k].name);
    fb::r300_ring_start(&d);
    d.base.hw_3d_accel = fb::r300_init_pipe(&d);
    check(d.base.hw_3d_accel, "%s: 3D", kCard[k].name);
    forget_textures();
    g_rig.name = kCard[k].name, g_rig.dev = &d.base, g_rig.vram = &g_emu.vram;
    g_rig.caps = {};
    d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.open = [k] { open_card(k); };
    g_rig.units = fb::r300::kUnits, g_rig.cube_levels = true, g_rig.cube_border = true, g_rig.any_level = true;
    g_rig.bias_below = g_rig.bias_above = 32, g_rig.stipple4 = false, g_rig.subpixel = fb::r300::kSubpixels, g_rig.tiled_color = true;
    g_rig.color_fmts = {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB5G6R5Unorm, PipeFmt::kB5G5R5A1Unorm, PipeFmt::kB4G4R4A4Unorm};
    g_rig.fragment = fragment;
    // float24 constants of the R300/R400 (r3xx US_ALU_CONST_R, 16 bits of mantissa) are off by up to 2^-17 below 1, plus
    // 2^-25 of the float; GL_DOT3 of a constant with itself scales that by up to 4 * 3 * (1/2 + 1/2) = 12
    g_rig.env_error = g_emu.r500() ? 1e-6 : 12 * (0x1p-17 + 0x1p-25);
    g_rig.scene = [](P::State& st, P::Fixed&) { // borders of 16-bit textures on the steps of their format
        for (P::TexBinding& b : st.tex[1]) {
            const auto f = b.tex.fmt;
            const uint32_t bits[4] = {f == PipeFmt::kB4G4R4A4Unorm ? 4u : 5u, f == PipeFmt::kB5G6R5Unorm ? 6u : f == PipeFmt::kB4G4R4A4Unorm ? 4u : 5u,
                                      f == PipeFmt::kB4G4R4A4Unorm ? 4u : 5u, f == PipeFmt::kB5G5R5A1Unorm ? 1u : f == PipeFmt::kB4G4R4A4Unorm ? 4u : 8u};
            if (f != PipeFmt::kB5G6R5Unorm && f != PipeFmt::kB5G5R5A1Unorm && f != PipeFmt::kB4G4R4A4Unorm) continue;
            for (int k = 0; k < 4; ++k) {
                const float top = static_cast<float>((1u << bits[k]) - 1);
                b.samp.border[k] = std::round(b.samp.border[k] * top) / top;
            }
        }
    };
    g_rig.finish = [] {
        fb::r300_hw_wait_idle(dev());
        check(g_emu.clean(), "%s: caches not written back", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[160];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu quads, %lu packets, %lu ring writes, %lu fills, %lu blits", n(g_emu.triangles), n(g_emu.quads), n(g_emu.packets),
                 n(g_emu.kicks), n(g_emu.fills), n(g_emu.blits));
        return std::string(s);
    };
}

// The depth buffer of a window: gpu-srv sizes it and reads it back through the driver
void test_window_depth(CardKind kind) {
    open_card(kind);
    g_where = std::string(kCard[kind].name) + ", window depth";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    gpusrv::PipeClient* pc = gpusrv::pipe_client_create();
    check(gpusrv::pipe_set_fixed(dev(), *pc), "%s: fixed level", kCard[kind].name);
    for (const PipeFmt fmt : {PipeFmt::kZ16Unorm, PipeFmt::kZ24UnormS8Uint}) {
        const uint32_t cpp = P::fmt_info(fmt).bytes, pitch = kW * cpp;
        gpusrv::BoView v;
        v.in_vram = true, v.vram = kDepthAt, v.width = kW, v.height = kH, v.pitch = pitch, v.bpp = cpp * 8;
        v.flags = cpp == 2 ? abi::kGemFlagDepth : abi::kGemFlagDepth24S8;
        const uint64_t bytes = gpusrv::zs_layout_bytes(dev(), fmt, kW, kH, pitch, pc);
        v.size = std::max(bytes, uint64_t{pitch} * kH);
        // tiles of 128 bytes a row for a pitch of whole tiles, rows to a whole tile (Mesa r300_texture_desc.c:25-60)
        check(bytes == (pitch % 128 ? 0 : uint64_t{pitch} * ((kH + 15) / 16 * 16)) && gpusrv::bo_driver_zs(dev(), v, pc) == (bytes != 0), "%s: depth of a window", kCard[kind].name);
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
        check(ok && !bad, "%s: %u pixels of the depth of a window", kCard[kind].name, bad);
        const P::Rect part{33, 17, 100, 50};
        ok = gpusrv::bo_read_zs(dev(), v, part, got.data());
        for (uint32_t y = 0; y < part.h; ++y)
            for (uint32_t x = 0; x < part.w; ++x) bad += distance(fmt, got[y * part.w + x], want[(part.y + y) * kW + part.x + x]) > 1;
        check(ok && !bad, "%s: part of the depth of a window", kCard[kind].name);
    }
}

// The family of each ID (Linux include/drm/drm_pciids.h, lines in the comments)
void test_probe() {
    using F = R300Family;
    static const struct {
        uint16_t id;
        F family;
    } kIds[] = {{0x4144, F::kR300} /* 34 */,  {0x4e48, F::kR350} /* 82 */,  {0x4150, F::kRV350} /* 42 */, {0x5b60, F::kRV380} /* 141 */,
                {0x4a49, F::kR420} /* 57 */,  {0x5549, F::kR423} /* 108 */, {0x5e4c, F::kRV410} /* 161 */, {0x5954, F::kRS480} /* 127 */,
                {0x7142, F::kRV515} /* 388 */, {0x7100, F::kR520} /* 372 */, {0x71c2, F::kRV530} /* 423 */, {0x7291, F::kRV560} /* 464 */,
                {0x7280, F::kRV570} /* 454 */, {0x7249, F::kR580} /* 447 */};
    for (const auto& i : kIds) check(fb::r300::r300_chip(i.id).family == i.family, "family of %x", i.id);
}

void test_notes() {
    open_card(kRv350);
    const P::Texture cube = make_texture(PipeTexTarget::kCube, 32, 32, PipeFmt::kB8G8R8A8Unorm, 6, kTexAt);
    auto run = [&](const char* name, bool tex, auto&& set) { expect_note(name, tex ? &cube : nullptr, [] { return g_emu.triangles; }, set); };
    run("two-sided stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.back.ref = 3; });
    const P::Texture tex565 = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB5G6R5Unorm, 1, kTexAt);
    expect_note("border colour finer than the texture format", &tex565, [] { return g_emu.triangles; }, [](P::State& s, P::Fixed&) {
        P::Sampler& m = s.tex[1][0].samp;
        m.wrap[0] = abi::PipeWrap::kClampToBorder, m.border[0] = 0.5f;
    });
    run("filter across cube map edges", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.cube_faces = false, s.tex[1][0].samp.mag = s.tex[1][0].samp.min = abi::PipeFilter::kLinear; });
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 200;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_probe();
    for (const CardKind k : {kR300, kR420, kR520}) open_card(k), test_env(argc > 3 ? static_cast<uint32_t>(atoi(argv[3])) : 4);
    test_notes();
    const int only = argc > 4 ? atoi(argv[4]) : -1;
    for (int i = 0; i < kCards; ++i) {
        const auto k = static_cast<CardKind>(i);
        if (only >= 0 && only != i) continue;
        test_window_depth(k), test_upload(), test_levels();
        test_2d(rounds), test_render_to_texture(rounds), test_pictures(rounds), test_max_lod(), test_alpha_tie();
    }
    printf("R300 TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0); // the shader cache of card_draw stays
}
