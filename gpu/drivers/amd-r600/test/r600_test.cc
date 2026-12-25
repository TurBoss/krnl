// Host test of the AMD R600/R700 driver against the card model emu.h: 2D hooks, then the fixed-function pipe, on an
// R600-class (RV670) and an R700-class (RV730) card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/amd-r600/driver.cc"
#include "drivers/amd-r600/cp.cc"
#include "drivers/amd-r600/engine.cc"
#include "drivers/amd-r600/fixed.cc"
#include "drivers/amd-r600/pipe.cc"
#include "drivers/amd-r600/prog.cc"
#include "drivers/amd-r600/query.cc"
#include "drivers/amd-r600/msaa.cc"
#include "drivers/amd-r600/r600_2d.cc"
#include "drivers/amd-r600/r600_display.cc"
namespace fb { using namespace r600; }
#include "drivers/amd-r600/test/emu.h"
#include "drivers/common/test/fixed_driver.h"
#include "drivers/common/test/pipe_tris.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::r600::Card g_emu;

namespace fb::r600 {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write(static_cast<uint32_t>(off), v); }
} // namespace fb::r600

namespace {

using Chip = emu::r600::Chip;
using fb::r600::Family;

constexpr uint64_t kMcBase = 0xa0000000;
constexpr size_t kVramBytes = 16u << 20;

enum CardKind { kRv670, kRv730, kCards };
// RAMCFG: 8 banks, 4 KiB rows, no long bursts (R600: NOOFBANK 0, NOOFROWS 4:2; R700: NOOFBANK 1:0, NOOFROWS 5:3)
const struct {
    const char* name;
    Chip chip;
    Family family;
    uint16_t device;
    uint32_t ramcfg;
} kCard[kCards] = {
    {"RV670", Chip::kRv670, Family::kRv670, abi::kPciDevAmdRv670Xt, 1u | 2u << 2},
    {"RV730", Chip::kRv730, Family::kRv730, abi::kPciDevAmdRv730Xt, 1u | 2u << 3},
};

uint64_t fake_clock(fb::R600Dev*) {
    static uint64_t t;
    return t += 100;
}

// Microcode files of big-endian words, as many as the card's RAM holds (linux radeon_ucode.h:27)
std::vector<uint8_t> firmware(size_t words, uint32_t seed) {
    std::vector<uint8_t> v(words * 4);
    for (size_t i = 0; i < words; ++i) abi::wr_be32(&v[i * 4], static_cast<uint32_t>(i * 0x9e3779b9u) ^ seed);
    return v;
}

bool same_ucode(const std::vector<uint32_t>& ram, const std::vector<uint8_t>& file) {
    if (ram.size() * 4 != file.size()) return false;
    for (size_t i = 0; i < ram.size(); ++i)
        if (ram[i] != abi::rd_be32(&file[i * 4])) return false;
    return true;
}

// The texture environments of a state: the driver's pixel shader of them (key of pipe.cc fixed_key) on the card's
// shader core; colour sum and fog are not part of test_env.
bool fragment(const P::State& st, uint32_t units, const emu::Color& primary, const emu::Color* tex, emu::Color& out) {
    const P::Fixed& f = *st.ff;
    if (P::color_sum(f) || f.fog != abi::PipeFog::kOff) return false;
    const fb::r600::FixedKey key = fb::r600::fixed_key(st, units);
    uint32_t off;
    uint8_t gprs;
    if (!fb::r600::fixed_ps(&fb::g_r600, key, off, gprs)) return false;
    std::vector<std::array<float, 4>> in(2 + static_cast<uint32_t>(__builtin_popcount(units)), {0.5f, 0.5f, 0, 1});
    for (int c = 0; c < 4; ++c) in[0][c] = static_cast<float>(primary.c[c]), in[1][c] = 0;
    std::vector<uint32_t> consts(9 * 4); // kcache bank 0 of fixed_ps: the units' constants, the fog colour
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u)
        for (int c = 0; c < 4; ++c) consts[u * 4 + c] = fb::f2u(f.unit[u].env.constant[c]);
    float o[4];
    const bool ok = g_emu.shade(kMcBase + off, gprs, in, consts, [&](uint32_t res, float t[4]) {
        if (res >= abi::kPipeFixedUnits || !(units >> res & 1)) return false;
        for (int c = 0; c < 4; ++c) t[c] = static_cast<float>(tex[res].c[c]);
        return true;
    }, o);
    for (int c = 0; c < 4; ++c) out.c[c] = o[c];
    return ok;
}

// pipe: the fixed-function scenes through prog.cc (pipe_tris.h), the path GL 1.x state takes on hardware
bool open_card(CardKind k, bool pipe = false) {
    g_emu.reset(kCard[k].chip, kVramBytes, kMcBase, kCard[k].ramcfg);
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    std::fill(g_vram.begin(), g_vram.end(), 0);
    fb::R600Dev& d = fb::g_r600;
    d = fb::R600Dev{};
    d.mmio = 0x1000, d.family = kCard[k].family, d.device_id = kCard[k].device, d.clock_us = fake_clock;
    d.vram_mc_base = kMcBase;
    d.area = static_cast<uint32_t>((kVramBytes - fb::r600::kAreaBytes) & ~uint64_t{0xffff});
    d.vram = g_emu.vram.data();
    d.base.name = fb::r600::chip_name(d.family), d.base.hw_present = true;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(d.vram), d.base.vram_bytes = d.area;
    d.base.width = kW, d.base.height = kH, d.base.pitch = kW * 4, d.base.bpp = 32, d.base.mode_missing = on_missing;
    const bool r7 = fb::r600::is_r700(d.family);
    const std::vector<uint8_t> pfp = firmware(r7 ? 848 : 576, 0x50465000), me = firmware(r7 ? 1360 : 1792 * 3, 0x4d450000);
    g_where = std::string(kCard[k].name) + ", start";
    const bool ok = fb::r600::start(&d, pfp.data(), pfp.size(), me.data(), me.size());
    check(ok, "%s: driver start failed in state %s", kCard[k].name, d.state);
    check(!ok || (same_ucode(g_emu.me_ram(), me) && same_ucode(g_emu.pfp_ram(), pfp)), "%s: microcode in the CP", kCard[k].name);
    g_rig.name = std::string(kCard[k].name) + (pipe ? " pipe" : ""), g_rig.dev = &d.base, g_rig.vram = &g_emu.vram;
    g_rig.caps = {};
    if (ok && d.base.pipe_caps) d.base.pipe_caps(dev(), g_rig.caps);
    g_rig.open = [k, pipe] { open_card(k, pipe); };
    g_rig.heap_at = 0;
    if (ok && pipe) {
        fb::r600::init_prog(&d);
        constexpr uint64_t kVtxAt = 25u << 19, kHeapAt = 13u << 20; // above the rig's second surface at 12 MiB
        pipe_tris::attach({&d.base, g_emu.vram.data(), kVtxAt, kHeapAt - kVtxAt, [] { fb::r600::wait_idle(dev()); }, kHeapAt, d.area - kHeapAt});
        g_rig.heap_at = kHeapAt;
    }
    g_rig.units = abi::kPipeFixedUnits, g_rig.fragment = fragment;
    g_rig.subpixel = 256; // PA_SU_VTX_CNTL QUANT_MODE 1/256 of emit_defaults
    g_rig.stipple4 = false; // the driver notes polygon stipple as missing
    g_rig.outline_back = true; // emit_ds_state takes Batch::back
    // SX compares IEEE floats (R6xx_3D_Registers SX_ALPHA_REF): the software's threshold half a 16-bit step from the reference, clear of float rounding
    g_rig.alpha_bits = 16;
    // CB_COLOR*_INFO BLEND_FLOAT32 0, which 8-bit components require: source colours truncated to a 12-bit mantissa (R6xx_3D_Registers)
    g_rig.color_mantissa = 12;
    g_rig.color_fmts = {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB5G6R5Unorm, PipeFmt::kB5G5R5A1Unorm, PipeFmt::kB4G4R4A4Unorm};
    g_rig.finish = [] {
        fb::r600::wait_idle(dev());
        std::string why;
        const bool clean = g_emu.clean(&why);
        check(clean, "%s: %s", g_where.c_str(), why.c_str());
    };
    g_rig.counts = [] {
        const auto& c = g_emu.count;
        char s[200];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu ring writes, %lu packets, %lu draws, %lu triangles, %lu quads, %lu pixels, %lu syncs, %lu fences",
                 n(c.kicks), n(c.packets), n(c.draws), n(c.triangles), n(c.quads), n(c.pixels), n(c.syncs), n(c.fences));
        return std::string(s);
    };
    return ok;
}

// The depth buffer of a window in tiles: cleared through the driver, read back by gpu-srv through it
void test_window_depth(CardKind kind) {
    if (!open_card(kind)) return;
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    gpusrv::PipeClient* pc = gpusrv::pipe_client_create();
    check(gpusrv::pipe_set_fixed(dev(), *pc), "%s: fixed level", kCard[kind].name);
    for (const PipeFmt fmt : {PipeFmt::kZ16Unorm, PipeFmt::kZ24UnormS8Uint}) {
        const uint32_t cpp = P::fmt_info(fmt).bytes, pitch = kW * cpp;
        g_where = std::string(kCard[kind].name) + ", window depth format " + std::to_string(static_cast<uint32_t>(fmt));
        gpusrv::BoView v;
        v.in_vram = true, v.vram = kDepthAt, v.width = kW, v.height = kH, v.pitch = pitch, v.bpp = cpp * 8;
        v.flags = cpp == 2 ? abi::kGemFlagDepth : abi::kGemFlagDepth24S8;
        const uint64_t bytes = gpusrv::zs_layout_bytes(dev(), fmt, kW, kH, pitch, pc);
        v.size = std::max(bytes, uint64_t{pitch} * kH);
        if (!check(bytes && gpusrv::bo_driver_zs(dev(), v, pc), "%s: depth in tiles", g_where.c_str())) continue;
        st->zs = window(fmt, kDepthAt), st->scissor_en = true;
        P::Clear c;
        c.mask = abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
        std::vector<uint32_t> want(size_t{kW} * kH), got(want.size());
        for (uint32_t i = 0; i < 60; ++i) {
            st->scissor = {i ? rnd(kW) : 0, i ? rnd(kH) : 0, i ? 1 + rnd(150) : kW, i ? 1 + rnd(100) : kH};
            const uint32_t z = rnd(0x10000);
            c.depth = static_cast<float>(z) / 65535, c.stencil = static_cast<uint8_t>(i);
            check(dev()->pipe_clear(dev(), *st, c), "%s: clear", g_where.c_str());
            for (uint32_t y = st->scissor.y; y < std::min(kH, st->scissor.y + st->scissor.h); ++y)
                for (uint32_t x = st->scissor.x; x < std::min(kW, st->scissor.x + st->scissor.w); ++x)
                    want[y * kW + x] = cpp == 2 ? z : z << 8 | z >> 8 | i << 24;
        }
        g_rig.finish();
        bool ok = gpusrv::bo_read_zs(dev(), v, {0, 0, kW, kH}, got.data());
        uint32_t bad = 0;
        for (size_t i = 0; i < want.size(); ++i) bad += distance(fmt, got[i], want[i]) > 1;
        check(ok && !bad, "%s: %u pixels of the depth of a window", g_where.c_str(), bad);
        const P::Rect part{33, 17, 100, 50};
        ok = gpusrv::bo_read_zs(dev(), v, part, got.data());
        bad = 0;
        for (uint32_t y = 0; y < part.h; ++y)
            for (uint32_t x = 0; x < part.w; ++x) bad += distance(fmt, got[y * part.w + x], want[(part.y + y) * kW + part.x + x]) > 1;
        check(ok && !bad, "%s: %u pixels of part of the depth of a window", g_where.c_str(), bad);
    }
}

} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0); // the lines before an abort reach the log
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    if (open_card(kRv670)) test_env(2); // every environment; 2 samples each, the shader core is slow
    for (int pipe = 0; pipe < 2; ++pipe) // the fixed hooks, then the scenes through the pipe ("<card> pipe")
        for (int i = 0; i < kCards; ++i) {
            const auto k = static_cast<CardKind>(i);
            if (!open_card(k, pipe)) continue;
            auto part = [&](const char* what, auto&& run) {
                const int before = g_pass + g_fail, failed = g_fail;
                run();
                printf("%s %s: %d checks, %d failed; %s\n", g_rig.name.c_str(), what, g_pass + g_fail - before, g_fail - failed, g_rig.counts().c_str());
            };
            if (!pipe) { // the 2D engine and uploads are the same either way
                part("2D", [&] { test_2d(rounds); });
                part("window depth", [&] { test_window_depth(k); });
                part("upload", [] { test_upload(); });
                part("levels", [] { test_levels(); });
            }
            part("render to texture", [&] { test_render_to_texture(rounds); });
            part("pictures", [&] { test_pictures(rounds); });
            part("alpha ties", [] { test_alpha_tie(); });
            part("largest level of detail", [] { test_max_lod(); });
            part("DOT3_RGBA alpha scale", [] { test_dot3_alpha(); });
            if (pipe)
                printf("%s: %llu batches with libGL's programs, %llu with soft_card's (states libGL has no program for)\n", g_rig.name.c_str(),
                       static_cast<unsigned long long>(pipe_tris::g_gl_draws), static_cast<unsigned long long>(pipe_tris::g_soft_draws));
            pipe_tris::g_gl_draws = pipe_tris::g_soft_draws = 0;
        }
    printf("R600 TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0);
}
