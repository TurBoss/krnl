// Host test of gpu-srv's software access to driver layouts (FbDev::sw_layouts) through the command path: dispatches,
// clears the card declines and draws of programs on a mock vintage card with tiled textures, colour and depth
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "mock_kernel.h"
#include "core/pipe.h"
#include "core/shader/glsl.h"
#include "core/util/sw_pipe.h"
#include "drivers/fb_drv.h"
#include <bit>
#include <cmath>
#include <cstdarg>
#include <random>

using abi::GpuCmdOp;
using abi::PipeFmt;
namespace P = gpu::pipe;
namespace G = gpu::shader::glsl;

namespace {

int g_checks, g_failed;
bool g_rows; // textures of the card in padded rows, which the CPU reads in place, else in tiles it decodes texel by texel
bool check(bool ok, const char* fmt, ...) {
    ++g_checks;
    if (ok) return true;
    ++g_failed;
    va_list ap;
    va_start(ap, fmt);
    printf("FAIL (%s) ", g_rows ? "rows" : "tiles"), vprintf(fmt, ap), printf("\n");
    va_end(ap);
    return false;
}

std::mt19937 g_rng(7);

// --- the card: textures in 4x4 tiles or padded rows, colour in tiles of 32 bytes by 4 rows, Z24S8 in 4x4 tiles of its own
// words ---

constexpr size_t kVram = 32u << 20;
std::vector<uint32_t> g_vram(kVram / 4);
uint8_t* vram() { return reinterpret_cast<uint8_t*>(g_vram.data()); }
fb::FbDev g_card;
uint32_t g_clears_declined, g_views_open, g_tex_reads; // g_tex_reads: of pipe_tex_read

uint32_t tiles(uint32_t n, uint32_t t = 4) { return (n + t - 1) / t; }
uint32_t dim(uint32_t n, uint32_t l) { return std::max(n >> l, 1u); }

bool laid_out(const P::Texture& t) {
    return t.fmt == PipeFmt::kB8G8R8A8Unorm && t.target == abi::PipeTexTarget::k2D && t.depth == 1 && t.samples == 1;
}
uint32_t level_pitch(const P::Texture& t, uint32_t l) { return ((dim(t.width, l) * 4 + 63) & ~63u) + 64; } // never tight
uint64_t level_bytes(const P::Texture& t, uint32_t l) {
    return g_rows ? uint64_t{level_pitch(t, l)} * dim(t.height, l) : uint64_t{tiles(dim(t.width, l))} * tiles(dim(t.height, l)) * 64;
}
uint64_t level_off(const P::Texture& t, uint32_t level) {
    uint64_t o = 0;
    for (uint32_t l = 0; l < level; ++l) o += level_bytes(t, l);
    return o;
}
// Byte offset of texel (x, y) of a level, from the start of the texture
uint64_t texel_at(const P::Texture& t, uint32_t level, uint32_t x, uint32_t y) {
    if (g_rows) return level_off(t, level) + uint64_t{y} * level_pitch(t, level) + x * 4;
    return level_off(t, level) + (uint64_t{y / 4} * tiles(dim(t.width, level)) + x / 4) * 64 + ((y % 4) * 4 + x % 4) * 4;
}
// Word (x, y) of a depth buffer, from its start
uint64_t zs_at(uint32_t w, uint32_t x, uint32_t y) { return (uint64_t{y / 4} * tiles(w) + x / 4) * 64 + ((y % 4) * 4 + x % 4) * 4; }
// Byte bx of row y of a colour buffer
uint64_t color_at(const fb::ColorSurf& s, uint32_t bx, uint32_t y) {
    return s.vram_off + (uint64_t{y / 4} * (s.pitch / 32) + bx / 32) * 128 + (y % 4) * 32 + bx % 32;
}

// Words of the card: depth in bits 31:8, stencil in 7:0 (the pipe format has the stencil in 31:24)
uint32_t z_enc(float z) { return static_cast<uint32_t>(std::lround(std::clamp(z, 0.0f, 1.0f) * 16777215.0f)) << 8; }
float z_dec(uint32_t b) { return static_cast<float>(b >> 8) / 16777215.0f; }
const P::DepthCodec kCodec{z_enc, z_dec, 0xffffff00u, 0, 8, true};
uint32_t to_card(uint32_t v) { return v << 8 | v >> 24; }
uint32_t from_card(uint32_t v) { return v >> 8 | v << 24; }

bool tex_rows(const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    if (layer) return false;
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            uint8_t* d = data + (size_t{j} * w + i) * 4;
            if (t.driver_zs) {
                uint32_t& v = g_vram[(t.mem.vram + zs_at(t.width, x + i, y + j)) / 4], p = from_card(v);
                if (write) memcpy(&p, d, 4), v = to_card(p);
                else memcpy(d, &p, 4);
            } else {
                uint8_t* at = vram() + t.mem.vram + texel_at(t, level, x + i, y + j);
                write ? memcpy(at, d, 4) : memcpy(d, at, 4);
            }
        }
    return true;
}

void texel(const P::TexelView& v, uint32_t x, uint32_t y, uint32_t, float* out) {
    const uint8_t* p = vram() + v.off + (uint64_t{y / 4} * tiles(v.width) + x / 4) * 64 + ((y % 4) * 4 + x % 4) * 4;
    for (int k = 0; k < 4; ++k) out[k] = p[k == 3 ? 3 : 2 - k] / 255.0f;
}

std::vector<uint8_t> g_view; // of the colour buffer, one at a time

fb::FbDev* probe() {
    fb::FbDev& d = g_card;
    d.name = "vintage", d.pixels = g_vram.data(), d.hw_present = true;
    d.width = 320, d.height = 200, d.pitch = 1280, d.bpp = 32, d.fb_bytes = 1280 * 200, d.vram_bytes = kVram;
    d.pipe_caps = [](fb::FbDev*, abi::PipeCaps& c) {
        gpusrv::g_sw_backend.caps(c);
        c.level = static_cast<uint32_t>(abi::PipeLevel::kSm4);
        c.features &= ~abi::kPipeFeatCompute, c.max_cs_threads = 0; // gpu-srv offers compute when software reaches the layouts
    };
    d.pipe_fmt_caps = [](fb::FbDev*, PipeFmt f) { return gpu::sw::sw_pipe_fmt_caps(f); };
    d.pipe_draw = [](fb::FbDev* s, P::State&, const P::Draw&) { return fb::pipe_decline(*s, "draws: none on this card"); };
    d.pipe_clear = [](fb::FbDev* s, P::State&, const P::Clear&) { return ++g_clears_declined, fb::pipe_decline(*s, "clears: none on this card"); };
    d.pipe_tex_size = [](fb::FbDev*, const P::Texture& t) { return laid_out(t) ? level_off(t, t.levels) : 0; };
    d.pipe_tex_write = [](fb::FbDev*, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* p) {
        return tex_rows(t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(p)), true);
    };
    d.pipe_tex_read = [](fb::FbDev*, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* p) {
        return ++g_tex_reads, tex_rows(t, level, layer, x, y, w, h, static_cast<uint8_t*>(p), false);
    };
    d.pipe_zs_size = [](fb::FbDev*, PipeFmt f, uint32_t w, uint32_t h, uint32_t) {
        return f == PipeFmt::kZ24UnormS8Uint ? uint64_t{tiles(w)} * tiles(h) * 64 : 0;
    };
    d.pipe_zs_words = [](fb::FbDev*, const P::Texture& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t* words, bool write) {
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                uint32_t& v = g_vram[(t.mem.vram + zs_at(t.width, x + i, y + j)) / 4];
                write ? v = words[j * w + i] : words[j * w + i] = v;
            }
        return &kCodec;
    };
    d.cpu_tex_view = [](fb::FbDev*, const P::Texture& t, uint32_t level, P::TexelView& v) {
        if (!t.driver_layout || !laid_out(t) || level >= t.levels) return false;
        v.off = t.mem.vram + level_off(t, level), v.slice = level_bytes(t, level), v.pitch = 0, v.fmt = t.fmt;
        v.width = dim(t.width, level), v.height = dim(t.height, level), v.texel = g_rows ? nullptr : texel;
        if (g_rows) v.pitch = level_pitch(t, level);
        return true;
    };
    d.color_layout = [](fb::FbDev*, fb::ColorSurf& s) {
        if (P::fmt_info(s.fmt).bytes != 4) return false;
        s.tiling = 1, s.pitch = tiles(s.width * 4, 32) * 32, s.align = 4096;
        s.bytes = (uint64_t{s.pitch} * tiles(s.height) * 4 + 4095) & ~uint64_t{4095};
        return true;
    };
    d.color_show = [](fb::FbDev*, const fb::ColorSurf&, bool) { return false; };
    d.color_cpu_begin = [](fb::FbDev*, const fb::ColorSurf& s, const P::Rect& r, bool keep, fb::CpuRows& out) {
        if (g_views_open++) check(false, "a second CPU view of a colour buffer");
        const uint32_t row = r.w * 4;
        g_view.assign(size_t{row} * r.h, 0xa5);
        for (uint32_t y = 0; keep && y < r.h; ++y)
            for (uint32_t x = 0; x < row; ++x) g_view[size_t{y} * row + x] = vram()[color_at(s, r.x * 4 + x, r.y + y)];
        return out = {g_view.data(), row}, true;
    };
    d.color_cpu_end = [](fb::FbDev*, const fb::ColorSurf& s, const P::Rect& r, bool written) {
        --g_views_open;
        const uint32_t row = r.w * 4;
        for (uint32_t y = 0; written && y < r.h; ++y)
            for (uint32_t x = 0; x < row; ++x) vram()[color_at(s, r.x * 4 + x, r.y + y)] = g_view[size_t{y} * row + x];
    };
    d.sw_layouts = true;
    return &d;
}

// --- a client ---

struct Client {
    uint32_t pid, shm;
    std::vector<uint32_t> cs;
    size_t last = ~size_t{0};
    explicit Client(uint32_t p) : pid(p), shm(100 + p) { mock::g_kernel.shm[shm].resize(4u << 20); }
    uint8_t* mem() { return mock::g_kernel.shm[shm].data(); }
    int32_t call(const abi::DrmReq& q) {
        memcpy(mem(), &q, sizeof(q));
        mock::Request r;
        mock::g_kernel.post(r, pid, abi::OpCode::kWrite, shm, sizeof(q));
        return mock::g_kernel.wait(r);
    }
    uint32_t create(abi::DrmReq r) {
        r.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate);
        if (call(r) < 0) return 0;
        mock::Request q;
        abi::DrmResp a{};
        mock::g_kernel.post(q, pid, abi::OpCode::kRead, shm, sizeof(a));
        mock::g_kernel.wait(q);
        return memcpy(&a, mem(), sizeof(a)), a.handle;
    }
    uint32_t texture(PipeFmt f, uint32_t w, uint32_t h, uint32_t levels = 1) {
        abi::DrmReq r{};
        r.flags = abi::kGemFlagTexture, r.width = w, r.height = h, r.fmt = static_cast<uint32_t>(f), r.levels = levels, r.depth = 1;
        r.target = static_cast<uint32_t>(abi::PipeTexTarget::k2D);
        return create(r);
    }
    uint32_t color(uint32_t w, uint32_t h) { // a plain colour buffer, in the card's layout
        abi::DrmReq r{};
        r.flags = abi::kGemFlagVram, r.width = w, r.height = h, r.x = abi::kTexUseTarget;
        return create(r);
    }
    uint32_t buffer(uint32_t bytes) {
        abi::DrmReq r{};
        r.flags = abi::kGemFlagBuffer, r.width = bytes;
        return create(r);
    }
    void close(uint32_t h) {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kGemClose), r.handle = h;
        call(r);
    }
    abi::PipeCaps caps() {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kPipeCaps), r.cs_shm_id = shm, r.cs_shm_off = 4096;
        abi::PipeCaps c{};
        if (call(r) >= 0) memcpy(&c, mem() + 4096, sizeof(c));
        return c;
    }

    struct Cmd {
        std::vector<uint32_t>& w;
        Cmd& u(uint32_t v) { return w.push_back(v), *this; }
        Cmd& f(float v) { return u(std::bit_cast<uint32_t>(v)); }
    };
    Cmd cmd(GpuCmdOp op) {
        end_cmd(), last = cs.size();
        cs.push_back(static_cast<uint32_t>(op));
        return {cs};
    }
    void end_cmd() {
        if (last < cs.size()) cs[last] |= static_cast<uint32_t>(cs.size() - last) << 16;
        last = ~size_t{0};
    }
    int32_t submit() {
        end_cmd();
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kCsSubmit), r.cs_bytes = static_cast<uint32_t>(cs.size() * 4);
        r.cs_shm_id = shm, r.cs_shm_off = 4096;
        memcpy(mem() + 4096, cs.data(), cs.size() * 4);
        cs.clear();
        const int32_t res = call(r);
        return res < 0 ? res : 0;
    }
    void tex_write(uint32_t h, uint32_t level, uint32_t w, uint32_t hh, const uint32_t* px) {
        Cmd c = cmd(GpuCmdOp::kTexWrite);
        c.u(h).u(level).u(0).u(0).u(0).u(w).u(hh);
        for (size_t i = 0; i < size_t{w} * hh; ++i) c.u(px[i]);
    }
    void shader(uint32_t id, const gpu::shader::Module& m) {
        gpu::Vec<uint8_t> w;
        if (!gpu::shader::serialize(m, w)) abort();
        Cmd c = cmd(GpuCmdOp::kPipeShaderCreate);
        c.u(id).u(static_cast<uint32_t>(w.size()));
        for (size_t i = 0; i < w.size(); i += 4) {
            uint32_t v = 0;
            memcpy(&v, w.data() + i, std::min<size_t>(4, w.size() - i));
            c.u(v);
        }
    }
    void texture_bind(uint32_t stage, uint32_t unit, uint32_t h, uint32_t base = 0, uint32_t max = 1000) {
        cmd(GpuCmdOp::kPipeSetTexture).u(stage).u(unit).u(h).u(static_cast<uint32_t>(abi::PipeTexTarget::k2D)).u(0x03020100u).u(base).u(max);
        Cmd s = cmd(GpuCmdOp::kPipeSetSampler);
        s.u(stage).u(unit);
        for (int k = 0; k < 3; ++k) s.u(static_cast<uint32_t>(abi::PipeWrap::kClampToEdge));
        s.u(0).u(0).u(0).f(0.0f).f(-1000.0f).f(1000.0f).u(1).u(abi::kPipeNone).u(0).u(0).u(0).u(0);
    }
    void targets(uint32_t color, uint32_t zs, uint32_t level = 0) {
        Cmd c = cmd(GpuCmdOp::kPipeSetTargets);
        c.u(color != abi::kPipeNone ? 1 : 0).u(zs).u(0).u(0);
        if (color != abi::kPipeNone) c.u(color).u(level).u(0);
    }
    void viewport(float w, float h) { cmd(GpuCmdOp::kPipeSetViewport).f(0).f(0).f(w).f(h).f(0).f(1); }
    void scissor(bool on, uint32_t x = 0, uint32_t y = 0, uint32_t w = 0, uint32_t h = 0) { cmd(GpuCmdOp::kPipeSetScissor).u(on).u(x).u(y).u(w).u(h); }
    // a peek at a BO while the server is idle
    gpusrv::BoView view(uint32_t h) {
        gpusrv::BoView v;
        if (!gpusrv::bo_view(&g_card, h, {mock::g_kernel.files[pid]}, v, gpusrv::BoUse::kGeneral, true)) abort();
        v.tex.mem = {v.vram, v.size};
        return v;
    }
};

std::string stats() {
    gpu::Vec<char> s;
    gpusrv::pipe_sw_stats(s);
    return std::string(s.data(), s.size());
}
bool noted(const char* what) { return stats().find(what) != std::string::npos; }

G::Program link(const char* vs, const char* fs, const char* gs = nullptr) {
    G::Options o;
    o.max_version = 430;
    G::Shader a, b, g;
    G::Program p;
    if (!G::compile(gpu::shader::Stage::kVertex, vs, strlen(vs), o, a) || !G::compile(gpu::shader::Stage::kFragment, fs, strlen(fs), o, b) ||
        (gs && !G::compile(gpu::shader::Stage::kGeometry, gs, strlen(gs), o, g)) || !G::link(a, b, nullptr, 0, p, nullptr, 0, {}, gs ? &g : nullptr)) {
        printf("%s\n%s\n%s\n", a.log.data() ? a.log.data() : "", b.log.data() ? b.log.data() : "", p.log.data() ? p.log.data() : "");
        abort();
    }
    return p;
}
G::Program link_cs(const char* cs) {
    G::Options o;
    o.max_version = 430;
    o.compute = o.storage_buffers = o.images = true;
    o.max_group_invocations = 1024, o.max_shared_bytes = 32768, o.max_compute_texture_units = 16;
    for (uint32_t k = 0; k < 3; ++k) o.max_group_size[k] = 1024, o.max_group_count[k] = 65535;
    const auto cs_stage = static_cast<uint32_t>(gpu::shader::Stage::kCompute);
    o.max_storage_blocks[cs_stage] = o.max_images[cs_stage] = 8;
    o.max_combined_storage_blocks = o.max_storage_bindings = o.max_combined_images = o.max_image_units = o.max_shader_outputs = 8;
    o.max_storage_block_size = 1u << 27;
    G::Shader a;
    G::Program p;
    if (!G::compile(gpu::shader::Stage::kCompute, cs, strlen(cs), o, a) || !G::link_compute(a, p)) {
        printf("%s\n%s\n", a.log.data() ? a.log.data() : "", p.log.data() ? p.log.data() : "");
        abort();
    }
    return p;
}

std::vector<uint32_t> random_px(size_t n) {
    std::vector<uint32_t> v(n);
    for (uint32_t& p : v) p = g_rng();
    return v;
}
// A BGRA texel as packUnorm4x8 of its RGBA
uint32_t rgba(uint32_t bgra) { return (bgra >> 16 & 255) | (bgra & 0xff00u) | (bgra & 255) << 16 | (bgra & 0xff000000u); }

// A triangle over the viewport, positions from gl_VertexID
const char* const kVs = "#version 150\nvoid main() { gl_Position = vec4(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID >> 1) * 4 - 1), 0.0, 1.0); }\n";

// --- 1: compute sampling a texture in the card's layout in place; images in it refused with the reason ---

void test_dispatch(Client& c) {
    constexpr uint32_t kN = 32, kLevels = 3;
    const abi::PipeCaps caps = c.caps();
    check((caps.features & abi::kPipeFeatCompute) && caps.max_cs_threads, "compute offered on a card with sw_layouts");
    const uint32_t t = c.texture(PipeFmt::kB8G8R8A8Unorm, kN, kN, kLevels), out = c.buffer(kN * kN * 4 * 3);
    if (!check(t && out, "objects of the dispatch")) return;
    std::vector<uint32_t> lv[kLevels];
    for (uint32_t l = 0; l < kLevels; ++l) lv[l] = random_px(size_t{kN >> l} * (kN >> l)), c.tex_write(t, l, kN >> l, kN >> l, lv[l].data());
    check(!c.submit() && c.view(t).tex.driver_layout, "a texture in the card's layout");
    const G::Program p = link_cs("#version 430\nlayout(local_size_x = 8, local_size_y = 8) in;\nuniform sampler2D t;\n"
                                 "layout(std430, binding = 0) buffer O { uint o[]; };\n"
                                 "void main() { ivec2 p = ivec2(gl_GlobalInvocationID.xy); uint i = uint(p.y * 32 + p.x);\n"
                                 " o[i] = packUnorm4x8(texelFetch(t, p, 0)); o[1024u + i] = packUnorm4x8(texelFetch(t, p >> 1, 1));\n"
                                 " o[2048u + i] = packUnorm4x8(textureLod(t, (vec2(p) + 0.5) / 32.0, 0.0)); }\n");
    c.shader(1, p.vs), c.cmd(GpuCmdOp::kPipeBindCompute).u(1);
    c.texture_bind(2, p.vs.samplers[0].unit, t);
    c.cmd(GpuCmdOp::kPipeSetStorageBuffer).u(2).u(p.vs.sbufs[0].binding).u(out).u(0).u(kN * kN * 4 * 3);
    c.cmd(GpuCmdOp::kPipeDispatch).u(kN / 8).u(kN / 8).u(1);
    const uint64_t before = gpusrv::g_pipe_sw_dispatches;
    const int32_t r = c.submit();
    check(r == 0 && gpusrv::g_pipe_sw_dispatches == before + 1, "software dispatch on the card's layout: %d %s", r, stats().c_str());
    const auto* o = reinterpret_cast<const uint32_t*>(c.view(out).cpu);
    uint32_t bad[3] = {};
    for (uint32_t y = 0; o && y < kN; ++y)
        for (uint32_t x = 0; x < kN; ++x) {
            const uint32_t i = y * kN + x;
            bad[0] += o[i] != rgba(lv[0][i]), bad[1] += o[1024 + i] != rgba(lv[1][(y / 2) * (kN / 2) + x / 2]), bad[2] += o[2048 + i] != rgba(lv[0][i]);
        }
    check(o && !bad[0] && !bad[1] && !bad[2], "texels of the tiled texture: %u of level 0, %u of level 1, %u sampled differ", bad[0], bad[1], bad[2]);

    // an image in the card's layout: refused with the reason, nothing written
    const G::Program q = link_cs("#version 430\nlayout(local_size_x = 8, local_size_y = 8) in;\nlayout(rgba8) uniform writeonly image2D img;\n"
                                 "void main() { imageStore(img, ivec2(gl_GlobalInvocationID.xy), vec4(1.0, 0.0, 0.5, 1.0)); }\n");
    c.shader(2, q.vs), c.cmd(GpuCmdOp::kPipeBindCompute).u(2);
    c.cmd(GpuCmdOp::kPipeSetImage).u(2).u(q.vs.images[0].unit).u(t).u(abi::kPipeNone).u(0).u(0).u(0);
    c.cmd(GpuCmdOp::kPipeDispatch).u(kN / 8).u(kN / 8).u(1);
    check(c.submit() < 0 && noted("pipe_fail[dispatch:image_in_a_driver_layout]"), "an image in the card's layout refused: %s", stats().c_str());
    std::vector<uint32_t> back(kN * kN);
    const gpusrv::BoView tv = c.view(t);
    tex_rows(tv.tex, 0, 0, 0, 0, kN, kN, reinterpret_cast<uint8_t*>(back.data()), false);
    check(back == lv[0], "the refused dispatch left the texture alone");

    // a depth texture in the card's depth layout: refused with the reason, never read as rows
    const uint32_t z = c.texture(PipeFmt::kZ24UnormS8Uint, kN, kN);
    check(z && c.view(z).tex.driver_zs, "a depth texture in the card's depth layout");
    c.cmd(GpuCmdOp::kPipeBindCompute).u(1), c.texture_bind(2, p.vs.samplers[0].unit, z);
    c.cmd(GpuCmdOp::kPipeDispatch).u(kN / 8).u(kN / 8).u(1);
    check(c.submit() < 0 && noted("pipe_fail[dispatch:texture_in_the_driver's_depth_layout]"), "a depth texture in the card's layout refused: %s", stats().c_str());
    c.cmd(GpuCmdOp::kPipeBindCompute).u(abi::kPipeNone), c.cmd(GpuCmdOp::kPipeShaderDestroy).u(1), c.cmd(GpuCmdOp::kPipeShaderDestroy).u(2);
    check(!c.submit(), "compute shaders gone");
    c.close(t), c.close(out), c.close(z);
}

// --- 2: clears the card declines, through the command path: scissor box, tiled colour, depth words of the card ---

struct Planes {
    std::vector<uint32_t> color, zs; // colour pixels, depth words of the card
};
Planes planes(Client& c, uint32_t col, uint32_t zs, uint32_t w, uint32_t h) {
    const gpusrv::BoView cv = c.view(col), zv = c.view(zs);
    Planes p{std::vector<uint32_t>(size_t{w} * h), std::vector<uint32_t>(size_t{w} * h)};
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            for (uint32_t k = 0; k < 4; ++k) reinterpret_cast<uint8_t*>(&p.color[y * w + x])[k] = vram()[color_at(cv.color, x * 4 + k, y)];
            p.zs[y * w + x] = g_vram[(zv.vram + zs_at(w, x, y)) / 4];
        }
    return p;
}

void test_clears(Client& c) {
    constexpr uint32_t kW = 70, kH = 46;
    const uint32_t col = c.color(kW, kH), zs = c.texture(PipeFmt::kZ24UnormS8Uint, kW, kH);
    if (!check(col && zs, "targets of the clears")) return;
    const gpusrv::BoView cv = c.view(col), zv = c.view(zs);
    if (!check(cv.color.tiling && zv.tex.driver_zs, "tiled colour and depth in the card's layout")) return;
    // random pixels and words
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW * 4; ++x) vram()[color_at(cv.color, x, y)] = static_cast<uint8_t>(g_rng());
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) g_vram[(zv.vram + zs_at(kW, x, y)) / 4] = g_rng();
    Planes want = planes(c, col, zs, kW, kH);
    c.targets(col, zs);
    struct Case {
        uint32_t mask;
        P::Rect box; // w 0: no scissor
        float color[4];
        float depth;
        uint8_t stencil;
        uint8_t color_mask = 0xf;
    };
    const Case cases[] = {
        {abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks, {13, 7, 29, 17}, {0.2f, 0.4f, 0.6f, 1.0f}, 0.375f, 0x5a},
        {abi::kPipeClearStencil | abi::kPipeClearNoMasks, {0, 3, 41, 30}, {}, 0.0f, 0xc3},
        {abi::kPipeClearDepth | abi::kPipeClearNoMasks, {37, 0, 33, 46}, {}, 0.8125f, 0},
        {abi::kPipeClearColor, {5, 21, 64, 9}, {1.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0, 0x9}, // red and alpha only (GL 4.6 17.4.3)
        {abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks, {66, 41, 30, 30}, {0.0f, 1.0f, 0.0f, 1.0f}, 0.0f, 0x81},
    };
    uint32_t n = 0;
    for (const Case& k : cases) {
        ++n;
        c.scissor(k.box.w != 0, k.box.x, k.box.y, k.box.w, k.box.h);
        c.cmd(GpuCmdOp::kPipeSetBlend).u(0).u(0).u(1).u(0).u(0).u(1).u(0).u(0).u(k.color_mask);
        c.cmd(GpuCmdOp::kPipeClear).u(k.mask).f(k.color[0]).f(k.color[1]).f(k.color[2]).f(k.color[3]).f(k.depth).u(k.stencil);
        const uint32_t declined = g_clears_declined;
        const int32_t r = c.submit();
        check(r == 0 && g_clears_declined == declined + 1, "clear %u through software: %d %s", n, r, stats().c_str());
        const uint32_t x1 = std::min(kW, k.box.x + k.box.w), y1 = std::min(kH, k.box.y + k.box.h);
        uint32_t px = 0;
        for (uint8_t b = 0; b < 4; ++b) {
            const auto v = static_cast<uint32_t>(std::lround(k.color[b == 3 ? 3 : 2 - b] * 255.0f));
            px |= v << (8 * b);
        }
        const uint32_t keep = (k.color_mask & 1 ? 0u : 0xff0000u) | (k.color_mask & 2 ? 0u : 0xff00u) | (k.color_mask & 4 ? 0u : 0xffu) |
                              (k.color_mask & 8 ? 0u : 0xff000000u);
        for (uint32_t y = k.box.y; y < y1; ++y)
            for (uint32_t x = k.box.x; x < x1; ++x) {
                uint32_t& p = want.color[y * kW + x];
                uint32_t& z = want.zs[y * kW + x];
                if (k.mask & abi::kPipeClearColor) p = (p & keep) | (px & ~keep);
                if (k.mask & abi::kPipeClearDepth) z = (z & 0xffu) | z_enc(k.depth);
                if (k.mask & abi::kPipeClearStencil) z = (z & ~0xffu) | k.stencil;
            }
        const Planes got = planes(c, col, zs, kW, kH);
        uint32_t bad = 0, zbad = 0, first = ~0u;
        for (size_t i = 0; i < got.color.size(); ++i) {
            bad += got.color[i] != want.color[i], zbad += got.zs[i] != want.zs[i];
            if (first == ~0u && (got.color[i] != want.color[i] || got.zs[i] != want.zs[i])) first = static_cast<uint32_t>(i);
        }
        check(!bad && !zbad, "clear %u: %u pixels and %u depth words differ, first at %u, %u: %08x %08x want %08x %08x", n, bad, zbad, first % kW, first / kW,
              first != ~0u ? got.color[first] : 0, first != ~0u ? got.zs[first] : 0, first != ~0u ? want.color[first] : 0, first != ~0u ? want.zs[first] : 0);
    }
    c.scissor(false), c.cmd(GpuCmdOp::kPipeSetBlend).u(0).u(0).u(1).u(0).u(0).u(1).u(0).u(0).u(0xf);
    c.targets(abi::kPipeNone, abi::kPipeNone);
    check(!c.submit() && !g_views_open, "targets unbound, views closed");
    c.close(col), c.close(zs);
}

// --- 3: textures of the geometry stage in the card's layout ---

// Linear RGBA8 target pixels of a draw
std::vector<uint32_t> target_px(Client& c, uint32_t h, uint32_t n) {
    const gpusrv::BoView v = c.view(h);
    const auto* p = reinterpret_cast<const uint32_t*>(vram() + v.vram);
    return std::vector<uint32_t>(p, p + n);
}

void test_geometry(Client& c) {
    constexpr uint32_t kW = 64, kH = 16, kT = 16;
    const uint32_t t = c.texture(PipeFmt::kB8G8R8A8Unorm, kT, kT), rt = c.texture(PipeFmt::kR8G8B8A8Unorm, kW, kH);
    if (!check(t && rt, "objects of the geometry draws")) return;
    const std::vector<uint32_t> tx = random_px(kT * kT);
    c.tex_write(t, 0, kT, kT, tx.data());
    check(!c.submit() && c.view(t).tex.driver_layout && !c.view(rt).tex.driver_layout && !c.view(rt).tex.driver_zs, "a tiled texture and a linear target");
    // four columns, each of a texel the geometry shader fetches
    const G::Program p = link(kVs, "#version 150\nflat in vec4 c; out vec4 o; void main() { o = c; }\n",
                              "#version 150\nlayout(triangles) in; layout(triangle_strip, max_vertices = 4) out;\nuniform sampler2D g; flat out vec4 c;\n"
                              "void main() { int i = gl_PrimitiveIDIn; float x = -1.0 + 0.5 * float(i);\n"
                              " vec4 k = texelFetch(g, ivec2((i * 5 + 1) % 16, (i * 3 + 2) % 16), 0);\n"
                              " for (int v = 0; v < 4; ++v) { c = k; gl_Position = vec4(x + 0.5 * float(v & 1), float(v >> 1) * 2.0 - 1.0, 0.0, 1.0); EmitVertex(); }\n"
                              " EndPrimitive(); }\n");
    check(!p.vs.samplers.size() && !p.fs.samplers.size() && p.gs.samplers.size() == 1, "only the geometry stage samples");
    c.shader(11, p.vs), c.shader(12, p.fs), c.shader(13, p.gs);
    c.cmd(GpuCmdOp::kPipeBindShaders).u(11).u(12).u(13);
    c.texture_bind(3, p.gs.samplers[0].unit, t);
    c.targets(rt, abi::kPipeNone), c.viewport(kW, kH), c.scissor(false);
    std::vector<uint32_t> want(kW * kH);
    for (uint32_t i = 0; i < want.size(); ++i) {
        const uint32_t col = i % kW / 16;
        want[i] = rgba(tx[(col * 3 + 2) % 16 * kT + (col * 5 + 1) % 16]);
    }
    for (int sw = 1; sw >= 0; --sw) {
        g_card.sw_layouts = sw;
        std::vector<uint32_t> blank(kW * kH, 0x11223344u);
        memcpy(vram() + c.view(rt).vram, blank.data(), blank.size() * 4);
        c.cmd(GpuCmdOp::kPipeDraw).u(static_cast<uint32_t>(abi::PipePrim::kTriangles)).u(0).u(12).u(1).u(0);
        const int32_t r = c.submit();
        const std::vector<uint32_t> got = target_px(c, rt, kW * kH);
        uint32_t bad = 0;
        for (size_t i = 0; i < got.size(); ++i) bad += got[i] != want[i];
        if (sw)
            check(r == 0 && !bad, "geometry stage texels from the card's layout: %d, %u pixels differ (%08x want %08x)", r, bad, got[0], want[0]);
        else
            check(r < 0 && got == blank, "without sw_layouts a geometry stage texture in the card's layout is refused: %d, %s", r, stats().c_str());
    }
    g_card.sw_layouts = true;
    c.cmd(GpuCmdOp::kPipeBindShaders).u(0).u(0).u(0);
    for (uint32_t id : {11, 12, 13}) c.cmd(GpuCmdOp::kPipeShaderDestroy).u(id);
    c.targets(abi::kPipeNone, abi::kPipeNone);
    check(!c.submit(), "geometry shaders gone");
    c.close(t), c.close(rt);
}

// --- 4: a texture drawn into one of its own levels (GL 4.6 9.3) ---

void test_feedback(Client& c) {
    constexpr uint32_t kN = 32;
    const uint32_t t = c.texture(PipeFmt::kB8G8R8A8Unorm, kN, kN, 2);
    if (!check(t, "texture of the feedback draws")) return;
    std::vector<uint32_t> lv[2] = {random_px(kN * kN), random_px(kN * kN / 4)};
    c.tex_write(t, 0, kN, kN, lv[0].data()), c.tex_write(t, 1, kN / 2, kN / 2, lv[1].data());
    const G::Program p = link(kVs, "#version 150\nuniform sampler2D t; out vec4 o;\n"
                                   "void main() { ivec2 p = ivec2(gl_FragCoord.xy); o = texelFetch(t, p >> 1, 0).bgra; }\n");
    const G::Program q = link(kVs, "#version 150\nuniform sampler2D t; out vec4 o;\n"
                                   "void main() { o = texelFetch(t, ivec2(gl_FragCoord.xy), 0).gbra; }\n");
    c.shader(21, p.vs), c.shader(22, p.fs), c.shader(23, q.fs);
    c.targets(t, abi::kPipeNone, 0), c.viewport(kN, kN), c.scissor(false);
    // level 0 from level 1, which the texture's levels (base 1) do not overlap: no feedback loop (9.3.1)
    c.cmd(GpuCmdOp::kPipeBindShaders).u(21).u(22).u(0), c.texture_bind(1, p.fs.samplers[0].unit, t, 1, 1);
    c.cmd(GpuCmdOp::kPipeDraw).u(static_cast<uint32_t>(abi::PipePrim::kTriangles)).u(0).u(3).u(1).u(0);
    const uint32_t reads = g_tex_reads;
    int32_t r = c.submit();
    check(g_rows == (g_tex_reads == reads), "the target level %s", g_rows ? "in place" : "staged through pipe_tex_read");
    std::vector<uint32_t> got(kN * kN), want(kN * kN);
    auto swz = [](uint32_t v, int r, int g, int b) { // BGRA bytes of RGBA components r, g, b of the BGRA texel v
        const uint8_t s[4] = {static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 24)};
        return uint32_t{s[b]} | uint32_t{s[g]} << 8 | uint32_t{s[r]} << 16 | uint32_t{s[3]} << 24;
    };
    tex_rows(c.view(t).tex, 0, 0, 0, 0, kN, kN, reinterpret_cast<uint8_t*>(got.data()), false);
    for (uint32_t i = 0; i < want.size(); ++i) want[i] = swz(lv[1][(i / kN / 2) * (kN / 2) + i % kN / 2], 2, 1, 0); // .bgra
    uint32_t bad = 0;
    for (size_t i = 0; i < got.size(); ++i) bad += got[i] != want[i];
    check(r == 0 && !bad, "level 0 drawn from level 1 of the same texture: %d, %u differ %s", r, bad, stats().c_str());
    // each texel read only by the invocation that writes it: defined after a texture barrier (9.3.1)
    lv[0] = got;
    c.cmd(GpuCmdOp::kPipeBindShaders).u(21).u(23).u(0), c.texture_bind(1, q.fs.samplers[0].unit, t, 0, 0);
    c.cmd(GpuCmdOp::kPipeDraw).u(static_cast<uint32_t>(abi::PipePrim::kTriangles)).u(0).u(3).u(1).u(0);
    r = c.submit();
    tex_rows(c.view(t).tex, 0, 0, 0, 0, kN, kN, reinterpret_cast<uint8_t*>(got.data()), false);
    bad = 0;
    for (size_t i = 0; i < got.size(); ++i) bad += got[i] != swz(lv[0][i], 1, 2, 0); // .gbra
    check(r == 0 && !bad, "each texel of level 0 read and written by one invocation: %d, %u differ %s", r, bad, stats().c_str());
    c.cmd(GpuCmdOp::kPipeBindShaders).u(0).u(0).u(0);
    for (uint32_t id : {21, 22, 23}) c.cmd(GpuCmdOp::kPipeShaderDestroy).u(id);
    c.targets(abi::kPipeNone, abi::kPipeNone);
    check(!c.submit(), "feedback shaders gone");
    c.close(t);
}

// --- without sw_layouts: no software compute on driver layouts ---

void test_modern(Client& c) {
    g_card.sw_layouts = false;
    const abi::PipeCaps caps = c.caps();
    check(!(caps.features & (abi::kPipeFeatCompute | abi::kPipeFeatFallback)) && !caps.max_cs_threads, "no software compute or fallback offered without sw_layouts");
    g_card.sw_layouts = true;
}

} // namespace

fb::FbDev* fb::probe_fb(abi::IoRing&) { return probe(); }

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::thread(server_main, 0).detach();
    Client c(10);
    test_clears(c), test_modern(c);
    for (const bool rows : {false, true}) {
        g_rows = rows;
        test_dispatch(c), test_geometry(c), test_feedback(c);
    }
    printf("swlay_test: %d checks, %d failed\n", g_checks, g_failed);
    fflush(stdout);
    _Exit(g_failed != 0);
}
