// Haswell draws that store: state bits, binding tables and batches of the pipe hooks on a fake device, decoded by Mesa
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#define main snb_main
#include "test.cc"
#undef main
#include "drivers/intel-common/render_state.h"
#include <chrono>
#include <map>
#include <algorithm>
#include <vector>

extern "C" unsigned dec_pci;

namespace {

struct Found {
    uint32_t vs = 0, gs = 0, wm1 = 0, wm2 = 0, ps4 = 0, draws = 0, flags = 0, bt[3] = {}; // VS, GS, PS
    uint64_t state = 0;
};

Found parse(uint64_t at) {
    Found f;
    const uint32_t* c = mem_at(at);
    for (uint32_t len; c[0] != 0x05000000u; c += len) {
        const uint32_t h = c[0];
        len = h >> 29 == 0 ? (h >> 23 < 0x10 ? 1 : (h & 0x3f) + 2) : h >> 16 == 0x6904 || (h >> 27) == 13 ? 1 : (h & 0xff) + 2;
        switch (h >> 16) {
        case 0x6101: f.state = c[2] & ~0xfffu; break;
        case 0x7810: f.vs = c[2]; break;
        case 0x7811: f.gs = c[2]; break;
        case 0x7814: f.wm1 = c[1], f.wm2 = c[2]; break;
        case 0x7820: f.ps4 = c[4]; break;
        case 0x7826: f.bt[0] = c[1]; break;
        case 0x7829: f.bt[1] = c[1]; break;
        case 0x782a: f.bt[2] = c[1]; break;
        case 0x7b00: ++f.draws; break;
        }
    }
    return f;
}

// Adds a store to buffer 2 and to image 1
void add_stores(S::Module& m) {
    const S::Dst none{S::File::kNone, 15, false, 0, 0, S::kNoRel};
    m.sbuf(2, true), m.image(1, S::TexTarget::k2D, S::TexRet::kUint, true);
    m.emit(S::Op::kStG, none, S::msrc(m.imm_u(0, 0, 0, 0)), S::msrc(m.imm_u(1, 2, 3, 4))).unit = 2;
    S::Inst& i = m.emit(S::Op::kStImg, none, S::msrc(m.imm_u(0, 0, 0, 0)), S::msrc(m.imm_u(5, 6, 7, 8)));
    i.unit = 1, i.target = S::TexTarget::k2D;
}

S::Module stage(S::Stage s, bool stores, bool color = true) {
    S::Module m;
    m.stage = s;
    if (s == S::Stage::kVertex) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kPosition)), S::isrc(m.input(S::Sem::kGeneric, 0)));
    if (stores) add_stores(m);
    if (s == S::Stage::kFragment && color) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor)), S::msrc(m.imm_f(1, 1, 1, 1)));
    if (s != S::Stage::kGeometry) return m;
    m.gs_in = m.gs_out = S::GsPrim::kTriangles, m.gs_max_vertices = 3;
    const uint32_t ip = m.input(S::Sem::kPosition), op = m.output(S::Sem::kPosition);
    for (uint16_t v = 0; v < 3; ++v) {
        S::Src a = S::isrc(ip);
        a.buf = v;
        m.emit(S::Op::kMov, S::odst(op), a), m.emit(S::Op::kEmit);
    }
    return m;
}

// The table of a stage has the surfaces of the buffer and of the image
void check_table(Device& d, const Found& f, uint32_t k, const P::Mem& buf, const P::Image& img) {
    const uint32_t* t = mem_at(f.state + f.bt[k]);
    const uint32_t *b = mem_at(f.state + t[eu::kBtBuf + 2]), *i = mem_at(f.state + t[eu::kBtImage]);
    auto bytes = [](const uint32_t* s) { return (s[2] & 0x7f) + ((s[2] >> 16 & 0x3fff) << 7) + (s[3] >> 21 << 21) + 1; };
    CHECK(b[0] >> 29 == 4 && (b[0] >> 18 & 0x1ff) == 511 && b[1] == kPoolAt + buf.vram && bytes(b) == buf.size);
    CHECK(i[0] >> 29 == 4 && (i[0] >> 18 & 0x1ff) == 511 && i[1] == kPoolAt + img.tex.mem.vram && bytes(i) == img.tex.mem.size);
}

// What the command streamer does until a walker: its registers, and whether the walker runs
bool walker_runs(Device& d, uint64_t at, const uint32_t (&counts)[3], uint32_t& walkers) {
    std::vector<uint32_t> r(0x10000 / 4);
    bool pred = true, runs = false;
    const uint32_t* c = mem_at(at);
    for (uint32_t len; c[0] != 0x05000000u; c += len) {
        const uint32_t h = c[0], op = h >> 23;
        len = h >> 29 == 0 ? (op < 0x10 ? 1 : (h & 0x3f) + 2) : h >> 16 == 0x6904 || (h >> 27) == 13 ? 1 : h >> 24 == 0x70 ? (h & 0xffff) + 2 : (h & 0xff) + 2;
        auto reg = [&](uint32_t k) -> uint32_t& { return r[(c[k] & 0xffff) / 4]; };
        if (op == 0x22) for (uint32_t k = 1; k + 1 < len; k += 2) reg(k) = c[k + 1];
        else if (op == 0x29) reg(1) = *mem_at(c[2]);
        else if (op == 0x2a) reg(2) = reg(1);
        else if (op == 0x1a) {
            uint64_t a = 0, b = 0, acc = 0;
            for (uint32_t k = 1; k < len; ++k) {
                const uint32_t o = c[k] >> 20, x = c[k] >> 10 & 0x3ff, y = c[k] & 0x3ff;
                uint32_t* g = &r[0x2600 / 4];
                if (o == 0x80) (x == 32 ? a : b) = g[2 * y] | uint64_t{g[2 * y + 1]} << 32;
                else if (o == 0x102) acc = a & b;
                else if (o == 0x103) acc = a | b;
                else if (o == 0x180 && y == 49) g[2 * x] = static_cast<uint32_t>(acc), g[2 * x + 1] = static_cast<uint32_t>(acc >> 32);
                else CHECK(false);
            }
        } else if (op == 0x0c) {
            const uint32_t* g = &r[0x2400 / 4];
            const uint32_t cmp = h & 3, comb = h >> 3 & 3, load = h >> 6 & 3;
            CHECK(cmp != 3);
            const bool v = cmp == 0 || (cmp == 2 && g[0] == g[2] && g[1] == g[3]);
            const bool n = comb == 0 ? v : comb == 1 ? v && pred : comb == 2 ? v || pred : v != pred;
            if (load >= 2) pred = load == 2 ? n : !n;
        } else if (h >> 16 == 0x7105) {
            CHECK((h >> 8 & 1) && (h >> 10 & 1)), ++walkers, runs = pred;
            for (uint32_t k = 0; k < 3; ++k) CHECK(r[0x2500 / 4 + k] == counts[k]);
        }
    }
    return runs;
}

// Each slice of each level of a 3D texture as a 2D image lies where the whole level has it, and is one slice long
void image_slices(Device& d) {
    P::Image im;
    im.tex.fmt = abi::PipeFmt::kR32Uint, im.tex.target = abi::PipeTexTarget::k3D;
    im.tex.width = im.tex.height = 16, im.tex.depth = 8, im.tex.levels = 3;
    im.tex.mem = {1u << 20, P::linear_size(im.tex.fmt, im.tex.target, 16, 16, 8, 3)};
    for (im.level = 0; im.level < 3; ++im.level) {
        const uint32_t w = 16u >> im.level, n = 8u >> im.level;
        ImageLevel all, one;
        im.slice = false, im.tex.first_layer = 0;
        if (!image_level(d, im, all) || all.depth != n || all.texels != w * w * n) ++g_fail, std::printf("level %u\n", im.level);
        im.slice = true;
        for (im.tex.first_layer = 0; im.tex.first_layer < n; ++im.tex.first_layer)
            if (!image_level(d, im, one) || one.depth != 1 || one.texels != w * w || one.offset != all.offset + w * w * 4 * im.tex.first_layer)
                ++g_fail, std::printf("level %u slice %u\n", im.level, im.tex.first_layer);
    }
}

// A raw surface has at most 1 GiB (PRM, RENDER_SURFACE_STATE: "can range from 1 to 2^30")
void raw_limit(Device& d) {
    S::Module m;
    m.stage = S::Stage::kCompute;
    m.local_size[0] = m.local_size[1] = m.local_size[2] = 1;
    m.image(0, S::TexTarget::k2D, S::TexRet::kFloat, true);
    S::Inst& w = m.emit(S::Op::kStImg, S::Dst{S::File::kNone, 15, false, 0, 0, S::kNoRel}, S::msrc(m.imm_u(0, 0, 0, 0)), S::msrc(m.imm_u(0, 0, 0, 0)));
    w.unit = 0, w.target = S::TexTarget::k2D;
    P::State st;
    st.cs = d.pipe_shader_create(&d, m), st.cs_ir = &m;
    CHECK(st.cs);
    P::Texture& x = st.img[0].tex;
    x.target = abi::PipeTexTarget::k2D, x.width = 16384, x.depth = x.levels = 1;
    for (uint32_t height : {64u, 8192u, 8193u, 16384u}) {
        x.fmt = P::PipeFmt::kR32G32Uint, x.height = height, x.mem = {0, uint64_t{16384} * height * 8};
        d.pipe_reason = nullptr;
        const bool ok = d.pipe_dispatch(&d, st, {{1, 1, 1}, {}});
        const bool refused = d.pipe_reason && std::strstr(d.pipe_reason, "image too large");
        std::printf("raw image of %u MiB: %s\n", height / 8, ok ? "taken" : d.pipe_reason ? d.pipe_reason : "no reason");
        CHECK(refused == (height > 8192));
    }
    d.pipe_reason = nullptr;
}

float as_float(uint32_t v) { float f; std::memcpy(&f, &v, 4); return f; }

// The last stage picks one of 16 viewports and one of three layers, clips two distances and culls with two more
void viewports(Device& d) {
    for (uint32_t k = 0; k < 8; ++k) {
        const bool geom = k & 1, picks = k & 2, culls = k & 4;
        S::Module vs = stage(S::Stage::kVertex, false), gs = stage(S::Stage::kGeometry, false), fs = stage(S::Stage::kFragment, false);
        S::Module& last = geom ? gs : vs;
        const auto out = [&](S::Sem sem, uint8_t mask, S::Src v) {
            S::Dst o = S::odst(last.output(sem));
            o.mask = mask, last.outputs[last.outputs.size() - 1].mask = mask;
            last.emit(S::Op::kMov, o, v);
        };
        const size_t n = last.code.size();
        if (picks) out(S::Sem::kViewport, 1, S::msrc(last.imm_u(5, 5, 5, 5))), out(S::Sem::kLayer, 1, S::msrc(last.imm_u(2, 2, 2, 2)));
        if (culls) out(S::Sem::kClipDist, 3, S::msrc(last.imm_f(1, 1, 1, 1))), out(S::Sem::kCullDist, 3, S::msrc(last.imm_f(1, 1, 1, 1)));
        if (geom && last.code.size() > n) { // outputs come before the first vertex, and hold for all here
            std::vector<S::Inst> c(last.code.begin(), last.code.end());
            std::rotate(c.begin(), c.begin() + static_cast<long>(n), c.end());
            for (size_t i = 0; i < c.size(); ++i) last.code[i] = c[i];
        }
        P::State st;
        st.vs = d.pipe_shader_create(&d, vs), st.fs = d.pipe_shader_create(&d, fs), st.vs_ir = &vs, st.fs_ir = &fs;
        if (geom) st.gs = d.pipe_shader_create(&d, gs), st.gs_ir = &gs;
        CHECK(st.vs && st.fs && (st.gs || !geom));
        st.ncolor = 1;
        st.color[0] = {.mem = {4u << 20, 256 * 256 * 4}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kB8G8R8A8Unorm};
        st.vb[0] = {.mem = {6u << 20, 4096}, .stride = 16};
        st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.nattrib = 1;
        st.rs.clip_mask = 3;
        st.views = picks ? 16 : 1;
        st.vp = {0, 0, 16, 16, 0, 1};
        for (uint32_t i = 1; i < st.views; ++i) st.more_views[i - 1] = {{16.0f * i, 8, 16, 32, 0.01f * i, 1}, i % 2 == 1, {16 * i + 3, 9, 5, 6}};
        P::Draw dr;
        dr.count = 3;
        CHECK(d.pipe_draw(&d, st, dr) && draws_submit(d));
        const uint32_t *c = mem_at(g_batch_at.back()), *clip = nullptr, *sf = nullptr, *cc = nullptr, *sc = nullptr;
        uint64_t state = 0;
        for (uint32_t len; c[0] != 0x05000000u; c += len) {
            const uint32_t h = c[0];
            len = h >> 29 == 0 ? (h >> 23 < 0x10 ? 1 : (h & 0x3f) + 2) : h >> 16 == 0x6904 || (h >> 27) == 13 ? 1 : (h & 0xff) + 2;
            if (h >> 16 == 0x6101) state = c[3] & ~0xfffu; // dynamic state
            if (h >> 16 == 0x7812) clip = c;
            if (h >> 16 == 0x7821) sf = mem_at(state + c[1]);
            if (h >> 16 == 0x7823) cc = mem_at(state + c[1]);
            if (h >> 16 == 0x780f) sc = mem_at(state + c[1]);
        }
        CHECK(clip && sf && cc && sc);
        if (!clip || !sf || !cc || !sc) return;
        CHECK((clip[3] & 15) == (picks ? 15u : 0u));
        CHECK((clip[2] >> 16 & 0xff) == (culls ? 3u : 0u) && (clip[1] & 0xff) == (culls ? 0x30u : 0u));
        for (uint32_t i = 0; i < st.views; ++i) {
            const P::View v = P::view(st, i);
            CHECK(as_float(sf[16 * i + 3]) == v.vp.x + v.vp.w / 2 && as_float(sf[16 * i + 4]) == v.vp.y + v.vp.h / 2);
            CHECK(as_float(cc[2 * i]) == 0 && as_float(cc[2 * i + 1]) == 1);
            const uint32_t x0 = static_cast<uint32_t>(v.scissor_en ? static_cast<float>(v.scissor.x) : v.vp.x);
            CHECK((sc[2 * i] & 0xffff) == x0);
        }
    }
}

// Programs that run for single samples, take the coverage and write a mask, with every sample count
void samples(Device& d) {
    for (uint32_t k = 0; k < 24; ++k) {
        const uint32_t n = k / 8 == 0 ? 1 : k / 8 == 1 ? 4 : 8;
        const bool id = k & 1, pos = k & 2, mask = k & 4, each = n > 1 && (id || pos);
        S::Module vs = stage(S::Stage::kVertex, false), fs = stage(S::Stage::kFragment, false);
        const uint32_t t = fs.temp();
        const auto sum = [&](S::Sem sem) { fs.emit(S::Op::kMov, S::rdst(t), S::isrc(fs.input(sem, 0, S::Interp::kFlat))), fs.emit(S::Op::kMov, S::odst(fs.output(S::Sem::kColor)), S::rsrc(t)); };
        if (id) sum(S::Sem::kSampleId);
        if (pos) sum(S::Sem::kSamplePos);
        if (mask) {
            fs.emit(S::Op::kMov, S::rdst(t), S::isrc(fs.input(S::Sem::kSampleMask, 0, S::Interp::kFlat)));
            fs.emit(S::Op::kMov, S::odst(fs.output(S::Sem::kSampleMask), 1), S::rsrc(t));
        }
        P::State st;
        st.vs = d.pipe_shader_create(&d, vs), st.fs = d.pipe_shader_create(&d, fs), st.vs_ir = &vs, st.fs_ir = &fs;
        CHECK(st.vs && st.fs);
        st.ncolor = 1;
        st.color[0] = {.mem = {4u << 20, 256 * 256 * 4 * n}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kB8G8R8A8Unorm};
        st.color[0].samples = static_cast<uint8_t>(n), st.color[0].sample_stride = 256 * 256 * 4;
        st.rs.flags |= abi::kPipeRsMultisample;
        st.vp = {0, 0, 256, 256, 0, 1};
        st.vb[0] = {.mem = {20u << 20, 4096}, .stride = 16};
        st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.nattrib = 1;
        P::Draw dr;
        dr.count = 3;
        const size_t first = g_batch_at.size();
        CHECK(d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr) && draws_submit(d));
        Found f;
        for (size_t b = first; b < g_batch_at.size(); ++b)
            if (const Found x = parse(g_batch_at[b]); x.draws) f = x;
        CHECK(f.draws == 1);
        CHECK((f.wm2 >> 31) == (n > 1 && !each) && (f.wm1 >> 17 & 3) == (each ? 3u : 0u)); // dispatch for pixels, Z and W at samples
        CHECK((f.wm1 >> 10 & 1) == mask && (f.ps4 >> 9 & 1) == mask && (f.wm1 >> 25 & 1) == mask); // coverage in, mask out, kills
        CHECK((f.ps4 >> 3 & 3) == (n > 1 && pos ? 3u : 0u) && (f.ps4 & 7) == (each ? 2u : 3u)); // sample positions, widths
    }
}

void indirect_dispatches(Device& d) {
    S::Module m;
    m.stage = S::Stage::kCompute;
    m.local_size[0] = 8, m.local_size[1] = m.local_size[2] = 1;
    m.sbuf(0, true);
    m.emit(S::Op::kStG, S::Dst{S::File::kNone, 15, false, 0, 0, S::kNoRel}, S::msrc(m.imm_u(0, 0, 0, 0)), S::msrc(m.imm_u(1, 2, 3, 4))).unit = 0;
    P::State st;
    st.cs = d.pipe_shader_create(&d, m), st.cs_ir = &m, st.sbuf[0] = {20u << 20, 4096};
    CHECK(st.cs);
    static const uint32_t kValues[] = {0, 1, 7, 0xffff, 0x10000, 0x80000000u, ~0u};
    uint32_t walkers = 0, n = 0;
    for (uint32_t x : kValues)
        for (uint32_t y : kValues)
            for (uint32_t z : kValues) {
                const uint32_t counts[3] = {x, y, z};
                std::memcpy(const_cast<uint32_t*>(mem_at(kPoolAt + (30u << 20))), counts, 12);
                P::Dispatch q{};
                q.indirect = {30u << 20, 12};
                const size_t first = g_batch_at.size();
                CHECK(d.pipe_dispatch(&d, st, q) && draws_submit(d) && g_batch_at.size() > first);
                const bool want = x && y && z && x <= 0xffff && y <= 0xffff && z <= 0xffff;
                CHECK(walker_runs(d, g_batch_at.back(), counts, walkers) == want), ++n;
            }
    CHECK(walkers == n);
    std::printf("%u indirect dispatches\n", n);
}

#include "streams.inc"
#include "tess.inc"
#include "draws.inc"
#include "scratch.inc"

} // namespace

#ifndef HSW_MAIN // ivb_test.cc has its own
#define HSW_MAIN main
#endif
int HSW_MAIN(int argc, char** argv) {
    g_out = std::fopen(argc > 1 ? argv[1] : "/dev/null", "w");
    dec_pci = 0x0a26;
    static const Chip chip{0x0a26, 75, 2, "hsw"};
    static Device d;
    d.chip = &chip, d.pool = kPoolAt, d.vram_bytes = kPool, d.fb_bytes = 1u << 20;
    auto* mem = static_cast<uint8_t*>(std::calloc(1, kPool));
    d.aperture = mem, d.shown = 0;
    g_mem.push_back({kPoolAt, kPool, mem});
    d.vram_take = [](fb::FbDev*, uint64_t bytes, uint64_t, uint64_t& off) { off = g_take, g_take += bytes; return g_take <= kPool; };
    d.vram_give = [](fb::FbDev*, uint64_t, uint64_t) {};
    static Engine rcs, bcs;
    rcs.d = bcs.d = &d, rcs.ok = true, rcs.render = true;
    d.rcs = &rcs, d.bcs = &bcs;
    CHECK(render_init(d) && rect_init(d));
    render_hook(d);
    abi::PipeCaps caps{};
    d.pipe_caps(&d, caps);
    if (const char* name = getenv("CAPS")) { // for the version of OpenGL they allow
        FILE* f = fopen(name, "wb");
        if (!f) return 1;
        fwrite(&caps, sizeof caps, 1, f);
        for (uint32_t i = 0; i < uint32_t(abi::PipeFmt::kCount); ++i) { const uint32_t c = d.pipe_fmt_caps(&d, abi::PipeFmt(i)); fwrite(&c, 4, 1, f); }
        fclose(f);
        return 0;
    }
    CHECK(caps.max_gfx_storage_bufs == P::kMaxGfxStorageBufs && caps.max_gfx_images >= 8 && caps.max_storage_range == 1u << 30);
    CHECK((caps.features2 & abi::kPipeFeat2FragmentStores) && (caps.features2 & abi::kPipeFeat2VertexStores) && caps.max_cs_threads >= 1024);

    uint32_t cases = 0;
    for (uint32_t k = 0; k < 64; ++k) {
        const bool vw = k & 1, gw = k & 2, fw = k & 4, color = k & 8, early = k & 16, geom = k & 32;
        if (gw && !geom) continue;
        S::Module vs = stage(S::Stage::kVertex, vw), gs = stage(S::Stage::kGeometry, gw), fs = stage(S::Stage::kFragment, fw, color);
        fs.early_depth = early;
        P::State st;
        st.vs = d.pipe_shader_create(&d, vs), st.fs = d.pipe_shader_create(&d, fs), st.vs_ir = &vs, st.fs_ir = &fs;
        if (geom) st.gs = d.pipe_shader_create(&d, gs), st.gs_ir = &gs;
        CHECK(st.vs && st.fs && (st.gs || !geom));
        st.ncolor = 1;
        st.color[0] = {.mem = {4u << 20, 256 * 256 * 4}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kB8G8R8A8Unorm};
        if (!color) st.blend[0].color_mask = 0;
        st.zs = {.mem = {5u << 20, 256 * 256 * 4}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kZ24UnormS8Uint};
        st.ds.depth_test = true;
        st.vp = {0, 0, 256, 256, 0, 1};
        st.vb[0] = {.mem = {6u << 20, 4096}, .stride = 16};
        st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.nattrib = 1;
        const uint32_t where[3] = {0, P::kStageGs, 1};
        for (uint32_t s = 0; s < 3; ++s) {
            st.gfx_sbuf[where[s]][2] = {(20u + s) << 20, 4096};
            P::Image& i = st.gfx_img[where[s]][1];
            i.tex.fmt = abi::PipeFmt::kR32Uint, i.tex.target = abi::PipeTexTarget::k2D, i.tex.width = i.tex.height = 64, i.tex.levels = 1;
            i.tex.mem = {(24u + s) << 20, 64 * 64 * 4};
        }
        P::Draw dr;
        dr.count = 3;
        CHECK(d.pipe_draw(&d, st, dr) && draws_submit(d)); // copies the targets to tiles first
        const size_t first = g_batch_at.size();
        CHECK(d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr) && d.pipe_draw(&d, st, dr));
        CHECK(draws_submit(d));
        const bool any = vw || gw || fw;
        uint32_t draws = 0, batches = 0;
        for (size_t b = first; b < g_batch_at.size(); ++b) {
            const Found f = parse(g_batch_at[b]);
            if (!f.draws) continue;
            draws += f.draws, ++batches;
            CHECK((f.vs >> 12 & 1) == vw && (f.gs >> 12 & 1) == gw);
            const uint32_t edsc = f.wm1 >> 21 & 3;
            if (std::getenv("SHOW")) std::printf("case %u: wm %08x %08x ps %08x vs %08x gs %08x\n", k, f.wm1, f.wm2, f.ps4, f.vs, f.gs);
            CHECK((f.wm1 >> 29 & 1) == (color || fw) && edsc == (!fw ? 0u : early ? 2u : 1u) && (f.wm2 >> 30 & 1) == (fw && !color));
            CHECK((f.ps4 >> 5 & 1) == fw);
            if (vw) check_table(d, f, 0, st.gfx_sbuf[where[0]][2], st.gfx_img[where[0]][1]);
            if (gw) check_table(d, f, 1, st.gfx_sbuf[where[1]][2], st.gfx_img[where[1]][1]);
            if (fw) check_table(d, f, 2, st.gfx_sbuf[where[2]][2], st.gfx_img[where[2]][1]);
        }
        if (draws != 2 || batches != (any ? 2u : 1u)) std::printf("case %u: %u draws in %u batches\n", k, draws, batches);
        CHECK(draws == 2 && batches == (any ? 2u : 1u)); // the second draw waits for what the first one stores
        ++cases;
    }
    CHECK(caps.max_vertex_streams == S::kMaxVertexStreams && (caps.features2 & abi::kPipeFeat2Tessellation || caps.max_patch_vertices == S::kMaxPatchVertices));
    urb_splits(d), tessellation(d), largest(d, caps);
    static const Chip small{0x0a06, 75, 1, "hsw"};
    d.chip = &small, tessellation(d), largest(d, caps), d.chip = &chip;
    samples(d), viewports(d), streams(d), indirect_dispatches(d), image_slices(d), raw_limit(d);
    mixed_draws(d);
    static const Chip gt3{0x0a26, 75, 3, "hsw"};
    for (const Chip* c : {&small, &chip, &gt3}) d.chip = c, scratch_memory(d);
    d.chip = &chip;
    Feedback(d).all(true);
    std::fclose(g_out);
    std::printf("%u cases, %u batches, %u failures\n", cases, g_batches, g_fail);
    return g_fail != 0;
}
