// Host test of the S3 Savage driver: what it sends through the BCI to an emulated card gives the picture the software
// pipe draws from the same state and triangles
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/s3-savage/driver.cc"
#include "drivers/s3-savage/savage_display.cc"
#include "drivers/s3-savage/savage_2d.cc"
#include "drivers/s3-savage/savage_3d.cc"
namespace fb { using namespace savage; }
#include "drivers/s3-savage/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;

namespace fb::savage {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write(static_cast<uint32_t>(off), v); }
void bci_w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write(static_cast<uint32_t>(off), v); }
void w16(uintptr_t, uintptr_t off, uint16_t v) { g_emu.write(static_cast<uint32_t>(off), v); }
} // namespace fb::savage

namespace {

using fb::g_savage;

// The VGA registers at MMIO 0x83c0: sequencer and CRTC as plain indexed registers
struct Vga {
    uint8_t sr[256] = {}, cr[256] = {}, sr_idx = 0, cr_idx = 0, misc = 0;
} g_vga;
uint8_t vga_in(void*, uintptr_t a) {
    switch (a) {
    case 0x05: return g_vga.sr[g_vga.sr_idx];
    case 0x15: return g_vga.cr[g_vga.cr_idx];
    case 0x0c: return g_vga.misc;
    case 0x1a: return 8; // in vertical retrace
    default: return 0;
    }
}
void vga_out(void*, uintptr_t a, uint8_t v) {
    switch (a) {
    case 0x04: g_vga.sr_idx = v; break;
    case 0x05: g_vga.sr[g_vga.sr_idx] = v; break;
    case 0x14: g_vga.cr_idx = v; break;
    case 0x15: g_vga.cr[g_vga.cr_idx] = v; break;
    case 0x02: g_vga.misc = v; break;
    default: break;
    }
}

enum CardKind { kSavage4, kProSavage, kSavage3D, kCards };
const char* const kName[kCards] = {"Savage4", "ProSavage", "Savage3D"};
CardKind g_kind = kSavage4;

void open_card(CardKind k) {
    g_kind = k;
    g_emu = emu::Card{};
    g_emu.kind = k == kSavage3D ? emu::Card::kS3d : k == kProSavage ? emu::Card::kPro : emu::Card::kS4;
    g_emu.vram.assign(16u << 20, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    g_vga = Vga{};
    fb::SavageDev& s = g_savage;
    s = fb::SavageDev{};
    s.family = k == kSavage3D ? fb::Family::kSavage3D : k == kProSavage ? fb::Family::kProSavage : fb::Family::kSavage4;
    s.mmio = 0x1000, s.io.in = vga_in, s.io.out = vga_out;
    s.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), s.base.vram_bytes = g_emu.vram.size();
    s.base.width = kW, s.base.height = kH, s.base.pitch = kW * 4, s.base.bpp = 32, s.base.mode_missing = on_missing;
    s.base.hw_wait_idle = fb::savage_wait_idle, s.base.hw_fence = fb::savage_hw_fence, s.base.hw_fence_passed = fb::savage_hw_fence_passed;
    fb::savage_bci_setup(&s), fb::savage_init_2d(&s), fb::savage_init_pipe(s.base);
    g_rig.name = kName[k], g_rig.dev = &s.base, g_rig.vram = &g_emu.vram;
    g_rig.caps = {}, s.base.pipe_caps(dev(), g_rig.caps);
    g_rig.units = k == kSavage3D ? 1 : 2, g_rig.lod_clamps = false, g_rig.stipple4 = false, g_rig.tiled_color = true;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal | (k == kSavage3D ? 0u : 1u << kAddEnv);
    g_rig.depth_for = nullptr;
    if (k == kSavage3D) g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ16Unorm; };
    // one filter for minification and magnification, linear between levels with linear in them; the Savage3D has one
    // wrap mode for s and t; the stencil needs the alpha test off. One scene in four keeps the noted ones for the
    // software draws; without levels to filter between the card has one filter and no note.
    g_rig.scene = [k](P::State& st, P::Fixed& f) {
        const bool soft = one_in(4);
        for (P::TexBinding& b : st.tex[1]) {
            P::Sampler& m = b.samp;
            if (soft) {
                const uint32_t top = b.tex.levels ? b.tex.levels - 1u : 0u, first = std::min(b.tex.base_level, top);
                if (m.mip == abi::PipeMipFilter::kNone || std::min(b.tex.max_level, top) <= first) m.mag = m.min;
                continue;
            }
            if (m.mip == abi::PipeMipFilter::kLinear) m.min = abi::PipeFilter::kLinear;
            m.mag = m.min;
            if (k == kSavage3D) m.wrap[1] = m.wrap[0];
        }
        if (!soft && st.ds.stencil) f.alpha_func = PipeCompare::kAlways;
    };
    g_rig.open = [k] { open_card(k); };
    g_rig.fragment = [](const P::State&, uint32_t, const emu::Color&, const emu::Color*, emu::Color&) { return false; }; // test_env is not run
    g_rig.finish = [] { fb::savage_wait_idle(dev()); };
    g_rig.counts = [] {
        char t[160];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(t, sizeof(t), "%lu triangles in %lu draws, %lu fills, %lu copies, %lu expansions, %lu BCI words", n(g_emu.triangles), n(g_emu.draws), n(g_emu.fills),
                 n(g_emu.copies), n(g_emu.monos), n(g_emu.words));
        return std::string(t);
    };
}

// Colour BOs in tiles: CPU views, reads and the 2D engine against a linear copy
void test_tiles(uint32_t rounds) {
    g_rig.open();
    for (const PipeFmt fmt : {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB5G6R5Unorm}) {
        g_where = g_rig.name + ", tiles";
        const uint32_t n = P::fmt_info(fmt).bytes, w = 200 + rnd(300), h = 50 + rnd(200);
        fb::ColorSurf c;
        c.fmt = fmt, c.width = w, c.height = h, c.use = abi::kTexUseTarget;
        check(dev()->color_layout(dev(), c) && c.tiling && c.bytes >= uint64_t{c.pitch} * h, "%s: layout", g_where.c_str());
        c.vram_off = 6u << 20;
        std::vector<uint8_t> want(size_t{w} * h * n);
        for (uint8_t& b : want) b = static_cast<uint8_t>(rnd(256));
        fb::CpuRows v;
        const P::Rect all{0, 0, w, h};
        check(dev()->color_cpu_begin(dev(), c, all, false, v), "%s: view", g_where.c_str());
        for (uint32_t y = 0; y < h; ++y) memcpy(v.at + size_t{y} * v.pitch, &want[size_t{y} * w * n], w * n);
        dev()->color_cpu_end(dev(), c, all, true);
        for (uint32_t round = 0; round < rounds; ++round) {
            const uint32_t op = rnd(3), rw = 1 + rnd(w / 2), rh = 1 + rnd(h / 2), x = rnd(w - rw), y = rnd(h - rh), sx = rnd(w - rw), sy = rnd(h - rh);
            const uint32_t px = rnd(~0u) & (n == 4 ? ~0u : 0xffffu);
            fb::ColorOp o;
            o.bytes = n, o.dst = &c, o.src = &c, o.x = x, o.y = y, o.w = rw, o.h = rh, o.sx = sx, o.sy = sy, o.pixel = px;
            std::vector<uint8_t> before = want;
            if (op == 0) {
                o.kind = fb::ColorOpKind::kFill;
                for (uint32_t j = 0; j < rh; ++j)
                    for (uint32_t i = 0; i < rw; ++i) memcpy(&want[(size_t{y + j} * w + x + i) * n], &px, n);
            } else if (op == 1) {
                o.kind = fb::ColorOpKind::kCopy;
                for (uint32_t j = 0; j < rh; ++j) memcpy(&want[(size_t{y + j} * w + x) * n], &before[(size_t{sy + j} * w + sx) * n], rw * n);
            } else { // a part of the CPU view
                const P::Rect r{x, y, rw, rh};
                check(dev()->color_cpu_begin(dev(), c, r, true, v), "%s: view of a part", g_where.c_str());
                for (uint32_t j = 0; j < rh; ++j) {
                    check(!memcmp(v.at + size_t{j} * v.pitch, &want[(size_t{y + j} * w + x) * n], rw * n), "%s: view row %u", g_where.c_str(), j);
                    for (uint32_t i = 0; i < rw * n; ++i) v.at[size_t{j} * v.pitch + i] = want[(size_t{y + j} * w + x) * n + i] = static_cast<uint8_t>(rnd(256));
                }
                dev()->color_cpu_end(dev(), c, r, true);
            }
            if (op < 2) check(dev()->color_2d(dev(), o), "%s: 2D operation %u", g_where.c_str(), op);
            std::vector<uint8_t> got(want.size());
            check(dev()->color_read(dev(), c, all, got.data(), w * n) && got == want, "%s: operation %u, %ux%u at %u,%u from %u,%u", g_where.c_str(), op, rw, rh, x, y, sx, sy);
            if (got != want) return;
        }
    }
}

// The depth buffer of a window: gpu-srv sizes it and reads it back through the driver
void test_window_depth() {
    g_rig.open();
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    gpusrv::PipeClient* pc = gpusrv::pipe_client_create();
    check(gpusrv::pipe_set_fixed(dev(), *pc), "%s: fixed level", g_rig.name.c_str());
    for (const PipeFmt fmt : {PipeFmt::kZ16Unorm, PipeFmt::kZ24UnormS8Uint}) {
        if (g_kind == kSavage3D && fmt != PipeFmt::kZ16Unorm) continue;
        const uint32_t cpp = P::fmt_info(fmt).bytes, pitch = kW * cpp;
        gpusrv::BoView v;
        v.in_vram = true, v.vram = kDepthAt, v.width = kW, v.height = kH, v.pitch = pitch, v.bpp = cpp * 8;
        v.flags = cpp == 2 ? abi::kGemFlagDepth : abi::kGemFlagDepth24S8;
        const uint64_t bytes = gpusrv::zs_layout_bytes(dev(), fmt, kW, kH, pitch, pc);
        v.size = std::max(bytes, uint64_t{pitch} * kH);
        check(bytes && gpusrv::bo_driver_zs(dev(), v, pc), "%s: depth of a window", g_rig.name.c_str());
        st->zs = window(fmt, kDepthAt), st->scissor_en = true;
        P::Clear c;
        c.mask = abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
        std::vector<uint32_t> want(size_t{kW} * kH), got(want.size());
        for (uint32_t i = 0; i < 40; ++i) {
            st->scissor = {i ? rnd(kW) : 0, i ? rnd(kH) : 0, i ? 1 + rnd(150) : kW, i ? 1 + rnd(100) : kH};
            const uint32_t z = rnd(0x10000);
            c.depth = static_cast<float>(z) / 65535, c.stencil = static_cast<uint8_t>(i);
            dev()->pipe_clear(dev(), *st, c);
            for (uint32_t y = st->scissor.y; y < std::min(kH, st->scissor.y + st->scissor.h); ++y)
                for (uint32_t x = st->scissor.x; x < std::min(kW, st->scissor.x + st->scissor.w); ++x) want[y * kW + x] = cpp == 2 ? z : (z << 8 | z >> 8) | i << 24;
        }
        bool ok = gpusrv::bo_read_zs(dev(), v, {0, 0, kW, kH}, got.data());
        uint32_t bad = 0;
        for (size_t i = 0; i < want.size(); ++i) bad += distance(fmt, got[i], want[i]) > 1;
        check(ok && !bad, "%s: %u pixels of the depth of a window", g_rig.name.c_str(), bad);
    }
}

void test_notes() {
    open_card(kSavage4);
    const P::Texture t = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 6, kTexAt);
    auto run = [&](const char* name, bool tex, auto&& set) { expect_note(name, tex ? &t : nullptr, [] { return g_emu.triangles; }, set); };
    run("blend equation", false, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kMin; });
    run("blend factor", false, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = s.blend[0].src_a = abi::PipeBlendFactor::kConstColor; });
    run("separate alpha blending", false, [](P::State& s, P::Fixed&) { s.blend[0].src_a = abi::PipeBlendFactor::kDstColor; });
    run("two-sided stencil", false, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.back.ref = 3; });
    run("stencil with alpha test", false, [](P::State& s, P::Fixed& f) { s.ds.stencil = true, f.alpha_func = PipeCompare::kGreater; });
    run("texture environment", true, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kSubtract); });
    run("texture environment scale", true, [](P::State&, P::Fixed& f) { f.unit[0].env.shift_rgb = 1; });
    run("texture wrap mode", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClampToBorder; });
    run("different filters for minification and magnification", true, [](P::State& s, P::Fixed&) {
        s.tex[1][0].samp.mip = abi::PipeMipFilter::kNearest, s.tex[1][0].samp.min = abi::PipeFilter::kNearest, s.tex[1][0].samp.mag = abi::PipeFilter::kLinear;
    });
    printf("notes: %u states drawn in software\n", g_note_software);
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_notes();
    for (int i = 0; i < kCards; ++i) {
        open_card(static_cast<CardKind>(i));
        test_tiles(rounds / 4 + 4), test_window_depth(), test_upload(), test_levels(), test_2d(rounds), test_pictures(rounds);
    }
    printf("SAVAGE TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0); // the shader cache of card_draw stays
}
