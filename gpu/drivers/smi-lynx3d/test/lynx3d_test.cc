// Host test of the Silicon Motion Lynx3D family driver: the vertex and state registers it writes to a model of the card give
// the picture the software pipe draws from the same state and triangles; mode setting, PLL, DDC and the tiled textures
// against the registers and the memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/smi-lynx3d/driver.cc"
#include "drivers/smi-lynx3d/lynx3d_display.cc"
#include "drivers/smi-lynx3d/lynx3d_2d.cc"
#include "drivers/smi-lynx3d/lynx3d_3d.cc"
namespace fb { using namespace lynx3d; }
#include "drivers/smi-lynx3d/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;
static emu::DdcSlave g_ddc; // the monitor on the DDC lines

namespace fb::lynx3d {
namespace {
constexpr uintptr_t kRegBase = 0x10000;
uint32_t at(uintptr_t base, uintptr_t off) {
    if (base != kRegBase) check(false, "register base %lx", static_cast<unsigned long>(base));
    return static_cast<uint32_t>(off);
}
} // namespace
uint32_t r32(uintptr_t b, uintptr_t off) { return g_emu.read(at(b, off)); }
void w16(uintptr_t b, uintptr_t off, uint16_t v) { g_emu.write(at(b, off), v, 2); }
void w32(uintptr_t b, uintptr_t off, uint32_t v) { g_emu.write(at(b, off), v, 4); }
} // namespace fb::lynx3d

namespace {

using fb::g_lx;

constexpr uint32_t kVram = 8u << 20;

void dbg_from_env() {
    if (const char* e = getenv("LYNX3D_DBG")) { // end of the place:x,y
        static std::string scene;
        static int dx, dy;
        char buf[64];
        if (sscanf(e, "%63[^:]:%d,%d", buf, &dx, &dy) == 3) scene = buf;
        g_emu.dbg = [](int x, int y) { return x == dx && y == dy && g_where.size() >= scene.size() && g_where.compare(g_where.size() - scene.size(), scene.size(), scene) == 0; };
    }
}

uint8_t vga_in(void*, uintptr_t a) { return g_emu.vga_in(static_cast<uint32_t>(a - 0x3c0)); }
void vga_out(void*, uintptr_t a, uint8_t v) { g_emu.vga_out(static_cast<uint32_t>(a - 0x3c0), v); }

// What the engine has: one filter for both directions, one wrap mode, levels down to 8 texels, no bias or clamps.
// One scene in four leaves the notes the driver does not keep to the software draws.
void scene(P::State& st, P::Fixed& f) {
    const bool hw = !one_in(4);
    if (hw && !g_lx.c0720() && f.alpha_func != PipeCompare::kNever) f.alpha_func = PipeCompare::kAlways;
    P::Blend& b = st.blend[0];
    if (hw) b.src_a = b.src_rgb, b.dst_a = b.dst_rgb;
    if (!(f.unit[0].flags & abi::kPipeEnvEnable)) return;
    P::TexBinding& tb = st.tex[1][0];
    P::Sampler& s = tb.samp;
    s.max_aniso = 1;
    if (hw) s.min = s.mag, s.lod_bias = 0, s.min_lod = -1000, s.max_lod = 1000;
    for (auto& w : s.wrap) {
        if ((hw && (w == abi::PipeWrap::kClampToBorder || w == abi::PipeWrap::kMirrorClampToEdge)) || (w == abi::PipeWrap::kClamp && (s.min == abi::PipeFilter::kLinear || s.mag == abi::PipeFilter::kLinear)))
            w = abi::PipeWrap::kClampToEdge;
    }
    if (hw && tb.tex.target != PipeTexTarget::k1D) s.wrap[1] = s.wrap[0];
    const uint32_t base = std::min(tb.tex.base_level, tb.tex.levels - 1), bw = std::max(tb.tex.width >> base, 1u);
    const uint32_t bh = tb.tex.target == PipeTexTarget::k1D ? bw : std::max(tb.tex.height >> base, 1u), side = std::min(bw, bh);
    const uint32_t s8 = side > 8 ? fb::fixed::log2_floor(side) - 3 : 0;
    if (g_lx.c0720()) tb.tex.max_level = std::min(tb.tex.max_level, base + s8);
    else tb.tex.max_level = 1000;
}

void open_card(bool c0720 = true) {
    g_emu = emu::Card{};
    g_emu.vram.assign(kVram, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.c0720 = c0720, g_emu.ddc = &g_ddc;
    g_emu.sr[fb::kSrLinear] = fb::kSr18Linear, g_emu.sr[fb::kSr3d] = fb::kSr663dOff, g_emu.sr[fb::kSrMemSize] = 0xc0; // 8 MB
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    dbg_from_env();
    fb::LxDev& d = g_lx;
    d = fb::LxDev{};
    d.chip = fb::chip_lookup(c0720 ? fb::kDev3dm : fb::kDev3d, c0720 ? 0xb1 : 0xa3), d.rev = c0720 ? 0xb1 : 0xa3;
    d.regs = fb::lynx3d::kRegBase, d.vram = kVram, d.caps3d = fb::default_caps3d(*d.chip, d.rev, 0xc0);
    d.vga.in = vga_in, d.vga.out = vga_out, d.vga.base = 0x3c0;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), d.base.vram_bytes = kVram - 2048;
    d.base.mode_missing = getenv("LYNX3D_NOTES") ? [](const fb::FbDev* b, const char* m) { printf("  note %s (%s)\n", m, g_where.c_str()), on_missing(b, m); } : on_missing;
    d.base.depths = fb::kDepth8 | fb::kDepth16 | fb::kDepth24 | fb::kDepth32;
    d.base.hw_flush = fb::lx_flush, d.base.hw_wait_idle = fb::lx_wait_idle;
    fb::init_2d(d.base), fb::init_pipe(d.base);
    check(fb::lx_hw_set_mode(&d.base, 800, 600, 32), "mode for the pictures");
    g_rig.name = c0720 ? "Lynx3DM" : "Lynx3D", g_rig.dev = &d.base, g_rig.vram = &g_emu.vram, g_rig.units = 1;
    g_rig.color_fmts = {PipeFmt::kB5G6R5Unorm, PipeFmt::kB8G8R8A8Unorm};
    g_rig.target_alpha = false, g_rig.second_at = 3u << 20;
    g_rig.vertex_color_bits = 8; // clipped vertices get 8-bit colours
    g_rig.stipple4 = false;
    g_rig.classics = c0720 ? (1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kAddEnv) : (1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal);
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ16Unorm; };
    g_rig.scene = scene;
    g_rig.caps = {}, d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.open = [c0720] { open_card(c0720); };
    g_rig.finish = [] {
        fb::lx_wait_idle(dev());
        check(!g_lx.dead, "%s: engine lost", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[200];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu primitives (%lu perspective), %lu pixels, %lu fills, %lu copies", n(g_lx.triangles), n(g_emu.triangles),
                 n(g_emu.perspective), n(g_emu.pixels), n(g_emu.fills), n(g_emu.copies));
        return std::string(s);
    };
}

// PLL settings within 0.5 % in the VCO range of SMI_CommonCalcClock
void test_pll() {
    uint32_t bad = 0, worst = 0;
    for (uint32_t khz = 20000; khz <= 200000; khz += 125) {
        uint32_t m, n1, n2, got;
        if (!fb::pll_values(khz, 200000, m, n1, n2, got)) {
            if (++bad < 5) printf("  no PLL settings for %u kHz\n", khz);
            continue;
        }
        const double vco = 14318.18 * m / n1, out = vco / (1 << n2);
        worst = std::max(worst, static_cast<uint32_t>(std::fabs(out - khz) * 10000 / khz));
        bad += vco < 19990 || vco > 200010 || m < 1 || m > 255 || n1 < 1 || n1 > 63 || n2 > 1;
    }
    check(!bad && worst <= 50, "PLL: %u clocks without settings, largest error %u/10000", bad, worst);
}

std::vector<uint8_t> edid_1024x768() {
    std::vector<uint8_t> e(128);
    const uint8_t head[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x38, 0xa3, 0x01, 0x00, 0, 0, 0, 0, 1, 20, 1, 3, 0x0e, 30, 23, 0x78, 0x0a};
    memcpy(e.data(), head, sizeof(head));
    const uint8_t dtd[18] = {0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 0x18, 0x88, 0x36, 0x00, 0x2c, 0x01, 0x11, 0x00, 0x00, 0x18};
    memcpy(&e[54], dtd, sizeof(dtd));
    for (int i = 72; i < 126; i += 18) e[i + 3] = 0x10;
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}

// The EDID through SR72, then the CRT mode at each depth: CRTC and its overflow, VCLK1, the video processor, flips
void test_display() {
    for (const bool c0720 : {false, true}) {
        open_card(c0720);
        g_where = c0720 ? "display 0720" : "display 0820";
        g_ddc = emu::DdcSlave{}, g_ddc.edid = edid_1024x768();
        check(fb::lx_display_init(&g_lx), "%s: display init", g_where.c_str());
        check(g_lx.base.edid_len == 128 && !memcmp(g_lx.base.edid_data, g_ddc.edid.data(), 128), "%s: EDID through DDC, %u bytes", g_where.c_str(),
              static_cast<uint32_t>(g_lx.base.edid_len));
        fb::FbDev& b = g_lx.base;
        check(b.width == 1024 && b.height == 768 && b.bpp == 16, "%s: preferred mode %ux%u %u bpp", g_where.c_str(), b.width, b.height, b.bpp);
        for (const uint32_t depth : {8u, 16u, 24u, 32u}) {
            check(fb::lx_hw_set_mode(&b, 1024, 768, depth), "%s: mode at depth %u", g_where.c_str(), depth);
            const uint32_t cpp = depth / 8, pitch = 1024 * cpp;
            auto C = [](uint32_t i) { return static_cast<uint32_t>(g_emu.cr[i]); };
            const uint32_t htotal = C(0) + 5, hde = C(1) + 1, vtotal = (C(6) | (C(7) & 1) << 8 | (C(7) >> 5 & 1) << 9 | (C(0x30) >> 3 & 1) << 10) + 2;
            check(b.pitch == pitch && htotal == 1344 / 8 && hde == 128 && vtotal == 806 && C(0x13) == (pitch / 8 & 0xff), "%s depth %u: timing %u %u %u", g_where.c_str(), depth,
                  htotal, vtotal);
            const uint32_t vfmt = g_emu.vpr[0], want = depth == 8 ? fb::kVpr8 : depth == 16 ? fb::kVpr16 : depth == 24 ? fb::kVpr24 : fb::kVpr32;
            check(vfmt == want && g_emu.vpr[4] == ((pitch >> 3) << 16 | pitch >> 3), "%s depth %u: video processor %x %x", g_where.c_str(), depth, vfmt, g_emu.vpr[4]);
            uint32_t m, n1, n2, got;
            check(fb::pll_values(65000, g_lx.chip->max_clock, m, n1, n2, got) && g_emu.sr[fb::kSrVclkNum] == m && g_emu.sr[fb::kSrVclkDen] == (n1 | n2 << 7) &&
                      (g_emu.misc & 0x0c) == 0x0c && (g_emu.sr[fb::kSrDisplay] & 0x87) == 0x02 && !(g_emu.sr[fb::kSrDisable] & 0x8b),
                  "%s depth %u: VCLK1 and outputs", g_where.c_str(), depth);
            uint32_t pal_bad = 0;
            for (uint32_t i = 0; i < 256; ++i) pal_bad += g_emu.palette[i] != fb::dac_ramp(depth, i);
            check(!pal_bad, "%s depth %u: %u palette entries", g_where.c_str(), depth, pal_bad);
            // the 2D hooks take the screen's pixel size
            const uint32_t px = depth == 8 ? 0x5a : depth == 24 ? 0x776655 : cpp == 4 ? 0x123456 : 0x7bcd;
            check(cpp == 3 ? b.hw_fill_area(&b, {0, pitch, 3, 2}, 5, 4, 3, px) : b.hw_fill_rect(&b, 0, pitch / cpp, 3, 2, 5, 4, px), "fill");
            uint32_t wrong = 0;
            for (uint32_t y = 0; y < 8; ++y)
                for (uint32_t x = 0; x < 12; ++x) {
                    uint32_t v = 0;
                    memcpy(&v, &g_emu.vram[pitch * y + x * cpp], cpp);
                    wrong += v != (x >= 3 && x < 8 && y >= 2 && y < 6 ? px : 0u);
                }
            check(!wrong, "%s depth %u: %u pixels of a fill", g_where.c_str(), depth, wrong);
            std::fill(g_emu.vram.begin(), g_emu.vram.begin() + (1 << 20), 0);
        }
        check(fb::lx_hw_set_scanout(&b, 0x300000, true) && (g_emu.vpr[3] & g_lx.chip->flip_mask) == 0x300000 / 8 && !fb::lx_hw_set_scanout(&b, 0x300008, false),
              "%s: scanout %x", g_where.c_str(), g_emu.vpr[3]);
    }
}

// Tiled levels: texels go to the vendor's 16 byte x 8 row tiles, small levels repeat in their padding
void test_tiles() {
    open_card();
    g_where = "tiles";
    for (const PipeFmt fmt : {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB5G6R5Unorm}) {
        const P::Texture t = make_texture(PipeTexTarget::k2D, 64, 4, fmt, 7, kTexAt);
        const uint32_t bpp = P::fmt_info(fmt).bytes;
        std::vector<uint8_t> px(64 * 4 * bpp);
        for (uint8_t& v : px) v = static_cast<uint8_t>(rnd(256));
        check(dev()->pipe_tex_write(dev(), t, 0, 0, 0, 0, 64, 4, px.data()), "write");
        uint32_t bad = 0;
        for (uint32_t y = 0; y < 8; ++y) // repeats of the 4 rows in the 8 row tiles
            for (uint32_t x = 0; x < 64; ++x) {
                const uint32_t off = (y / 8) * 8 * 64 * bpp + (x * bpp / 16) * 128 + (y % 8) * 16 + (x * bpp) % 16;
                bad += memcmp(&g_emu.vram[kTexAt + off], &px[((y % 4) * 64 + x) * bpp], bpp) != 0;
            }
        std::vector<uint8_t> back(px.size());
        check(!bad && dev()->pipe_tex_read(dev(), t, 0, 0, 0, 0, 64, 4, back.data()) && back == px, "format %u: %u texels in the wrong place", static_cast<uint32_t>(fmt), bad);
    }
}

// What the hardware has not is named
void test_notes() {
    open_card();
    const P::Texture tex = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 6, kTexAt);
    P::Texture npot = tex; // no place: the driver never reads it
    npot.target = PipeTexTarget::kRect, npot.width = npot.height = 24, npot.levels = 1;
    auto count = [] { return g_lx.triangles; };
    using F = abi::PipeBlendFactor;
    auto run = [&](const char* name, const P::Texture* t, auto&& set) { expect_note(name, t, count, set); };
    run("blend factor", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = s.blend[0].src_a = F::kConstColor; });
    run("blend equation", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kSubtract; });
    run("stencil", nullptr, [](P::State& s, P::Fixed&) { s.ds.stencil = true; });
    run("polygon stipple", nullptr, [](P::State& s, P::Fixed&) { s.rs.flags |= abi::kPipeRsPolyStipple; });
    run("logic operation", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].logic = true, s.blend[0].logic_op = abi::PipeLogicOp::kXor; });
    run("colour mask", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].color_mask = 5; });
    run("depth buffer format", nullptr, [](P::State& s, P::Fixed&) { s.ds.depth_test = true; });
    run("texture of this size or format", &npot, [](P::State&, P::Fixed&) {});
    run("texture environment", &tex, [](P::State&, P::Fixed& f) { classic_env(f.unit[0].env, kBlendEnv, 1), f.unit[0].env.constant[0] = 0.25f; });
    run("different wrap modes for s and t", &tex, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[1] = abi::PipeWrap::kClampToEdge; });
    run("different minification and magnification filters", &tex, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.min = abi::PipeFilter::kNearest; });
    run("texture level of detail bias", &tex, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.lod_bias = 1; });
    run("texture levels below 8 texels", &tex, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mip = abi::PipeMipFilter::kNearest; });
    run("GL_CLAMP with a linear filter", &tex, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = s.tex[1][0].samp.wrap[1] = abi::PipeWrap::kClamp; });
    printf("notes: %u states drawn in software\n", g_note_software);
}

// Many draws after a mode change, all through the vertex registers
void test_many() {
    open_card();
    g_where = "many";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt);
    Triangles tri;
    random_triangles(tri, 50, 0, *st, false, false, false);
    for (uint32_t i = 0; i < 20; ++i) {
        check(dev()->draw_tris(dev(), *st, tri.b), "draw");
        g_rig.finish();
    }
    check(g_lx.lockups == 0 && g_emu.triangles >= 1000, "%u lockups, %u primitives", static_cast<uint32_t>(g_lx.lockups), static_cast<uint32_t>(g_emu.triangles));
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_pll(), test_display(), test_tiles(), test_notes(), test_many();
    for (const bool c0720 : {true, false}) {
        open_card(c0720);
        test_upload(), test_levels(), test_2d(rounds), test_pictures(c0720 ? rounds : rounds / 3), test_max_lod();
    }
    printf("LYNX3D TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
