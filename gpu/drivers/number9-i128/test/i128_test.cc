// Host test of the Revolution IV driver: the display lists it sends to a model of the card give the picture the software
// pipe draws from the same state and triangles; mode setting, PLL and DDC against the registers; memory sizing, IBM RGB52x
// DACs, mode setting and 2D through the registers of the Revolution 3D, Imagine 128 and Imagine 128 Series 2
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/number9-i128/driver.cc"
#include "drivers/number9-i128/i128_display.cc"
#include "drivers/number9-i128/i128_2d.cc"
#include "drivers/number9-i128/i128_3d.cc"
namespace fb { using namespace i128; }
#include "drivers/number9-i128/test/emu.h"
#include "drivers/common/test/ddc_eeprom.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;

static emu::DdcSlave g_ddc; // the monitor on the DDC lines

namespace fb::i128 {
// the driver adds block offsets to the base address or to the offset
uint32_t r32(uintptr_t base, uintptr_t off) {
    off += base - g_i128.regs;
    if (off == kRbaseI + kIoMirror + kIoDdc) {
        const uint32_t v = g_emu.reg[off / 4] & ~(kDdcSdaIn | kDdcSclIn);
        return v | (g_ddc.line_sda() ? kDdcSdaIn : 0u) | (g_ddc.scl ? kDdcSclIn : 0u);
    }
    return g_emu.read(static_cast<uint32_t>(off));
}
void w32(uintptr_t base, uintptr_t off, uint32_t v) {
    off += base - g_i128.regs;
    if (off == kRbaseI + kIoMirror + kIoDdc) { // the outputs drive the lines in DDC2 mode
        const bool on = (v & kDdcMode) == kDdcMode2 && (g_emu.reg[(kRbaseI + kIoMirror + kIoSoftSw) / 4] & 3u) == 1;
        g_ddc.update(!on || (v & kDdcSclOut), !on || (v & kDdcSdaOut));
    }
    g_emu.write(static_cast<uint32_t>(off), v);
}
} // namespace fb::i128

namespace {

using fb::g_i128;

constexpr uint32_t kVram = 16u << 20;

void open_card() {
    g_emu = emu::Card{};
    g_emu.vram.assign(kVram, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    if (const char* e = getenv("I128_DBG")) { // scene,x,y
        static std::string scene;
        static int dx, dy;
        char buf[64];
        if (sscanf(e, "%63[^,],%d,%d", buf, &dx, &dy) == 3) scene = std::string("scene ") + buf;
        g_emu.dbg = [](int x, int y) { return x == dx && y == dy && g_where.size() >= scene.size() && g_where.compare(g_where.size() - scene.size(), scene.size(), scene) == 0; };
    }
    fb::I128Dev& d = g_i128;
    d = fb::I128Dev{};
    d.chip = fb::chip_for(abi::kPciDevNumber9I128T2r4);
    d.regs = 0x1000, d.vram = kVram, d.list_off = kVram - fb::kListBytes;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), d.base.vram_bytes = d.list_off;
    d.base.width = kW, d.base.height = kH, d.base.pitch = kW * 4, d.base.mode_missing = on_missing;
    d.base.depths = fb::kDepth8 | fb::kDepth15 | fb::kDepth16 | fb::kDepth32;
    d.base.hw_flush = fb::i128_flush, d.base.hw_wait_idle = fb::i128_wait_idle;
    fb::init_2d(d.base), fb::init_pipe(d.base);
    g_rig.name = "Revolution IV", g_rig.dev = &d.base, g_rig.vram = &g_emu.vram, g_rig.units = 1;
    g_rig.lod_clamps = g_rig.stipple4 = g_rig.persp_mip = false; // the LOD bias and mixed clamps in software
    // the colour and the specular colour are 8 bit each when added (GPLGPU de3d_texel_pipe.v, the model): the sum rounds twice
    g_rig.sum_steps = true;
    // the blender in the memory controller: (Cs Fs + Cd Fd) >> 8, no rounding (GPLGPU mc_dat16.v; mesa-remeber: ONE is 255/256)
    g_rig.blend_shift8 = true;
    // modulated alpha is (At Af + 128) >> 8 of the 8-bit filtered texel and colour (GPLGPU de3d_texel_pipe.v, the model)
    g_rig.modulate_shift8 = true;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | 1u << kBlendEnv;
    g_rig.depth_for = [](PipeFmt c) { return P::fmt_info(c).bytes == 4 ? PipeFmt::kZ24UnormS8Uint : PipeFmt::kZ16Unorm; };
    // trilinear filtering takes the blender: not with blending, alpha test or fog
    g_rig.scene = [](P::State& st, P::Fixed& f) {
        P::Sampler& s = st.tex[1][0].samp;
        const P::Blend& b = st.blend[0];
        const bool blend = b.enable && (b.src_rgb != abi::PipeBlendFactor::kOne || b.dst_rgb != abi::PipeBlendFactor::kZero);
        if (s.mip == abi::PipeMipFilter::kLinear && (blend || f.alpha_func != PipeCompare::kAlways || f.fog != abi::PipeFog::kOff)) s.mip = abi::PipeMipFilter::kNearest;
    };
    g_rig.caps = {}, d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.open = [] { open_card(); };
    g_rig.finish = [] {
        fb::i128_wait_idle(dev());
        check(!g_emu.busy && !g_i128.dead, "%s: engine not idle", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[160];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu lists, %lu list words, %lu fills, %lu blits, %lu TEX_INV, %lu register writes left out", n(g_emu.triangles),
                 n(g_emu.lists), n(g_emu.words), n(g_emu.fills), n(g_emu.blits), n(g_emu.invalidates), n(g_i128.reg_skips));
        return std::string(s);
    };
}

// The PLL settings for every clock are within 1 % and inside the VCO and reference ranges; from 25 to 27.25 MHz the ranges
// have none (the X driver's search has the same gap)
void test_pll() {
    uint32_t bad = 0, worst = 0;
    for (uint32_t khz = 25000; khz <= fb::kMaxClock; khz += 250) {
        uint32_t m, n, df, got;
        if (!fb::ibm52x::pair_pll(fb::kPllSilverHammer, khz, m, n, df, got)) {
            if (khz >= 27500 && ++bad < 5) printf("  no PLL settings for %u kHz\n", khz);
            continue;
        }
        const double vrf = 37500.0 / n / (df < 3 ? 2 : 1), vco = vrf * m, out = df < 2 ? vco / (4 >> df) : vco;
        worst = std::max(worst, static_cast<uint32_t>(std::fabs(out - khz) * 10000 / khz));
        bad += vrf < 1500 || vrf > 9000 || vco < 65000 || vco > 270000 || m < 65 || m > 128;
    }
    check(!bad && worst <= 100, "PLL: %u clocks without settings, largest error %u/10000", bad, worst);
}

// 1024x768 at 65 MHz: the low bytes of horizontal blanking (plus 256), front porch and sync
std::vector<uint8_t> edid_1024x768(uint8_t hbl = 64, uint8_t hfp = 24, uint8_t hs = 136) {
    std::vector<uint8_t> e(128);
    const uint8_t head[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x38, 0xa3, 0x01, 0x00, 0, 0, 0, 0, 1, 20, 1, 3, 0x0e, 30, 23, 0x78, 0x0a};
    memcpy(e.data(), head, sizeof(head));
    const uint8_t dtd[18] = {0x64, 0x19, 0x00, hbl, 0x41, 0x00, 0x26, 0x30, hfp, hs, 0x36, 0x00, 0x2c, 0x01, 0x11, 0x00, 0x00, 0x18};
    memcpy(&e[54], dtd, sizeof(dtd));
    for (int i = 72; i < 126; i += 18) e[i + 3] = 0x10; // empty descriptors
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}

// The EDID through the DDC lines, the mode from it at each depth: CRT registers, DAC pixel format, palette, scanout
void test_display() {
    open_card();
    g_where = "display";
    g_ddc = emu::DdcSlave{}, g_ddc.edid = edid_1024x768();
    check(fb::i128_display_init(&g_i128), "display init");
    check(g_i128.base.edid_len == 128 && !memcmp(g_i128.base.edid_data, g_ddc.edid.data(), 128), "EDID through DDC: %u bytes", static_cast<uint32_t>(g_i128.base.edid_len));
    fb::FbDev& b = g_i128.base;
    check(b.width == 1024 && b.height == 768 && b.bpp == 32, "preferred mode %ux%u %u bpp", b.width, b.height, b.bpp);
    for (const uint32_t depth : {8u, 15u, 16u, 32u}) {
        check(fb::i128_hw_set_mode(&b, 1024, 768, depth), "mode at depth %u", depth);
        const uint32_t cpp = fb::depth_bpp(depth) / 8, iclock = 64 / (cpp * 8);
        auto G = [](uint32_t r) { return g_emu.G(r); };
        check(b.depth() == depth && b.bpp == cpp * 8 && b.pitch == 1024 * cpp && b.fb_bytes == 1024u * 768 * cpp, "depth %u: screen format", depth);
        check(G(fb::kCrtHac) == 1024 / iclock && G(fb::kCrtHbl) == 320 / iclock && G(fb::kCrtHfp) == 24 / iclock && G(fb::kCrtHs) == 136 / iclock, "depth %u: horizontal timing", depth);
        check(G(fb::kCrtVac) == 768 && G(fb::kCrtVbl) == 38 && G(fb::kCrtVfp) == 3 && G(fb::kCrtVs) == 6 && G(fb::kDbPtch) == 1024 * cpp, "depth %u: vertical timing", depth);
        const uint32_t pf = g_emu.dac[fb::ibm52x::kPixFmt] & 7, sub = depth == 32 ? g_emu.dac[fb::ibm52x::k32bpp] : depth == 8 ? g_emu.dac[fb::ibm52x::k8bpp] : g_emu.dac[fb::ibm52x::k16bpp];
        check(pf == (depth == 32 ? 6u : depth == 8 ? 3u : 4u) && sub == (depth == 32 ? 3u : depth == 8 ? 0u : depth == 15 ? 0xc5u : 0xc7u), "depth %u: DAC pixel format %x %x", depth, pf, sub);
        uint32_t pal_bad = 0;
        for (uint32_t i = 0; i < 256; ++i) pal_bad += g_emu.palette[i] != (depth == 8 ? fb::rgb332_palette(i) : i * 0x010101u);
        check(!pal_bad, "depth %u: %u palette entries", depth, pal_bad);
        uint32_t m, n, df, got;
        check(fb::ibm52x::pair_pll(fb::kPllSilverHammer, 65000, m, n, df, got) && (g_emu.dac[fb::ibm52x::pair_m(2)] & 0x3f) == (m & 0x3f) && g_emu.dac[fb::ibm52x::pair_n(2)] == n, "depth %u: pixel PLL", depth);
        // the 2D hooks take the screen's pixel size
        const uint32_t px = depth == 8 ? 0x5a : depth == 32 ? 0x123456 : 0x7bcd;
        check(b.hw_fill_rect(&b, 4096, 1024, 3, 2, 5, 4, px), "depth %u: fill", depth);
        fb::i128_wait_idle(&b);
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 12; ++x) {
                uint32_t v = 0;
                memcpy(&v, &g_emu.vram[4096 + (y * 1024 + x) * cpp], cpp);
                wrong += v != (x >= 3 && x < 8 && y >= 2 && y < 6 ? px : 0u);
            }
        check(!wrong, "depth %u: %u pixels of a fill", depth, wrong);
        std::fill(g_emu.vram.begin(), g_emu.vram.begin() + (1 << 20), 0);
    }
    check(!fb::i128_hw_set_mode(&b, 1024, 768, 24) && b.depth() == 32, "no packed 24 bit pixels");
    check(fb::i128_hw_set_scanout(&b, 0x300000, false) && g_emu.G(fb::kDbAdr) == 0x300000 && !fb::i128_hw_set_scanout(&b, 0x300008, false), "scanout address");
}

// What the hardware has not is named
void test_notes() {
    open_card();
    const P::Texture tex = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt);
    auto run = [&](const char* name, bool t, auto&& set) { expect_note(name, t ? &tex : nullptr, [] { return g_emu.triangles; }, set); };
    run("blend factor", false, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = s.blend[0].src_a = abi::PipeBlendFactor::kConstColor; });
    run("blend equation", false, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kSubtract; });
    run("separate alpha blending", false, [](P::State& s, P::Fixed&) { s.blend[0].src_a = abi::PipeBlendFactor::kZero; });
    run("stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true; });
    run("colour mask", false, [](P::State& s, P::Fixed&) { s.blend[0].color_mask = 5; });
    run("polygon stipple", false, [](P::State& s, P::Fixed&) { s.rs.flags |= abi::kPipeRsPolyStipple; });
    run("texture environment", true, [](P::State&, P::Fixed& f) { classic_env(f.unit[0].env, kBlendEnv, 1); });
    run("edge and border clamps of one texture", true, [](P::State& s, P::Fixed&) {
        s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClampToEdge, s.tex[1][0].samp.wrap[1] = abi::PipeWrap::kClampToBorder;
    });
    run("depth buffer of another size than the colour pixels", false, [](P::State& s, P::Fixed&) { s.zs = window(PipeFmt::kZ16Unorm, kDepthAt), s.ds.depth_test = true; });
    printf("notes: %u states drawn in software\n", g_note_software);
}

// A list that would end in a triangle keeps FLOW PRV set: the driver ends it with a command
void test_list_end() {
    open_card();
    g_where = "list end";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt);
    Triangles tri;
    random_triangles(tri, 3, 0, *st, false, false, false);
    for (uint32_t i = 0; i < 20; ++i) {
        check(dev()->draw_tris(dev(), *st, tri.b), "draw");
        g_rig.finish();
    }
    check(!g_emu.prv && g_i128.lockups == 0, "FLOW PRV after the last list: %u lockups", static_cast<uint32_t>(g_i128.lockups));
}

// --- Revolution 3D (T2R) ---

constexpr uint32_t kT2rVram = 8u << 20;

// A T2R board: the IBM RGB526 answers 2 at its id index, the 2D registers hold what the BIOS left
void open_t2r(bool wram, uint32_t vram = kT2rVram) {
    g_emu = emu::Card{};
    g_emu.series = 3, g_emu.wram = wram, g_emu.sgram = !wram;
    g_emu.vram.assign(vram, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.dac[fb::ibm52x::kId] = fb::ibm52x::kId52x;
    for (const uint32_t r : {fb::kDePge, fb::kDeMsrc, fb::kDeWkey, fb::kRmsk, fb::kXy4}) g_emu.D(r) = 0x5a5a0001u;
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    fb::I128Dev& d = g_i128;
    d = fb::I128Dev{};
    d.chip = fb::chip_for(abi::kPciDevNumber9I128T2r), d.mem = wram ? fb::Mem::kWram : fb::Mem::kSgram, d.direct = true, d.dac = fb::Dac::kIbm526;
    d.regs = 0x1000, d.vram = vram, d.list_off = vram;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), d.base.vram_bytes = d.list_off;
    d.base.width = kW, d.base.height = kH, d.base.pitch = kW * 4, d.base.mode_missing = on_missing;
    d.base.depths = fb::kDepth8 | fb::kDepth15 | fb::kDepth16 | fb::kDepth32;
    d.base.hw_flush = fb::i128_flush, d.base.hw_wait_idle = fb::i128_wait_idle;
    fb::engine_init_2d(&d);
    fb::init_2d(d.base);
    g_rig.name = wram ? "Revolution 3D WRAM" : "Revolution 3D SGRAM", g_rig.dev = &d.base, g_rig.vram = &g_emu.vram;
    g_rig.open = [wram] { open_t2r(wram); };
    g_rig.finish = [] {
        fb::i128_wait_idle(dev());
        check(!g_emu.busy && !g_emu.pipe && !g_i128.dead, "%s: engine not idle", g_where.c_str());
    };
}

// Clocks without settings within 1 % in the IBM RGB526 ranges, printed as ranges
void test_pll_ibm526() {
    uint32_t bad = 0, worst = 0, first_ok = 0, gaps = 0;
    for (uint32_t khz = 25000, from = 0; khz <= fb::kMaxClockIbm526 + 250; khz += 250) {
        uint32_t m, n, df, got;
        const bool ok = khz <= fb::kMaxClockIbm526 && fb::ibm52x::pair_pll(fb::kPllIbm526, khz, m, n, df, got);
        if (!ok && khz <= fb::kMaxClockIbm526) {
            if (!from) from = khz;
            continue;
        }
        if (from && khz <= fb::kMaxClockIbm526 + 250) printf("  IBM RGB526: no PLL settings from %u to %u kHz\n", from, khz - 250), ++gaps;
        from = 0;
        if (!ok) continue;
        if (!first_ok) first_ok = khz;
        const double vrf = 25175.0 / n / (df < 3 ? 2 : 1), vco = vrf * m, out = df < 2 ? vco / (4 >> df) : vco;
        worst = std::max(worst, static_cast<uint32_t>(std::fabs(out - khz) * 10000 / khz));
        bad += vrf < 1500 || vrf > 3380 || vco < 65000 || vco > 220000 || m < 65 || m > 128;
    }
    check(!bad && worst <= 100 && first_ok, "IBM RGB526 PLL: %u settings out of range, largest error %u/10000", bad, worst);
    printf("IBM RGB526 PLL: settings from %u kHz, %u gaps\n", first_ok, gaps);
}

// Memory by the subsystem id or, without a known one, CONFIG1 and ID; the type by CONFIG2
void test_t2r_memory() {
    open_t2r(false);
    g_where = "T2R memory";
    fb::I128Dev& d = g_i128;
    auto io = [](uint32_t off) -> uint32_t& { return g_emu.reg[(fb::kRbaseI + fb::kIoMirror + off) / 4]; };
    static constexpr uint32_t kMb[8] = {4, 8, 12, 20, 8, 12, 16, 24};
    for (uint32_t sub = 0; sub < 16; ++sub) {
        io(fb::kIoConfig2) = sub & 1 ? 2u : 4u;
        check(fb::size_memory(&d, sub, 64u << 20) && d.vram == kMb[sub & 7] << 20 && (d.mem == fb::Mem::kSgram) == ((sub & 1) != 0),
              "subsystem %x: %u bytes", sub, d.vram);
    }
    for (uint32_t k = 0; k < 4; ++k) {
        io(fb::kIoConfig1) = k & 1 ? fb::kC1Bus128 : 0u, io(fb::kIoId) = k & 2 ? fb::kIdBanks2 : 0u;
        check(fb::size_memory(&d, 0x10, 64u << 20) && d.vram == (2u << 20 << (k & 1) << (k >> 1)), "unknown subsystem, CONFIG1/ID %u: %u bytes", k, d.vram);
    }
    check(fb::size_memory(&d, 0x07, 16u << 20) && d.vram == 16u << 20, "memory limited by BAR 0");
}

// The IBM RGB526 by its id; a TI TVP3025 is named and refused
void test_t2r_dac() {
    open_t2r(false);
    g_where = "T2R DAC";
    check(fb::dac_detect(&g_i128), "IBM RGB526 found");
    g_emu.dac[fb::ibm52x::kId] = 0;
    check(!fb::dac_detect(&g_i128), "no DAC with another id");
    g_emu.ti_dac = true;
    check(!fb::dac_detect(&g_i128), "TI TVP3025 refused");
    g_i128.chip = fb::chip_for(abi::kPciDevNumber9I128T2r4);
    check(fb::dac_detect(&g_i128), "SilverHammer without a probe");
}

// Blanking, front porch and sync of no whole transfers: truncated as the X driver does (i128init.c:413-416); before
// 479dac2d1 such modes were refused at the pixel sizes they do not divide
void test_odd_blanking(bool t2r) {
    if (t2r) open_t2r(false);
    else open_card();
    g_where = t2r ? "Revolution 3D SGRAM" : "Revolution IV";
    g_ddc = emu::DdcSlave{}, g_ddc.edid = edid_1024x768(66, 20, 130); // 322, 20, 130 pixels
    fb::FbDev& b = g_i128.base;
    check(fb::i128_display_init(&g_i128), "%s: init, odd blanking", g_where.c_str());
    std::string row;
    for (const uint32_t depth : {8u, 16u, 32u}) {
        const uint32_t cpp = depth / 8, iclock = (t2r ? 32 : 64) / depth;
        auto G = [](uint32_t r) { return g_emu.G(r); };
        check(fb::i128_hw_set_mode(&b, 1024, 768, depth) && G(fb::kCrtHac) == 1024 / iclock && G(fb::kCrtHbl) == 322 / iclock &&
                  G(fb::kCrtHfp) == 20 / iclock && G(fb::kCrtHs) == 130 / iclock && b.pitch == 1024 * cpp,
              "%s %u: blanking 322, front porch 20, sync 130 in %u pixel transfers", g_where.c_str(), depth, iclock);
        char t[64];
        snprintf(t, sizeof(t), " %u bpp %u/%u/%u/%u", depth, G(fb::kCrtHac), G(fb::kCrtHbl), G(fb::kCrtHfp), G(fb::kCrtHs));
        row += t;
    }
    printf("%-20s blanking 322/20/130, transfers active/blanking/porch/sync:%s\n", g_where.c_str(), row.c_str());
}

// Mode setting with the IBM RGB526 as xf86-video-i128 programs it for SGRAM and WRAM boards
void test_t2r_display(bool wram) {
    open_t2r(wram);
    g_where = wram ? "T2R display WRAM" : "T2R display SGRAM";
    g_ddc = emu::DdcSlave{}, g_ddc.edid = edid_1024x768();
    fb::FbDev& b = g_i128.base;
    check(fb::i128_display_init(&g_i128), "%s: init", g_where.c_str());
    check(b.width == 1024 && b.height == 768 && b.bpp == 32, "%s: preferred mode %ux%u %u bpp", g_where.c_str(), b.width, b.height, b.bpp);
    auto io = [](uint32_t off) { return g_emu.reg[(fb::kRbaseI + fb::kIoMirror + off) / 4]; };
    auto G = [](uint32_t r) { return g_emu.G(r); };
    for (const uint32_t depth : {8u, 15u, 16u, 32u}) {
        g_emu.sgram_writes = 0;
        check(fb::i128_hw_set_mode(&b, 1024, 768, depth), "%s: mode at depth %u", g_where.c_str(), depth);
        const uint32_t cpp = fb::depth_bpp(depth) / 8, iclock = (wram ? 64 : 32) / (cpp * 8);
        check(b.pitch == 1024 * cpp && G(fb::kDbPtch) == 1024 * cpp, "%s %u: pitch", g_where.c_str(), depth);
        check(G(fb::kCrtHac) == 1024 / iclock && G(fb::kCrtHbl) == 320 / iclock && G(fb::kCrtHfp) == 24 / iclock && G(fb::kCrtHs) == 136 / iclock,
              "%s %u: horizontal timing in %u pixel transfers", g_where.c_str(), depth, iclock);
        check(G(fb::kCrt1Con) == 0x170u && G(fb::kCrt2Con) == (wram ? 0x00040100u : 0x20000100u), "%s %u: CRT_1CON %x CRT_2CON %x", g_where.c_str(), depth, G(fb::kCrt1Con), G(fb::kCrt2Con));
        check(((io(fb::kIoConfig2) & fb::kC2NotSgram) != 0) == wram, "%s %u: CONFIG2 %x", g_where.c_str(), depth, io(fb::kIoConfig2));
        check(wram ? !g_emu.sgram_writes : g_emu.sgram_writes == 4 && io(fb::kIoSgram) == 0xa1089030u, "%s %u: SGRAM setup %x", g_where.c_str(), depth, io(fb::kIoSgram));
        check(g_emu.reg[(fb::kRbaseW + fb::kMw0Sz) / 4] == 0xb, "%s %u: MW0_SZ of 8 MB", g_where.c_str(), depth);
        const uint32_t* dac = g_emu.dac;
        const uint32_t misc2 = !wram && depth > 16 ? 0x07u : 0x47u;
        check((dac[fb::ibm52x::kMisc1] & 0x23u) == (wram ? 0x21u : 0x20u) && dac[fb::ibm52x::kMisc2] == misc2, "%s %u: DAC MISC1 %x MISC2 %x", g_where.c_str(), depth, dac[fb::ibm52x::kMisc1], dac[fb::ibm52x::kMisc2]);
        check(dac[fb::ibm52x::kSysRefDiv] == (wram ? 0x08u : 0x09u) && dac[fb::ibm52x::kSysVcoDiv] == (wram ? 0x41u : 0x83u), "%s %u: memory clock", g_where.c_str(), depth);
        check(!dac[fb::ibm52x::kF0] && !dac[fb::ibm52x::kF0 + 3], "%s %u: VGA clock pairs left to the BIOS", g_where.c_str(), depth);
        const uint32_t pf = dac[fb::ibm52x::kPixFmt] & 7;
        check(pf == (depth == 32 ? 6u : depth == 8 ? 3u : 4u), "%s %u: pixel format %x", g_where.c_str(), depth, pf);
        uint32_t m, n, df, got;
        check(fb::ibm52x::pair_pll(fb::kPllIbm526, 65000, m, n, df, got) && dac[fb::ibm52x::pair_m(2)] == (df << 6 | (m & 0x3f)) && dac[fb::ibm52x::pair_n(2)] == n, "%s %u: pixel PLL", g_where.c_str(), depth);
        const uint32_t px = depth == 8 ? 0x5a : depth == 32 ? 0x123456 : 0x7bcd;
        check(b.hw_fill_rect(&b, 4096, 1024, 3, 2, 5, 4, px), "%s %u: fill", g_where.c_str(), depth);
        fb::i128_wait_idle(&b);
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 12; ++x) {
                uint32_t v = 0;
                memcpy(&v, &g_emu.vram[4096 + (y * 1024 + x) * cpp], cpp);
                wrong += v != (x >= 3 && x < 8 && y >= 2 && y < 6 ? px : 0u);
            }
        check(!wrong, "%s %u: %u pixels of a fill", g_where.c_str(), depth, wrong);
        std::fill(g_emu.vram.begin(), g_emu.vram.begin() + (1 << 20), 0);
    }
    check(!fb::i128_hw_set_mode(&b, 2560, 1024, 16), "%s: no pitch above 2048 pixels", g_where.c_str());
    fb::i128::g_edid.valid = false;
    // WRAM above 4 MB: a scanout that crosses 4 MB has a row start there
    check(fb::i128_hw_set_mode(&b, 1280, 1024, 32) != wram, "%s: 1280x1024 at 32 bpp across 4 MB", g_where.c_str());
    check(fb::i128_hw_set_mode(&b, 1024, 768, 32), "%s: 1024x768", g_where.c_str());
    check(fb::i128_hw_set_scanout(&b, 0x300000, false) && fb::i128_hw_set_scanout(&b, 0x300010, false) != wram, "%s: scanout across 4 MB", g_where.c_str());
}

// Copies right in their own rows, at every pixel size: memmove; the T2R without right to left BITBLT
void test_overlap(uint32_t rounds, const char* where) {
    g_where = where;
    uint32_t bad = 0;
    for (uint32_t i = 0; i < rounds; ++i) {
        const uint32_t cpp = 1u << rnd(3), pitch = 16 * (8 + rnd(100)), w = 1 + rnd(pitch / cpp - 1), h = 1 + rnd(40);
        const uint32_t sx = rnd(pitch / cpp - w + 1), dx = std::min(sx + 1 + rnd(w + 4), pitch / cpp - w), y = rnd(20);
        if (dx <= sx) continue;
        const fb::Target2d t{0x10000u, pitch, cpp};
        for (uint32_t k = 0; k < pitch * 64; ++k) g_emu.vram[t.off + k] = static_cast<uint8_t>(rnd(256));
        std::vector<uint8_t> want(g_emu.vram.begin(), g_emu.vram.end());
        for (uint32_t r = 0; r < h; ++r) memmove(&want[t.off + (y + r) * pitch + dx * cpp], &want[t.off + (y + r) * pitch + sx * cpp], w * cpp);
        const bool ok = fb::copy_2d(&g_i128, t, dx, y, t, sx, y, w, h);
        fb::i128_wait_idle(dev());
        bad += !ok || !std::equal(want.begin(), want.end(), g_emu.vram.begin());
    }
    check(!bad, "%u of %u overlapping copies", bad, rounds);
    printf("%s: %lu blits\n", where, static_cast<unsigned long>(g_emu.blits));
}

void test_t2r(uint32_t rounds) {
    test_pll_ibm526(), test_t2r_memory(), test_t2r_dac(), test_t2r_display(false), test_t2r_display(true), test_odd_blanking(true);
    open_t2r(false), test_overlap(rounds, "T2R overlapping copies");
    for (const bool wram : {false, true}) {
        open_t2r(wram);
        test_2d(rounds);
        printf("%-20s 2D: %lu fills, %lu blits\n", g_rig.name.c_str(), static_cast<unsigned long>(g_emu.fills), static_cast<unsigned long>(g_emu.blits));
    }
}

// --- Imagine 128 and Imagine 128 Series 2 ---

struct I128Board {
    const char* name;
    uint8_t series;
    fb::Mem mem;
    bool banks2;     // ID bit 10: two memory banks and an IBM RGB528
    uint32_t id_rev; // ID bits 2:0, 0: no VGA_CTL
};
constexpr I128Board kI128Boards[] = {
    {"Imagine 128", 1, fb::Mem::kVram, true, 1},
    {"Imagine 128-II VRAM", 2, fb::Mem::kVram, false, 0},
    {"Imagine 128-II DRAM", 2, fb::Mem::kDram, true, 2},
};
constexpr uint32_t kI128Vram = 8u << 20;

uint32_t& io_reg(uint32_t off) { return g_emu.reg[(fb::kRbaseI + fb::kIoMirror + off) / 4]; }

// A board with an IBM DAC, the 2D registers hold what the BIOS left
void open_i128(const I128Board& bd, uint32_t vram = kI128Vram) {
    g_emu = emu::Card{};
    g_emu.series = bd.series, g_emu.sgram = false;
    g_emu.vram.assign(vram, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.dac[fb::ibm52x::kId] = fb::ibm52x::kId52x;
    io_reg(fb::kIoId) = (bd.banks2 ? fb::kIdBanks2 : 0u) | bd.id_rev;
    for (const uint32_t r : {fb::kDePge, fb::kDeMsrc, fb::kDeWkey, fb::kRmsk, fb::kXy4}) g_emu.D(r) = 0x5a5a0001u;
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    fb::I128Dev& d = g_i128;
    d = fb::I128Dev{};
    d.chip = fb::chip_for(bd.series == 1 ? abi::kPciDevNumber9I128 : abi::kPciDevNumber9I128_2), d.mem = bd.mem, d.direct = true;
    d.regs = 0x1000, d.vram = vram, d.list_off = vram;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), d.base.vram_bytes = d.list_off;
    d.base.width = kW, d.base.height = kH, d.base.pitch = kW * 4, d.base.mode_missing = on_missing;
    d.base.depths = fb::kDepth8 | fb::kDepth15 | fb::kDepth16 | fb::kDepth32;
    d.base.hw_flush = fb::i128_flush, d.base.hw_wait_idle = fb::i128_wait_idle;
    check(fb::dac_detect(&d), "%s: IBM DAC", bd.name);
    fb::engine_init_2d(&d);
    fb::init_2d(d.base);
    fb::i128::g_edid.valid = false;
    g_rig.name = bd.name, g_rig.dev = &d.base, g_rig.vram = &g_emu.vram;
    g_rig.open = [bd] { open_i128(bd); };
    g_rig.finish = [] {
        fb::i128_wait_idle(dev());
        check(!g_emu.busy && !g_emu.pipe && !g_i128.dead, "%s: engine not idle", g_where.c_str());
    };
}

// VRAM from CONFIG1 and ID on both series; DRAM on series 2 with subsystem 8 and I/O and memory decoding on; the clock limit
void test_i128_memory() {
    open_i128(kI128Boards[0]);
    g_where = "Imagine 128 memory";
    fb::I128Dev& d = g_i128;
    for (const uint32_t series : {1u, 2u}) {
        d.chip = fb::chip_for(series == 1 ? abi::kPciDevNumber9I128 : abi::kPciDevNumber9I128_2);
        for (uint32_t k = 0; k < 4; ++k) {
            io_reg(fb::kIoConfig1) = k & 1 ? fb::kC1Bus128 : 0u, io_reg(fb::kIoId) = k & 2 ? fb::kIdBanks2 : 0u;
            check(fb::size_memory(&d, 0x08, 64u << 20, series == 1 ? 3 : 1) && d.vram == (2u << 20 << (k & 1) << (k >> 1)) && d.mem == fb::Mem::kVram,
                  "series %u, CONFIG1/ID %u: %u bytes VRAM", series, k, d.vram);
        }
    }
    check(fb::size_memory(&d, 0x08, 64u << 20, 3) && d.mem == fb::Mem::kDram, "series 2 DRAM board");
    check(fb::size_memory(&d, 0x00, 64u << 20, 3) && d.mem == fb::Mem::kVram, "series 2 with another subsystem: VRAM");
    check(fb::max_clock(&d) == 220000, "series 2: 220 MHz");
    d.chip = fb::chip_for(abi::kPciDevNumber9I128);
    d.vram = 4u << 20;
    check(fb::max_clock(&d) == 175000, "Imagine 128 with 4 MB: 175 MHz");
    d.vram = 8u << 20;
    check(fb::max_clock(&d) == 220000, "Imagine 128 with 8 MB: 220 MHz");
}

// IBM RGB528 with two banks; else a TI TVP3025 (series 1, refused) or an IBM RGB526 (series 2)
void test_i128_dac() {
    open_i128(kI128Boards[0]);
    g_where = "Imagine 128 DAC";
    fb::I128Dev& d = g_i128;
    check(d.dac == fb::Dac::kIbm528, "Imagine 128 with two banks: IBM RGB528");
    io_reg(fb::kIoId) = 0;
    g_emu.ti_dac = true;
    check(!fb::dac_detect(&d) && d.dac == fb::Dac::kTi3025, "Imagine 128 with a TI TVP3025 refused");
    g_emu.ti_dac = false;
    check(!fb::dac_detect(&d), "Imagine 128 without a TI TVP3025 refused");
    d.chip = fb::chip_for(abi::kPciDevNumber9I128_2);
    check(fb::dac_detect(&d) && d.dac == fb::Dac::kIbm526, "series 2 with one bank: IBM RGB526");
    io_reg(fb::kIoId) = fb::kIdBanks2;
    check(fb::dac_detect(&d) && d.dac == fb::Dac::kIbm528, "series 2 with two banks: IBM RGB528");
    g_emu.dac[fb::ibm52x::kId] = 0;
    check(!fb::dac_detect(&d), "series 2 without an IBM DAC refused");
}

// Mode setting as xf86-video-i128 programs these boards; series 1 has no DDC
void test_i128_display(const I128Board& bd) {
    open_i128(bd);
    g_where = std::string(bd.name) + " display";
    const char* w = g_where.c_str();
    fb::I128Dev& d = g_i128;
    fb::FbDev& b = d.base;
    g_ddc = emu::DdcSlave{}, g_ddc.edid = edid_1024x768();
    check(fb::i128_display_init(&d), "%s: init", w);
    check(bd.series == 1 ? !b.edid_len : b.edid_len == 128, "%s: EDID %u bytes", w, static_cast<uint32_t>(b.edid_len));
    check(b.width == 1024 && b.height == 768 && b.bpp == 32, "%s: first mode %ux%u %u bpp", w, b.width, b.height, b.bpp);
    const bool ibm528 = d.dac == fb::Dac::kIbm528, dram = bd.mem == fb::Mem::kDram;
    auto G = [](uint32_t r) { return g_emu.G(r); };
    for (const uint32_t depth : {8u, 15u, 16u, 32u}) {
        check(fb::i128_hw_set_mode(&b, 1024, 768, depth), "%s: mode at depth %u", w, depth);
        fb::modes::ModeTiming m;
        check(fb::modes::mode_pick(fb::i128::g_edid.valid ? &fb::i128::g_edid : nullptr, 1024, 768, fb::max_clock(&d), m), "%s: timing", w);
        const uint32_t cpp = fb::depth_bpp(depth) / 8, iclock = (ibm528 ? 128 : dram ? 32 : 64) / (cpp * 8);
        check(b.pitch == 1024 * cpp && G(fb::kDbPtch) == 1024 * cpp, "%s %u: pitch", w, depth);
        check(G(fb::kCrtHac) == 1024 / iclock && G(fb::kCrtHbl) == (m.htotal - 1024u) / iclock && G(fb::kCrtHfp) == (m.hsync_start - 1024u) / iclock &&
                  G(fb::kCrtHs) == static_cast<uint32_t>(m.hsync_end - m.hsync_start) / iclock,
              "%s %u: horizontal timing in %u pixel transfers", w, depth, iclock);
        check(G(fb::kCrt1Con) == 0x70u && G(fb::kCrt2Con) == (dram ? 0x20000100u : 0x00040101u), "%s %u: CRT_1CON %x CRT_2CON %x", w, depth, G(fb::kCrt1Con), G(fb::kCrt2Con));
        check(io_reg(fb::kIoConfig2) & fb::kC2NotSgram, "%s %u: CONFIG2 %x", w, depth, io_reg(fb::kIoConfig2));
        check(!g_emu.sgram_writes && g_emu.reg[(fb::kRbaseW + fb::kMw0Sz) / 4] == 0xb, "%s %u: no SGRAM setup, MW0_SZ of 8 MB", w, depth);
        check(((io_reg(fb::kIoVgaCtl) & 0xffu) == 0x82u) == (bd.id_rev != 0), "%s %u: VGA_CTL %x", w, depth, io_reg(fb::kIoVgaCtl));
        const uint32_t* dac = g_emu.dac;
        const uint32_t misc1 = 0x20u | (dram ? 0u : ibm528 ? 3u : 1u), misc2 = dram && depth > 16 ? 0x07u : 0x47u;
        check((dac[fb::ibm52x::kMisc1] & 0x23u) == misc1 && dac[fb::ibm52x::kMisc2] == misc2 && dac[fb::ibm52x::kDacOp] == (ibm528 ? 2u : 0u),
              "%s %u: DAC MISC1 %x MISC2 %x DAC_OP %x", w, depth, dac[fb::ibm52x::kMisc1], dac[fb::ibm52x::kMisc2], dac[fb::ibm52x::kDacOp]);
        check(ibm528 ? !dac[fb::ibm52x::kSysRefDiv] && !dac[fb::ibm52x::kSysVcoDiv] : dac[fb::ibm52x::kSysRefDiv] == 0x08u && dac[fb::ibm52x::kSysVcoDiv] == 0x41u,
              "%s %u: memory clock %x %x", w, depth, dac[fb::ibm52x::kSysRefDiv], dac[fb::ibm52x::kSysVcoDiv]);
        uint32_t pm, pn, df, got;
        check(fb::ibm52x::pair_pll(fb::kPllIbm526, m.clock, pm, pn, df, got) && dac[fb::ibm52x::pair_m(2)] == (df << 6 | (pm & 0x3f)) && dac[fb::ibm52x::pair_n(2)] == pn, "%s %u: pixel PLL", w, depth);
        const uint32_t px = depth == 8 ? 0x5a : depth == 32 ? 0x123456 : 0x7bcd;
        check(b.hw_fill_rect(&b, 4096, 1024, 3, 2, 5, 4, px), "%s %u: fill", w, depth);
        fb::i128_wait_idle(&b);
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 12; ++x) {
                uint32_t v = 0;
                memcpy(&v, &g_emu.vram[4096 + (y * 1024 + x) * cpp], cpp);
                wrong += v != (x >= 3 && x < 8 && y >= 2 && y < 6 ? px : 0u);
            }
        check(!wrong, "%s %u: %u pixels of a fill", w, depth, wrong);
        std::fill(g_emu.vram.begin(), g_emu.vram.begin() + (1 << 20), 0);
    }
    if (dram) return;
    fb::i128::g_edid.valid = false;
    // VRAM: split transfers for rows of no power of two; above 4 MB a scanout across 4 MB has a row start there
    check(fb::i128_hw_set_mode(&b, 800, 600, 16) && G(fb::kCrt2Con) == 0x01040101u, "%s: 800 pixel rows split, CRT_2CON %x", w, G(fb::kCrt2Con));
    check(!fb::i128_hw_set_mode(&b, 1280, 1024, 32) && fb::i128_hw_set_mode(&b, 1280, 1024, 16), "%s: 1280x1024 at 32 bpp across 4 MB", w);
    open_i128(bd, 2u << 20);
    check(fb::i128_hw_set_mode(&b, 800, 600, 16) && G(fb::kCrt2Con) == 0x01040103u && g_emu.reg[(fb::kRbaseW + fb::kMw0Sz) / 4] == 9,
          "%s: 2 MB, CRT_2CON %x", w, G(fb::kCrt2Con));
}

// Fills and copies at the widths the Imagine 128 BITBLT cannot do, in both directions and overlapping in a row: memmove
void test_i128_widths() {
    open_i128(kI128Boards[0]);
    g_where = "Imagine 128 BITBLT widths";
    uint32_t bad = 0, n = 0;
    for (const uint32_t cpp : {1u, 2u, 4u})
        for (uint32_t bytes = 92; bytes <= 136; bytes += cpp) {
            const uint32_t pw = bytes / cpp, pitch = 2048;
            const fb::Target2d t{0x20000u, pitch, cpp};
            for (const int shift : {0, -5, 7, 0x41}) {
                for (uint32_t k = 0; k < pitch * 48; ++k) g_emu.vram[t.off + k] = static_cast<uint8_t>(rnd(256));
                std::vector<uint8_t> want(g_emu.vram.begin(), g_emu.vram.end());
                const uint32_t sx = 80, dx = static_cast<uint32_t>(static_cast<int>(sx) + shift), sy = 3, dy = shift ? 3 : 20, h = 9;
                bool ok;
                if (!shift) {
                    const uint32_t v = 0x89abcdefu & (cpp == 4 ? ~0u : (1u << 8 * cpp) - 1);
                    for (uint32_t r = 0; r < h; ++r)
                        for (uint32_t i = 0; i < pw; ++i) memcpy(&want[t.off + (sy + r) * pitch + (sx + i) * cpp], &v, cpp);
                    ok = fb::fill_2d(&g_i128, t, sx, sy, pw, h, v, ~0u);
                } else {
                    for (uint32_t r = 0; r < h; ++r) memmove(&want[t.off + (dy + r) * pitch + dx * cpp], &want[t.off + (sy + r) * pitch + sx * cpp], pw * cpp);
                    ok = fb::copy_2d(&g_i128, t, dx, dy, t, sx, sy, pw, h);
                }
                fb::i128_wait_idle(dev());
                bad += !ok || !std::equal(want.begin(), want.end(), g_emu.vram.begin()), ++n;
            }
        }
    check(!bad, "%u of %u fills and copies at Imagine 128 BITBLT widths", bad, n);
}

void test_i128(uint32_t rounds) {
    test_i128_memory(), test_i128_dac();
    for (const I128Board& bd : kI128Boards) test_i128_display(bd);
    test_i128_widths();
    for (const I128Board& bd : kI128Boards) {
        open_i128(bd);
        test_overlap(rounds, (std::string(bd.name) + " overlapping copies").c_str());
        open_i128(bd);
        test_2d(rounds);
        printf("%-20s 2D: %lu fills, %lu blits\n", g_rig.name.c_str(), static_cast<unsigned long>(g_emu.fills), static_cast<unsigned long>(g_emu.blits));
    }
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_pll(), test_display(), test_odd_blanking(false), test_notes(), test_list_end();
    open_card();
    test_upload(), test_levels(), test_2d(rounds), test_render_to_texture(rounds), test_pictures(rounds), test_max_lod();
    if (!getenv("FIXED_SCENE")) test_t2r(rounds), test_i128(rounds);
    printf("I128 TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
