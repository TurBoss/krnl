// Sandy Bridge batches of the pipe hooks on a fake device, decoded by Mesa
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/intel-common/render.h"
#include "core/shader/ir.h"
#include "drivers/intel-xe/eu/gen.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" void dec_batch(const uint32_t* batch, uint32_t bytes, uint64_t addr, FILE* fp);

namespace {
constexpr uint32_t kPool = 64u << 20, kPoolAt = 0x1000000, kSysAt = 0x10000000;
struct Range { uint64_t at, size; uint8_t* p; };
std::vector<Range> g_mem;
uint64_t g_sys = kSysAt, g_take = 32u << 20;
FILE* g_out;
unsigned g_batches, g_fail;
void note_batch(uint64_t at);
}

extern "C" const void* dec_lookup(uint64_t a, uint32_t* size) {
    for (const Range& r : g_mem)
        if (a >= r.at && a < r.at + r.size) return *size = static_cast<uint32_t>(r.at + r.size - a), r.p + (a - r.at);
    return nullptr;
}

namespace fb::intel {
void Io::log(const char* a, uint64_t v, const char* b, uint64_t) const { std::printf("log: %s %llx %s\n", a, (unsigned long long)v, b ? b : ""); }
bool Io::fail(const char* why) { return std::printf("fail: %s\n", why), false; }
}

namespace fb::gen6 {
bool sysmem_alloc(Device&, Mem& m, uint64_t bytes, Cache) {
    bytes = (bytes + 4095) & ~4095ull;
    m = Mem{};
    m.cpu = static_cast<uint8_t*>(std::aligned_alloc(4096, bytes)), m.gtt = g_sys, m.size = bytes;
    std::memset(m.cpu, 0, bytes);
    g_mem.push_back({g_sys, bytes, m.cpu});
    g_sys += bytes + 4096;
    return true;
}
void sysmem_free(Device&, Mem& m) { m = Mem{}; }
const SysMap* sys_map_at(const Device&, uint64_t) { return nullptr; }
bool ring_begin(Engine&, uint32_t) { return true; }
void ring_emit(Engine&, uint32_t) {}
void ring_submit(Engine&) {}
bool engine_idle(Engine&) { return true; }
bool engine_wait(Engine&, uint32_t) { return true; }
uint32_t seqno_done(const Engine& e) { return e.seqno; }
bool seqno_passed(const Engine&, uint32_t) { return true; }
bool engine_poll(Engine&, uint32_t) { return true; }
uint32_t clock_hz(Device&) { return 12500000; }
bool clock_read(Device&, uint64_t& t) { return t = 0, true; }
bool blt_copy_linear(Device&, uint64_t, uint64_t, uint64_t) { return false; }
bool blt_copy(Device&, uint32_t, const BltSurf&, uint32_t, uint32_t, const BltSurf&, uint32_t, uint32_t, uint32_t, uint32_t) { return false; }
bool blt_blit(Device&, const gpu::pipe::Surface&, const gpu::pipe::Rect&, const gpu::pipe::Surface&, const gpu::pipe::Rect&) { return false; }
bool request_batch(Engine& e, uint64_t gtt) {
    note_batch(gtt);
    uint32_t size = 0;
    const auto* p = static_cast<const uint32_t*>(dec_lookup(gtt, &size));
    uint32_t n = 0;
    while (n < size / 4 && p[n] != kMiBatchEnd) ++n;
    std::fprintf(g_out, "=== batch %u at %llx, dwords %u\n", g_batches++, (unsigned long long)gtt, n);
    dec_batch(p, (n + 1) * 4, gtt, g_out);
    ++e.seqno;
    return true;
}
}

namespace S = gpu::shader;
namespace P = gpu::pipe;
using namespace fb::gen6;

#define CHECK(c) ((c) ? void() : (void)(++g_fail, std::printf("FAIL %d: %s (%s)\n", __LINE__, #c, d.pipe_reason ? d.pipe_reason : "-")))

#include "compute.inc"
#include "caps.inc"
#include "feedback.inc"
#include "stores6.inc"
namespace { void note_batch(uint64_t at) { g_batch_at.push_back(at); } }

int main(int argc, char** argv) {
    g_out = std::fopen(argc > 1 ? argv[1] : "/dev/null", "w");
    static const Chip chip{0x0116, 60, 2, "snb"}, gt1{0x0106, 60, 1, "snb gt1"};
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

    S::Module vs;
    vs.stage = S::Stage::kVertex;
    {
        const uint32_t p = vs.input(S::Sem::kGeneric, 0), c = vs.input(S::Sem::kGeneric, 1);
        const uint32_t op = vs.output(S::Sem::kPosition), oc = vs.output(S::Sem::kGeneric, 0);
        vs.cbuf(0, 4);
        vs.emit(S::Op::kAdd, S::odst(op), S::isrc(p), S::csrc(0, 1));
        vs.emit(S::Op::kMov, S::odst(oc), S::isrc(c));
    }
    S::Module fs;
    fs.stage = S::Stage::kFragment;
    {
        const uint32_t tc = fs.input(S::Sem::kGeneric, 0), o = fs.output(S::Sem::kColor);
        fs.sampler(0, S::TexTarget::k2D);
        S::Inst& t = fs.emit(S::Op::kTex, S::odst(o), S::isrc(tc));
        t.unit = 0, t.target = S::TexTarget::k2D;
    }
    static P::State st;
    st.vs = d.pipe_shader_create(&d, vs), st.fs = d.pipe_shader_create(&d, fs);
    st.vs_ir = &vs, st.fs_ir = &fs;
    CHECK(st.vs && st.fs);
    st.ncolor = 1;
    st.color[0] = {.mem = {4u << 20, 256 * 256 * 4}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kB8G8R8A8Unorm};
    st.zs = {.mem = {5u << 20, 256 * 256 * 4}, .width = 256, .height = 256, .pitch = 1024, .fmt = abi::PipeFmt::kZ24UnormS8Uint};
    st.vp = {0, 0, 256, 256, 0, 1};
    P::Clear c;
    c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
    c.color[0] = 1, c.depth = 1, c.stencil = 0x55;
    CHECK(d.pipe_clear(&d, st, c));
    c.mask = abi::kPipeClearDepth | abi::kPipeClearNoMasks;
    CHECK(d.pipe_clear(&d, st, c));
    c.mask = abi::kPipeClearStencil;
    st.ds.front.writemask = 0xf;
    CHECK(d.pipe_clear(&d, st, c));

    st.ds.depth_test = st.ds.depth_write = st.ds.stencil = true;
    st.ds.front.zpass = abi::PipeStencilOp::kReplace, st.ds.back = st.ds.front;
    st.vb[0] = {.mem = {6u << 20, 4096}, .stride = 32};
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16};
    st.nattrib = 2;
    st.ib.mem = {7u << 20, 4096}, st.ib.index_bytes = 2;
    const float cb[16] = {0, 0, 0, 0, 0.5f, 0.25f, 0.125f, 0};
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(cb), st.cb[0][0].bytes = sizeof(cb);
    P::Texture& t = st.tex[1][0].tex;
    t.mem = {8u << 20, 1u << 20}, t.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t.width = 64, t.height = 64, t.levels = 7;
    t.mem.size = P::linear_size(t.fmt, t.target, 64, 64, 1, 7);
    P::Draw dr;
    dr.count = 3;
    CHECK(d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr));
    dr.indexed = true, dr.count = 6;
    st.ib.restart = true, st.ib.restart_index = 0xffff;
    t.swizzle[0] = abi::kPipeSwzB, t.swizzle[2] = abi::kPipeSwzR;
    CHECK(d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr));
    st.ib.restart_index = 7;
    if (!std::getenv("OLD")) CHECK(d.pipe_draw_supported(&d, st, dr)); // the index list is rewritten
    st.ib.restart = false;
    st.cb[0][0].cpu = nullptr, st.cb[0][0].mem = {9u << 20, 64}; // pulled
    CHECK(d.pipe_draw(&d, st, dr));
    st.zs.fmt = abi::PipeFmt::kZ32FloatS8X24Uint, st.zs.mem = {10u << 20, 256 * 256 * 8}, st.zs.pitch = 2048;
    CHECK(d.pipe_draw(&d, st, dr));
    // stream output of the vertex shader, going on, then geometry shaders with and without it
    const P::StreamDecl decl[2] = {{S::Sem::kPosition, 0, 0, 4, 0, 0}, {S::Sem::kGeneric, 0, 1, 2, 1, 4}};
    dr.indexed = false;
    st.so.nbuf = 2, st.so.ndecl = 2, st.so.decl = decl;
    st.so.buf[0] = {{11u << 20, 4096}, 16}, st.so.buf[1] = {{12u << 20, 1000}, 12};
    for (const abi::PipePrim p : {abi::PipePrim::kPoints, abi::PipePrim::kLineStrip, abi::PipePrim::kTriangleStrip, abi::PipePrim::kQuads}) {
        dr.prim = p, dr.count = 8, st.so.append = false;
        CHECK(d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr));
        for (volatile uint32_t* c = d.r3d->stream_pos.back().pos.cpu; c;) {
            CHECK(d.r3d->stream_pos.size() == 1);
            c[0] = 100;
            c[2] = 107;
            c = nullptr; // the counter before and after
        }
        st.so.append = true;
        CHECK(d.pipe_draw(&d, st, dr));
        const uint32_t n = p == abi::PipePrim::kPoints ? 1 : p == abi::PipePrim::kLineStrip ? 2 : 3;
        CHECK(d.r3d->stream_pos.back().first == 7 * n);
    }
    dr.prim = abi::PipePrim::kTrianglesAdj;
    CHECK(!d.pipe_draw_supported(&d, st, dr));
    S::Module gs;
    gs.stage = S::Stage::kGeometry, gs.gs_in = S::GsPrim::kTriangles, gs.gs_out = S::GsPrim::kTriangles, gs.gs_max_vertices = 3;
    {
        const uint32_t ip = gs.input(S::Sem::kPosition), ig = gs.input(S::Sem::kGeneric, 0);
        const uint32_t op = gs.output(S::Sem::kPosition), og = gs.output(S::Sem::kGeneric, 0);
        gs.cbuf(1, 2);
        for (uint16_t v = 0; v < 3; ++v) {
            S::Src a = S::isrc(ip), g = S::isrc(ig);
            a.buf = g.buf = v;
            gs.emit(S::Op::kAdd, S::odst(op), a, S::csrc(1, 1)), gs.emit(S::Op::kMov, S::odst(og), g);
            gs.emit(S::Op::kEmit);
        }
    }
    st.gs = d.pipe_shader_create(&d, gs), st.gs_ir = &gs;
    CHECK(st.gs);
    st.cb[P::kStageGs][1].cpu = reinterpret_cast<const uint8_t*>(cb), st.cb[P::kStageGs][1].bytes = 32;
    dr.prim = abi::PipePrim::kTriangles, dr.count = 9, st.so.append = false;
    CHECK(d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr));
    st.so = {};
    CHECK(d.pipe_draw(&d, st, dr) && d.pipe_draw(&d, st, dr));
    st.gs = nullptr, st.gs_ir = nullptr;
    CHECK(d.pipe_draw(&d, st, dr));

    if (!std::getenv("NO_STORES")) test_stores(d, st), test_tests(d, st), test_discard(d, st); // to compare the other batches with trees that lack them

    // 4 samples: clears, a draw, fetches and blits of colour, depth and stencil
    P::Texture mt;
    mt.target = abi::PipeTexTarget::k2DMS, mt.samples = 4, mt.width = 101, mt.height = 57, mt.depth = 1, mt.levels = 1;
    auto size = [&](abi::PipeFmt f) { return mt.fmt = f, ms_tex_size(d, mt); };
    const uint64_t cs = size(abi::PipeFmt::kB8G8R8A8Unorm), zs = size(abi::PipeFmt::kZ32FloatS8X24Uint);
    // 208 x 116 texels: rows 116 + 60 + 44 + 4 for the odd height, in whole tiles
    CHECK(cs == 896ull * 224 && zs == 1664ull * 224 && !size(abi::PipeFmt::kR32G32B32A32Float));
    P::Surface ms{.mem = {13u << 20, cs}, .width = 101, .height = 57, .pitch = 0, .fmt = abi::PipeFmt::kB8G8R8A8Unorm}, one = st.color[0];
    P::Surface mz{.mem = {14u << 20, zs}, .width = 101, .height = 57, .pitch = 0, .fmt = abi::PipeFmt::kZ32FloatS8X24Uint};
    ms.samples = mz.samples = 4, one.width = 101, one.height = 57;
    st.color[0] = ms, st.zs = mz, st.rs.flags |= abi::kPipeRsMultisample, st.ms.alpha_to_coverage = true;
    c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
    CHECK(d.pipe_clear(&d, st, c));
    CHECK(d.pipe_draw_supported(&d, st, dr) && d.pipe_draw(&d, st, dr));
    P::Blit bl;
    bl.dst[0] = bl.src[0] = 3, bl.dst[1] = bl.src[1] = 5, bl.dst[2] = bl.src[2] = 64, bl.dst[3] = bl.src[3] = 50;
    bl.clip = {0, 0, 101, 57}, bl.mask = abi::kPipeBlitColor;
    CHECK(d.pipe_blit_region(&d, one, ms, bl));
    P::Surface ms2 = ms;
    ms2.mem.vram = 15u << 20;
    CHECK(d.pipe_blit_region(&d, ms2, ms, bl));
    P::Surface mz2 = mz;
    mz2.mem.vram = 16u << 20, bl.mask = abi::kPipeBlitStencil;
    CHECK(d.pipe_blit_region(&d, mz2, mz, bl));
    if (const char* out = std::getenv("CAPS_OUT")) return dump_caps(d, out);
    test_compute(d);
    d.chip = &gt1;
    test_compute(d);
    Feedback(d).all(false);
    d.hw_wait_idle(&d);
    std::fclose(g_out);
    std::printf("%u batches, %u failures\n", g_batches, g_fail);
    return g_fail != 0;
}
