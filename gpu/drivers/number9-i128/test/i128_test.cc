// Host test of the Revolution IV driver: the display lists it sends to a model of the card give the picture the software
// pipe draws from the same state and triangles; mode setting, PLL and DDC against the registers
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
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;

// The monitor on the DDC lines: an EEPROM at 0x50 with the EDID
struct DdcSlave {
    std::vector<uint8_t> edid;
    bool scl = true, sda = true, out = true, ack = false, master_ack = false;
    enum { kIdle, kAddr, kOffset, kRead } mode = kIdle;
    uint32_t bit = 0, byte = 0, offset = 0;
    bool line_sda() const { return sda && out; }
    void update(bool nscl, bool nsda) {
        if (scl && nscl && sda != nsda) { // start or stop
            mode = nsda ? kIdle : kAddr, bit = byte = 0, out = true, ack = false;
        } else if (!scl && nscl) { // rising: data is valid
            if (ack && mode == kRead) master_ack = !(nsda && out);
            else if (!ack && (mode == kAddr || mode == kOffset)) byte = byte << 1 | nsda, ++bit;
        } else if (scl && !nscl && mode != kIdle) { // falling: the next bit
            if (ack) {
                ack = false, out = true;
                if (mode == kAddr) {
                    mode = byte >> 1 != 0x50 ? kIdle : byte & 1 ? kRead : kOffset;
                    if (mode == kRead) load();
                } else if (mode == kOffset) {
                    offset = byte;
                } else if (master_ack) {
                    ++offset, load();
                } else {
                    mode = kIdle;
                }
                if (mode != kRead) bit = byte = 0;
            } else if (mode == kRead) {
                if (++bit < 8) out = byte >> (7 - bit) & 1;
                else out = true, ack = true;
            } else if (bit == 8) {
                ack = true, out = mode == kOffset || byte >> 1 == 0x50 ? false : true;
            }
        }
        scl = nscl, sda = nsda;
    }
    void load() { byte = offset < edid.size() ? edid[offset] : 0xff, bit = 0, out = byte >> 7 & 1; }
} g_ddc;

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
    d.regs = 0x1000, d.vram = kVram, d.list_off = kVram - fb::kListBytes;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), d.base.vram_bytes = d.list_off;
    d.base.width = kW, d.base.height = kH, d.base.pitch = kW * 4, d.base.mode_missing = on_missing;
    d.base.depths = fb::kDepth8 | fb::kDepth15 | fb::kDepth16 | fb::kDepth32;
    d.base.hw_flush = fb::i128_flush, d.base.hw_wait_idle = fb::i128_wait_idle;
    fb::init_2d(d.base), fb::init_pipe(d.base);
    g_rig.name = "Revolution IV", g_rig.dev = &d.base, g_rig.vram = &g_emu.vram, g_rig.units = 1;
    g_rig.lod_clamps = g_rig.lod_bias = g_rig.mixed_clamps = g_rig.stipple4 = g_rig.persp_mip = false;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal;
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
        if (!fb::pll_values(khz, m, n, df, got)) {
            if (khz >= 27500 && ++bad < 5) printf("  no PLL settings for %u kHz\n", khz);
            continue;
        }
        const double vrf = 37500.0 / n / (df < 3 ? 2 : 1), vco = vrf * m, out = df < 2 ? vco / (4 >> df) : vco;
        worst = std::max(worst, static_cast<uint32_t>(std::fabs(out - khz) * 10000 / khz));
        bad += vrf < 1500 || vrf > 9000 || vco < 65000 || vco > 270000 || m < 65 || m > 128;
    }
    check(!bad && worst <= 100, "PLL: %u clocks without settings, largest error %u/10000", bad, worst);
}

std::vector<uint8_t> edid_1024x768() {
    std::vector<uint8_t> e(128);
    const uint8_t head[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x38, 0xa3, 0x01, 0x00, 0, 0, 0, 0, 1, 20, 1, 3, 0x0e, 30, 23, 0x78, 0x0a};
    memcpy(e.data(), head, sizeof(head));
    const uint8_t dtd[18] = {0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 0x18, 0x88, 0x36, 0x00, 0x2c, 0x01, 0x11, 0x00, 0x00, 0x18};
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
    g_ddc = DdcSlave{}, g_ddc.edid = edid_1024x768();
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
        const uint32_t pf = g_emu.dac[fb::kDacPixFmt] & 7, sub = depth == 32 ? g_emu.dac[fb::kDac32bpp] : depth == 8 ? g_emu.dac[fb::kDac8bpp] : g_emu.dac[fb::kDac16bpp];
        check(pf == (depth == 32 ? 6u : depth == 8 ? 3u : 4u) && sub == (depth == 32 ? 3u : depth == 8 ? 0u : depth == 15 ? 0xc5u : 0xc7u), "depth %u: DAC pixel format %x %x", depth, pf, sub);
        uint32_t pal_bad = 0;
        for (uint32_t i = 0; i < 256; ++i) pal_bad += g_emu.palette[i] != (depth == 8 ? fb::rgb332_palette(i) : i * 0x010101u);
        check(!pal_bad, "depth %u: %u palette entries", depth, pal_bad);
        uint32_t m, n, df, got;
        check(fb::pll_values(65000, m, n, df, got) && (g_emu.dac[fb::kDacM0 + 4] & 0x3f) == (m & 0x3f) && g_emu.dac[fb::kDacN0 + 4] == n, "depth %u: pixel PLL", depth);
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

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_pll(), test_display(), test_notes(), test_list_end();
    open_card();
    test_upload(), test_levels(), test_2d(rounds), test_render_to_texture(rounds), test_pictures(rounds), test_max_lod();
    printf("I128 TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
