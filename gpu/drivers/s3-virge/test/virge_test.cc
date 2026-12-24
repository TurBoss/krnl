// Host test of the S3 ViRGE driver: what it writes to the registers of an emulated card gives the picture the
// software pipe draws from the same state and triangles
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/s3-virge/driver.cc"
#include "drivers/s3-virge/virge_display.cc"
#include "drivers/s3-virge/virge_2d.cc"
#include "drivers/s3-virge/virge_3d.cc"
namespace fb { using namespace virge; }
#include "drivers/s3-virge/test/emu.h"
#include "drivers/common/test/fixed_driver.h"

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}

static emu::Card g_emu;

namespace fb::virge {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write(static_cast<uint32_t>(off), v); }
} // namespace fb::virge

namespace {

using fb::g_virge;

// The VGA registers: sequencer and CRTC as plain indexed registers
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

enum CardKind { kDx, kGx2, kCards };
const char* const kName[kCards] = {"ViRGE/DX", "ViRGE/GX2"};
constexpr uint32_t kVram = 4u << 20;

void open_card(CardKind k) {
    g_emu = emu::Card{};
    g_emu.gx2 = k == kGx2;
    g_emu.vram.assign(kVram, 0), std::fill(g_vram.begin(), g_vram.end(), 0);
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    g_vga = Vga{};
    fb::VirgeDev& s = g_virge;
    s = fb::VirgeDev{};
    s.chip = k == kGx2 ? fb::Chip::kGx2 : fb::Chip::kDxGx;
    s.mmio = 0x1000, s.io.in = vga_in, s.io.out = vga_out;
    s.scratch = kVram - fb::kScratchBytes;
    s.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), s.base.vram_bytes = s.scratch;
    s.base.width = kW, s.base.height = kH, s.base.pitch = kW * 2, s.base.bpp = 16, s.base.mode_missing = on_missing;
    s.base.hw_wait_idle = fb::virge_wait_idle, s.base.hw_fence = fb::virge_hw_fence, s.base.hw_fence_passed = fb::virge_hw_fence_passed;
    fb::virge_init_2d(&s), fb::virge_init_pipe(s.base);
    g_rig.name = kName[k], g_rig.dev = &s.base, g_rig.vram = &g_emu.vram;
    g_rig.caps = {}, s.base.pipe_caps(dev(), g_rig.caps);
    g_rig.units = 1, g_rig.in_range = true, g_rig.lod_clamps = true, g_rig.stipple4 = false, g_rig.mixed_clamps = false, g_rig.persp_mip = false;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kAddEnv;
    g_rig.color_fmts = {PipeFmt::kB5G5R5A1Unorm, PipeFmt::kB8G8R8Unorm};
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ16Unorm; };
    g_rig.depth_at = 3u << 19, g_rig.tex_at = 2u << 20, g_rig.second_at = 3u << 20;
    // what the engine draws exactly: the nearest level, one filter where the level stays, one wrap mode, an opaque border, alpha blending over the target,
    // fog by the vertex alpha where blending leaves it free, no secondary colour, alpha test or stencil
    // One scene in four keeps the noted modes that are not closest modes for the software draws.
    g_rig.scene = [](P::State& st, P::Fixed& f) {
        const bool soft = one_in(4);
        for (P::TexBinding& b : st.tex[1]) {
            P::Sampler& m = b.samp;
            if (m.mip == abi::PipeMipFilter::kLinear) m.mip = abi::PipeMipFilter::kNearest;
            if (m.mip == abi::PipeMipFilter::kNone) m.mag = m.min; // one filter per triangle, perspective ones change between them
            m.wrap[1] = m.wrap[0];
            if (!soft) m.border[3] = 1;
            // the border colour register has the precision of the texels
            const float steps = b.tex.fmt == PipeFmt::kB4G4R4A4Unorm ? 15 : b.tex.fmt == PipeFmt::kB5G5R5A1Unorm ? 31 : 255;
            for (int k = 0; k < 3; ++k) m.border[k] = std::round(m.border[k] * steps) / steps;
        }
        if (soft) return;
        using F = abi::PipeBlendFactor;
        P::Blend& bl = st.blend[0];
        if (bl.enable && !(bl.src_rgb == F::kOne && bl.dst_rgb == F::kZero)) bl.src_rgb = bl.src_a = F::kSrcAlpha, bl.dst_rgb = bl.dst_a = F::kOneMinusSrcAlpha;
        f.frag_flags &= ~abi::kPipeFragColorSum, f.alpha_func = PipeCompare::kAlways, st.ds.stencil = false;
        fb::virge::Stage sg;
        const bool tex = (f.unit[0].flags & abi::kPipeEnvEnable) && fb::virge::stage(fb::Env{f.unit[0].env, 0}, sg) && sg.tex;
        const bool blend = bl.enable && bl.src_rgb == F::kSrcAlpha;
        if (!tex || (blend && !(sg.alpha_tex && !sg.lit))) f.fog = abi::PipeFog::kOff;
    };
    g_rig.open = [k] { open_card(k); };
    g_rig.fragment = [](const P::State&, uint32_t, const emu::Color&, const emu::Color*, emu::Color&) { return false; }; // test_env is not run
    g_rig.finish = [] { fb::virge_wait_idle(dev()); };
    g_rig.counts = [] {
        char t[160];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(t, sizeof(t), "%lu triangles, %lu fills, %lu copies, %lu expansions, %lu register writes", n(g_emu.triangles), n(g_emu.fills), n(g_emu.copies),
                 n(g_emu.monos), n(g_emu.words));
        return std::string(t);
    };
}

// The 2D hooks at 8, 15/16 and 24 bits per pixel: every byte of the card's memory after each
void test_2d_depths(uint32_t rounds) {
    g_rig.open();
    for (const uint32_t cpp : {1u, 2u, 3u}) {
        dev()->bpp = cpp * 8;
        std::vector<uint8_t> want = vram();
        for (uint32_t round = 0; round < rounds; ++round) {
            const uint32_t op = rnd(6), pitch_px = 8 * (8 + rnd(120)), pitch = pitch_px * cpp, rows = 4 + rnd(150);
            const uint32_t at = 8 * rnd(100000), from = one_in(2) ? at : 8 * rnd(100000);
            const uint32_t w = 1 + rnd(std::min(pitch_px, 2047u)), h = 1 + rnd(rows - 1), x = rnd(pitch_px - w + 1), y = rnd(rows - h + 1);
            const uint32_t sx = rnd(pitch_px - w + 1), sy = rnd(rows - h + 1), mask = (1u << (8 * cpp)) - 1, c = rnd(~0u) & mask, c2 = rnd(~0u) & mask;
            if (uint64_t{std::max(at, from)} + uint64_t{rows} * pitch > dev()->vram_bytes) continue;
            g_where = g_rig.name + ", 2D " + std::to_string(cpp * 8) + " bpp, hook " + std::to_string(op);
            auto px = [&](uint32_t base, uint32_t xx, uint32_t yy) { return &want[base + yy * pitch + xx * cpp]; };
            bool ok = false;
            std::vector<uint8_t> before = want;
            if (op == 0 || op == 4) {
                const fb::Area a{at, pitch, x, y};
                ok = op == 0 ? dev()->hw_fill_rect(dev(), at, pitch_px, x, y, w, h, c) : dev()->hw_fill_area(dev(), a, w, h, cpp, c);
                for (uint32_t j = 0; j < h; ++j)
                    for (uint32_t i = 0; i < w; ++i) memcpy(px(at, x + i, y + j), &c, cpp);
            } else if (op == 1 || op == 5) {
                const bool apart = at + uint64_t{rows} * pitch <= from || from + uint64_t{rows} * pitch <= at;
                if (at != from && !apart) continue; // the hooks take whole surfaces
                for (uint32_t i = 0; i < 2048; ++i) want[from + rnd(rows * pitch)] = static_cast<uint8_t>(rnd(256));
                vram() = want, before = want;
                const fb::Area d{at, pitch, x, y}, r{from, pitch, sx, sy};
                ok = op == 1 ? dev()->hw_blit_2d(dev(), at, from, pitch_px, x, y, sx, sy, w, h) : dev()->hw_copy_area(dev(), d, r, w, h, cpp);
                for (uint32_t j = 0; j < h; ++j) memcpy(px(at, x, y + j), &before[from + (sy + j) * pitch + sx * cpp], w * cpp);
            } else if (op == 2) {
                const uint32_t row = (w + 7) / 8;
                std::vector<uint8_t> bits(size_t{row} * h);
                for (uint8_t& b : bits) b = static_cast<uint8_t>(rnd(256));
                ok = dev()->hw_blit_mono1bpp(dev(), at, pitch_px, x, y, w, h, c, c2, bits.data(), bits.size());
                for (uint32_t j = 0; j < h; ++j)
                    for (uint32_t i = 0; i < w; ++i) memcpy(px(at, x + i, y + j), bits[j * row + i / 8] >> (7 - i % 8) & 1 ? &c : &c2, cpp);
            } else {
                const uint64_t bytes = 1 + rnd(200000);
                if (at + bytes > dev()->vram_bytes) continue;
                ok = dev()->hw_vram_clear(dev(), at, bytes);
                memset(&want[at], 0, bytes);
            }
            g_rig.finish();
            check(ok && same_memory(want), "%s, %ux%u at %u,%u from %u,%u of %x/%x, pitch %u", g_where.c_str(), w, h, x, y, sx, sy, at, from, pitch);
            want = vram();
        }
    }
    dev()->bpp = 16;
}

// After triangles the first scanline of the next BitBLT lands in the scratch memory, not in the picture
void test_flush_3d() {
    g_rig.open();
    g_where = g_rig.name + ", 2D after 3D";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G5R5A1Unorm, kColorAt);
    Triangles tri;
    random_triangles(tri, 4, 0, *st, false, false, false);
    for (uint32_t i = 0; i < tri.b.verts; ++i) { // inside the coordinates of the engine
        float* v = &tri.data[i * tri.b.stride];
        v[0] = std::clamp(v[0], 0.0f, 300.0f), v[1] = std::clamp(v[1], 0.0f, 190.0f);
    }
    check(dev()->draw_tris(dev(), *st, tri.b), "%s: draw", g_where.c_str());
    const std::vector<uint8_t> before = vram();
    check(dev()->hw_fill_rect(dev(), 3u << 20, 64, 0, 0, 64, 4, 0x1234), "%s: fill", g_where.c_str());
    g_rig.finish();
    std::vector<uint8_t> want = before;
    for (uint32_t i = 0; i < 64 * 4; ++i) want[(3u << 20) + 2 * i] = 0x34, want[(3u << 20) + 2 * i + 1] = 0x12;
    check(same_memory(want) && g_emu.garbage_rows == 1, "%s: the fill", g_where.c_str());
}

// The depth buffer of a window: gpu-srv sizes it and reads it back through the driver
void test_window_depth() {
    g_rig.open();
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    gpusrv::PipeClient* pc = gpusrv::pipe_client_create();
    check(gpusrv::pipe_set_fixed(dev(), *pc), "%s: fixed level", g_rig.name.c_str());
    for (const uint32_t w : {kW, 317u}) {
        const uint32_t pitch = w * 2;
        gpusrv::BoView v;
        v.in_vram = true, v.vram = g_rig.depth_at, v.width = w, v.height = kH, v.pitch = pitch, v.bpp = 16, v.flags = abi::kGemFlagDepth;
        const uint64_t bytes = gpusrv::zs_layout_bytes(dev(), PipeFmt::kZ16Unorm, w, kH, pitch, pc);
        v.size = std::max(bytes, uint64_t{pitch} * kH);
        check(bytes && gpusrv::bo_driver_zs(dev(), v, pc), "%s: depth of a window %u wide", g_rig.name.c_str(), w);
        st->zs = window(PipeFmt::kZ16Unorm, g_rig.depth_at), st->zs.width = st->zs.tex_width = w, st->scissor_en = true;
        P::Clear c;
        c.mask = abi::kPipeClearDepth | abi::kPipeClearNoMasks;
        std::vector<uint32_t> want(size_t{w} * kH), got(want.size());
        for (uint32_t i = 0; i < 40; ++i) {
            st->scissor = {i ? rnd(w) : 0, i ? rnd(kH) : 0, i ? 1 + rnd(150) : w, i ? 1 + rnd(100) : kH};
            const uint32_t z = rnd(0x10000);
            c.depth = static_cast<float>(z) / 65535;
            check(dev()->pipe_clear(dev(), *st, c), "%s: clear", g_rig.name.c_str());
            for (uint32_t y = st->scissor.y; y < std::min(kH, st->scissor.y + st->scissor.h); ++y)
                for (uint32_t x = st->scissor.x; x < std::min(w, st->scissor.x + st->scissor.w); ++x) want[y * w + x] = z;
        }
        g_rig.finish();
        bool ok = gpusrv::bo_read_zs(dev(), v, {0, 0, w, kH}, got.data());
        uint32_t bad = 0;
        for (size_t i = 0; i < want.size(); ++i) bad += distance(PipeFmt::kZ16Unorm, got[i] & 0xffff, want[i]) > 1;
        check(ok && !bad, "%s: %u pixels of the depth of a window %u wide", g_rig.name.c_str(), bad, w);
    }
}

// A level drawn texel for texel over a quad of its size, replaced, into a 24 bpp window
uint32_t level_differs(const P::TexBinding& b, uint32_t level) {
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    *f = {};
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8Unorm, kColorAt), st->tex[1][0] = b;
    f->unit[0].flags = abi::kPipeEnvEnable;
    plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
    const float w = static_cast<float>(std::max(b.tex.width >> level, 1u)), h = static_cast<float>(std::max(b.tex.height >> level, 1u));
    float tc[4][3] = {};
    corners(b.tex, level, 0, tc);
    std::vector<float> data;
    quad(data, 1, 0, w, h, 0, ~0u, tc);
    fb::tnl::Batch tri;
    tri.data = data.data(), tri.verts = 6, tri.stride = 10, tri.units = 1;
    g_notes.clear();
    check(dev()->draw_tris(dev(), *st, tri), "%s: draw", g_where.c_str());
    on_reference(*st, nullptr, &tri);
    g_rig.finish();
    check(g_notes.empty(), "%s: notes", g_where.c_str());
    const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < static_cast<uint32_t>(h); ++y)
        for (uint32_t x = 0; x < static_cast<uint32_t>(w); ++x) bad += distance(PipeFmt::kB8G8R8Unorm, hw[y * kW + x], sw[y * kW + x]) > 1;
    return bad;
}

// Every level of textures of each format, size and target in their squares
void test_levels_virge() {
    g_rig.open();
    struct Kind {
        PipeTexTarget target;
        uint32_t w, h;
    };
    static constexpr Kind kKinds[] = {{PipeTexTarget::k2D, 128, 32}, {PipeTexTarget::k2D, 16, 64}, {PipeTexTarget::k2D, 1, 8}, {PipeTexTarget::k1D, 64, 1}, {PipeTexTarget::k2D, 128, 2}};
    for (const Kind& k : kKinds)
        for (const PipeFmt fmt : {PipeFmt::kB8G8R8A8Unorm, PipeFmt::kB4G4R4A4Unorm, PipeFmt::kB5G5R5A1Unorm})
            for (const abi::PipeWrap wrap : {abi::PipeWrap::kRepeat, abi::PipeWrap::kClampToBorder}) {
                uint32_t levels = 1;
                while (std::max(k.w, k.h) >> levels) ++levels;
                P::Texture t = make_texture(k.target, k.w, k.h, fmt, levels, g_rig.tex_at);
                for (uint32_t level = 0; level < t.levels; ++level) {
                    P::TexBinding b;
                    b.tex = t, b.tex.base_level = level, b.samp.mip = abi::PipeMipFilter::kNone, b.samp.mag = b.samp.min = abi::PipeFilter::kNearest;
                    b.samp.wrap[0] = b.samp.wrap[1] = wrap, b.samp.border[3] = 1;
                    g_where = g_rig.name + ", levels";
                    const uint32_t bad = level_differs(b, level);
                    if (!check(!bad, "%s: target %u %ux%u format %u wrap %u level %u: %u pixels differ", g_rig.name.c_str(), static_cast<uint32_t>(k.target), k.w, k.h,
                               static_cast<uint32_t>(fmt), static_cast<uint32_t>(wrap), level, bad))
                        return;
                }
            }
}

// A texture written between two draws that have the rest of the state in common
void test_upload_virge() {
    g_rig.open();
    g_where = g_rig.name + ", upload";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8Unorm, kColorAt);
    f->unit[0].flags = abi::kPipeEnvEnable;
    plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
    P::TexBinding& b = st->tex[1][0];
    b.tex = make_texture(PipeTexTarget::k2D, 8, 8, PipeFmt::kB8G8R8A8Unorm, 1, g_rig.tex_at), b.samp.mip = abi::PipeMipFilter::kNone;
    Triangles tri;
    random_triangles(tri, 1, 1, *st, false, false, false);
    const float at[3][2] = {{0, 0}, {2 * kW, 0}, {0, 2 * kH}};
    for (uint32_t i = 0; i < 3; ++i) memcpy(&tri.data[i * tri.b.stride], at[i], 8);
    for (uint32_t i = 0; i < 4; ++i) {
        const std::vector<uint32_t> px(64, rnd(~0u));
        const bool ok = dev()->pipe_tex_write(dev(), b.tex, 0, 0, 0, 0, 8, 8, px.data()) && dev()->draw_tris(dev(), *st, tri.b);
        g_rig.finish();
        check(ok && pixels(st->color[0], true) == std::vector<uint32_t>(size_t{kW} * kH, px[0] & 0xffffff), "%s %u", g_where.c_str(), i);
    }
}

// A long perspective triangle replaced by a texture: with Gouraud colours the driver halves it, the texture stays
// perspective correct across the halves
void test_split_persp() {
    g_rig.open();
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8Unorm, kColorAt);
    f->unit[0].flags = abi::kPipeEnvEnable;
    plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
    P::TexBinding& b = st->tex[1][0];
    b.tex = make_texture(PipeTexTarget::k2D, 64, 64, PipeFmt::kB8G8R8A8Unorm, 1, g_rig.tex_at);
    b.samp.mip = abi::PipeMipFilter::kNone, b.samp.mag = b.samp.min = abi::PipeFilter::kNearest;
    b.samp.wrap[0] = b.samp.wrap[1] = abi::PipeWrap::kRepeat;
    std::vector<uint32_t> texels(64 * 64);
    for (uint32_t& t : texels) t = rnd(~0u);
    check(dev()->pipe_tex_write(dev(), b.tex, 0, 0, 0, 0, 64, 64, texels.data()), "%s: texture", g_rig.name.c_str());
    memcpy(g_mem + b.tex.mem.vram, texels.data(), texels.size() * 4); // the reference's copy, texels apart
    P::Clear c;
    c.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
    check(clear_both(*st, c), "%s: clear", g_rig.name.c_str());
    for (const bool gouraud : {false, true}) {
        g_where = g_rig.name + (gouraud ? ", halved perspective triangle" : ", perspective triangle");
        static constexpr float kAt[3][5] = {{2, 3, 1.6f, 0, 0}, {317, 40, 0.3f, 3, 0.5f}, {30, 197, 0.9f, 0.4f, 2.5f}}; // x, y, 1/w, s, t
        std::vector<float> data(3 * 10, 0.0f);
        for (uint32_t i = 0; i < 3; ++i) {
            fb::tnl::Vertex v;
            v.x = kAt[i][0], v.y = kAt[i][1], v.z = 0.5f, v.rhw = kAt[i][2];
            v.argb = gouraud ? 0xff000000u | 0x7fu << (8 * i) : 0xff808080u, v.spec = 0xff000000u;
            memcpy(&data[i * 10], &v, sizeof(v));
            const float q = kAt[i][2], tc[4] = {kAt[i][3] * q, kAt[i][4] * q, 0, q};
            memcpy(&data[i * 10 + 6], tc, sizeof(tc));
        }
        fb::tnl::Batch tri;
        tri.data = data.data(), tri.verts = 3, tri.stride = 10, tri.units = 1;
        const uint64_t before = g_emu.triangles;
        g_notes.clear();
        check(dev()->draw_tris(dev(), *st, tri), "%s: draw", g_where.c_str());
        on_reference(*st, nullptr, &tri);
        g_rig.finish();
        const uint64_t n = g_emu.triangles - before;
        check(g_notes.empty() && (gouraud ? n > 2 : n == 1), "%s: %lu triangles", g_where.c_str(), static_cast<unsigned long>(n));
        const std::vector<uint32_t> hw = pixels(st->color[0], true), sw = pixels(st->color[0], false);
        uint32_t bad = 0;
        for (size_t i = 0; i < hw.size(); ++i) bad += distance(PipeFmt::kB8G8R8Unorm, hw[i], sw[i]) > 1;
        check(bad < 100, "%s: %u pixels differ", g_where.c_str(), bad);
    }
}

// One mode the engine lacks in each draw: the note of it, and the triangle anyway
void note_virge(const char* name, const P::Texture* tex, const std::function<void(P::State&, P::Fixed&)>& set) {
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8Unorm, kColorAt), st->zs = window(PipeFmt::kZ16Unorm, g_rig.depth_at);
    plain_env(f->unit[0].env);
    if (tex) {
        f->unit[0].flags = abi::kPipeEnvEnable, st->tex[1][0].tex = *tex;
        P::Sampler& m = st->tex[1][0].samp;
        m.mip = abi::PipeMipFilter::kNone, m.min = m.mag, m.border[3] = 1;
    }
    set(*st, *f);
    Triangles tri;
    random_triangles(tri, 1, tex ? 1 : 0, *st, false, false, false);
    for (uint32_t i = 0; i < 3; ++i) { // inside the coordinates of the engine
        float* v = &tri.data[i * tri.b.stride];
        v[0] = std::clamp(v[0], 0.0f, 300.0f), v[1] = std::clamp(v[1], 0.0f, 190.0f);
    }
    tri.b.fill = true;
    g_notes.clear(), g_where = name;
    const bool ok = dev()->draw_tris(dev(), *st, tri.b);
    g_rig.finish();
    check(ok && g_notes.size() == 1 && g_notes.count(name), "note \"%s\"", name);
    note_in_software(name, *st, tri);
}

void test_notes() {
    open_card(kDx);
    const P::Texture t = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 6, g_rig.tex_at);
    using F = abi::PipeBlendFactor;
    note_virge("blend equation", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].enable = true, s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kMin; });
    note_virge("blend factor", nullptr, [](P::State& s, P::Fixed&) { s.blend[0].enable = true, s.blend[0].src_rgb = s.blend[0].src_a = F::kConstColor; });
    note_virge("alpha test", nullptr, [](P::State&, P::Fixed& f) { f.alpha_func = PipeCompare::kGreater; });
    note_virge("stencil", nullptr, [](P::State& s, P::Fixed&) { s.ds.stencil = true; });
    note_virge("fog", nullptr, [](P::State&, P::Fixed& f) { f.fog = abi::PipeFog::kLinear; });
    note_virge("secondary colour per vertex", nullptr, [](P::State&, P::Fixed& f) { f.frag_flags = abi::kPipeFragColorSum; });
    note_virge("texture environment", &t, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kSubtract); });
    note_virge("texture environment scale", &t, [](P::State&, P::Fixed& f) { f.unit[0].env.shift_rgb = 1; });
    note_virge("texture wrap mode", &t, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = s.tex[1][0].samp.wrap[1] = abi::PipeWrap::kClampToEdge; });
    note_virge("different wrap modes for s and t", &t, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[1] = abi::PipeWrap::kClampToBorder; });
    note_virge("linear filter between levels", &t, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mip = abi::PipeMipFilter::kLinear; });
    note_virge("fog", &t, [](P::State& s, P::Fixed& f) { f.fog = abi::PipeFog::kLinear, s.blend[0].enable = true, s.blend[0].src_rgb = F::kSrcAlpha, s.blend[0].dst_rgb = F::kOneMinusSrcAlpha; });
    printf("notes: %u states drawn in software\n", g_note_software);
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    if (getenv("VIRGE_ONLY_PICTURES")) {
        open_card(kDx), test_levels_virge(), test_pictures(rounds);
        printf("VIRGE TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
        fflush(stdout), _Exit(g_fail ? 1 : 0);
    }
    test_notes();
    for (int i = 0; i < kCards; ++i) {
        open_card(static_cast<CardKind>(i));
        test_2d_depths(rounds / 2 + 10), test_flush_3d(), test_window_depth(), test_upload_virge(), test_split_persp(), test_levels_virge(), test_pictures(rounds);
    }
    printf("VIRGE TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0); // the shader cache of card_draw stays
}
