// Host test of the bcm-v3d draw path: draws into a batch, the job's lists pass the control list validator
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "drivers/bcm-v3d/cl_decode.h"
#include "drivers/bcm-v3d/draw.h"
#include "drivers/bcm-v3d/pipe.h"
#include "drivers/bcm-v3d/records.h"
#include "drivers/bcm-v3d/texture.h"

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
void* realloc(void* p, size_t n) { return ::realloc(p, n); }
} // namespace usr

using namespace fb::v3d;
using fb::FbDev;
namespace P = gpu::pipe;
namespace S = gpu::shader;

static int g_fail = 0;
#define CHECK(c) \
    do { \
        if (!(c)) std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c), ++g_fail; \
    } while (0)

// GPU memory of the test: every allocation at its own range from 0x200000 on
struct Region {
    uint32_t gpu, bytes;
    uint8_t* cpu;
};
static std::vector<Region> g_mem;
static uint32_t g_next = 0x200000;
static std::vector<Job> g_jobs;

static Region* region_at(uint32_t gpu, uint32_t bytes) {
    for (Region& r : g_mem)
        if (gpu >= r.gpu && gpu - r.gpu <= r.bytes && bytes <= r.bytes - (gpu - r.gpu)) return &r;
    return nullptr;
}
static uint32_t host_alloc(uint32_t bytes, uint8_t*& cpu) {
    bytes = (bytes + 4095u) & ~4095u;
    cpu = static_cast<uint8_t*>(std::aligned_alloc(4096, bytes));
    std::memset(cpu, 0xa5, bytes); // not zeroed: the driver writes what it uses
    const uint32_t gpu = g_next;
    g_next += bytes + 4096u; // a gap: overruns land in unmapped space
    g_mem.push_back({gpu, bytes, cpu});
    return gpu;
}

namespace fb::v3d {

bool bo_alloc(Device&, uint32_t bytes, Bo& out, uint32_t) {
    out.bytes = (bytes + 4095u) & ~4095u;
    out.gpu = host_alloc(bytes, out.cpu);
    return true;
}
void bo_free(Device&, Bo& bo) {
    for (size_t i = 0; i < g_mem.size(); ++i)
        if (g_mem[i].gpu == bo.gpu) std::free(g_mem[i].cpu), g_mem.erase(g_mem.begin() + static_cast<long>(i));
    bo = {};
}
uint64_t submit(Device&, Queue& q, const Job& j) {
    g_jobs.push_back(j);
    return q.next_seq++;
}
// The test's GPU finishes jobs once asked
void progress(Device&, Queue& q) { q.done_seq = q.next_seq - 1; }
bool wait(Device& d, Queue& q, uint64_t seq, uint64_t) { return progress(d, q), q.done_seq >= seq; }
void stop_all(Device&, Queue&) {}
bool mmu_flush(Device&) { return true; }

#ifdef DRAW_TEST_STUB_COMPILER
// Programs of the shape the compiler produces; the code is QPU nops
static void nops(Program& p) {
    for (int i = 0; i < 8; ++i) p.code.push(0x3c003186bb800000ull);
}
bool compile_fs(uint32_t, const S::Module& ir, const FsKey&, Program& p, const char**) {
    nops(p);
    p.uniforms.push({UniformKind::kConstant, 0, 0, 0x3f800000u});
    if (!ir.samplers.empty()) {
        p.uniforms.push({UniformKind::kTexConfigP0, 0, 0, 0xfu});
        p.uniforms.push({UniformKind::kTexConfigP1, 0, 0, 0x1u});
    }
    p.uniforms.push({UniformKind::kFragCoordYScale, 0, 0, 0});
    VaryingSlot v;
    v.sem = S::Sem::kGeneric;
    p.fs_inputs.push(v), v.comp = 1, v.interp = S::Interp::kFlat, p.fs_inputs.push(v);
    p.rt_written = 1;
    return true;
}
bool compile_vs(uint32_t, const S::Module&, const VsKey& k, bool coord, Program& p, const char**) {
    nops(p);
    p.uniforms.push({UniformKind::kViewportXScale, 0, 0, 0});
    p.uniforms.push({UniformKind::kCbufWord, 0, 4, 0});
    p.vattr_sizes[0] = 2, p.vattr_sizes[2] = coord ? 0 : 4;
    p.vpm_input_size = 1, p.vpm_output_size = coord ? 1 : 1 + (4 + k.num_varyings + 7) / 8;
    p.separate_segments = true;
    p.uses_vid = coord;
    return true;
}
#endif
} // namespace fb::v3d

static uint8_t* sys_cpu(const FbDev*, uint64_t off, uint64_t bytes) {
    Region* r = region_at(gpu_addr(off), static_cast<uint32_t>(bytes));
    return r ? r->cpu + (gpu_addr(off) - r->gpu) : nullptr;
}

static bool mapped(void*, uint32_t addr, uint32_t bytes, bool) { return region_at(addr, bytes) != nullptr; }
static const uint8_t* readable(void*, uint32_t addr, uint32_t* avail) {
    Region* r = region_at(addr, 1);
    if (!r) return nullptr;
    *avail = r->bytes - (addr - r->gpu);
    return r->cpu + (addr - r->gpu);
}

// Validates the last job and returns the shader state packets of its binning list
static void validate_last(uint32_t ver) {
    CHECK(!g_jobs.empty());
    if (g_jobs.empty()) return;
    const Job& j = g_jobs.back();
    uint32_t avail = 0;
    const uint8_t* bin = readable(nullptr, j.bin_start, &avail);
    const uint8_t* ren = readable(nullptr, j.render_start, &avail);
    CHECK(bin && ren);
    if (!bin || !ren) return;
    cl::Memory m{nullptr, mapped, readable};
    cl::Report r;
    const cl::List b{bin, j.bin_start, 0, j.bin_end}, rl{ren, j.render_start, 0, j.render_end};
    // segments run to the end address across branches
    const bool ok = cl::validate_job(ver, b, rl, m, r);
    for (uint32_t i = 0; i < r.issues.size(); ++i) {
        char line[256];
        cl::format(r.issues[i], line, sizeof(line));
        std::fprintf(stderr, "  v%u: %s\n", ver, line);
    }
    CHECK(ok && r.errors == 0);
}

static uint32_t count_op(uint32_t ver, uint32_t start, uint32_t end, uint8_t op, uint32_t* last = nullptr) {
    uint32_t n = 0, at = start;
    while (at < end) {
        uint32_t avail = 0;
        const uint8_t* p = readable(nullptr, at, &avail);
        if (!p) break;
        const uint32_t len = cl::length(ver, p[0]);
        if (!len) break;
        if (p[0] == op && ++n && last) *last = cl::Bits{const_cast<uint8_t*>(p + 1)}.get(0, 32);
        if (p[0] == cl::kBranch) {
            cl::Bits bits{const_cast<uint8_t*>(p + 1)};
            at = bits.get(0, 32);
            continue;
        }
        at += len;
    }
    return n;
}

static void test_draw(uint32_t ver) {
    g_jobs.clear();
    Device d;
    d.id.ver = ver, d.id.vpm_bytes = 16384, d.id.rev = 0;
    abi::IoRing ring{};
    d.ring = &ring;
    g_pipe.dev = &d;
    FbDev fb{};
    fb.hw_sys_cpu = sys_cpu;
    attach_draw(fb);
    CHECK(fb.pipe_draw && fb.pipe_shader_create);

    // VS: position and one varying from attribute 0; FS: texture 0 at the varying times constant 0
    S::Module vs_ir, fs_ir;
    vs_ir.stage = S::Stage::kVertex, fs_ir.stage = S::Stage::kFragment;
    const uint32_t a0 = vs_ir.input(S::Sem::kGeneric, 0);
    vs_ir.emit(S::Op::kMov, S::odst(vs_ir.output(S::Sem::kPosition)), S::isrc(a0));
    vs_ir.emit(S::Op::kMov, S::odst(vs_ir.output(S::Sem::kGeneric, 0)), S::isrc(a0));
    fs_ir.sampler(0, S::TexTarget::k2D);
    fs_ir.cbuf(0, 1);
    const uint32_t uv = fs_ir.input(S::Sem::kGeneric, 0), texel = fs_ir.temp();
    fs_ir.emit(S::Op::kTex, S::rdst(texel), S::isrc(uv)).unit = 0;
    fs_ir.emit(S::Op::kMul, S::odst(fs_ir.output(S::Sem::kColor, 0)), S::rsrc(texel), S::csrc(0, 0));
    CHECK(!vs_ir.failed() && !fs_ir.failed());
    P::State st;
    st.vs = fb.pipe_shader_create(&fb, vs_ir), st.fs = fb.pipe_shader_create(&fb, fs_ir);
    st.vs_ir = &vs_ir, st.fs_ir = &fs_ir;
    uint8_t* cpu = nullptr;
    const uint32_t rt = host_alloc(64 * 256, cpu);
    st.color[0].mem = {rt - kVaBase, 64 * 256}, st.color[0].fmt = abi::PipeFmt::kR8G8B8A8Unorm;
    st.color[0].width = st.color[0].height = 64, st.color[0].pitch = 256;
    st.ncolor = 1;
    st.vp = {0, 0, 64, 64, 0, 1};
    const uint32_t vb = host_alloc(4096, cpu);
    st.vb[0].mem = {vb - kVaBase, 3 * 8}, st.vb[0].stride = 8;
    st.attrib[0].location = 0, st.attrib[0].fmt = abi::PipeFmt::kR32G32Float, st.nattrib = 1;
    static const uint8_t consts[16] = {1, 2, 3, 4, 5, 6, 7, 8};
    st.cb[0][0].cpu = consts, st.cb[0][0].bytes = sizeof consts;
    // A 16x16 RGBA8 texture in the driver's layout
    P::Texture& t = st.tex[1][0].tex;
    t.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t.width = t.height = 16, t.driver_layout = true;
    const uint32_t tx = host_alloc(16 * 16 * 4 * 2, cpu);
    t.mem = {tx - kVaBase, 16 * 16 * 4 * 2};

    P::Draw dr;
    dr.count = 3;
    CHECK(fb.pipe_draw(&fb, st, dr));
    dr.instances = 4, dr.base_instance = 1;
    CHECK(fb.pipe_draw(&fb, st, dr));
    const uint32_t ib = host_alloc(4096, cpu);
    st.ib.mem = {ib - kVaBase, 6 * 2}, st.ib.index_bytes = 2, st.ib.restart = true, st.ib.restart_index = 0xffff;
    dr = {}, dr.indexed = true, dr.count = 6, dr.base_vertex = -1;
    CHECK(fb.pipe_draw(&fb, st, dr));
    st.ib.restart_index = 7; // converted to all ones in a copy
    CHECK(fb.pipe_draw_supported(&fb, st, dr));
    // A vertex format the records cannot fetch is declined before the draw
    const abi::PipeFmt keep = st.attrib[0].fmt;
    rec::Attr ra;
    st.attrib[0].fmt = abi::PipeFmt::kB5G6R5Unorm;
    CHECK(!rec::attr_format(st.attrib[0].fmt, ra) && !fb.pipe_draw_supported(&fb, st, dr));
    st.attrib[0].fmt = keep;
    st.ib.restart_index = 0xffff;
    // A scissored clear is drawn: one more shader state, a triangle strip
    st.scissor_en = true, st.scissor = {8, 8, 16, 16};
    P::Clear cc;
    cc.mask = abi::kPipeClearColor, cc.color[0] = 1.0f;
    CHECK(fb.pipe_clear(&fb, st, cc));
    st.scissor_en = false;
    CHECK(batch_flush(d, g_pipe.queue, g_pipe.arena, g_pipe.batch));
    validate_last(ver);
    const Job& j = g_jobs.back();
    CHECK(count_op(ver, j.bin_start, j.bin_end, cl::kGlShaderState) == 4);
    CHECK(count_op(ver, j.bin_start, j.bin_end, cl::kVertexArrayPrims) == 2);
    CHECK(count_op(ver, j.bin_start, j.bin_end, cl::kVertexArrayInstancedPrims) == 1);
    CHECK(count_op(ver, j.bin_start, j.bin_end, cl::kIndexedPrimList) == 1);
    CHECK(count_op(ver, j.bin_start, j.bin_end, cl::kBaseVertexBaseInstance) == 2);
    CHECK(count_op(ver, j.bin_start, j.bin_end, cl::kFlatShadeFlags) + count_op(ver, j.bin_start, j.bin_end, cl::kZeroAllFlatShadeFlags) == 4);
    // Restart index 7: the draw reads a copy with 7 as all ones, 32-bit once 0xffff is a vertex
    {
        uint16_t* idx = reinterpret_cast<uint16_t*>(sys_cpu(&fb, st.ib.mem.vram, 12));
        const uint16_t src[6] = {0, 1, 7, 2, 3, 4};
        __builtin_memcpy(idx, src, sizeof src);
        st.ib.restart_index = 7;
        dr = {}, dr.indexed = true, dr.count = 6;
        CHECK(fb.pipe_draw(&fb, st, dr));
        idx[5] = 0xffff;
        CHECK(fb.pipe_draw(&fb, st, dr));
        st.ib.index_bytes = 4, st.ib.mem.size = 24;
        uint32_t* idx32 = reinterpret_cast<uint32_t*>(idx);
        const uint32_t src32[6] = {0, 1, 7, 2, 3, 0xffffffffu};
        __builtin_memcpy(idx32, src32, sizeof src32);
        CHECK(!fb.pipe_draw(&fb, st, dr)); // no wider type
        st.ib.index_bytes = 2, st.ib.mem.size = 12, st.ib.restart_index = 0xffff;
        CHECK(batch_flush(d, g_pipe.queue, g_pipe.arena, g_pipe.batch));
        validate_last(ver);
        const Job& rj = g_jobs.back();
        CHECK(count_op(ver, rj.bin_start, rj.bin_end, cl::kIndexedPrimList) == 2);
        CHECK(count_op(ver, rj.bin_start, rj.bin_end, cl::kIndexBufferSetup) == 2);
        // The copies: 16-bit with 0xffff for 7, then 32-bit
        const uint16_t want16[6] = {0, 1, 0xffff, 2, 3, 4};
        const uint32_t want32[6] = {0, 1, 0xffffffffu, 2, 3, 0xffff};
        bool found16 = false, found32 = false;
        for (const Region& r : g_mem) {
            for (uint32_t o = 0; o + sizeof want32 <= r.bytes; o += 4) {
                found16 |= !__builtin_memcmp(r.cpu + o, want16, sizeof want16) && r.cpu + o != reinterpret_cast<uint8_t*>(idx);
                found32 |= !__builtin_memcmp(r.cpu + o, want32, sizeof want32);
            }
        }
        CHECK(found16 && found32);
    }
    // An occlusion query around one draw: the binning list counts into its slot, then stops
    P::Query* q = fb.pipe_query_create(&fb, abi::PipeQueryType::kSamplesPassed, 0);
    CHECK(q && fb.pipe_query_begin(&fb, q));
    const uint32_t oq = g_pipe.oq_addr;
    st.count_samples = true;
    dr = {}, dr.count = 3;
    CHECK(oq && fb.pipe_draw(&fb, st, dr));
    CHECK(fb.pipe_query_end(&fb, q));
    st.count_samples = false;
    CHECK(fb.pipe_draw(&fb, st, dr) && g_pipe.batch.oq == 0);
    *reinterpret_cast<uint32_t*>(sys_cpu(&fb, oq - kVaBase, 4)) = 42; // what the TLB would have counted
    uint64_t passed_samples = 0;
    CHECK(fb.pipe_query_result(&fb, q, true, passed_samples) == fb::QueryState::kReady && passed_samples == 42);
    CHECK(!g_pipe.batch.open); // the result flushed the batch
    validate_last(ver);
    CHECK(count_op(ver, g_jobs.back().bin_start, g_jobs.back().bin_end, cl::kOcclusionQueryCounter) == 3);
    fb.pipe_query_destroy(&fb, q);
    // Render to level 1 of a mipmapped texture in the driver's layout: a UIF or UB-linear store
    P::Texture rt_tex;
    rt_tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm, rt_tex.width = rt_tex.height = 256, rt_tex.levels = 3;
    Layout l;
    CHECK(tex_layout(ver, rt_tex, l));
    const uint32_t rtt = host_alloc(l.alloc_size, cpu);
    P::Surface& c0 = st.color[0];
    c0 = {};
    c0.mem = {rtt - kVaBase, l.alloc_size}, c0.fmt = rt_tex.fmt, c0.width = c0.height = 128, c0.level = 1;
    c0.tex_width = c0.tex_height = 256, c0.levels = 3;
    // with a depth/stencil buffer in the driver's layout
    P::Texture zt;
    zt.fmt = abi::PipeFmt::kZ24UnormS8Uint, zt.width = zt.height = 128, zt.driver_zs = true;
    Layout zl;
    CHECK(tex_layout(ver, zt, zl));
    const uint32_t zb = host_alloc(zl.alloc_size, cpu);
    st.zs.mem = {zb - kVaBase, zl.alloc_size}, st.zs.fmt = zt.fmt, st.zs.width = st.zs.height = 128, st.zs.driver_zs = true;
    st.ds.depth_test = st.ds.depth_write = st.ds.stencil = true;
    dr = {}, dr.count = 3;
    CHECK(fb.pipe_draw(&fb, st, dr));
    CHECK(batch_flush(d, g_pipe.queue, g_pipe.arena, g_pipe.batch));
    validate_last(ver);
    CHECK(g_pipe.batch.zs_key.addr == zb && g_pipe.batch.zs_key.tiling != cl::kRaster);
    // LESS with a stencil test that always passes keeps early Z in the LT/LE direction
    CHECK(g_pipe.batch.frame.early_z && !g_pipe.batch.frame.early_z_greater);
    CHECK(count_op(ver, g_jobs.back().bin_start, g_jobs.back().bin_end, cl::kStencilCfg) == 2);
    const Batch& bt = g_pipe.batch;
    CHECK(bt.color_key[0].tiling == static_cast<uint8_t>(l.level[1].tiling) && bt.color[0].io.format == bt.color_key[0].tiling);
    CHECK(bt.color_key[0].addr == rtt + l.level[1].offset && l.level[1].tiling != Tiling::Raster);
    // A window colour BO in the driver's layout, sampled by the next draw
    Layout cl_l;
    CHECK(color_layout_of(ver, abi::PipeFmt::kB8G8R8A8Unorm, 300, 200, cl_l));
    const uint32_t cbo = host_alloc(cl_l.alloc_size, cpu);
    c0 = {};
    c0.mem = {cbo - kVaBase, cl_l.alloc_size}, c0.fmt = abi::PipeFmt::kB8G8R8A8Unorm, c0.width = 300, c0.height = 200;
    c0.tiling = kColorTiling, c0.pitch = cl_l.level[0].stride;
    st.zs = {};
    t = {};
    t.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t.width = 256, t.height = 256, t.tiling = kColorTiling;
    t.mem = {rtt - kVaBase, l.alloc_size};
    CHECK(fb.pipe_draw(&fb, st, dr));
    CHECK(batch_flush(d, g_pipe.queue, g_pipe.arena, g_pipe.batch));
    validate_last(ver);
    CHECK(g_pipe.batch.color_key[0].addr == cbo && g_pipe.batch.color_key[0].tiling != cl::kRaster);
    CHECK(g_pipe.batch.color[0].io.rb_swap);
    // Bytes X, B, G, R: reversed channels, the X byte under A neither written nor cleared by the TLB
    P::Surface xc = c0;
    xc.fmt = abi::PipeFmt::kX8B8G8R8Unorm;
    st.color[0] = xc;
    CHECK(fb.pipe_draw(&fb, st, dr));
    CHECK(g_pipe.batch.color[0].io.channel_reverse && !g_pipe.batch.color[0].io.rb_swap);
    CHECK(batch_flush(d, g_pipe.queue, g_pipe.arena, g_pipe.batch));
    validate_last(ver);
    uint32_t wmask = 0;
    CHECK(count_op(ver, g_jobs.back().bin_start, g_jobs.back().bin_end, cl::kColorWriteMasks, &wmask) && (wmask & 0xf) == 8);
    P::Clear xclr;
    xclr.mask = abi::kPipeClearColor;
    CHECK(!batch_clear(d, g_pipe.queue, g_pipe.arena, g_pipe.batch, st, xclr));
    st.color[0] = c0;
    // Blit of the tiled window BO to the linear target, scaled and mirrored
    P::Surface lin;
    lin.mem = {rt - kVaBase, 64 * 256}, lin.fmt = abi::PipeFmt::kR8G8B8A8Unorm, lin.width = lin.height = 64, lin.pitch = 256;
    CHECK(fb.pipe_blit(&fb, lin, {0, 0, 64, 32}, c0, {10, 10, 128, 128}, abi::PipeFilter::kLinear, true, false));
    P::Surface lin_src = lin;
    CHECK(!fb.pipe_blit(&fb, c0, {0, 0, 8, 8}, lin_src, {0, 0, 9, 8}, abi::PipeFilter::kNearest, false, false));
    CHECK(batch_flush(d, g_pipe.queue, g_pipe.arena, g_pipe.batch));
    validate_last(ver);
    CHECK(g_pipe.batch.color_key[0].addr == rt);
    // The same pixels of a linear source go through the tile buffer, a job of its own
    CHECK(fb.pipe_blit(&fb, lin, {0, 0, 8, 8}, c0, {0, 0, 8, 8}, abi::PipeFilter::kNearest, false, false));
    CHECK(g_pipe.batch.open); // not tile aligned: drawn
    const size_t blit_jobs = g_jobs.size();
    CHECK(fb.pipe_blit(&fb, c0, {0, 0, 64, 64}, lin_src, {0, 0, 64, 64}, abi::PipeFilter::kNearest, false, false));
    CHECK(g_jobs.size() == blit_jobs + 2 && !g_pipe.batch.open); // the open batch, then the copy
    validate_last(ver);
    CHECK(g_pipe.batch.color[0].load_src && g_pipe.batch.color[0].src.addr == rt && g_pipe.batch.color_key[0].addr == cbo);

    // pipe_fmt_caps: each reported vertex, target, blend and texture format is drawn with
    CHECK(fb.pipe_fmt_caps != nullptr);
    for (uint32_t i = 1; fb.pipe_fmt_caps && i < static_cast<uint32_t>(abi::PipeFmt::kCount); ++i) {
        const abi::PipeFmt f = static_cast<abi::PipeFmt>(i);
        const uint32_t c = fb.pipe_fmt_caps(&fb, f);
        CHECK(c == fmt_caps(f));
        if (c & abi::kFmtCapVertex) {
            P::State vs = st;
            vs.attrib[0].fmt = f, vs.vb[0].mem.size = 3 * 16, vs.vb[0].stride = 16;
            CHECK(fb.pipe_draw(&fb, vs, dr));
        }
        const bool zs = zs_format(f).ok;
        if ((c & abi::kFmtCapRender) && !zs) {
            Layout fl;
            CHECK(color_layout_of(ver, f, 64, 64, fl));
            P::State rs = st;
            P::Surface& s = rs.color[0];
            s = {};
            s.mem = {host_alloc(fl.alloc_size, cpu) - kVaBase, fl.alloc_size}, s.fmt = f, s.width = s.height = 64;
            s.tiling = kColorTiling, s.pitch = fl.level[0].stride;
            rs.blend[0].enable = c & abi::kFmtCapBlend;
            rs.blend[0].dst_rgb = rs.blend[0].dst_a = abi::PipeBlendFactor::kOneMinusSrcAlpha;
            CHECK(fb.pipe_draw(&fb, rs, dr));
        }
        if ((c & abi::kFmtCapRender) && zs) {
            P::Texture zt2;
            zt2.fmt = f, zt2.width = zt2.height = 128, zt2.driver_zs = true;
            Layout fl;
            CHECK(tex_layout(ver, zt2, fl));
            P::State rs = st;
            rs.zs.mem = {host_alloc(fl.alloc_size, cpu) - kVaBase, fl.alloc_size}, rs.zs.fmt = f;
            rs.zs.width = rs.zs.height = 128, rs.zs.driver_zs = true;
            rs.ds.depth_test = rs.ds.depth_write = true, rs.ds.stencil = zs_format(f).stencil;
            rs.color[0].width = rs.color[0].height = 128;
            CHECK(fb.pipe_draw(&fb, rs, dr));
        }
        if (tex::format(f).ok() || (c & abi::kFmtCapTexture)) {
            P::State ts = st;
            P::TexBinding& b = ts.tex[1][0];
            b.tex = {};
            b.tex.stencil = f == abi::PipeFmt::kS8Uint;
            b.tex.fmt = b.tex.stencil ? abi::PipeFmt::kZ24UnormS8Uint : f;
            b.tex.width = b.tex.height = 16, b.tex.driver_layout = true;
            Layout fl;
            CHECK(tex_layout(ver, b.tex, fl));
            b.tex.mem = {host_alloc(fl.alloc_size, cpu) - kVaBase, fl.alloc_size};
            b.samp.min = b.samp.mag = c & abi::kFmtCapFilter ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest;
            CHECK(fb.pipe_draw(&fb, ts, dr));
        }
        CHECK(batch_flush(d, g_pipe.queue, g_pipe.arena, g_pipe.batch));
    }
    validate_last(ver);

    // CPU writes into memory of queued draws wait for them: the open batch is submitted first
    FbDev mem{};
    d.va_bytes = 1u << 30;
    attach_memory(mem, d);
    uint64_t sys_off = 0;
    uint8_t* sys = nullptr;
    CHECK(mem.hw_sys_take(&mem, 4096, sys_off, sys));
    st.vb[0].mem = {sys_off, 3 * 8};
    dr = {}, dr.count = 3;
    CHECK(fb.pipe_draw(&fb, st, dr) && g_pipe.batch.open);
    CHECK(g_pipe.sys.size() == 1 && g_pipe.sys[0].in_batch);
    const uint32_t word = 7;
    CHECK(mem.pipe_write(&mem, sys_off + 16, &word, 4));
    CHECK(!g_pipe.batch.open && !g_pipe.sys[0].in_batch && g_pipe.sys[0].seq == g_pipe.queue.next_seq - 1);
    CHECK(sys[16] == 7 && g_pipe.batch_bos.size() == 0);
    CHECK(mem.pipe_copy(&mem, sys_off + 32, sys_off + 16, 4) && sys[32] == 7);
    CHECK(!mem.pipe_write(&mem, sys_off + 4094, &word, 4));
    // An upload of linear rows into a tiled texture level is one TLB copy job; only aligned regions
    P::Texture tex;
    tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm, tex.width = tex.height = 128, tex.levels = 1, tex.driver_layout = true;
    uint64_t tex_off = 0;
    uint8_t* tex_cpu = nullptr;
    const uint64_t tex_bytes = mem.pipe_tex_size(&mem, tex);
    CHECK(tex_bytes && mem.hw_sys_take(&mem, tex_bytes, tex_off, tex_cpu));
    tex.mem = {tex_off, tex_bytes};
    uint64_t rows_off = 0;
    uint8_t* rows_cpu = nullptr;
    CHECK(mem.hw_sys_take(&mem, 128 * 512, rows_off, rows_cpu));
    const size_t jobs = g_jobs.size();
    CHECK(mem.pipe_tex_copy(&mem, tex, 0, 0, {0, 0, 128, 128}, 0, rows_off, 512, false));
    CHECK(g_jobs.size() == jobs + 1);
    validate_last(ver);
    const Job& cj = g_jobs.back();
    CHECK(count_op(ver, cj.bin_start, cj.bin_end, cl::kGlShaderState) == 0);
    CHECK(count_op(ver, cj.render_start, cj.render_end, cl::kSupertileCoords) >= 1);
    CHECK(sys_find(gpu_addr(tex_off), 1)->seq == g_pipe.queue.next_seq - 1);
    CHECK(sys_find(gpu_addr(rows_off), 1)->seq == g_pipe.queue.next_seq - 1);
    CHECK(mem.pipe_tex_copy(&mem, tex, 0, 0, {0, 0, 128, 128}, 0, rows_off, 512, true));
    CHECK(!mem.pipe_tex_copy(&mem, tex, 0, 0, {0, 0, 20, 20}, 0, rows_off, 512, false));
    CHECK(!mem.pipe_tex_copy(&mem, tex, 0, 0, {8, 0, 64, 64}, 0, rows_off, 512, false));
    CHECK(!mem.pipe_tex_copy(&mem, tex, 0, 0, {0, 0, 128, 128}, abi::kPipeCopyDepth, rows_off, 512, false));
    CHECK(g_jobs.size() == jobs + 2);
    mem.hw_sys_give(&mem, rows_off), mem.hw_sys_give(&mem, tex_off);
    mem.hw_sys_give(&mem, sys_off);
    CHECK(g_pipe.sys.size() == 0 && mem.sys_used == 0);
    // Display memory: refused until vram_bus is known, mapped at kVaBase then, remapped when it moves
    {
        std::vector<uint32_t> pt(4096);
        d.table.attach(pt.data(), 4096);
        d.display_bytes = 16384;
        P::State ds = st;
        ds.color[0].mem = {0, 64 * 256};
        dr = {}, dr.count = 3;
        fb.vram_bus = 0;
        CHECK(!fb.pipe_draw_supported(&fb, ds, dr) && d.display_bus == 0);
        fb.vram_bus = 0x200000;
        CHECK(fb.pipe_draw_supported(&fb, ds, dr) && d.display_bus == 0x200000 && pt[kVaBase / 4096] != 0);
        const uint32_t first = pt[kVaBase / 4096];
        fb.vram_bus = 0x400000;
        CHECK(fb.pipe_draw_supported(&fb, ds, dr) && d.display_bus == 0x400000 && pt[kVaBase / 4096] != first);
        CHECK(pt[(kVaBase + 16384) / 4096] == 0);
        d.display_bytes = d.display_bus = 0, fb.vram_bus = 0;
    }
    fb.pipe_shader_destroy(&fb, st.vs), fb.pipe_shader_destroy(&fb, st.fs);
    clear_release(&fb), blit_release(&fb);
    g_pipe.arena.release(d);
    g_pipe.queue = Queue{};
    for (Bo& b : g_pipe.oq_pages) bo_free(d, b);
    g_pipe.oq_pages.clear(), g_pipe.oq_free.clear();
    for (Region& r : g_mem) std::free(r.cpu);
    g_mem.clear();
}

int main() {
    test_draw(42);
    test_draw(71);
    if (g_fail) return std::printf("draw_test: %d failures\n", g_fail), 1;
    std::printf("draw_test: all passed\n");
    return 0;
}
