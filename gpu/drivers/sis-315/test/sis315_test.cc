// Host test of the SiS 315PRO driver: the queue packets it sends to an emulated card give the pictures the software
// pipe draws from the same state and triangles; fences, depths, combiner words and command streams of the vendor ICD
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/sis-315/driver.cc"
#include "drivers/sis-315/sis315_3d.cc"
#include "drivers/sis-315/test/emu.h"
#include "drivers/common/test/fixed_driver.h"
#include <dirent.h>
#include <fstream>
#include <sstream>

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;

namespace fb::sis315 {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write(static_cast<uint32_t>(off), v); }
} // namespace fb::sis315

namespace {

namespace S = fb::sis315;
using S::g_sis315;

constexpr uint32_t kCardVram = 32u << 20;
std::vector<std::string> g_card_errors; // of a card that collects them
bool g_collect = false;

bool fragment(const P::State& st, uint32_t units, const emu::Color& primary, const emu::Color* tex, emu::Color& out) {
    S::Regs r;
    S::Stages sg;
    for (int32_t& u : sg.of_unit) u = -1;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits && sg.n < S::kTexStages; ++u)
        if (units >> u & 1) sg.of_unit[u] = static_cast<int32_t>(sg.n), sg.unit[sg.n] = u, ++sg.n;
    S::combiner_regs(dev(), st, sg, r);
    emu::Color src[8] = {{{0.5, 0.5, 0.5, 0.5}}, {{1, 1, 1, 1}}, emu::unpack(r[S::kREnvColor]), primary, {}, primary, tex[sg.unit[0]], tex[sg.unit[1]]};
    bool ok = true;
    for (uint32_t s = 0; s < sg.n; ++s) {
        bool bad;
        src[5] = emu::combine(r[S::kRComb0 + s], r[S::kRCombA0 + s], src, &bad);
        ok &= !bad;
    }
    out = src[5];
    return ok;
}

void open_card() {
    g_emu = emu::Card{};
    g_emu.vram.assign(kCardVram, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.error = [](const std::string& s) {
        if (g_collect) return g_card_errors.push_back(s);
        check(false, "card: %s (%s)", s.c_str(), g_where.c_str());
    };
    g_emu.attach();
    fb::sis::test::Ports& p = g_emu.ports;
    p.unlocked = true, p.sr[0x06] = fb::sis::sr06_depth(fb::sis::Gen::k315, 32);
    S::Sis315Dev& d = g_sis315;
    d = S::Sis315Dev{};
    d.mmio = 0x1000, d.io = fb::sis::test::io_for(p), d.device = 0x0325, d.has_3d = true, d.vram = kCardVram;
    d.qsize = S::kQueueBytes, d.qmask = S::kQueueBytes - 1, d.qbase = d.vram - S::kQueueBytes, d.scratch = d.qbase - S::kScratchBytes;
    fb::FbDev& b = d.base;
    // of the probe, which is not part of this test
    b.name = "sis-315pro", b.hw_present = true, b.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), b.vram_bytes = d.scratch;
    b.depths = fb::kDepth8 | fb::kDepth15 | fb::kDepth16 | fb::kDepth32, b.mode_missing = on_missing;
    b.hw_set_mode = S::sis315_set_mode, b.hw_set_scanout = S::sis315_set_scanout, b.hw_status = S::sis315_status;
    b.hw_wait_idle = S::sis315_wait_idle, b.hw_flush = S::sis315_flush, b.hw_stop = S::sis315_stop;
    b.hw_fence = S::sis315_fence, b.hw_fence_passed = S::sis315_fence_passed;
    b.hw_fill_rect = S::sis315_fill_rect, b.hw_blit_2d = S::sis315_blit_2d, b.hw_fill_area = S::sis315_fill_area, b.hw_copy_area = S::sis315_copy_area;
    b.hw_vram_clear = S::sis315_vram_clear;
    b.width = kW, b.height = kH, b.pitch = kW * 4, b.fb_bytes = size_t{kW} * 4 * kH, (void)b.set_depth(32);
    check(S::queue_setup(d), "queue setup");
    S::sis315_init_pipe(b);
    g_rig.name = "315PRO", g_rig.dev = &b, g_rig.vram = &g_emu.vram, g_rig.units = S::kTexStages, g_rig.cube_levels = false, g_rig.any_level = true;
    g_rig.bias_below = g_rig.bias_above = 32, g_rig.z24_tolerance = 72; // E7M17 has 64 unorm24 steps below 1
    g_rig.stipple4 = false;
    g_rig.caps = {}, b.pipe_caps(dev(), g_rig.caps);
    g_rig.open = [] { open_card(); }, g_rig.fragment = fragment, g_rig.old_hooks = nullptr;
    // the stipple takes the stage after the user textures, which two textures leave none of; one environment colour.
    // One scene in four is drawn in software.
    g_rig.scene = [](P::State& st, P::Fixed& f) {
        if (one_in(4)) return;
        const bool two = (f.unit[0].flags & abi::kPipeEnvEnable) && (f.unit[1].flags & abi::kPipeEnvEnable);
        if (two && (st.rs.flags & abi::kPipeRsPolyStipple)) {
            st.rs.flags &= ~abi::kPipeRsPolyStipple;
            for (uint32_t& r : st.rs.poly_stipple) r = ~0u;
        }
        memcpy(f.unit[1].env.constant, f.unit[0].env.constant, sizeof(f.unit[0].env.constant));
    };
    g_rig.finish = [] {
        S::sis315_wait_idle(dev());
        check(g_emu.clean(), "%s: caches not written back", g_where.c_str());
    };
    g_rig.counts = [] {
        char s[160];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(s, sizeof(s), "%lu triangles, %lu bursts, %lu packets, %lu queue kicks, %lu fills, %lu copies, %lu quad clears", n(g_emu.triangles), n(g_emu.bursts),
                 n(g_emu.packets), n(g_emu.kicks), n(g_emu.fills), n(g_emu.blits), n(g_emu.clears));
        return std::string(s);
    };
}

// The depth buffer of a window: gpu-srv sizes it and reads it back through the driver
void test_window_depth() {
    open_card();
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
        const uint32_t tol = cpp == 2 ? 1 : g_rig.z24_tolerance;
        uint32_t bad = 0;
        if (bytes) {
            bool ok = gpusrv::bo_read_zs(dev(), v, {0, 0, kW, kH}, got.data());
            for (size_t i = 0; i < want.size(); ++i) bad += distance(fmt, got[i], want[i]) > tol;
            check(ok && !bad, "%u pixels of the depth of a window", bad);
            const P::Rect part{33, 17, 100, 50};
            ok = gpusrv::bo_read_zs(dev(), v, part, got.data());
            for (uint32_t y = 0; y < part.h; ++y)
                for (uint32_t x = 0; x < part.w; ++x) bad += distance(fmt, got[y * part.w + x], want[(part.y + y) * kW + part.x + x]) > tol;
            check(ok && !bad, "part of the depth of a window");
        } else {
            for (size_t i = 0; i < want.size(); ++i) {
                uint16_t z;
                memcpy(&z, &g_emu.vram[kDepthAt + i * 2], 2);
                bad += distance(fmt, z, want[i]) > tol;
            }
            check(!bad, "%u pixels of a Z16 window depth", bad);
        }
    }
}

void test_notes() {
    open_card();
    const P::Texture npot = make_texture(PipeTexTarget::k2D, 24, 20, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt);
    const P::Texture small = make_texture(PipeTexTarget::k2D, 16, 16, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt + kTexRoom);
    auto run = [&](const char* name, const P::Texture* tex, auto&& set) { expect_note(name, tex, [] { return g_emu.triangles; }, set); };
    run("blend equation", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kReverseSubtract; });
    run("separate alpha blending", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].src_a = abi::PipeBlendFactor::kDstColor; });
    run("two-sided stencil", nullptr, [](P::State& s, P::Fixed&) { s.ds.stencil = true, s.ds.back.ref = 3; });
    run("blend constant", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = s.blend[0].src_a = abi::PipeBlendFactor::kConstColor; });
    run("texture of this size or format", &npot, [](P::State&, P::Fixed&) {});
    run("mirror clamp to edge", &small, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kMirrorClampToEdge; });
    run("texture environment operation", &small, [](P::State&, P::Fixed& f) { f.unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kDot3Rgb); });
    run("alpha scale of DOT3_RGBA", &small, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kDot3Rgba), f.unit[0].env.shift_a = 1; });
    printf("notes: %u states drawn in software\n", g_note_software);
}

// Fences pass in order, also across the wrap of the queue and of the 32 bits of 0x8b70, and behind 2D work
void test_fences() {
    open_card();
    g_where = "fences";
    fb::FbDev* b = dev();
    S::Sis315Dev& d = g_sis315;
    uint64_t last = 0;
    for (uint32_t i = 0; i < 3000; ++i) { // about 3 MiB of packets through the 1 MiB queue
        const uint32_t c = rnd(0x1000000);
        check(b->hw_fill_rect(b, kColorAt, kW, rnd(kW - 8), rnd(kH - 8), 8, 8, c), "fill %u", i);
        P::Clear cl;
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(new_state(*f));
        st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->blend[0].color_mask = 7, cl.mask = abi::kPipeClearColor;
        rand4(cl.color, 0, 1);
        if (one_in(8)) check(b->pipe_clear(b, *st, cl), "quad clear %u", i);
        const uint64_t t = b->hw_fence(b);
        if (!check(t > last, "fence %lu after %lu", static_cast<unsigned long>(t), static_cast<unsigned long>(last))) return;
        last = t;
        if (one_in(16)) {
            uint32_t polls = 0;
            while (!b->hw_fence_passed(b, t) && polls < 8) ++polls;
            check(polls < 8, "fence %u passed", i);
        }
    }
    check(g_emu.qsize() == S::kQueueBytes && g_emu.kicks > 40, "the queue wraps");
    d.seq = 0xfffffff0u; // the 32 bits of 0x8b70 wrap
    for (uint32_t i = 0; i < 40; ++i) {
        const uint64_t t = b->hw_fence(b);
        uint32_t polls = 0;
        while (!b->hw_fence_passed(b, t) && polls < 8) ++polls;
        check(t == 0xfffffff1ull + i && polls < 8, "fence %lx across the wrap of 0x8b70", static_cast<unsigned long>(t));
    }
    // a fence behind 2D work waits for the 2D engine to drain, read three times
    check(b->hw_fill_rect(b, kColorAt, kW, 0, 0, 4, 4, 1), "fill before a fence");
    const uint64_t t = b->hw_fence(b);
    g_emu.busy = 3;
    check(!b->hw_fence_passed(b, t), "a fence passes before the 2D engine drained");
    check(b->hw_fence_passed(b, t), "a fence passes after the 2D engine drained");
    g_rig.finish();
}

// Mode setting at each depth; the 2D engine draws pixels of the screen's size
void test_modes() {
    for (const uint32_t depth : {8u, 15u, 16u, 24u, 32u}) {
        open_card();
        g_where = "mode at depth " + std::to_string(depth);
        fb::FbDev* b = dev();
        const bool ok = b->hw_set_mode(b, 640, 480, depth);
        if (depth == 24) {
            check(!ok, "%s: no 24 bpp scanout", g_where.c_str());
            continue;
        }
        const uint32_t cpp = fb::depth_bpp(depth) / 8, sr06 = g_emu.ports.sr[0x06];
        check(ok && b->depth() == depth && b->bpp == cpp * 8 && b->pitch == 640 * cpp && b->width == 640 && b->height == 480, "%s: mode", g_where.c_str());
        check((sr06 & 0x1e) == (fb::sis::sr06_depth(fb::sis::Gen::k315, depth) & 0x1e) && S::mode_depth(g_sis315.io) == depth, "%s: SR06 %x", g_where.c_str(), sr06);
        check(g_sis315.queue_on, "%s: queue", g_where.c_str());
        const uint32_t c = 0x89abcdefu & (cpp == 4 ? ~0u : (1u << 8 * cpp) - 1);
        check(b->hw_fill_rect(b, 0, 640, 3, 5, 17, 9, 0x89abcdef), "%s: fill", g_where.c_str());
        check(b->hw_blit_2d(b, 0, 0, 640, 100, 50, 3, 5, 17, 9), "%s: copy", g_where.c_str());
        g_rig.finish();
        uint32_t bad = 0;
        for (const uint32_t ox : {3u, 100u})
            for (uint32_t y = 0; y < 9; ++y)
                for (uint32_t x = 0; x < 17; ++x) {
                    uint32_t v = 0;
                    memcpy(&v, &g_emu.vram[((ox == 3 ? 5 : 50) + y) * b->pitch + (ox + x) * cpp], cpp);
                    bad += v != c;
                }
        check(!bad && !g_emu.vram[5 * b->pitch + 20 * cpp] && b->hw_set_scanout(b, 640 * 480 * 4, true), "%s: %u wrong pixels", g_where.c_str(), bad);
        check(S::vram_size(g_sis315.io) == 1u << 20, "VRAM size of SR14 0");
    }
    fb::sis::test::Ports p;
    const fb::vga::Io io = fb::sis::test::io_for(p);
    p.unlocked = true;
    for (const auto& k : {std::pair<uint8_t, uint32_t>{0x40, 16u << 20}, {0x44, 32u << 20}, {0x48, 24u << 20}, {0x5c, 64u << 20}, {0x70, 128u << 20}}) {
        p.sr[0x14] = k.first;
        check(S::vram_size(io) == k.second, "VRAM size of SR14 %x: %u", k.first, S::vram_size(io));
    }
}

// The model refuses what the kernel validator refuses
void test_rejects() {
    struct Case {
        const char* what;
        std::function<void(S::Sis315Dev&)> emit;
    };
    const Case cases[] = {
        {"header on an odd dword", [](S::Sis315Dev& d) { q_put(d, S::kNil3d), q_put(d, S::kReg3d | 0x8b18), q_put(d, 0); }},
        {"unknown register", [](S::Sis315Dev& d) { q_reg(d, 0x8b10, 0); }},
        {"end of list value", [](S::Sis315Dev& d) { q_reg(d, S::kEndList, 1); }},
        {"AGP texture level", [](S::Sis315Dev& d) { q_reg(d, S::tex_stage(0) + S::kTexFilter, 1u << 20); }},
        {"burst length 0", [](S::Sis315Dev& d) { q_even(d), q_put(d, S::kVertexData), q_put(d, S::pkt_len(0)); }},
        {"vertices without a primitive", [](S::Sis315Dev& d) {
             q_reg(d, S::kEndList, 2), q_reg(d, S::kVtxStride, 4u << 20), q_even(d), q_put(d, S::kVertexData), q_put(d, S::pkt_len(12));
             for (uint32_t i = 0; i < 12; ++i) q_put(d, 0);
         }},
        {"coarse Z mode", [](S::Sis315Dev& d) { q_reg(d, S::k8a84, 0x18000000); }},
    };
    for (const Case& c : cases) {
        open_card();
        g_card_errors.clear(), g_collect = true;
        S::Sis315Dev& d = g_sis315;
        check(q_room(d, 64), "room");
        c.emit(d);
        q_publish(d);
        g_collect = false;
        check(!g_card_errors.empty(), "the card takes a stream with %s", c.what);
    }
}

// Combiner words of the vendor ICD (traces env_<format>_<mode>) in the model give the GL texture environment
void test_icd_combiners() {
    struct Word {
        bool rgba;
        uint32_t mode, cw, aw;
    };
    static constexpr Word kWords[] = {
        {true, 0x2100, 0x50560500, 0x50d83000}, {true, 0x1e01, 0x60510500, 0x60c43000}, {true, 0x0104, 0x51810500, 0x50d83000},
        {true, 0x2101, 0x61469401, 0x50c43000}, {true, 0x0be2, 0x21461401, 0x50d83000}, {false, 0x2100, 0x50560500, 0x50c43000},
        {false, 0x1e01, 0x60510500, 0x50c43000}, {false, 0x0104, 0x51810500, 0x50c43000}, {false, 0x2101, 0x60510500, 0x50c43000},
        {false, 0x0be2, 0x21461401, 0x50c43000},
    };
    for (const Word& w : kWords) {
        double worst = 0;
        for (uint32_t i = 0; i < 200; ++i) {
            emu::Color f = random_color(), t = random_color(), k = random_color(), want;
            if (!w.rgba) t.c[3] = 1;
            for (int c = 0; c < 3; ++c) {
                const double cf = f.c[c], ct = t.c[c];
                switch (w.mode) {
                case 0x2100: want.c[c] = cf * ct; break;
                case 0x1e01: want.c[c] = ct; break;
                case 0x0104: want.c[c] = emu::sat(cf + ct); break;
                case 0x2101: want.c[c] = w.rgba ? cf * (1 - t.c[3]) + ct * t.c[3] : ct; break;
                default: want.c[c] = cf * (1 - ct) + k.c[c] * ct; break;
                }
            }
            want.c[3] = w.rgba && w.mode != 0x2101 ? (w.mode == 0x1e01 ? t.c[3] : f.c[3] * t.c[3]) : f.c[3];
            const emu::Color src[8] = {{{0.5, 0.5, 0.5, 0.5}}, {{1, 1, 1, 1}}, k, f, {}, f, t, {}};
            const emu::Color got = emu::combine(w.cw, w.aw, src);
            for (int c = 0; c < 4; ++c) worst = std::max(worst, std::fabs(got.c[c] - want.c[c]));
        }
        check(worst < 1e-9, "ICD words %08x %08x of mode %x (%s texture): error %g", w.cw, w.aw, w.mode, w.rgba ? "RGBA" : "RGB", worst);
    }
}

// Command buffers of the ICD (mesa-remeber tmp/sis315/traces) through the model; the 2D clear packets 968a0005 that
// the kernel refuses are left out with the buffers they are in
void test_icd_streams(const char* dir) {
    DIR* dp = dir ? opendir(dir) : nullptr;
    if (!dp) return (void)printf("ICD traces: none (SIS315_TRACES)\n");
    std::vector<std::string> names;
    while (const dirent* e = readdir(dp)) {
        const std::string n = e->d_name;
        if (n.size() > 4 && n.compare(n.size() - 4, 4, ".txt") == 0 && n.compare(0, 3, "ch_") != 0 && n.compare(0, 6, "chips_") != 0) names.push_back(n);
    }
    closedir(dp);
    std::sort(names.begin(), names.end());
    uint32_t buffers = 0, skipped = 0, refused = 0, outside = 0, traces = 0;
    std::map<std::string, uint32_t> why;
    bool stencil_checked = false;
    for (const std::string& n : names) {
        std::ifstream in(std::string(dir) + "/" + n);
        std::string line;
        std::vector<std::vector<uint32_t>> bufs; // packets as dwords: reg, value or header, data...
        std::vector<bool> keep;
        std::vector<uint32_t> burst;
        uint32_t burst_n = 0;
        auto flush_burst = [&] {
            if (!burst_n) return;
            bufs.back().push_back(0xb68a0000u), bufs.back().push_back(static_cast<uint32_t>(burst.size()));
            bufs.back().insert(bufs.back().end(), burst.begin(), burst.end());
            burst.clear(), burst_n = 0;
        };
        while (std::getline(in, line)) {
            unsigned a, v, k;
            char word[16];
            if (line.compare(0, 6, "CMDBUF") == 0) {
                if (!bufs.empty()) flush_burst();
                bufs.emplace_back(), keep.push_back(true);
            } else if (bufs.empty()) {
                continue;
            } else if (sscanf(line.c_str(), " R %x = %x", &a, &v) == 2) {
                flush_burst(), bufs.back().push_back(a), bufs.back().push_back(v);
            } else if (sscanf(line.c_str(), " BURST %x %u %15s", &a, &k, word) == 3) {
                flush_burst();
                if (a != 0xb68a0000u) keep.back() = false;
                else burst_n = k;
            } else if (burst_n && sscanf(line.c_str(), " [%u] %x", &k, &v) == 2) {
                burst.push_back(v);
            } else if (line.compare(0, 2, "  ") != 0 && !line.empty()) {
                flush_burst();
            }
        }
        if (!bufs.empty()) flush_burst();
        if (bufs.empty()) continue;
        ++traces;
        open_card();
        S::Sis315Dev& d = g_sis315;
        for (size_t i = 0; i < bufs.size(); ++i) {
            if (!keep[i]) {
                ++skipped;
                continue;
            }
            ++buffers;
            g_card_errors.clear(), g_collect = true;
            const std::vector<uint32_t>& p = bufs[i];
            for (size_t j = 0; j < p.size();) {
                if (p[j] == 0xb68a0000u) {
                    const uint32_t len = p[j + 1];
                    if (!q_room(d, len + 4)) break;
                    q_even(d), q_put(d, S::kVertexData), q_put(d, S::pkt_len(len));
                    for (uint32_t m = 0; m < len; ++m) q_put(d, p[j + 2 + m]);
                    j += 2 + len;
                } else {
                    if (!q_room(d, 2)) break;
                    q_reg(d, p[j], p[j + 1]), j += 2;
                }
            }
            q_publish(d);
            g_collect = false;
            if (g_card_errors.empty()) continue;
            const bool unmodelled = g_card_errors[0].compare(0, 13, "not modelled:") == 0;
            ++(unmodelled ? outside : refused), ++why[n + ": " + g_card_errors[0]];
        }
        if (n == "st_wmc.txt") { // glStencilMask 0x3c, glClearStencil 0x5a on a never cleared Z24S8 buffer
            uint32_t bad = 0;
            for (uint32_t y = 0; y < 480; y += 7)
                for (uint32_t x = 0; x < 640; x += 5) bad += g_emu.vram[0x216000 + y * 2560 + x * 4 + 3] != (0x5a & 0x3c);
            check(!bad, "ICD stencil clear through 0x8b0c: %u wrong pixels", bad);
            stencil_checked = true;
        }
    }
    printf("ICD traces: %u traces, %u command buffers through the model, %u refused, %u with what the model leaves out, %u with 2D clear packets not sent\n", traces,
           buffers, refused, outside, skipped);
    std::map<std::string, uint32_t> kinds; // the reasons without the trace names
    for (const auto& w : why) kinds[w.first.substr(w.first.find(": ") + 2)] += w.second;
    for (const auto& k : kinds) printf("  %s (%u)\n", k.first.c_str(), k.second);
    check(!refused, "the model refuses %u command buffers of the ICD", refused);
    check(stencil_checked || traces == 0, "trace st_wmc");
}

} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    open_card(), test_env(20);
    test_icd_combiners();
    test_icd_streams(getenv("SIS315_TRACES"));
    test_rejects();
    test_notes();
    test_fences();
    test_modes();
    test_window_depth(), test_upload(), test_levels(), test_2d(rounds), test_render_to_texture(rounds), test_pictures(rounds), test_max_lod();
    printf("SIS315 TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0); // the shader cache of card_draw stays
}
