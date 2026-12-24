// Host test of gpu-srv's software access to driver layouts (FbDev::sw_layouts) through the command path: dispatches,
// clears the card declines and draws of programs on a mock vintage card with tiled textures, colour and depth
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "mock_kernel.h"
#include "core/pipe.h"
#include "core/shader/glsl.h"
#include "core/util/sw_pipe.h"
#include "drivers/fb_drv.h"
#include <algorithm>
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

// --- the card: textures in 4x4 tiles or padded rows, colour in tiles of 32 bytes by 4 rows (test_split: 64 by 16 in
// reversed order along a row, in-place CPU views within one tile only), Z24S8 in 4x4 tiles of its own words ---

constexpr size_t kVram = 32u << 20;
std::vector<uint32_t> g_vram(kVram / 4);
uint8_t* vram() { return reinterpret_cast<uint8_t*>(g_vram.data()); }
fb::FbDev g_card;
uint32_t g_clears_declined, g_views_open, g_tex_reads; // g_tex_reads: of pipe_tex_read
uint32_t g_zs_reads, g_zs_writes;                     // calls of pipe_zs_words
uint32_t g_tex_views, g_views_ends;                   // calls of cpu_tex_view, cpu_views_end
uint32_t g_tw = 32, g_th = 4; // colour tiles: bytes, rows
bool g_rev;                   // tiles of a row in reversed order
uint32_t g_in_place, g_crossing; // views of FbDev::view_tile_w: in place within a tile, refused across tiles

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
    const uint32_t n = s.pitch / g_tw, tx = g_rev ? n - 1 - bx / g_tw : bx / g_tw;
    return s.vram_off + (uint64_t{y / g_th} * n + tx) * (g_tw * g_th) + (y % g_th) * g_tw + bx % g_tw;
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
bool g_view_in_place;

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
        ++(write ? g_zs_writes : g_zs_reads);
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                uint32_t& v = g_vram[(t.mem.vram + zs_at(t.width, x + i, y + j)) / 4];
                write ? v = words[j * w + i] : words[j * w + i] = v;
            }
        return &kCodec;
    };
    d.cpu_tex_view = [](fb::FbDev*, const P::Texture& t, uint32_t level, P::TexelView& v) {
        ++g_tex_views;
        if (!t.driver_layout || !laid_out(t) || level >= t.levels) return false;
        v.off = t.mem.vram + level_off(t, level), v.slice = level_bytes(t, level), v.pitch = 0, v.fmt = t.fmt;
        v.width = dim(t.width, level), v.height = dim(t.height, level), v.texel = g_rows ? nullptr : texel;
        if (g_rows) v.pitch = level_pitch(t, level);
        return true;
    };
    d.cpu_views_end = [](fb::FbDev*) { ++g_views_ends; };
    d.color_layout = [](fb::FbDev*, fb::ColorSurf& s) {
        if (P::fmt_info(s.fmt).bytes != 4) return false;
        s.tiling = 1, s.pitch = tiles(s.width * 4, g_tw) * g_tw, s.align = 4096;
        s.bytes = (uint64_t{s.pitch} * tiles(s.height, g_th) * g_th + 4095) & ~uint64_t{4095};
        return true;
    };
    d.color_show = [](fb::FbDev*, const fb::ColorSurf&, bool) { return false; };
    d.color_cpu_begin = [](fb::FbDev* self, const fb::ColorSurf& s, const P::Rect& r, bool keep, fb::CpuRows& out) {
        if (g_views_open++) check(false, "a second CPU view of a colour buffer");
        if (self->view_tile_w) { // in place within one tile, nothing across tiles
            if (r.x * 4 / g_tw != ((r.x + r.w) * 4 - 1) / g_tw || r.y / g_th != (r.y + r.h - 1) / g_th) return --g_views_open, ++g_crossing, false;
            return ++g_in_place, g_view_in_place = true, out = {vram() + color_at(s, r.x * 4, r.y), g_tw}, true;
        }
        const uint32_t row = r.w * 4;
        g_view.assign(size_t{row} * r.h, 0xa5);
        for (uint32_t y = 0; keep && y < r.h; ++y)
            for (uint32_t x = 0; x < row; ++x) g_view[size_t{y} * row + x] = vram()[color_at(s, r.x * 4 + x, r.y + y)];
        return out = {g_view.data(), row}, true;
    };
    d.color_cpu_end = [](fb::FbDev*, const fb::ColorSurf& s, const P::Rect& r, bool written) {
        --g_views_open;
        if (g_view_in_place) return void(g_view_in_place = false);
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

G::Program link(const char* vs, const char* fs, const char* gs = nullptr, bool fs_stores = false) {
    G::Options o;
    o.max_version = 430;
    if (fs_stores) { // storage buffers of the fragment stage
        o.storage_buffers = true, o.max_storage_blocks[static_cast<uint32_t>(gpu::shader::Stage::kFragment)] = 8;
        o.max_combined_storage_blocks = o.max_storage_bindings = o.max_shader_outputs = 16, o.max_storage_block_size = 1u << 27;
    }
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

// --- 5: accesses cut at the tiles of the card's in-place views (FbDev::view_tile_w): the pixels of the uncut access ---

struct Image {
    std::vector<uint8_t> color, zs; // bytes of both buffers
    bool operator==(const Image&) const = default;
};
Image image(Client& c, uint32_t col, uint32_t zs) {
    const gpusrv::BoView cv = c.view(col), zv = c.view(zs);
    return {std::vector<uint8_t>(vram() + cv.color.vram_off, vram() + cv.color.vram_off + cv.color.bytes),
            std::vector<uint8_t>(vram() + zv.vram, vram() + zv.vram + zv.size)};
}
void put(Client& c, uint32_t col, uint32_t zs, const Image& m) {
    memcpy(vram() + c.view(col).color.vram_off, m.color.data(), m.color.size()), memcpy(vram() + c.view(zs).vram, m.zs.data(), m.zs.size());
}

struct Vert {
    float x, y, z, size; // window pixels, NDC depth, point size
};

void test_split(Client& c) {
    constexpr uint32_t kW = 91, kH = 53, kTw = 64, kTh = 16; // 16 x 16 pixels a tile, the last column and row partly
    g_tw = kTw, g_th = kTh, g_rev = true;
    const uint32_t col = c.color(kW, kH), zs = c.texture(PipeFmt::kZ24UnormS8Uint, kW, kH), src = c.color(60, 40), vb = c.buffer(4096);
    const uint32_t tex = c.texture(PipeFmt::kB8G8R8A8Unorm, 16, 16);
    if (!check(col && zs && src && vb && tex && c.view(col).color.tiling && c.view(zs).tex.driver_zs, "targets of the cut accesses")) return;
    const std::vector<uint32_t> texels = random_px(16 * 16);
    c.tex_write(tex, 0, 16, 16, texels.data());
    const gpusrv::BoView sv = c.view(src);
    for (uint64_t i = 0; i < sv.color.bytes; ++i) vram()[sv.color.vram_off + i] = static_cast<uint8_t>(g_rng());
    Image init = image(c, col, zs);
    for (uint8_t& b : init.color) b = static_cast<uint8_t>(g_rng());
    for (size_t i = 0; i < init.zs.size(); i += 4) { // depth from 0.25 to 0.75, random stencil
        const uint32_t v = z_enc(0.25f + 0.5f * static_cast<float>(g_rng() % 1000) / 1000.0f) | (g_rng() & 0xff);
        memcpy(&init.zs[i], &v, 4);
    }
    const G::Program p = link("#version 330\nlayout(location = 0) in vec4 p; out vec4 c;\n"
                              "void main() { gl_Position = vec4(p.xyz, 1.0); gl_PointSize = p.w; c = vec4(fract(p.xy * 3.7), float(gl_VertexID) * 0.13, 1.0); }\n",
                              "#version 330\nin vec4 c; out vec4 o; void main() { o = vec4(c.x, abs(dFdx(c.y)) * 16.0 + c.y * 0.5, c.z, 1.0); }\n");
    const G::Program q = link("#version 330\nlayout(location = 0) in vec4 p; out vec4 c;\nvoid main() { gl_Position = vec4(p.xyz, 1.0); gl_PointSize = p.w; c = vec4(p.x); }\n",
                              "#version 330\nin vec4 c; out vec4 o; void main() { o = vec4(gl_PointCoord, c.x * 0.5 + 0.5, 1.0); }\n");
    const G::Program tp = link("#version 330\nlayout(location = 0) in vec4 p; out vec4 c;\nvoid main() { gl_Position = vec4(p.xyz, 1.0); c = vec4(p.xy * 1.7, 0.0, 1.0); }\n",
                               "#version 330\nuniform sampler2D t; in vec4 c; out vec4 o; void main() { o = texture(t, c.xy); }\n");
    c.shader(31, p.vs), c.shader(32, p.fs), c.shader(33, q.vs), c.shader(34, q.fs), c.shader(37, tp.vs), c.shader(38, tp.fs);
    c.targets(col, zs), c.viewport(kW, kH);
    c.cmd(GpuCmdOp::kPipeSetVertexBuffer).u(0).u(vb).u(0).u(16).u(0);
    c.cmd(GpuCmdOp::kPipeSetVertexAttribs).u(1).u(0).u(0).u(static_cast<uint32_t>(PipeFmt::kR32G32B32A32Float)).u(0);
    check(!c.submit(), "state of the cut accesses");

    auto raster = [&](uint32_t flags, float point, float line) {
        c.cmd(GpuCmdOp::kPipeSetRaster).u(flags).u(0).u(0).u(0).f(0).f(0).f(0).f(point).f(line).u(0);
    };
    auto stipple = [&](uint32_t factor, uint32_t pattern, uint32_t rot) {
        Client::Cmd k = c.cmd(GpuCmdOp::kPipeSetStipple);
        k.u(factor).u(pattern);
        for (uint32_t i = 0; i < 32; ++i) { // rows of a pattern, rot pixels and rows on
            const uint32_t r = (0x9b3c61f5u * ((i + rot) % 32 + 1)) ^ 0x5a5a0ff0u;
            k.u(rot % 32 ? r << (rot % 32) | r >> (32 - rot % 32) : r);
        }
    };
    auto depth = [&](uint32_t flags, abi::PipeCompare f) {
        Client::Cmd k = c.cmd(GpuCmdOp::kPipeSetDepthStencil);
        k.u(flags).u(static_cast<uint32_t>(f));
        for (int i = 0; i < 14; ++i) k.u(0);
    };
    auto draw = [&](abi::PipePrim prim, const std::vector<Vert>& v) {
        Client::Cmd k = c.cmd(GpuCmdOp::kBufWrite);
        k.u(vb).u(0).u(static_cast<uint32_t>(v.size() * 16));
        for (const Vert& e : v) k.f(e.x / kW * 2.0f - 1.0f).f(e.y / kH * 2.0f - 1.0f).f(e.z).f(e.size);
        c.cmd(GpuCmdOp::kPipeDraw).u(static_cast<uint32_t>(prim)).u(0).u(static_cast<uint32_t>(v.size())).u(1).u(0);
    };
    // a line strip cut where it crosses tile edges into lines of their own: each restarts the stipple
    auto pieces_of = [&](const std::vector<Vert>& strip) {
        std::vector<Vert> out;
        for (size_t i = 0; i + 1 < strip.size(); ++i) {
            const Vert a = strip[i], b = strip[i + 1];
            std::vector<float> ts{0.0f, 1.0f};
            for (float e = 16.0f; e < 96.0f; e += 16.0f) {
                if ((a.x - e) * (b.x - e) < 0.0f) ts.push_back((e - a.x) / (b.x - a.x));
                if ((a.y - e) * (b.y - e) < 0.0f) ts.push_back((e - a.y) / (b.y - a.y));
            }
            std::sort(ts.begin(), ts.end());
            for (size_t k = 0; k + 1 < ts.size(); ++k)
                for (float t : {ts[k], ts[k + 1]}) out.push_back({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z, a.size});
        }
        return out;
    };
    const std::vector<Vert> strip{{2.3f, 3.1f, 0, 1}, {88.7f, 49.2f, 0, 1}, {10.2f, 47.5f, 0, 1}, {60.5f, 1.5f, 0, 1}, {33.0f, 30.0f, 0, 1}};
    const std::vector<Vert> big{{-5.0f, -3.0f, -0.2f, 1}, {97.0f, 8.0f, 0.4f, 1}, {30.0f, 60.0f, 0.1f, 1}, {95.0f, 55.0f, -0.5f, 1}};
    enum Kind { kStipple, kPoints, kPoly, kScissor, kDepth, kBlit, kClear, kTexture, kNaiveStipple, kNaiveAnchor, kKinds };
    const char* const names[] = {"stippled lines", "wide points", "polygon stipple", "scissor", "depth", "blit", "clear", "texture",
                                 "lines restarted at tile edges", "polygon stipple from tile corners"};
    auto scene = [&](Kind k, uint64_t* samples) {
        const uint32_t ds = abi::kPipeDsDepthTest | abi::kPipeDsDepthWrite;
        c.scissor(false), depth(0, abi::PipeCompare::kAlways), raster(0, 1.0f, 1.0f), stipple(1, 0xffff, 0);
        c.cmd(GpuCmdOp::kPipeBindShaders).u(k == kPoints ? 33 : k == kTexture ? 37 : 31).u(k == kPoints ? 34 : k == kTexture ? 38 : 32).u(0);
        switch (k) {
        case kStipple:
        case kNaiveStipple:
            raster(abi::kPipeRsLineStipple, 1.0f, 1.0f), stipple(3, 0x3f1b, 0);
            draw(k == kStipple ? abi::PipePrim::kLineStrip : abi::PipePrim::kLines, k == kStipple ? strip : pieces_of(strip));
            if (k == kStipple) raster(abi::kPipeRsLineStipple, 1.0f, 3.0f), draw(abi::PipePrim::kLineStrip, {{4.5f, 40.0f, 0, 1}, {86.0f, 12.5f, 0, 1}});
            break;
        case kPoints:
            raster(abi::kPipeRsPointSprite | abi::kPipeRsProgPointSize, 1.0f, 1.0f);
            draw(abi::PipePrim::kPoints, {{16.3f, 16.2f, 0, 9}, {32.0f, 32.0f, 0, 13}, {47.6f, 15.7f, 0, 7.5f}, {64.2f, 48.1f, 0, 11}, {80.5f, 32.5f, 0, 15}, {90.0f, 52.0f, 0, 6}});
            raster(abi::kPipeRsPointSprite | abi::kPipeRsProgPointSize | abi::kPipeRsPointSpriteLowerLeft, 1.0f, 1.0f);
            draw(abi::PipePrim::kPoints, {{40.0f, 24.0f, 0, 21}, {8.0f, 47.9f, 0, 10}});
            break;
        case kPoly:
        case kNaiveAnchor:
            raster(abi::kPipeRsPolyStipple, 1.0f, 1.0f), stipple(1, 0xffff, k == kPoly ? 0 : 16), draw(abi::PipePrim::kTriangleStrip, big);
            raster(abi::kPipeRsPolyStipple | abi::kPipeRsFragCoordLowerLeft, 1.0f, 1.0f), stipple(1, 0xffff, k == kPoly ? 7 : 23);
            draw(abi::PipePrim::kTriangles, {{20.0f, 2.0f, 0, 1}, {70.0f, 30.0f, 0, 1}, {5.0f, 50.0f, 0, 1}});
            break;
        case kScissor:
            c.scissor(true, 13, 9, 45, 37), draw(abi::PipePrim::kTriangleStrip, big);
            c.scissor(true, 31, 17, 2, 33), draw(abi::PipePrim::kTriangleStrip, big);
            break;
        case kDepth:
            depth(ds, abi::PipeCompare::kLess);
            c.cmd(GpuCmdOp::kPipeQueryBegin).u(5).u(static_cast<uint32_t>(abi::PipeQueryType::kSamplesPassed)).u(0);
            draw(abi::PipePrim::kTriangleStrip, big), draw(abi::PipePrim::kTriangles, {{0.0f, 50.0f, 0.9f, 1}, {90.0f, 40.0f, -0.9f, 1}, {45.0f, 0.0f, 0.0f, 1}});
            c.cmd(GpuCmdOp::kPipeQueryEnd).u(5);
            break;
        case kBlit:
            c.cmd(GpuCmdOp::kPipeBlit).u(col).u(0).u(0).u(7).u(5).u(70).u(40).u(src).u(0).u(0).u(3).u(2).u(50).u(31).u(static_cast<uint32_t>(abi::PipeFilter::kLinear));
            c.cmd(GpuCmdOp::kPipeBlit).u(col).u(0).u(0).u(60).u(30).u(31).u(23).u(src).u(0).u(0).u(0).u(0).u(60).u(40).u(static_cast<uint32_t>(abi::PipeFilter::kNearest));
            break;
        case kTexture:
            c.texture_bind(1, tp.fs.samplers[0].unit, tex), draw(abi::PipePrim::kTriangleStrip, big);
            break;
        case kClear:
            c.scissor(true, 9, 3, 71, 41);
            c.cmd(GpuCmdOp::kPipeClear).u(abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks).f(0.2f).f(0.4f).f(0.6f).f(1.0f).f(0.375f).u(0x5a);
            break;
        default: break;
        }
        const int32_t r = c.submit();
        if (k == kDepth && samples) {
            abi::DrmReq rq{};
            rq.op = static_cast<uint32_t>(abi::DrmOp::kPipeQuery), rq.handle = 5, rq.flags = abi::kPipeQueryWait, rq.cs_shm_id = c.shm, rq.cs_shm_off = 8192;
            abi::PipeQueryResult res{};
            if (c.call(rq) >= 0) memcpy(&res, c.mem() + 8192, sizeof(res));
            *samples = res.available == abi::kPipeQueryReady ? res.value : ~uint64_t{0};
        }
        return r;
    };
    // one scene at once and cut at the tiles, from the same pixels and depth words; zs_io: depth words read and written,
    // tv: texture views asked and ended
    uint32_t zs_io[2][2] = {}, tv[2][2] = {};
    auto run = [&](Kind k, bool cut, uint64_t* samples = nullptr) {
        put(c, col, zs, init);
        g_card.view_tile_w = cut ? kTw : 0, g_card.view_tile_h = cut ? kTh : 0;
        const uint32_t in_place = g_in_place, crossing = g_crossing, zr = g_zs_reads, zw = g_zs_writes, ta = g_tex_views, te = g_views_ends;
        const int32_t r = scene(k, samples);
        g_card.view_tile_w = g_card.view_tile_h = 0;
        check(r == 0, "%s %s: %d %s", names[k], cut ? "cut" : "at once", r, stats().c_str());
        if (cut) check(g_in_place > in_place && g_crossing == crossing, "%s: %u views in place, %u across tiles", names[k], g_in_place - in_place, g_crossing - crossing);
        zs_io[cut][0] = g_zs_reads - zr, zs_io[cut][1] = g_zs_writes - zw, tv[cut][0] = g_tex_views - ta, tv[cut][1] = g_views_ends - te;
        return image(c, col, zs);
    };
    Image want[kKinds];
    for (uint32_t k = 0; k < kKinds; ++k) {
        uint64_t n0 = 0, n1 = 0;
        want[k] = run(Kind(k), false, &n0);
        if (k >= kNaiveStipple) continue;
        const Image got = run(Kind(k), true, &n1);
        check(!(want[k] == init), "%s draws", names[k]);
        size_t bad = 0, zbad = 0, first = ~size_t{0};
        for (size_t i = 0; i < got.color.size(); ++i) bad += got.color[i] != want[k].color[i], first = first == ~size_t{0} && got.color[i] != want[k].color[i] ? i : first;
        for (size_t i = 0; i < got.zs.size(); ++i) zbad += got.zs[i] != want[k].zs[i];
        check(!bad && !zbad, "%s cut at the tiles: %zu colour bytes (first at %zu) and %zu depth bytes differ", names[k], bad, first, zbad);
        if (k == kDepth) check(n0 && n0 != ~uint64_t{0} && n0 == n1, "samples passed at once and cut: %llu, %llu", (unsigned long long)n0, (unsigned long long)n1);
        // depth staged once per draw, not per piece
        check(zs_io[1][0] == zs_io[0][0] && zs_io[1][1] == zs_io[0][1] && (k != kDepth || (zs_io[1][0] == 2 && zs_io[1][1] == 2)),
              "%s: depth read %u and written %u times cut, %u and %u at once", names[k], zs_io[1][0], zs_io[1][1], zs_io[0][0], zs_io[0][1]);
        // without depth and stencil tests their target is not reached
        if (k != kDepth && k != kClear) check(!zs_io[0][0] && !zs_io[0][1], "%s: depth read %u and written %u times without its tests", names[k], zs_io[0][0], zs_io[0][1]);
        // texture views asked and ended once per draw, not per piece
        check(tv[1][0] == tv[0][0] && tv[1][1] == tv[0][1] && (k != kTexture || (tv[0][0] && tv[0][1])), "%s: texture views %u and ends %u cut, %u and %u at once",
              names[k], tv[1][0], tv[1][1], tv[0][0], tv[0][1]);
    }
    // the guarded rules matter here: a stipple restarted per piece or anchored at its corner draws other pixels
    check(!(want[kNaiveStipple] == want[kStipple]), "a line stipple restarted at the tile edges differs");
    check(!(want[kNaiveAnchor] == want[kPoly]), "a polygon stipple from the corner of a tile differs");
    // shader stores would repeat per piece: refused across tiles, drawn within one tile
    const G::Program sp = link("#version 330\nlayout(location = 0) in vec4 p; out vec4 c;\nvoid main() { gl_Position = vec4(p.xyz, 1.0); c = vec4(fract(p.xy * 3.7), 0.5, 1.0); }\n",
                               "#version 430\nlayout(std430, binding = 0) buffer O { uint n[]; };\nin vec4 c; out vec4 o;\nvoid main() { atomicAdd(n[0], 1u); o = c; }\n", nullptr, true);
    const uint32_t sb = c.buffer(256);
    c.shader(35, sp.vs), c.shader(36, sp.fs);
    struct Stored {
        int32_t r;
        uint32_t n;
        Image m;
    };
    auto stores = [&](bool cut, bool one_tile) {
        put(c, col, zs, init), memset(c.view(sb).cpu, 0, 4);
        g_card.view_tile_w = cut ? kTw : 0, g_card.view_tile_h = cut ? kTh : 0;
        c.scissor(one_tile, 18, 18, 10, 10), depth(0, abi::PipeCompare::kAlways), raster(0, 1.0f, 1.0f);
        c.cmd(GpuCmdOp::kPipeBindShaders).u(35).u(36).u(0);
        c.cmd(GpuCmdOp::kPipeSetStorageBuffer).u(P::kStageFs).u(sp.fs.sbufs.size() ? sp.fs.sbufs[0].binding : 0).u(sb).u(0).u(256);
        draw(abi::PipePrim::kTriangleStrip, big);
        const int32_t r = c.submit();
        g_card.view_tile_w = g_card.view_tile_h = 0;
        uint32_t n;
        memcpy(&n, c.view(sb).cpu, 4);
        return Stored{r, n, image(c, col, zs)};
    };
    const Stored all = stores(false, false), refused = stores(true, false), tile = stores(false, true), tile_cut = stores(true, true);
    check(sp.fs.sbufs.size() == 1 && all.r == 0 && all.n > 0, "shader stores at once: %d, %u fragments", all.r, all.n);
    check(refused.r < 0 && refused.n == 0 && refused.m == init && stats().find("shader_stores_or_stream_output_across_tiles") != std::string::npos,
          "shader stores across tiles refused: %d, %u stores %s", refused.r, refused.n, stats().c_str());
    check(tile.r == 0 && tile_cut.r == 0 && tile.n && tile.n == tile_cut.n && tile.m == tile_cut.m, "shader stores within one tile: %d %d, %u and %u stores",
          tile.r, tile_cut.r, tile.n, tile_cut.n);
    c.cmd(GpuCmdOp::kPipeSetStorageBuffer).u(P::kStageFs).u(0).u(abi::kPipeNone).u(0).u(0);
    c.cmd(GpuCmdOp::kPipeBindShaders).u(0).u(0).u(0);
    for (uint32_t id : {35, 36}) c.cmd(GpuCmdOp::kPipeShaderDestroy).u(id);
    c.scissor(false), depth(0, abi::PipeCompare::kAlways), raster(0, 1.0f, 1.0f);
    c.cmd(GpuCmdOp::kPipeBindShaders).u(0).u(0).u(0);
    c.cmd(GpuCmdOp::kPipeSetVertexAttribs).u(0), c.cmd(GpuCmdOp::kPipeSetVertexBuffer).u(0).u(0).u(0).u(0).u(0);
    for (uint32_t id : {31, 32, 33, 34, 37, 38}) c.cmd(GpuCmdOp::kPipeShaderDestroy).u(id);
    c.targets(abi::kPipeNone, abi::kPipeNone);
    check(!c.submit() && !g_views_open, "cut accesses done, views closed");
    c.close(col), c.close(zs), c.close(src), c.close(vb), c.close(sb), c.close(tex);
    g_tw = 32, g_th = 4, g_rev = false;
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
    test_clears(c), test_modern(c), test_split(c);
    for (const bool rows : {false, true}) {
        g_rows = rows;
        test_dispatch(c), test_geometry(c), test_feedback(c);
    }
    printf("swlay_test: %d checks, %d failed\n", g_checks, g_failed);
    fflush(stdout);
    _Exit(g_failed != 0);
}
