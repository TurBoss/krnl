// Host test of the nv-fermi pipe backend: encodings against the spec examples and push-stream well-formedness
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-fermi/pipe.cc"
#include "drivers/nv-fermi/lost.cc"
#include "core/shader/glsl.h"
#include "../caps_file.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

namespace fb::nvf {
volatile uint32_t* push_reserve(Device& d, uint32_t words) {
    if (d.chan.push_put + words > d.chan.push_words) return nullptr;
    return d.cpu32(d.chan.push.vram + d.chan.push_put * 4ull);
}
void push_commit(Device& d, volatile uint32_t* end) {
    d.chan.push_put = static_cast<uint32_t>((reinterpret_cast<volatile uint8_t*>(end) - d.bar1 - d.chan.push.vram) / 4);
}
uint32_t fence_emit(Device& d) { return ++d.chan.seq; }
bool fence_wait(Device&, uint32_t, uint64_t) { return true; }
bool fence_done(Device&, uint32_t) { return true; }
void push_kick(Device&) {}
void m2mf_push(Device&, uint64_t, const void*, uint32_t) {}
bool tls_reserve(Device&, uint32_t) { return true; }
bool code_grow(Device&, uint64_t) { return false; }
void emit_fixed_defaults(Pb&) {}
} // namespace fb::nvf

using namespace fb::nvf;
namespace P = gpu::pipe;

static int g_fail;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                    \
            ++g_fail;                                                                                                  \
        }                                                                                                              \
    } while (0)

// Decodes the push stream into the last value written per (subchannel, method); false on malformed headers.
static bool decode(const uint32_t* p, uint32_t n, std::map<uint32_t, uint32_t>& last, uint32_t& writes) {
    for (uint32_t i = 0; i < n;) {
        const uint32_t h = p[i++], op = h & 0xe0000000, cnt = (h >> 16) & 0x1fff, subc = (h >> 13) & 7,
                       mthd = (h & 0x1fff) << 2;
        auto put = [&](uint32_t m, uint32_t v) { last[subc << 16 | m] = v, ++writes; };
        if (op == 0x80000000) {
            put(mthd, cnt);
            continue;
        }
        if (op != 0x20000000 && op != 0x60000000 && op != 0xa0000000) return false;
        if (i + cnt > n) return false;
        for (uint32_t k = 0; k < cnt; ++k) {
            const uint32_t m = op == 0x20000000 ? mthd + 4 * k : op == 0x60000000 ? mthd : (k ? mthd + 4 : mthd);
            put(m, p[i++]);
        }
    }
    return true;
}

// 2D engine blit packets (BLIT_DST_X .. BLIT_SRC_Y_INT, one 12-word method run on subchannel 3) in stream order
static std::vector<std::vector<uint32_t>> blit_runs(const uint32_t* p, uint32_t n) {
    std::vector<std::vector<uint32_t>> out;
    for (uint32_t i = 0; i < n;) {
        const uint32_t h = p[i++], op = h & 0xe0000000, cnt = (h >> 16) & 0x1fff, subc = (h >> 13) & 7,
                       mthd = (h & 0x1fff) << 2;
        if (op == 0x80000000) continue;
        if (op == 0x20000000 && subc == 3 && mthd == 0x08b0 && cnt == 12 && i + cnt <= n) out.emplace_back(p + i, p + i + cnt);
        i += cnt;
    }
    return out;
}

// QUERY_ADDRESS_HIGH .. QUERY_GET runs (3D subchannel) in stream order: {va high, va low, sequence, get}
static std::vector<std::vector<uint32_t>> query_runs(const uint32_t* p, uint32_t n) {
    std::vector<std::vector<uint32_t>> out;
    for (uint32_t i = 0; i < n;) {
        const uint32_t h = p[i++], op = h & 0xe0000000, cnt = (h >> 16) & 0x1fff, subc = (h >> 13) & 7,
                       mthd = (h & 0x1fff) << 2;
        if (op == 0x80000000) continue;
        if (op == 0x20000000 && subc == 0 && mthd == 0x1b00 && cnt == 4 && i + cnt <= n) out.emplace_back(p + i, p + i + cnt);
        i += cnt;
    }
    return out;
}

// Words of the CB_POS / CB_DATA uploads (cb_data) into the constant buffer at va, by byte offset; last upload wins
static std::map<uint32_t, uint32_t> cb_uploads(const uint32_t* p, uint32_t n, uint64_t va) {
    std::map<uint32_t, uint32_t> out;
    bool sel = false;
    for (uint32_t i = 0; i < n;) {
        const uint32_t h = p[i++], op = h & 0xe0000000, cnt = (h >> 16) & 0x1fff, subc = (h >> 13) & 7,
                       mthd = (h & 0x1fff) << 2;
        if (op == 0x80000000) continue;
        if (subc == 0 && op == 0x20000000 && mthd == 0x2380 && cnt == 3 && i + 3 <= n)
            sel = p[i + 1] == static_cast<uint32_t>(va >> 32) && p[i + 2] == static_cast<uint32_t>(va);
        if (subc == 0 && op == 0xa0000000 && mthd == 0x238c && sel && cnt >= 1 && i + cnt <= n)
            for (uint32_t k = 1; k < cnt; ++k) out[p[i] + 4 * (k - 1)] = p[i + k];
        i += cnt;
    }
    return out;
}

// Stream positions of the methods written on subchannel 0, in order
static std::vector<uint32_t> method_order(const uint32_t* p, uint32_t n) {
    std::vector<uint32_t> out;
    for (uint32_t i = 0; i < n;) {
        const uint32_t h = p[i++], op = h & 0xe0000000, cnt = (h >> 16) & 0x1fff, subc = (h >> 13) & 7,
                       mthd = (h & 0x1fff) << 2;
        if (op == 0x80000000) {
            if (!subc) out.push_back(mthd);
            continue;
        }
        if (!subc) out.push_back(mthd);
        i += cnt;
    }
    return out;
}

// NVF_CAPS_OUT=file: the caps for gl_glsl_test caps (libvk limit reports, as nvt_test)
static int dump_caps(const char* path) {
    abi::PipeCaps caps{};
    pipe_caps(nullptr, caps);
    caps.features |= abi::kPipeFeatTexView; // what gpu-srv adds for nv-fermi's pipe_tex_views
    return write_caps_file(path, caps, [](abi::PipeFmt f) { return pipe_fmt_caps(nullptr, f); }) ? 0 : 1;
}

int main() {
    if (const char* out = std::getenv("NVF_CAPS_OUT")) return dump_caps(out);
    // Encodings from tmp/nv-fermi-spec-3d.md 3.2 / 3.4 / 5.1
    P::Texture t;
    t.fmt = abi::PipeFmt::kB8G8R8A8Unorm, t.width = 256, t.height = 256, t.levels = 9;
    uint32_t w[16];
    Device d{};
    make_tic(d, t, w);
    CHECK(w[0] == 0x2a712488);
    t.fmt = abi::PipeFmt::kB5G6R5Unorm;
    make_tic(d, t, w);
    CHECK(w[0] == 0x3a712495);
    CHECK((w[5] >> 28) == 8 && (w[4] & 0x80000000));
    // RGTC: DXN1 / DXN2 with (r, 0, 0, 1) and (r, g, 0, 1), SNORM 1 or UNORM 2 per component
    t.fmt = abi::PipeFmt::kBc4Snorm;
    make_tic(d, t, w);
    CHECK(w[0] == 0x38089267);
    t.fmt = abi::PipeFmt::kBc5Unorm;
    make_tic(d, t, w);
    CHECK(w[0] == 0x386924a8);
    P::Sampler s;
    s.wrap[0] = s.wrap[1] = s.wrap[2] = abi::PipeWrap::kClampToEdge;
    s.min = s.mag = abi::PipeFilter::kNearest, s.mip = abi::PipeMipFilter::kNone;
    s.min_lod = 0, s.max_lod = 15;
    make_tsc(s, t, w);
    CHECK(w[0] == 0x00026092 && w[1] == 0x51 && w[2] == 0x00f00000);
    // The border colour takes the view swizzle the TSC border bypasses
    s.border[0] = 0.25f, s.border[1] = 0.5f, s.border[2] = 0.75f, s.border[3] = 1.0f;
    P::Texture sw = t;
    sw.swizzle[0] = abi::kPipeSwzA, sw.swizzle[1] = abi::kPipeSwzR, sw.swizzle[2] = abi::kPipeSwz0, sw.swizzle[3] = abi::kPipeSwz1;
    make_tsc(s, sw, w);
    CHECK(w[4] == 0x3f800000 && w[5] == 0x3e800000 && w[6] == 0 && w[7] == 0x3f800000);
    sw.fmt = abi::PipeFmt::kR32Uint, s.border[0] = __builtin_bit_cast(float, 7u);
    sw.swizzle[0] = abi::kPipeSwzG, sw.swizzle[1] = abi::kPipeSwzR;
    make_tsc(s, sw, w);
    CHECK(w[4] == 0x3f000000 && w[5] == 7u && w[6] == 0 && w[7] == 1u);
    CHECK(vtx_fmt(abi::PipeFmt::kR32G32B32A32Float) == 0x38200000);
    CHECK(vtx_fmt(abi::PipeFmt::kR32G32B32Float) == 0x38400000);
    CHECK(vtx_fmt(abi::PipeFmt::kR32G32Float) == 0x38800000);
    CHECK(vtx_fmt(abi::PipeFmt::kR32Float) == 0x3a400000);
    CHECK(vtx_fmt(abi::PipeFmt::kB8G8R8A8Unorm) == 0x91400000);
    CHECK(vtx_fmt(abi::PipeFmt::kR8G8B8A8Unorm) == 0x11400000);
    CHECK(vtx_fmt(abi::PipeFmt::kR16G16B16A16Snorm) == (0x00600000u | 0x08000000u));
    CHECK(vtx_fmt(abi::PipeFmt::kZ16Unorm) == 0);

    // Format caps: what emit_color / emit_fb / pipe_tex_size / vtx_fmt accept
    using abi::PipeFmt;
    const uint32_t rgba8 = pipe_fmt_caps(nullptr, PipeFmt::kR8G8B8A8Unorm);
    CHECK(rgba8 == (abi::kFmtCapVertex | abi::kFmtCapFilter | abi::kFmtCapRender | abi::kFmtCapBlend | abi::kFmtCapTexBuffer |
                    abi::kFmtCapMultisample));
    CHECK((pipe_fmt_caps(nullptr, PipeFmt::kR8G8B8A8Srgb) & ~abi::kFmtCapVertex) ==
          (abi::kFmtCapFilter | abi::kFmtCapTexBuffer | abi::kFmtCapRender | abi::kFmtCapBlend | abi::kFmtCapMultisample)); // sRGB targets encode
    // the render targets of rt_fmt: integer ones without blending (the raw formats GL images copy through)
    for (PipeFmt f : {PipeFmt::kR8Uint, PipeFmt::kR16Uint, PipeFmt::kR32Uint, PipeFmt::kR32G32Uint, PipeFmt::kR32G32B32A32Uint,
                      PipeFmt::kR8G8Sint, PipeFmt::kR10G10B10A2Uint})
        CHECK((pipe_fmt_caps(nullptr, f) & (abi::kFmtCapRender | abi::kFmtCapBlend)) == abi::kFmtCapRender);
    for (PipeFmt f : {PipeFmt::kR16Unorm, PipeFmt::kR8G8B8A8Snorm, PipeFmt::kR16G16Float, PipeFmt::kR32G32Float, PipeFmt::kB8G8R8A8Srgb})
        CHECK((pipe_fmt_caps(nullptr, f) & (abi::kFmtCapRender | abi::kFmtCapBlend)) == (abi::kFmtCapRender | abi::kFmtCapBlend));
    constexpr uint32_t kRenderMs = abi::kFmtCapRender | abi::kFmtCapMultisample;
    CHECK(pipe_fmt_caps(nullptr, PipeFmt::kZ24UnormS8Uint) == (abi::kFmtCapFilter | kRenderMs));
    CHECK(pipe_fmt_caps(nullptr, PipeFmt::kZ32FloatS8X24Uint) == (abi::kFmtCapFilter | kRenderMs));
    // texel buffers: the TIC formats without compression or depth, and RGB32 through R32_G32_B32
    CHECK(pipe_fmt_caps(nullptr, PipeFmt::kR32G32B32Float) == (abi::kFmtCapVertex | abi::kFmtCapTexBuffer));
    CHECK(pipe_fmt_caps(nullptr, PipeFmt::kR32G32B32Sint) == (abi::kFmtCapVertex | abi::kFmtCapTexBuffer));
    CHECK(pipe_fmt_caps(nullptr, PipeFmt::kR32Uint) == (abi::kFmtCapVertex | abi::kFmtCapTexBuffer | kRenderMs));
    CHECK(pipe_fmt_caps(nullptr, PipeFmt::kBc1Unorm) == abi::kFmtCapFilter);
    for (uint32_t f = 1; f < static_cast<uint32_t>(PipeFmt::kCount); ++f) {
        const auto pf = static_cast<PipeFmt>(f);
        const uint32_t c = pipe_fmt_caps(nullptr, pf);
        const P::FmtInfo& fi = P::fmt_info(pf);
        CHECK(!(c & abi::kFmtCapMultisample) == !(c & abi::kFmtCapRender)); // every target format multisamples
        CHECK(!(c & abi::kFmtCapTexBuffer) || (P::fmt_is_texel(pf) && !fi.compressed && fi.kind != P::kDepth));
        CHECK(!(P::fmt_is_texture(pf) && !fi.compressed && fi.kind != P::kDepth && tex_fmt(pf).size) || (c & abi::kFmtCapTexBuffer));
        CHECK(!!(c & abi::kFmtCapVertex) == P::fmt_is_vertex(pf)); // vtx_code covers every vertex format
        CHECK(!(c & abi::kFmtCapRender) || P::fmt_info(pf).kind == P::kDepth || fb::nv::g80::rt_fmt(pf));
        CHECK(!(c & abi::kFmtCapBlend) || !P::fmt_is_integer(pf));
    }
    CHECK(pipe_fmt_caps(nullptr, PipeFmt::kR8Sint) & abi::kFmtCapVertex);
    CHECK(pipe_fmt_caps(nullptr, PipeFmt::kR16Unorm) & abi::kFmtCapVertex);

    // Block-linear layout, nvc0_miptree_init_layout_tiled by hand for 256x256x4B, 9 levels
    Level lv;
    t.fmt = abi::PipeFmt::kB8G8R8A8Unorm;
    Layout ly = tex_layout(t, 2, &lv);
    CHECK(ly.size == 262144 + 65536 + 16384 + 4096 + 1024 + 4 * 512);
    CHECK(lv.off == 262144 + 65536 && lv.tile == 0x30 && lv.pitch == 256);
    P::Texture cube = t;
    cube.target = abi::PipeTexTarget::kCube, cube.width = cube.height = 100, cube.depth = 6, cube.levels = 1;
    ly = tex_layout(cube);
    CHECK(ly.layers == 6 && ly.tile0 == 0x40 && ly.layer_stride == 448 * 128 && ly.size == 6 * 448 * 128);
    P::Texture vol = t;
    vol.target = abi::PipeTexTarget::k3D, vol.width = vol.height = 16, vol.depth = 20, vol.levels = 1;
    ly = tex_layout(vol, 0, &lv);
    CHECK(lv.tile == (0x10 | 0x500) && ly.size == 64 * 16 * 32);

    // 32.32 blit step against 64-bit division
    for (uint32_t sw = 1; sw <= 16384; sw = sw * 3 + 1)
        for (uint32_t dw = 1; dw <= 16384; dw = dw * 5 + 3) {
            const uint64_t ref = (uint64_t{sw} << 32) / dw;
            CHECK(fb::nv::g80::step_32_32(sw, dw, false) == ref && fb::nv::g80::step_32_32(sw, dw, true) == 0 - ref);
        }

    // Full draw through a fake device: every header must be well formed and the state must land.
    std::vector<uint8_t> vram(64u << 20);
    d.bar1 = vram.data();
    d.bar1_size = vram.size();
    d.vram_size = 2 * vram.size();
    CHECK(d.cpu_heap.init(d.bar1_size - kCpuPoolSize, kCpuPoolSize));
    CHECK(d.gpu_heap.init(d.bar1_size, d.bar1_size - (1u << 20)));
    d.chan.push = d.alloc(d.cpu_heap, 1u << 20);
    d.chan.push_words = (1u << 20) / 4;
    auto* a = gpu::make<Accel>();
    d.accel = a;
    a->txc = d.alloc(d.cpu_heap, 0x20000);
    a->cb = d.alloc(d.cpu_heap, 0x100, 0x100);
    CHECK(pipe_init(d));

    const uint64_t tex_bytes = tex_layout(t).size;
    P::State st;
    st.ncolor = 1;
    P::Surface& c0 = st.color[0];
    c0.fmt = t.fmt, c0.width = c0.height = 256, c0.tex_width = c0.tex_height = 256, c0.levels = 9, c0.level = 1;
    c0.mem = {0x100000, tex_bytes};
    st.zs.fmt = abi::PipeFmt::kZ24UnormS8Uint, st.zs.tex_width = st.zs.tex_height = 128, st.zs.levels = 1;
    st.zs.width = st.zs.height = 128, st.zs.mem = {0x200000, 128 * 128 * 4};
    st.vp = {0, 0, 128, 128, 0, 1};
    st.ds.depth_test = st.ds.depth_write = true;
    st.blend[0].enable = true, st.blend[0].src_rgb = abi::PipeBlendFactor::kSrcAlpha;
    st.blend[0].dst_rgb = abi::PipeBlendFactor::kOneMinusSrcAlpha;
    Program vs, fs;
    vs.stage = 0, vs.off = 0x40000, vs.gprs = 8, vs.cbuf_mask = 1, vs.input_mask = 0x7;
    fs.stage = 1, fs.off = 0x40400, fs.gprs = 4, fs.tex_mask = 1;
    st.vs = handle(&vs), st.fs = handle(&fs);
    st.vb[0] = {{0x300000, 4096}, 20, 0};
    st.nattrib = 2;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0};
    st.attrib[1] = {1, 0, abi::PipeFmt::kB8G8R8A8Unorm, 16};
    uint8_t consts[64] = {1, 2, 3, 4};
    st.cb[0][0] = {consts, {}, sizeof(consts)};
    st.tex[1][0].tex = t;
    st.tex[1][0].tex.mem = {0x400000, tex_bytes};
    P::Draw dr;
    dr.count = 3, dr.instances = 2;
    CHECK(pipe_draw(&d.base, st, dr));
    std::map<uint32_t, uint32_t> m;
    uint32_t writes = 0;
    CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram), d.chan.push_put, m, writes));
    CHECK(m[0x0800] == hi(kVmBlBase + 0x100000) && m[0x0804] == lo(kVmBlBase + 0x100000 + 262144));
    CHECK(m[0x0808] == 128 && m[0x080c] == 128 && m[0x0810] == 0xcf && m[0x0814] == 0x40);
    CHECK(m[0x0fe8] == 0x16 && m[0x1538] == 1 && m[0x121c] == (076543210u << 4 | 1));
    CHECK(m[0x12cc] == 1 && m[0x12e8] == 1 && m[0x1344] == 0x4302 && m[0x1348] == 0x4303);
    CHECK(m[0x1160] == 0x38200000 && m[0x1164] == (0x91400000u | 16u << 7) && m[0x1168] == kConstAttr);
    CHECK(m[0x1c00] == (0x1000u | 20) && m[0x1f04] == lo(kVmBase + 0x300000 + 4095));
    CHECK(m[0x2044] == 0x40000 && m[0x2144] == 0x40400 && m[0x2410] == (1u << 4 | 1));
    CHECK(m[0x2484] == ((kTexAccel << 9) | 1));
    CHECK(m[0x1618] == (4u | 0x04000000u));
    CHECK(m[0x0d78] == 3);
    CHECK(std::strcmp(d.status, "probe") == 0);

    // Z32_S8_X24: zeta format 0x19 through the Z32_S8 kind alias, stencil tests and clears
    {
        P::State sz = st;
        sz.zs.fmt = abi::PipeFmt::kZ32FloatS8X24Uint, sz.zs.mem = {0x200000, 128 * 128 * 8};
        sz.ds.stencil = true, sz.ds.front.writemask = 0xff;
        uint32_t put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, sz, dr));
        std::map<uint32_t, uint32_t> mz;
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mz, writes));
        CHECK(mz[0x0fe0] == hi(kVmZ32S8Base + 0x200000) && mz[0x0fe4] == lo(kVmZ32S8Base + 0x200000) && mz[0x0fe8] == 0x19);
        CHECK(mz[0x1380] == 1);
        P::Clear cz;
        cz.mask = abi::kPipeClearDepth | abi::kPipeClearStencil, cz.depth = 1.0f, cz.stencil = 5;
        put = d.chan.push_put;
        CHECK(pipe_clear(&d.base, sz, cz));
        mz.clear();
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mz, writes));
        CHECK(mz[0x0da0] == 5 && mz[0x19d0] == 3 && mz[0x0fe8] == 0x19);
        abi::PipeCaps caps{};
        pipe_caps(nullptr, caps);
        CHECK(caps.features & abi::kPipeFeatDepthFloat);
        P::Texture tz = t;
        tz.fmt = abi::PipeFmt::kZ32FloatS8X24Uint, tz.levels = 1;
        CHECK(pipe_tex_size(nullptr, tz) != 0);
    }

    // Primitive restart only with a restart index the index type can hold (GL 4.6 section 10.3.6)
    {
        P::State si = st;
        P::Draw di = dr;
        di.indexed = true, si.ib.mem = {0x300000, 4096}, si.ib.restart = true;
        const struct { uint32_t bytes, index, on; } rs[] = {{2, 0x10007, 0}, {2, 0xffff, 1}, {1, 0x107, 0}, {4, 0x10007, 1}};
        for (const auto& r : rs) {
            si.ib.index_bytes = r.bytes, si.ib.restart_index = r.index;
            const uint32_t put = d.chan.push_put;
            CHECK(pipe_draw(&d.base, si, di));
            std::map<uint32_t, uint32_t> mi;
            CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mi, writes));
            CHECK(mi.count(0x1644) && mi[0x1644] == r.on && (!r.on || mi[0x1648] == r.index));
        }
    }

    // A pipe sampler unit from 16 up sampled through the hardware unit the program maps it to
    {
        P::State su = st;
        su.tex[1][20] = st.tex[1][0];
        su.tex[1][0] = {};
        Program fu = fs;
        fu.unit_src[0] = 20;
        su.fs = handle(&fu);
        const uint32_t put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, su, dr));
        std::map<uint32_t, uint32_t> mu;
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mu, writes));
        CHECK(mu[0x2484] == ((kTexAccel << 9) | 1));
        su.fs = st.fs;
        CHECK(!pipe_draw(&d.base, su, dr)); // unit 0 is unbound now
    }

    // Depth bounds and dual source blending: no blending while the program lacks the second colour
    {
        P::State sb = st;
        sb.ds.bounds = true, sb.ds.zmin = 0.25f, sb.ds.zmax = 0.75f;
        sb.blend[0].src_rgb = abi::PipeBlendFactor::kSrc1Color, sb.blend[0].dst_rgb = abi::PipeBlendFactor::kOneMinusSrc1Alpha;
        Program fd[2] = {fs, fs};
        fd[1].dual_source = true;
        for (int dual = 0; dual < 2; ++dual) {
            sb.fs = handle(&fd[dual]); // the program change alone re-emits the blend
            const uint32_t put = d.chan.push_put;
            CHECK(pipe_draw(&d.base, sb, dr));
            std::map<uint32_t, uint32_t> mb;
            CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mb, writes));
            CHECK(mb.count(0x1360) && mb[0x1360] == uint32_t(dual) && mb[0x1364] == uint32_t(dual));
            CHECK(!dual || (mb[0x1344] == 0xc900 && mb[0x1348] == 0xc903));
            CHECK(dual || (mb[0x19bc] == 1 && mb[0x0f9c] == 0x3e800000 && mb[0x0fa0] == 0x3f400000));
        }
        sb.ds.bounds = false;
        const uint32_t put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, sb, dr));
        std::map<uint32_t, uint32_t> mb;
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mb, writes));
        CHECK(mb.count(0x19bc) && mb[0x19bc] == 0);
    }

    // Stream output: TFB buffers, varying locations by output word (0xff skips what the program does not write),
    // recording off after the draw with the write position reported; appending draws continue from it
    {
        namespace S = gpu::shader;
        d.base.vram_bytes = d.bar1_size - kCpuPoolSize - d.scanout_vram; // as driver.cc
        P::State so = st;
        Program vo = vs;
        for (uint32_t w = 0x1c; w <= 0x21; ++w) vo.out_words[w / 32] |= 1u << (w % 32); // position, generic 0 xy
        so.vs = handle(&vo);
        const P::StreamDecl decl[] = {{S::Sem::kPosition, 0, 0, 4, 0, 0, 0}, {S::Sem::kGeneric, 0, 0, 1, 0, 16, 0},
                                      {S::Sem::kGeneric, 3, 1, 1, 0, 20, 0}};
        so.so.nbuf = 1, so.so.ndecl = 3, so.so.decl = decl;
        so.so.buf[0] = {{0x500000, 4096}, 24, 0};
        auto draw = [&](std::map<uint32_t, uint32_t>& ms, std::vector<std::vector<uint32_t>>* qr = nullptr) {
            const uint32_t put = d.chan.push_put;
            const bool ok = pipe_draw(&d.base, so, dr);
            const uint32_t* ps = reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put;
            CHECK(decode(ps, d.chan.push_put - put, ms, writes));
            if (qr) *qr = query_runs(ps, d.chan.push_put - put);
            return ok;
        };
        std::map<uint32_t, uint32_t> ms;
        std::vector<std::vector<uint32_t>> qr;
        CHECK(draw(ms, &qr));
        const uint64_t va = kVmBase + 0x500000;
        CHECK(ms[0x0700] == 0 && ms[0x0704] == 6 && ms[0x0708] == 24);
        CHECK(ms[0x2800] == 0x1f1e1d1cu && ms[0x2804] == 0xffffff20u);
        CHECK(ms[0x0380] == 1 && ms[0x0384] == hi(va) && ms[0x0388] == lo(va) && ms[0x038c] == 4096 && ms[0x0390] == 0);
        CHECK(ms.count(0x03a0) && ms[0x03a0] == 0 && ms[0x0724] == 0); // buffers 1-3 off
        CHECK(ms.count(0x0744) && ms[0x0744] == 0);                     // recording ends with the draw
        CHECK(ctx(d).so_pos.size() == 1 && ctx(d).so_pos[0].va == va);
        CHECK(!qr.empty() && qr.back()[3] == 0x0d005002u && qr.back()[2] == ctx(d).so_pos[0].q.seq);
        // the report lands: the next draw that appends starts behind it
        if (!ctx(d).so_pos.empty()) {
            volatile uint32_t* rep = d.cpu32(ctx(d).so_pos[0].q.vram);
            rep[0] = ctx(d).so_pos[0].q.seq, rep[1] = 720;
        }
        so.so.append = true;
        ms.clear();
        CHECK(draw(ms));
        CHECK(ms[0x0390] == 720 && ctx(d).so_pos.size() == 1);
        so.so.buf[0].mem = {0x600000, 4096}; // nothing recorded there
        ms.clear();
        CHECK(!draw(ms));
        so.so.append = false;
        P::Draw dq = dr;
        dq.prim = abi::PipePrim::kQuads;
        CHECK(!pipe_draw(&d.base, so, dq));
        abi::PipeCaps caps{};
        pipe_caps(nullptr, caps);
        CHECK((caps.features & abi::kPipeFeatStreamOut) && caps.max_xfb_components == 128);
    }

    // Seamless cube filtering: TEX_MISC from the linearly filtered cube samplings, which have to agree
    {
        P::State sq = st;
        P::TexBinding cb = st.tex[1][0];
        cb.tex.target = abi::PipeTexTarget::kCube, cb.tex.width = cb.tex.height = 64, cb.tex.depth = 6, cb.tex.levels = 1;
        cb.samp.min = cb.samp.mag = abi::PipeFilter::kLinear;
        Program fq = fs;
        fq.tex_mask = 3, fq.unit_src[1] = 1;
        sq.fs = handle(&fq);
        auto misc = [&](bool faces0, bool faces1, abi::PipeFilter f1, bool& ok) {
            sq.tex[1][0] = cb, sq.tex[1][1] = cb;
            sq.tex[1][0].samp.cube_faces = faces0, sq.tex[1][1].samp.cube_faces = faces1;
            sq.tex[1][1].samp.min = sq.tex[1][1].samp.mag = f1;
            ctx(d).valid = false;
            const uint32_t put = d.chan.push_put;
            ok = pipe_draw(&d.base, sq, dr);
            std::map<uint32_t, uint32_t> mq;
            CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mq, writes));
            return mq.count(0x1664) ? int(mq[0x1664]) : -1;
        };
        bool ok = false;
        CHECK(misc(false, false, abi::PipeFilter::kLinear, ok) == 4 && ok);
        CHECK(misc(true, true, abi::PipeFilter::kLinear, ok) == 0 && ok);
        CHECK(misc(true, false, abi::PipeFilter::kNearest, ok) == 0 && ok); // nearest sampling never crosses an edge
        misc(true, false, abi::PipeFilter::kLinear, ok);
        CHECK(!ok); // without the shader IR the mixed case cannot be converted
        abi::PipeCaps caps{};
        pipe_caps(nullptr, caps);
        CHECK(caps.features & abi::kPipeFeatCubeFaces);
    }

    // Integer targets: rt_fmt codes, no blending on them, clears with values clamped per target
    {
        P::State si = st;
        si.zs = {};
        si.ds.depth_test = si.ds.depth_write = false;
        si.ncolor = 3;
        auto target = [](PipeFmt f, uint64_t at) {
            P::Surface c;
            c.fmt = f, c.width = c.height = c.tex_width = c.tex_height = 64, c.levels = 1, c.level = 0;
            c.mem = {at, 64 * 64 * 16};
            return c;
        };
        si.color[0] = target(PipeFmt::kR8Uint, 0x800000);
        si.color[1] = target(PipeFmt::kR8G8B8A8Unorm, 0x840000);
        si.color[2] = target(PipeFmt::kR16G16Sint, 0x880000);
        for (uint32_t i = 0; i < 3; ++i) si.blend[i] = st.blend[0]; // the same blending for all: enables per target
        uint32_t put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, si, dr));
        std::map<uint32_t, uint32_t> mi;
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mi, writes));
        CHECK(mi[0x0810] == 0xf6 && mi[0x0850] == 0xd5 && mi[0x0890] == 0xdc && mi[0x15b8] == 1);
        CHECK(mi.count(0x1360) && mi[0x1360] == 0 && mi[0x1364] == 1 && mi[0x1368] == 0);
        // only the formats change: the enables follow
        P::State sj = si;
        sj.color[0].fmt = PipeFmt::kR8Unorm;
        put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, sj, dr));
        mi.clear();
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mi, writes));
        CHECK(mi.count(0x1360) && mi[0x1360] == 1 && mi[0x1368] == 0);
        // logic op replaces blending on every target (GL enum in LOGIC_OP)
        P::State sl = si;
        for (P::Blend& b : sl.blend) b.logic = true, b.logic_op = abi::PipeLogicOp::kXor;
        put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, sl, dr));
        mi.clear();
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mi, writes));
        CHECK(mi[0x19c4] == 1 && mi[0x19c8] == 0x1506 && mi.count(0x1364) && mi[0x1364] == 0);
        put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, si, dr));
        mi.clear();
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mi, writes));
        CHECK(mi.count(0x19c4) && mi[0x19c4] == 0 && mi[0x1364] == 1);
        // clear: R8UI and RG16I clamp 300 / -40000, RGBA8 takes the floats; three CLEAR_COLOR sets
        P::Clear cl;
        cl.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
        cl.color[0] = 0.5f, cl.color[1] = 0.25f, cl.color[2] = 1.0f, cl.color[3] = 0.0f;
        cl.color_bits[0] = 300, cl.color_bits[1] = static_cast<uint32_t>(-40000), cl.color_bits[2] = 7, cl.color_bits[3] = 9;
        put = d.chan.push_put;
        CHECK(pipe_clear(&d.base, si, cl));
        const uint32_t* ps = reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put;
        const uint32_t n = d.chan.push_put - put;
        // the CLEAR_COLOR words before each CLEAR_BUFFERS, in stream order
        std::vector<std::vector<uint32_t>> sets;
        std::vector<uint32_t> cleared, cur(4);
        for (uint32_t i = 0; i < n;) {
            const uint32_t h = ps[i++], op = h & 0xe0000000, cnt = (h >> 16) & 0x1fff, mthd = (h & 0x1fff) << 2, subc = (h >> 13) & 7;
            if (op == 0x80000000) {
                if (!subc && mthd == 0x19d0) sets.push_back(cur), cleared.push_back(cnt);
                continue;
            }
            for (uint32_t k = 0; k < cnt && i + k < n && !subc; ++k) {
                const uint32_t m = op == 0x20000000 ? mthd + 4 * k : mthd;
                if (m >= 0x0d80 && m < 0x0d90) cur[(m - 0x0d80) / 4] = ps[i + k];
                if (m == 0x19d0) sets.push_back(cur), cleared.push_back(ps[i + k]);
            }
            i += cnt;
        }
        CHECK(sets.size() == 3 && cleared.size() == 3);
        if (sets.size() == 3) {
            CHECK(sets[0] == std::vector<uint32_t>({255, static_cast<uint32_t>(-40000), 7, 9}) && cleared[0] >> 6 == 0); // R8UI: R clamped
            CHECK(sets[1] == std::vector<uint32_t>({0x3f000000, 0x3e800000, 0x3f800000, 0}) && cleared[1] >> 6 == 1);
            CHECK(sets[2] == std::vector<uint32_t>({300, static_cast<uint32_t>(-32768), 7, 9}) && cleared[2] >> 6 == 2);
        }
    }

    // Queries: an occlusion interval (reset, counting draws, SAMPLECNT report) and a statistics counter pair per draw
    {
        auto push = [&](uint32_t from) { return reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + from; };
        auto slot = [&](const std::vector<uint32_t>& r) { return d.cpu32((uint64_t{r[0]} << 32 | r[1]) - kVmBase); };
        P::Query* qs = query_create(&d.base, abi::PipeQueryType::kSamplesPassed, 0);
        P::Query* qv = query_create(&d.base, abi::PipeQueryType::kIaVertices, 0);
        CHECK(qs && qv && !query_create(&d.base, abi::PipeQueryType::kPrimsWritten, 0));
        CHECK(!query_create(&d.base, abi::PipeQueryType::kSamplesPassed, 1));
        uint32_t put = d.chan.push_put;
        CHECK(query_begin(&d.base, qs) && query_begin(&d.base, qv) && !query_begin(&d.base, qs));
        P::State sq = st;
        sq.count_samples = sq.count_stats = true;
        CHECK(pipe_draw(&d.base, sq, dr));
        CHECK(query_end(&d.base, qs) && query_end(&d.base, qv));
        std::map<uint32_t, uint32_t> mq;
        CHECK(decode(push(put), d.chan.push_put - put, mq, writes));
        CHECK(mq[0x1530] == 1 && mq[0x1514] == 0);
        auto runs = query_runs(push(put), d.chan.push_put - put);
        CHECK(runs.size() == 3 && runs[0][3] == 0x00801002 && runs[1][3] == 0x00801002 && runs[2][3] == 0x0100f002);
        uint64_t v = 0;
        if (runs.size() == 3) {
            CHECK(query_result(&d.base, qs, false, v) == fb::QueryState::kPending); // the report has not landed
            volatile uint32_t* r = slot(runs[2]);
            r[0] = runs[2][2];
            r[1] = 1234;
            CHECK(query_result(&d.base, qs, false, v) == fb::QueryState::kReady && v == 1234);
            volatile uint32_t *b = slot(runs[0]), *e = slot(runs[1]);
            b[0] = 100; // 64-bit counts across the low word wrap
            b[1] = 1;
            e[0] = 40;
            e[1] = 2;
            CHECK(query_result(&d.base, qv, true, v) == fb::QueryState::kReady && v == (uint64_t{2} << 32 | 40) - (uint64_t{1} << 32 | 100));
        }
        // without an open interval draws neither count samples nor report counters
        put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, st, dr));
        CHECK(query_runs(push(put), d.chan.push_put - put).empty());
        std::map<uint32_t, uint32_t> mn;
        CHECK(decode(push(put), d.chan.push_put - put, mn, writes) && !mn.count(0x1514));
        query_destroy(&d.base, qs), query_destroy(&d.base, qv);
        abi::PipeCaps caps{};
        pipe_caps(nullptr, caps);
        CHECK(caps.samples_bits == 32 && (caps.features2 & abi::kPipeFeat2PipelineStats) && (caps.features2 & abi::kPipeFeat2DepthBounds));
        CHECK(caps.features & abi::kPipeFeatDualSrc);
    }

    // Clear with partial color mask and scissor
    st.blend[0].color_mask = 0x7;
    st.scissor_en = true, st.scissor = {10, 20, 30, 40};
    P::Clear cl;
    cl.mask = abi::kPipeClearColor | abi::kPipeClearDepth;
    const uint32_t put0 = d.chan.push_put;
    CHECK(pipe_clear(&d.base, st, cl));
    m.clear();
    CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put0, d.chan.push_put - put0, m, writes));
    CHECK(m[0x19d0] == (0x1cu | 1u));
    CHECK(m[0x0ff4] == 128u << 16 && m[0x0ff8] == 128u << 16);

    // 2D blit from the texture level into a linear surface
    P::Surface lin;
    lin.fmt = abi::PipeFmt::kR8G8B8A8Unorm, lin.width = 64, lin.height = 64, lin.pitch = 256, lin.mem = {0x500000, 256 * 64};
    const uint32_t put1 = d.chan.push_put;
    CHECK(!pipe_blit(&d.base, lin, {0, 0, 64, 64}, c0, {0, 0, 128, 128}, abi::PipeFilter::kLinear, true, false));
    CHECK(d.chan.push_put == put1); // mirrored blits are left to gpu-srv without commands
    CHECK(d.base.pipe_reason && !std::strcmp(d.base.pipe_reason, "mirrored blit")); // reason for the software stand-in
    CHECK(pipe_blit(&d.base, lin, {0, 0, 64, 64}, c0, {0, 0, 128, 128}, abi::PipeFilter::kLinear, false, false));
    m.clear();
    CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put1, d.chan.push_put - put1, m, writes));
    CHECK(m[3u << 16 | 0x0200] == 0xd5 && m[3u << 16 | 0x0230] == 0xcf && m[3u << 16 | 0x08c4] == 2 &&
          m[3u << 16 | 0x088c] == 0x10);

    // Blit spans sample at destination pixel centres (nv::g80::blit_axis): a 2:1 reduction starts half a texel in
    // (filtering texels 0 and 1), an upscale from texel 0 gives pixel 0 a span of its own at origin 0
    {
        namespace G8 = fb::nv::g80;
        G8::BlitSpan sp[2];
        CHECK(G8::blit_axis(0, 64, 0, 128, false, false, sp) == 1 && sp[0].d0 == 0 && sp[0].n == 64 &&
              sp[0].o == int64_t{1} << 31 && sp[0].step == int64_t{2} << 32);
        CHECK(G8::blit_axis(0, 128, 0, 64, false, false, sp) == 2 && sp[0].d0 == 0 && sp[0].n == 1 && sp[0].o == 0 &&
              sp[0].step == 0 && sp[1].d0 == 1 && sp[1].n == 127 && sp[1].o == int64_t{1} << 30 &&
              sp[1].step == int64_t{1} << 31);
        CHECK(G8::blit_axis(5, 128, 10, 64, false, false, sp) == 1 && sp[0].d0 == 5 && sp[0].n == 128 &&
              sp[0].o == (int64_t{10} << 32) - (int64_t{1} << 30));
        CHECK(G8::blit_axis(3, 64, 7, 64, false, false, sp) == 1 && sp[0].o == int64_t{7} << 32 && sp[0].step == int64_t{1} << 32);
        // 16 texels over 90 pixels: pixel 22 samples s = 4.0 exactly, texel 4 (floor); the engine takes the lower texel on ties
        for (int m = 0; m < 2; ++m) {
            const uint32_t n = G8::blit_axis(40, 90, 0, 16, m, true, sp);
            auto texel = [&](uint32_t x) {
                for (uint32_t i = 0; i < n; ++i)
                    if (x >= sp[i].d0 && x < sp[i].d0 + sp[i].n)
                        return (sp[i].o + sp[i].step * int64_t{x - sp[i].d0} + (int64_t{1} << 31) - 1) >> 32; // ties down
                return int64_t{-1};
            };
            CHECK(texel(62) == (m ? 12 : 4) && texel(107) == (m ? 4 : 12));
        }
        const uint32_t* ps = reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram);
        auto r = blit_runs(ps + put1, d.chan.push_put - put1);
        CHECK(r.size() == 1 && r[0] == (std::vector<uint32_t>{0, 0, 64, 64, 0, 2, 0, 2, 0x80000000u, 0, 0x80000000u, 0}));
        P::Surface big = lin;
        big.width = big.height = 128, big.pitch = 512, big.mem = {0x600000, 512 * 128};
        const uint32_t put3 = d.chan.push_put;
        CHECK(pipe_blit(&d.base, big, {0, 0, 128, 128}, lin, {0, 0, 64, 64}, abi::PipeFilter::kLinear, false, false));
        r = blit_runs(ps + put3, d.chan.push_put - put3);
        CHECK(r.size() == 4);
        const uint32_t ax[2][4] = {{0, 1, 0, 0}, {1, 127, 0x40000000u, 0}}; // d0, n, origin fraction, origin integer
        for (uint32_t k = 0; k < r.size() && k < 4; ++k) {
            const uint32_t* x = ax[k & 1];
            const uint32_t* y = ax[k >> 1];
            const uint32_t xstep = x[1] == 1 ? 0 : 0x80000000u, ystep = y[1] == 1 ? 0 : 0x80000000u;
            CHECK(r[k] == (std::vector<uint32_t>{x[0], y[0], x[1], y[1], xstep, 0, ystep, 0, x[2], x[3], y[2], y[3]}));
        }
    }

    // GLSL -> IR -> SM20 through the driver hooks, then a draw and a depth-only draw (null FS)
    {
        namespace G = gpu::shader::glsl;
        static const char vsrc[] = "uniform mat4 mvp; attribute vec4 pos; varying vec2 uv;\n"
                                   "void main() { gl_Position = mvp * pos; uv = pos.xy; }\n";
        static const char fsrc[] = "uniform sampler2D t; varying vec2 uv;\n"
                                   "void main() { gl_FragColor = texture2D(t, uv); }\n";
        auto* vsh = gpu::make<G::Shader>();
        auto* fsh = gpu::make<G::Shader>();
        auto* prg = gpu::make<G::Program>();
        CHECK(G::compile(gpu::shader::Stage::kVertex, vsrc, sizeof(vsrc) - 1, {}, *vsh));
        CHECK(G::compile(gpu::shader::Stage::kFragment, fsrc, sizeof(fsrc) - 1, {}, *fsh));
        CHECK(G::link(*vsh, *fsh, nullptr, 0, *prg) && prg->fs.color0_all);
        pipe_hook(d);
        P::Shader* hvs = d.base.pipe_shader_create(&d.base, prg->vs);
        P::Shader* hfs = d.base.pipe_shader_create(&d.base, prg->fs);
        CHECK(hvs && hfs && prog(hvs)->off >= kCodeAccel && prog(hfs)->off >= kCodeAccel && !(prog(hfs)->off & 0x3f));
        CHECK(prog(hvs)->input_mask && prog(hfs)->tex_mask == 1 && (prog(hvs)->cbuf_mask & 1));
        uint32_t outs = 0; // output words for stream output: the position (0x70) and the two of uv
        for (uint32_t w : prog(hvs)->out_words) outs += __builtin_popcount(w);
        CHECK(outs == 6 && (prog(hvs)->out_words[0] >> 28) == 0xf);
        P::State s2 = st;
        s2.vs = hvs, s2.fs = hfs, s2.scissor_en = false;
        s2.cb[0][0] = {consts, {}, sizeof(consts)};
        s2.tex[1][0] = st.tex[1][0];
        s2.rs.clip_mask = 0xff;
        uint32_t put2 = d.chan.push_put;
        CHECK(pipe_draw(&d.base, s2, dr));
        m.clear();
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put2,
                     d.chan.push_put - put2, m, writes));
        CHECK(m[0x2044] == prog(hvs)->off && m[0x2144] == prog(hfs)->off && m[0x1510] == 0);
        s2.fs = nullptr;
        put2 = d.chan.push_put;
        CHECK(pipe_draw(&d.base, s2, dr));
        m.clear();
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put2,
                     d.chan.push_put - put2, m, writes));
        CHECK(m[0x2144] >= kCodeAccel && m[0x2144] != prog(hfs)->off);
        // Destroy and recreate at the same address must re-emit SP_START_ID
        const uint64_t old = prog(hvs)->off;
        d.base.pipe_shader_destroy(&d.base, hvs);
        hvs = d.base.pipe_shader_create(&d.base, prg->vs);
        s2.vs = hvs;
        put2 = d.chan.push_put;
        CHECK(pipe_draw(&d.base, s2, dr));
        m.clear();
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put2,
                     d.chan.push_put - put2, m, writes));
        CHECK(prog(hvs)->off == old && m[0x2044] == old);
        d.base.pipe_shader_destroy(&d.base, hvs);
        d.base.pipe_shader_destroy(&d.base, hfs);
        gpu::destroy(vsh), gpu::destroy(fsh), gpu::destroy(prg);
    }

    // Seamless and per-face cube samplers in one draw: faces apart in hardware, the seamless one filtered in the shader
    {
        namespace G = gpu::shader::glsl;
        static const char vsrc[] = "#version 420\nin vec4 pos; out vec3 v; void main() { gl_Position = pos; v = pos.xyz; }\n";
        static const char fsrc[] = "#version 420\nlayout(binding = 0) uniform samplerCube a; layout(binding = 1) uniform samplerCube b;\n"
                                   "in vec3 v; out vec4 c; void main() { c = texture(a, v) + texture(b, v); }\n";
        auto* vsh = gpu::make<G::Shader>();
        auto* fsh = gpu::make<G::Shader>();
        auto* prg = gpu::make<G::Program>();
        G::Options go;
        go.max_version = 420;
        CHECK(G::compile(gpu::shader::Stage::kVertex, vsrc, sizeof(vsrc) - 1, go, *vsh));
        CHECK(G::compile(gpu::shader::Stage::kFragment, fsrc, sizeof(fsrc) - 1, go, *fsh));
        CHECK(G::link(*vsh, *fsh, nullptr, 0, *prg));
        P::Shader* hvs = d.base.pipe_shader_create(&d.base, prg->vs);
        P::Shader* hfs = d.base.pipe_shader_create(&d.base, prg->fs);
        CHECK(hvs && hfs && prog(hfs)->tex_mask == 3);
        P::State sc = st;
        sc.vs = hvs, sc.fs = hfs, sc.vs_ir = &prg->vs, sc.fs_ir = &prg->fs;
        P::TexBinding cb = st.tex[1][0];
        cb.tex.target = abi::PipeTexTarget::kCube, cb.tex.width = cb.tex.height = 64, cb.tex.depth = 6, cb.tex.levels = 1;
        cb.samp.min = cb.samp.mag = abi::PipeFilter::kLinear;
        sc.tex[1][0] = cb, sc.tex[1][1] = cb;
        sc.tex[1][0].samp.cube_faces = true;
        ctx(d).valid = false;
        uint32_t put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, sc, dr));
        const uint32_t* pw = reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram);
        std::map<uint32_t, uint32_t> mc;
        CHECK(decode(pw + put, d.chan.push_put - put, mc, writes));
        const Program* var = prog(hfs)->seam_variant;
        CHECK(var && mc[0x1664] == 0 && mc[0x2144] == var->off && __builtin_popcount(var->seam_mask) == 2);
        CHECK(var && var->lodq_cb && var->lodq_units == 2 && (var->cbuf_mask >> (var->lodq_cb - 1) & 1));
        // the parameters: unit 0 keeps faces apart, unit 1 is seamless (vec4 1 .y)
        bool params = false;
        for (uint32_t i = put; i < d.chan.push_put; ++i) {
            const uint32_t h = pw[i];
            if ((h & 0xe0000000) == 0xa0000000 && ((h & 0x1fff) << 2) == 0x238c && ((h >> 16) & 0x1fff) == 41)
                params = pw[i + 1] == 0 && pw[i + 2 + 5] == 0 && pw[i + 2 + 20 + 5] == 0x3f800000u;
        }
        CHECK(params);
        CHECK(prog(hvs)->seam_variant == nullptr);
        for (uint32_t u = 0; u < 16; ++u) // the seam units read the faces as a 2D array of 6 layers
            if (var && (var->seam_mask >> u & 1))
                CHECK((ctx(d).tex[1][u].words[2] & 0x3c000) == 0x14000 && (ctx(d).tex[1][u].words[5] >> 16 & 0xfff) == 6);
        // agreeing samplers keep the program and set the switch
        sc.tex[1][0].samp.cube_faces = false;
        put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, sc, dr));
        mc.clear();
        CHECK(decode(pw + put, d.chan.push_put - put, mc, writes));
        CHECK(mc[0x1664] == 4 && mc[0x2144] == prog(hfs)->off);
        d.base.pipe_shader_destroy(&d.base, hvs);
        d.base.pipe_shader_destroy(&d.base, hfs);
        gpu::destroy(vsh), gpu::destroy(fsh), gpu::destroy(prg);
    }

    // Multisampling: targets and textures of (w << sx) x (h << sy) samples, MULTISAMPLE_MODE, TLD by sample, blits
    {
        P::Texture mt;
        mt.fmt = PipeFmt::kR8G8B8A8Unorm, mt.target = abi::PipeTexTarget::k2DMS, mt.width = mt.height = 64, mt.samples = 4;
        const uint64_t msz = pipe_tex_size(nullptr, mt);
        P::Texture one = mt;
        one.samples = 1, one.target = abi::PipeTexTarget::k2D;
        CHECK(msz >= 4 * pipe_tex_size(nullptr, one) && msz == pipe_tex_size(nullptr, [&] { P::Texture t = one; t.width = t.height = 128; return t; }()));
        P::Texture bad = mt;
        bad.samples = 3;
        CHECK(pipe_tex_size(nullptr, bad) == 0);
        bad = mt, bad.levels = 2;
        CHECK(pipe_tex_size(nullptr, bad) == 0);
        auto surf = [](PipeFmt f, uint32_t n, uint64_t at, uint64_t size) {
            P::Surface c;
            c.fmt = f, c.width = c.height = c.tex_width = c.tex_height = 64, c.levels = 1, c.samples = n, c.mem = {at, size};
            c.target = n > 1 ? abi::PipeTexTarget::k2DMS : abi::PipeTexTarget::k2D;
            return c;
        };
        P::State sm = st;
        sm.zs = {};
        sm.ds.depth_test = sm.ds.depth_write = false;
        sm.ncolor = 1, sm.color[0] = surf(PipeFmt::kR8G8B8A8Unorm, 4, 0x800000, msz);
        sm.rs.flags |= abi::kPipeRsMultisample;
        sm.ms.mask = 0x1234005, sm.ms.alpha_to_coverage = true;
        ctx(d).valid = false;
        uint32_t put = d.chan.push_put;
        const uint32_t* pw = reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram);
        std::map<uint32_t, uint32_t> mm;
        CHECK(pipe_draw(&d.base, sm, dr));
        CHECK(decode(pw + put, d.chan.push_put - put, mm, writes));
        CHECK(mm[0x0808] == 128 && mm[0x080c] == 128 && mm[0x15d0] == 2 && mm[0x0ff4] == 64u << 16 && mm[0x0ff8] == 64u << 16);
        CHECK(mm[0x1534] == 1 && mm[0x0fbc] == 0x4005 && mm[0x0fc8] == 0x4005 && mm[0x153c] == 1);
        sm.rs.flags &= ~abi::kPipeRsMultisample, sm.ms.alpha_to_coverage = false, sm.ms.alpha_to_one = true;
        put = d.chan.push_put, mm.clear();
        CHECK(pipe_draw(&d.base, sm, dr));
        CHECK(decode(pw + put, d.chan.push_put - put, mm, writes));
        CHECK(mm[0x1534] == 0 && mm[0x153c] == 0x10);
        // single-sampled targets: mode 1X1, alpha to one alone turns the coverage unit on
        P::State s1 = sm;
        s1.color[0] = surf(PipeFmt::kR8G8B8A8Unorm, 1, 0x800000, msz);
        put = d.chan.push_put, mm.clear();
        CHECK(pipe_draw(&d.base, s1, dr));
        CHECK(decode(pw + put, d.chan.push_put - put, mm, writes));
        CHECK(mm[0x15d0] == 0 && mm[0x1534] == 1 && mm[0x0808] == 64);
        P::State sx = sm; // targets have to agree
        sx.ncolor = 2, sx.color[1] = surf(PipeFmt::kR8G8B8A8Unorm, 2, 0x900000, msz);
        CHECK(!pipe_draw(&d.base, sx, dr));
        sx.ncolor = 1, sx.zs = surf(PipeFmt::kZ24UnormS8Uint, 8, 0xa00000, 0x100000);
        CHECK(!pipe_draw(&d.base, sx, dr));
        sx.zs = surf(PipeFmt::kZ24UnormS8Uint, 4, 0xa00000, 0x100000);
        put = d.chan.push_put, mm.clear();
        CHECK(pipe_draw(&d.base, sx, dr));
        CHECK(decode(pw + put, d.chan.push_put - put, mm, writes));
        CHECK(mm[0x1228] == 128 && mm[0x122c] == 128);
        // the texture: sizes in pixels, the sample pattern in TIC word 7, sample-space tiling
        P::TexBinding tb;
        tb.tex = mt, tb.tex.mem = {0x800000, msz};
        uint32_t idx = 0;
        bool wr = false;
        CHECK(tex_entry(d, 1, 5, tb, idx, wr));
        const uint32_t* tw = ctx(d).tex[1][5].words;
        CHECK((tw[2] & 0x3c000) == 0x4000 && (tw[4] & 0xffff) == 64 && (tw[5] & 0xffff) == 64 && (tw[7] >> 12 & 0xf) == 2);
        CHECK((tw[2] >> 22 & 0xf) == (tex_layout(mt).tile0 >> 4 & 0xf) && (tex_layout(mt).tile0 >> 4) == tile_mode(128, 1, false) >> 4);
        // blits: 4 -> 4 sample by sample, 1 -> 4 into every sample, 4 -> 1 depth from sample 0, colour resolves draw
        P::Blit bl;
        bl.dst[2] = bl.dst[3] = bl.src[2] = bl.src[3] = 64, bl.clip = {0, 0, 64, 64};
        const P::Surface a4 = surf(PipeFmt::kR8G8B8A8Unorm, 4, 0x800000, msz), b4 = surf(PipeFmt::kR8G8B8A8Unorm, 4, 0x900000, msz);
        const P::Surface a1 = surf(PipeFmt::kR8G8B8A8Unorm, 1, 0xb00000, msz);
        put = d.chan.push_put;
        CHECK(d.base.pipe_blit_region(&d.base, b4, a4, bl));
        auto r = blit_runs(pw + put, d.chan.push_put - put);
        CHECK(r.size() == 1 && r[0] == (std::vector<uint32_t>{0, 0, 128, 128, 0, 1, 0, 1, 0, 0, 0, 0}));
        mm.clear();
        CHECK(decode(pw + put, d.chan.push_put - put, mm, writes));
        CHECK(mm[3u << 16 | 0x0200] == 0xcf && mm[3u << 16 | 0x0230] == 0xcf && mm[3u << 16 | 0x0218] == 128);
        put = d.chan.push_put;
        CHECK(d.base.pipe_blit_region(&d.base, a4, a1, bl));
        r = blit_runs(pw + put, d.chan.push_put - put);
        // half a pixel per sample from a quarter in (nv::g80::blit_axis nearest), sample 0 rows and columns apart
        CHECK(r.size() == 4 && r[0] == (std::vector<uint32_t>{0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0}) &&
              r[3] == (std::vector<uint32_t>{1, 1, 127, 127, 0x80000000u, 0, 0x80000000u, 0, 0x40800000u, 0, 0x40800000u, 0}));
        bl.mask = abi::kPipeBlitDepth | abi::kPipeBlitStencil;
        bl.src[0] = 8, bl.src[2] = 72, bl.dst[0] = 8, bl.dst[2] = 72; // clipped to x 8..63
        const P::Surface z4 = surf(PipeFmt::kZ24UnormS8Uint, 4, 0xa00000, 0x100000), z1 = surf(PipeFmt::kZ24UnormS8Uint, 1, 0xc00000, 0x100000);
        put = d.chan.push_put;
        CHECK(d.base.pipe_blit_region(&d.base, z1, z4, bl));
        r = blit_runs(pw + put, d.chan.push_put - put);
        CHECK(r.size() == 1 && r[0] == (std::vector<uint32_t>{8, 0, 56, 64, 0, 2, 0, 2, 0, 16, 0, 0}));
        mm.clear();
        CHECK(decode(pw + put, d.chan.push_put - put, mm, writes));
        CHECK(mm[3u << 16 | 0x0220] == hi(kVmZ24Base + 0xc00000) && mm[3u << 16 | 0x0250] == hi(kVmZ24Base + 0xa00000));
        bl.mask = abi::kPipeBlitDepth; // one aspect of a packed format: refused
        CHECK(!d.base.pipe_blit_region(&d.base, z1, z4, bl));
        bl.mask = abi::kPipeBlitColor;
        bl.src[0] = bl.dst[0] = 0, bl.src[2] = bl.dst[2] = 64;
        put = d.chan.push_put, mm.clear();
        CHECK(d.base.pipe_blit_region(&d.base, a1, a4, bl));
        CHECK(decode(pw + put, d.chan.push_put - put, mm, writes));
        CHECK(ctx(d).resolve_fs[1] && mm[0x2144] == ctx(d).resolve_fs[1]->off && mm[0x0808] == 64 && mm[0x15d0] == 0);
        CHECK((ctx(d).tex[1][0].words[7] >> 12 & 0xf) == 2 && (ctx(d).tex[1][0].words[2] & 0x3c000) == 0x14000);
        P::Surface i4 = a4, i1 = a1;
        i4.fmt = i1.fmt = PipeFmt::kR8G8B8A8Uint;
        put = d.chan.push_put;
        CHECK(d.base.pipe_blit_region(&d.base, i1, i4, bl)); // integers: sample 0
        r = blit_runs(pw + put, d.chan.push_put - put);
        CHECK(r.size() == 1 && r[0] == (std::vector<uint32_t>{0, 0, 64, 64, 0, 2, 0, 2, 0, 0, 0, 0}));
        CHECK(!d.base.pipe_blit_region(&d.base, a1, a1, bl)); // single-sampled blits go elsewhere
        abi::PipeCaps caps{};
        pipe_caps(nullptr, caps);
        CHECK(caps.sample_counts == 0xf && (caps.features & abi::kPipeFeatTexMs) && caps.sample_pos[2][0] == 0x71);
    }

    // Compute: a GLSL shader with shared memory, a barrier, a storage buffer and a uniform through the COMPUTE object
    {
        namespace G = gpu::shader::glsl;
        static const char csrc[] = "#version 430\nlayout(local_size_x = 64) in;\n"
                                   "layout(std430, binding = 0) buffer B { uint v[]; };\nuniform uint k;\n"
                                   "shared uint s[64];\n"
                                   "void main() { uint i = gl_LocalInvocationID.x; s[i] = i * k; barrier();\n"
                                   "  v[gl_GlobalInvocationID.x] = s[63u - i] + gl_NumWorkGroups.x; }\n";
        auto* csh = gpu::make<G::Shader>();
        auto* prg = gpu::make<G::Program>();
        G::Options co;
        co.max_version = 430, co.compute = co.storage_buffers = true;
        co.max_storage_blocks[2] = co.max_combined_storage_blocks = co.max_storage_bindings = 16;
        co.max_storage_block_size = 1u << 27;
        co.max_group_count[0] = co.max_group_count[1] = co.max_group_count[2] = 65535;
        co.max_group_size[0] = co.max_group_size[1] = 1024, co.max_group_size[2] = 64;
        co.max_group_invocations = 1024, co.max_shared_bytes = 49152, co.max_compute_texture_units = 16;
        CHECK(G::compile(gpu::shader::Stage::kCompute, csrc, sizeof(csrc) - 1, co, *csh));
        CHECK(G::link_compute(*csh, *prg) && prg->compute);
        abi::PipeCaps caps{};
        pipe_caps(nullptr, caps);
        CHECK((caps.features & abi::kPipeFeatCompute) && caps.max_cs_threads == 1024 && caps.max_cs_shared == 49152);
        P::Shader* hcs = d.base.pipe_shader_create(&d.base, prg->vs);
        CHECK(hcs && prog(hcs)->stage == kStageCs && prog(hcs)->barriers && prog(hcs)->shared_bytes >= 256);
        CHECK(prog(hcs)->sbuf_mask == 1 && (prog(hcs)->cbuf_mask & 1));
        d.base.vram_bytes = d.bar1_size - kCpuPoolSize - d.scanout_vram; // as driver.cc
        static const uint32_t kval = 3;
        P::State sc{};
        sc.cs = hcs, sc.cs_ir = &prg->vs;
        sc.sbuf[0] = {0x10000, 1024 + 2}; // client memory; the table rounds down to whole dwords
        sc.cb[kStageCs][0] = {reinterpret_cast<const uint8_t*>(&kval), {}, 4};
        P::Query* q = query_create(&d.base, abi::PipeQueryType::kCsInvocations, 0);
        CHECK(q && query_begin(&d.base, q));
        P::Dispatch dp;
        dp.groups[0] = 4, dp.groups[1] = 2;
        ctx(d).valid = true, d.accel->pipe_state = false;
        uint32_t put = d.chan.push_put;
        CHECK(d.base.pipe_dispatch && d.base.pipe_dispatch(&d.base, sc, dp));
        std::map<uint32_t, uint32_t> mc;
        const uint32_t* ps = reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put;
        CHECK(decode(ps, d.chan.push_put - put, mc, writes));
        auto cp = [&](uint32_t mthd) { return mc[1u << 16 | mthd]; };
        CHECK(cp(0x03b4) == prog(hcs)->off && cp(0x02c0) == prog(hcs)->gprs);
        CHECK(cp(0x024c) == ((prog(hcs)->shared_bytes + 0xff) & ~0xffu) && cp(0x0250) == 64 && cp(0x0254) == 1);
        CHECK(cp(0x03ac) == (1u << 16 | 64) && cp(0x03b0) == 1 && cp(0x0238) == (2u << 16 | 4) && cp(0x023c) == 1);
        CHECK(mc.count(1u << 16 | 0x0110) && cp(0x0110) == 0 && cp(0x0368) == 0x1000);
        CHECK(cp(0x1694) == (1u << 8 | 1)); // c[1] = IR binding 0 bound last
        // the c[0] upload carries the buffer's address and its size in whole dwords
        bool table = false;
        const uint64_t bva = kVmBase + d.scanout_vram + 0x10000;
        for (uint32_t i = 0; i + 4 < d.chan.push_put - put; ++i)
            if ((ps[i] & 0xe000ffff) == (0xa0000000u | 1u << 13 | 0x238c >> 2) && ps[i + 1] == 0)
                table |= ps[i + 2 + kSm20BufInfo / 4] == static_cast<uint32_t>(bva) &&
                         ps[i + 3 + kSm20BufInfo / 4] == static_cast<uint32_t>(bva >> 32) && ps[i + 4 + kSm20BufInfo / 4] == 1024;
        CHECK(table);
        CHECK(!ctx(d).valid && d.accel->pipe_state && ctx(d).tex_dirty);
        CHECK(query_end(&d.base, q));
        uint64_t inv = 0;
        CHECK(query_result(&d.base, q, true, inv) == fb::QueryState::kReady && inv == 4 * 2 * 64);
        { // compute TEX_MISC: SEAMLESS_CUBE_MAP in bit 1
            Program pc = *prog(hcs);
            pc.tex_mask = 1;
            P::State sx = sc;
            sx.cs = handle(&pc);
            P::TexBinding& cb = sx.tex[kStageCs][0];
            cb.tex = st.tex[1][0].tex;
            cb.tex.target = abi::PipeTexTarget::kCube, cb.tex.width = cb.tex.height = 64, cb.tex.depth = 6, cb.tex.levels = 1;
            cb.samp.min = cb.samp.mag = abi::PipeFilter::kLinear;
            for (int faces = 0; faces < 2; ++faces) {
                cb.samp.cube_faces = faces;
                const uint32_t px = d.chan.push_put;
                CHECK(pipe_dispatch(&d.base, sx, dp));
                std::map<uint32_t, uint32_t> mx;
                CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + px, d.chan.push_put - px, mx, writes));
                CHECK(mx.count(1u << 16 | 0x1664) && mx[1u << 16 | 0x1664] == (faces ? 0u : 2u));
            }
        }
        query_destroy(&d.base, q);
        // empty grids launch nothing; a block over 1024 threads is refused
        put = d.chan.push_put;
        dp.groups[1] = 0;
        CHECK(pipe_dispatch(&d.base, sc, dp) && d.chan.push_put == put);
        d.base.pipe_shader_destroy(&d.base, hcs);
        gpu::destroy(csh), gpu::destroy(prg);
    }

    // Storage images: units 0 (2D load), 1 (declared, unbound) and 3 (3D atomic) take surface slots 0, 1 and 2 with
    // the slot words and c[0] info of img_slot; one program variant per bound format set
    {
        namespace ir = gpu::shader;
        ir::Module m;
        m.stage = ir::Stage::kCompute;
        m.local_size[0] = 8;
        m.image(0, ir::TexTarget::k2D, ir::TexRet::kFloat, false);
        m.image(1, ir::TexTarget::k2D, ir::TexRet::kFloat, false);
        m.image(3, ir::TexTarget::k3D, ir::TexRet::kUint, true);
        const uint32_t t = m.temp(), v = m.temp(), w = m.temp(), z = m.imm_u(0, 0, 0, 0), one = m.imm_u(1, 0, 0, 0);
        ir::Inst& l0 = m.emit(ir::Op::kLdImg, ir::rdst(v), ir::msrc(z));
        l0.unit = 0, l0.target = ir::TexTarget::k2D;
        ir::Inst& l1 = m.emit(ir::Op::kLdImg, ir::rdst(w), ir::msrc(z));
        l1.unit = 1, l1.target = ir::TexTarget::k2D;
        m.emit(ir::Op::kF2U, ir::rdst(v, 1), ir::rsrc(v, ir::swz_rep(0)));
        m.emit(ir::Op::kF2U, ir::rdst(w, 1), ir::rsrc(w, ir::swz_rep(0)));
        m.emit(ir::Op::kIAdd, ir::rdst(v, 1), ir::rsrc(v, ir::swz_rep(0)), ir::rsrc(w, ir::swz_rep(0)));
        ir::Inst& at = m.emit(ir::Op::kAtomImg, ir::rdst(t, 1), ir::msrc(z), ir::rsrc(v, ir::swz_rep(0)), ir::msrc(one));
        at.unit = 3, at.target = ir::TexTarget::k3D, at.atom = ir::AtomOp::kAdd;
        const char* err = nullptr;
        CHECK(ir::validate(m, &err));
        P::Shader* hcs = d.base.pipe_shader_create(&d.base, m);
        CHECK(hcs && prog(hcs)->img_shell && !prog(hcs)->img_variants);
        abi::PipeCaps caps{};
        pipe_caps(nullptr, caps);
        CHECK(caps.max_cs_images == 8);
        P::State sc{};
        sc.cs = hcs, sc.cs_ir = &m;
        P::Image& i0 = sc.img[0];
        i0.tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm, i0.tex.target = abi::PipeTexTarget::k2D;
        i0.tex.width = 75, i0.tex.height = 42, i0.tex.depth = 1, i0.tex.levels = 3, i0.level = 1;
        i0.tex.mem = {0x40000, tex_layout(i0.tex).size};
        P::Image& i3 = sc.img[3];
        i3.tex.fmt = abi::PipeFmt::kR32Uint, i3.tex.target = abi::PipeTexTarget::k3D;
        i3.tex.width = 37, i3.tex.height = 20, i3.tex.depth = 7, i3.tex.levels = 1;
        i3.tex.mem = {0x80000, tex_layout(i3.tex).size};
        ImgSlot s0, s3;
        CHECK(img_slot(i0, gpu_va(d, kVmBlBase, i0.tex.mem), s0) && !s0.raw && img_slot(i3, gpu_va(d, kVmBlBase, i3.tex.mem), s3));
        CHECK(s3.key.l3d && s3.info[2] == 7 && s3.words[3] % s3.info[6] == 0 && (s3.words[5] & 0xf00) == 0);
        P::Dispatch dp;
        dp.groups[0] = 1;
        ctx(d).valid = true, d.accel->pipe_state = false;
        uint32_t put = d.chan.push_put;
        CHECK(pipe_dispatch(&d.base, sc, dp));
        std::map<uint32_t, uint32_t> mc;
        const uint32_t* ps = reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put;
        CHECK(decode(ps, d.chan.push_put - put, mc, writes));
        auto cp = [&](uint32_t mthd) { return mc[1u << 16 | mthd]; };
        const Program* var = prog(hcs)->img_variants;
        CHECK(var && !var->img_next && !var->img_shell && var->img_units == 0xb && cp(0x03b4) == var->off && var->off != prog(hcs)->off);
        const uint32_t unbound[6] = {0, 0, 0, 0, 0x14000, 0};
        for (uint32_t k = 0; k < kSm20MaxImages; ++k)
            for (uint32_t i = 0; i < 6; ++i) {
                const uint32_t want = k == 0 ? s0.words[i] : k == 2 ? s3.words[i] : unbound[i];
                CHECK(mc.count(1u << 16 | (0x2700 + 0x20 * k + 4 * i)) && cp(0x2700 + 0x20 * k + 4 * i) == want);
                CHECK(mc.count(0x2700 + 0x20 * k + 4 * i) && mc[0x2700 + 0x20 * k + 4 * i] == unbound[i]); // 3D slots cleared
            }
        // the c[0] upload carries the info of slots 0 and 2, slot 1 zero
        bool info = false;
        for (uint32_t i = 0; i + 2 + (kSm20ImgInfo + 3 * kSm20ImgInfoStride) / 4 <= d.chan.push_put - put; ++i)
            if ((ps[i] & 0xe000ffff) == (0xa0000000u | 1u << 13 | 0x238c >> 2) && ps[i + 1] == 0 &&
                ((ps[i] >> 16) & 0x1fff) == 1 + (kSm20ImgInfo + 3 * kSm20ImgInfoStride) / 4) {
                const uint32_t* c0 = ps + i + 2;
                bool ok = true;
                for (uint32_t k = 0; k < 8; ++k)
                    ok &= c0[(kSm20ImgInfo) / 4 + k] == s0.info[k] && c0[(kSm20ImgInfo + kSm20ImgInfoStride) / 4 + k] == 0 &&
                          c0[(kSm20ImgInfo + 2 * kSm20ImgInfoStride) / 4 + k] == s3.info[k];
                info |= ok;
            }
        CHECK(info);
        // the same formats reuse the variant, another format compiles a second one
        CHECK(pipe_dispatch(&d.base, sc, dp) && prog(hcs)->img_variants == var && !var->img_next);
        i0.tex.fmt = abi::PipeFmt::kB8G8R8A8Unorm;
        CHECK(pipe_dispatch(&d.base, sc, dp) && prog(hcs)->img_variants != var && prog(hcs)->img_variants->img_next == var);
        // refused: no store format (atomic unit with B4G4R4A4 has none), short memory, a level outside the texture
        i3.tex.fmt = abi::PipeFmt::kR16Float;
        CHECK(pipe_dispatch(&d.base, sc, dp));
        i3.tex.fmt = abi::PipeFmt::kR32Uint;
        sc.img[1] = i0, sc.img[1].tex.fmt = abi::PipeFmt::kB4G4R4A4Unorm;
        CHECK(pipe_dispatch(&d.base, sc, dp)); // loads only
        put = d.chan.push_put;
        P::Image keep = i3;
        i3.tex.fmt = abi::PipeFmt::kB4G4R4A4Unorm, i3.tex.mem.size = tex_layout(i3.tex).size;
        CHECK(!pipe_dispatch(&d.base, sc, dp));
        i3 = keep, i3.tex.mem.size -= 1;
        CHECK(!pipe_dispatch(&d.base, sc, dp));
        i3 = keep, i3.level = 1;
        CHECK(!pipe_dispatch(&d.base, sc, dp) && d.chan.push_put == put);
        d.base.pipe_shader_destroy(&d.base, hcs);
    }

    // Graphics storage: the vertex shader adds to buffer 0 and stores to image 1 (B4G4R4A4, global path), the
    // fragment shader with early tests loads image 0, reads buffer 1 and stores to image 3 (3D IMAGE slots 0, 1)
    {
        namespace ir = gpu::shader;
        abi::PipeCaps caps{};
        pipe_caps(nullptr, caps);
        CHECK((caps.features2 & abi::kPipeFeat2FragmentStores) && (caps.features2 & abi::kPipeFeat2VertexStores) &&
              (caps.features2 & abi::kPipeFeat2FloatExchange));
        CHECK(caps.max_gfx_storage_bufs == 16 && caps.max_gfx_images == 8 && caps.max_storage_range >= 1u << 24);
        ir::Module vm, fm;
        vm.stage = ir::Stage::kVertex;
        const uint32_t vin = vm.input(ir::Sem::kGeneric, 0), vout = vm.output(ir::Sem::kPosition);
        vm.sbuf(0, true);
        vm.image(1, ir::TexTarget::k2D, ir::TexRet::kFloat, true);
        const uint32_t vt = vm.temp(), vz = vm.imm_u(0, 0, 0, 0), v1 = vm.imm_u(1, 0, 0, 0);
        vm.emit(ir::Op::kMov, ir::odst(vout), ir::isrc(vin));
        ir::Inst& va = vm.emit(ir::Op::kAtomG, ir::rdst(vt, 1), ir::msrc(vz), ir::msrc(v1), ir::msrc(vz));
        va.unit = 0, va.atom = ir::AtomOp::kAdd;
        ir::Inst& vs1 = vm.emit(ir::Op::kStImg, ir::Dst{ir::File::kNone, 0xf, false, 0, 0, ir::kNoRel}, ir::msrc(vz), ir::isrc(vin));
        vs1.unit = 1, vs1.target = ir::TexTarget::k2D;
        fm.stage = ir::Stage::kFragment;
        fm.early_depth = true;
        const uint32_t fo = fm.output(ir::Sem::kColor, 0);
        fm.image(0, ir::TexTarget::k2D, ir::TexRet::kFloat, false);
        fm.image(3, ir::TexTarget::k2D, ir::TexRet::kUint, true);
        fm.sbuf(1, false);
        const uint32_t ft = fm.temp(), fb2 = fm.temp(), fz = fm.imm_u(0, 0, 0, 0);
        ir::Inst& fl = fm.emit(ir::Op::kLdImg, ir::rdst(ft), ir::msrc(fz));
        fl.unit = 0, fl.target = ir::TexTarget::k2D;
        ir::Inst& fg = fm.emit(ir::Op::kLdG, ir::rdst(fb2), ir::msrc(fz));
        fg.unit = 1;
        ir::Inst& fs3 = fm.emit(ir::Op::kStImg, ir::Dst{ir::File::kNone, 0xf, false, 0, 0, ir::kNoRel}, ir::msrc(fz), ir::rsrc(fb2));
        fs3.unit = 3, fs3.target = ir::TexTarget::k2D;
        fm.emit(ir::Op::kMov, ir::odst(fo), ir::rsrc(ft));
        const char* err = nullptr;
        CHECK(ir::validate(vm, &err) && ir::validate(fm, &err));
        P::Shader* hv = d.base.pipe_shader_create(&d.base, vm);
        P::Shader* hf = d.base.pipe_shader_create(&d.base, fm);
        CHECK(hv && hf && prog(hv)->img_shell && prog(hf)->img_shell);
        P::State sg = st;
        sg.vs = hv, sg.fs = hf, sg.vs_ir = &vm, sg.fs_ir = &fm;
        sg.tex[1][0] = {};
        auto tex2d = [](abi::PipeFmt f, uint32_t w, uint32_t h, uint64_t at) {
            P::Image im;
            im.tex.fmt = f, im.tex.target = abi::PipeTexTarget::k2D, im.tex.width = w, im.tex.height = h;
            im.tex.depth = 1, im.tex.levels = 1, im.tex.mem = {at, tex_layout(im.tex).size};
            return im;
        };
        sg.gfx_img[1][0] = tex2d(abi::PipeFmt::kR8G8B8A8Unorm, 16, 16, 0x600000);
        sg.gfx_img[1][3] = tex2d(abi::PipeFmt::kR32Uint, 8, 8, 0x640000);
        sg.gfx_img[0][1] = tex2d(abi::PipeFmt::kB4G4R4A4Unorm, 8, 8, 0x680000);
        sg.gfx_sbuf[0][0] = {0x700000, 256};
        sg.gfx_sbuf[1][1] = {0x701000, 64 + 3};
        ImgSlot s0, s3, s1;
        CHECK(img_slot(sg.gfx_img[1][0], gpu_va(d, kVmBlBase, sg.gfx_img[1][0].tex.mem), s0));
        CHECK(img_slot(sg.gfx_img[1][3], gpu_va(d, kVmBlBase, sg.gfx_img[1][3].tex.mem), s3));
        CHECK(img_slot(sg.gfx_img[0][1], gpu_va(d, kVmBlBase, sg.gfx_img[0][1].tex.mem), s1) && s1.raw);
        ctx(d).valid = true;
        uint32_t put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, sg, dr));
        const uint32_t* ps = reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put;
        std::map<uint32_t, uint32_t> mg;
        CHECK(decode(ps, d.chan.push_put - put, mg, writes));
        const Program *vv = prog(hv)->img_variants, *fv = prog(hf)->img_variants;
        CHECK(vv && fv && vv->stores && fv->stores && vv->img_units == 2 && fv->img_units == 9);
        CHECK(mg[0x2044] == vv->off && mg[0x2144] == fv->off && mg[0x0210] == 1);
        const uint32_t unbound[6] = {0, 0, 0, 0, 0x14000, 0};
        for (uint32_t k = 0; k < 8; ++k)
            for (uint32_t i = 0; i < 6; ++i) {
                const uint32_t want = k == 0 ? s0.words[i] : k == 1 ? s3.words[i] : unbound[i];
                CHECK(mg.count(0x2700 + 0x20 * k + 4 * i) && mg[0x2700 + 0x20 * k + 4 * i] == want);
            }
        // c[0] of each stage: buffer table and image info
        const auto cv = cb_uploads(ps, d.chan.push_put - put, ctx(d).aux.va());
        const auto cf = cb_uploads(ps, d.chan.push_put - put, ctx(d).aux.va() + kAuxBytes);
        const uint64_t b0 = kVmBase + d.scanout_vram + 0x700000, b1 = kVmBase + d.scanout_vram + 0x701000;
        auto at = [](const std::map<uint32_t, uint32_t>& m, uint32_t off) {
            const auto it = m.find(off);
            return it == m.end() ? 0xdeadbeefu : it->second;
        };
        CHECK(at(cv, kSm20BufInfo) == lo(b0) && at(cv, kSm20BufInfo + 4) == hi(b0) && at(cv, kSm20BufInfo + 8) == 256);
        CHECK(at(cf, kSm20BufInfo + 16) == lo(b1) && at(cf, kSm20BufInfo + 20) == hi(b1) && at(cf, kSm20BufInfo + 24) == 64);
        bool info = true;
        for (uint32_t w = 0; w < 16; ++w)
            info &= at(cv, kSm20ImgInfo + 4 * w) == s1.info[w] && at(cf, kSm20ImgInfo + 4 * w) == s0.info[w] &&
                    at(cf, kSm20ImgInfo + kSm20ImgInfoStride + 4 * w) == s3.info[w];
        CHECK(info && s1.info[8] == lo(gpu_va(d, kVmBlBase, sg.gfx_img[0][1].tex.mem)) && s1.info[12] == 9 + s1.info[7]);
        // the next draw waits for the stores (SERIALIZE before the cache barriers)
        put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, sg, dr));
        ps = reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put;
        const std::vector<uint32_t> order = method_order(ps, d.chan.push_put - put);
        size_t i110 = order.size(), i1338 = order.size(), i21c = order.size(), i142c = order.size();
        for (size_t i = order.size(); i-- > 0;) {
            if (order[i] == 0x0110) i110 = i;
            if (order[i] == 0x1338) i1338 = i;
            if (order[i] == 0x021c) i21c = i;
            if (order[i] == 0x142c) i142c = i;
        }
        CHECK(i110 < i1338 && i1338 < i21c && i21c < i142c && i142c < order.size());
        // the slots stay as emitted until a dispatch invalidates the state
        mg.clear();
        CHECK(decode(ps, d.chan.push_put - put, mg, writes) && !mg.count(0x2700));
        ctx(d).valid = false;
        put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, sg, dr));
        ps = reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put;
        mg.clear();
        CHECK(decode(ps, d.chan.push_put - put, mg, writes) && mg[0x2700 + 0x20 + 16] == s3.words[4]);
        // refused: a fragment store to a format without an rt format; a store from the vertex shader works
        P::State sr = sg;
        sr.gfx_img[1][3] = tex2d(abi::PipeFmt::kB4G4R4A4Unorm, 8, 8, 0x640000);
        put = d.chan.push_put;
        CHECK(!pipe_draw(&d.base, sr, dr) && d.chan.push_put == put);
        sr = sg, sr.gfx_sbuf[1][1] = {d.bar1_size, 64}; // outside VRAM
        CHECK(!pipe_draw(&d.base, sr, dr));
        // a shader without stores keeps the hardware's own early tests and adds no barrier
        CHECK(pipe_draw(&d.base, st, dr));
        put = d.chan.push_put;
        CHECK(pipe_draw(&d.base, st, dr));
        mg.clear();
        CHECK(decode(reinterpret_cast<const uint32_t*>(const_cast<uint8_t*>(d.bar1) + d.chan.push.vram) + put, d.chan.push_put - put, mg, writes));
        CHECK(!mg.count(0x0110) && !mg.count(0x021c));
        d.base.pipe_shader_destroy(&d.base, hv);
        d.base.pipe_shader_destroy(&d.base, hf);
    }

    // Texel buffers: ONE_D_BUFFER TICs over a linear range, and buffer images through the global path
    {
        namespace ir = gpu::shader;
        abi::PipeCaps caps{};
        pipe_caps(nullptr, caps);
        CHECK(caps.max_texel_buffer == 1u << 27);
        CHECK((caps.features & abi::kPipeFeatFmtWide) && (caps.features & abi::kPipeFeatSrgb) && (caps.features & abi::kPipeFeatInteger));
        CHECK(caps.features & abi::kPipeFeatTexRgtc);
        for (abi::PipeFmt f : {abi::PipeFmt::kBc4Unorm, abi::PipeFmt::kBc4Snorm, abi::PipeFmt::kBc5Unorm, abi::PipeFmt::kBc5Snorm})
            CHECK(pipe_fmt_caps(nullptr, f) == abi::kFmtCapFilter);
        auto tic_of = [&](const P::TexBinding& tb, bool& ok) {
            std::vector<uint32_t> w(8);
            uint32_t idx = 0;
            bool written = false;
            ok = tex_entry(d, 1, 3, tb, idx, written);
            if (ok)
                for (uint32_t k = 0; k < 8; ++k) w[k] = d.vrd32(a->txc.vram + uint64_t{idx} * 32 + 4 * k);
            return w;
        };
        P::TexBinding tb;
        tb.tex.target = abi::PipeTexTarget::kBuffer, tb.tex.fmt = abi::PipeFmt::kR32G32B32Float;
        tb.tex.width = 70000, tb.tex.height = tb.tex.depth = tb.tex.levels = tb.tex.layers = 1;
        tb.tex.mem = {0x710010, 70000 * 12};
        bool ok = false;
        std::vector<uint32_t> w = tic_of(tb, ok);
        const uint64_t bva = kVmBase + d.scanout_vram + 0x710010;
        // R32_G32_B32 FLOAT, sources R G B 1
        CHECK(ok && w[0] == (0x02u | 7u << 6 | 7u << 9 | 7u << 12 | 7u << 15 | 2u << 18 | 3u << 21 | 4u << 24 | 7u << 27));
        CHECK(w[1] == lo(bva) && w[2] == (0x40059000u | hi(bva)) && w[3] == 0 && w[4] == 70000 && !w[5] && !w[6] && !w[7]);
        tb.tex.fmt = abi::PipeFmt::kR8G8B8A8Uint, tb.tex.width = 16, tb.tex.mem = {0x710000, 64};
        tb.tex.swizzle[0] = abi::kPipeSwzA;
        w = tic_of(tb, ok);
        CHECK(ok && (w[0] & 0x3f) == 0x08 && ((w[0] >> 6) & 7) == 4 && ((w[0] >> 18) & 7) == 5 && w[4] == 16);
        tb.tex.swizzle[0] = abi::kPipeSwzR;
        // refused: past the range, past the element limit, unaligned, compressed and depth formats
        P::TexBinding bad = tb;
        bad.tex.width = 17;
        tic_of(bad, ok);
        CHECK(!ok);
        bad = tb, bad.tex.width = (1u << 27) + 1, bad.tex.mem.size = uint64_t{bad.tex.width} * 4;
        tic_of(bad, ok);
        CHECK(!ok);
        bad = tb, bad.tex.mem.vram += 4;
        tic_of(bad, ok);
        CHECK(!ok);
        bad = tb, bad.tex.fmt = abi::PipeFmt::kBc1Unorm;
        tic_of(bad, ok);
        CHECK(!ok);
        bad = tb, bad.tex.fmt = abi::PipeFmt::kZ24UnormS8Uint;
        tic_of(bad, ok);
        CHECK(!ok);

        // imageBuffer: B4G4R4A4 stores in the fragment shader (no rt format) and an offset aligned to the texel only
        ir::Module fm;
        fm.stage = ir::Stage::kFragment;
        const uint32_t fo = fm.output(ir::Sem::kColor, 0), fz = fm.imm_u(0, 0, 0, 0);
        fm.image(2, ir::TexTarget::kBuffer, ir::TexRet::kFloat, true);
        ir::Inst& fs2 = fm.emit(ir::Op::kStImg, ir::Dst{ir::File::kNone, 0xf, false, 0, 0, ir::kNoRel}, ir::msrc(fz), ir::msrc(fz));
        fs2.unit = 2, fs2.target = ir::TexTarget::kBuffer;
        fm.emit(ir::Op::kMov, ir::odst(fo), ir::msrc(fz));
        const char* err = nullptr;
        CHECK(ir::validate(fm, &err));
        P::Shader* hf = d.base.pipe_shader_create(&d.base, fm);
        CHECK(hf && prog(hf)->img_shell);
        P::Image bound[P::kMaxImages];
        P::Image& bi = bound[2];
        bi.tex.target = abi::PipeTexTarget::kBuffer, bi.tex.fmt = abi::PipeFmt::kB4G4R4A4Unorm;
        bi.tex.width = 100, bi.tex.height = bi.tex.depth = bi.tex.levels = bi.tex.layers = 1;
        bi.tex.mem = {0x720002, 200};
        ImgSlot img[kSm20MaxImages];
        uint32_t nimg = 0;
        const Program* v = image_program(d, prog(hf), fm, bound, P::kMaxImages, img, nimg);
        const uint64_t iva = kVmBase + d.scanout_vram + 0x720002;
        CHECK(v && v->stores && nimg == 1 && img[0].info[0] == 100 && img[0].info[1] == 1 && img[0].info[2] == 1);
        CHECK(img[0].info[8] == lo(iva) && img[0].info[9] == hi(iva) && img[0].words[4] == 0x14000 && !img[0].words[1]);
        bi.tex.mem.size = 199; // too small
        CHECK(!image_program(d, prog(hf), fm, bound, P::kMaxImages, img, nimg));
        bi.tex.mem = {0x720001, 200}; // not aligned to the texel
        CHECK(!image_program(d, prog(hf), fm, bound, P::kMaxImages, img, nimg));
        d.base.pipe_shader_destroy(&d.base, hf);
    }

    // A lost channel: queued work is lost once, the device is lost (hw_lost); the 2D hooks go, the pipe hooks stay
    // for gpu-srv to refuse their work instead of drawing in software
    {
        static fb::GpuReset got;
        static int resets;
        d.base.gpu_reset = [](fb::FbDev*, const fb::GpuReset& r) { got = r, ++resets; };
        d.base.hw_2d_accel = d.base.hw_3d_accel = true;
        d.base.hw_fill_rect = [](fb::FbDev*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) { return true; };
        d.chan.fence.vram = 0x100;
        d.vwr32(d.chan.fence.vram, 7);
        d.chan.seq = 9, d.chan.work = true;
        const auto draw = d.base.pipe_draw;
        accel_lost(d);
        CHECK(d.base.hw_lost && d.chan.lost && resets == 1 && !got.ok && got.named && got.hung == 8 && got.last == 10 &&
              d.chan.seq == 10 && !d.chan.work);
        CHECK(!d.base.hw_2d_accel && !d.base.hw_3d_accel && !d.base.hw_fill_rect && !d.base.hw_wait_idle);
        CHECK(draw && d.base.pipe_draw == draw && d.base.pipe_caps && d.base.pipe_shader_create && d.base.pipe_tex_size &&
              d.base.pipe_tex_read);
        accel_lost(d);
        CHECK(resets == 1);
    }

    std::printf("%s (%u method writes decoded)\n", g_fail ? "FAILED" : "PASS", writes);
    return g_fail ? 1 : 0;
}
