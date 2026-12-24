// Apple AGX pipe hooks: gpu-srv's programmable pipeline on the draw encoder
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/hooks.h"

#include "common/mem.h"
#include "drivers/apple-agx/format.h"

namespace fb::apple_agx {

namespace {

namespace pp = gpu::pipe;
namespace sh = gpu::shader;

struct PipeState {
    Backend b;
    enc::Pass pass;
    bool open = false;
    enc::ComputePass cpass; // dispatches since the last render pass
    uint64_t seq = 0; // fence of the last submitted pass
};
PipeState* g_pipe = nullptr; // pointer: no global destructor

uint32_t fbits(float f) {
    uint32_t u;
    __builtin_memcpy(&u, &f, 4);
    return u;
}

bool flush_compute() {
    PipeState& p = *g_pipe;
    if (!p.cpass.dispatches) return true;
    uint64_t seq = 0;
    const bool ok = p.b.submit_compute(p.b.gpu.ctx, p.cpass, seq);
    p.cpass = enc::ComputePass{};
    if (ok) p.seq = seq;
    return ok;
}

bool flush_render() {
    PipeState& p = *g_pipe;
    if (!p.open) return true;
    p.open = false;
    if (!p.pass.draws && !p.pass.clear) return true;
    enc::PassWords w;
    const char* why = nullptr;
    uint64_t seq = 0;
    if (!enc::pass_end(p.b.gpu, p.pass, w, &why) || !p.b.submit(p.b.gpu.ctx, p.pass, w, seq)) return false;
    p.seq = seq;
    return true;
}

// At most one kind of work is open: draws flush the dispatches before them and dispatches the open render pass
bool flush() { return flush_render() && flush_compute(); }

bool open_pass(const pp::State& st) {
    PipeState& p = *g_pipe;
    if (p.open && enc::pass_matches(p.pass, st)) return true;
    if (!flush()) return false;
    const char* why = nullptr;
    if (!enc::pass_begin(st, p.pass, &why)) return false;
    p.open = true;
    return true;
}

void caps(FbDev*, abi::PipeCaps& c) {
    c.level = c.hw_level = static_cast<uint32_t>(abi::PipeLevel::kSm3);
    c.features = abi::kPipeFeatHw | abi::kPipeFeatVertexHw | abi::kPipeFeatFlowControl | abi::kPipeFeatVsTexture |
                 abi::kPipeFeatNpot | abi::kPipeFeatInstancing | abi::kPipeFeatIndepBlend | abi::kPipeFeatIndepEnable |
                 abi::kPipeFeatDualSrc | abi::kPipeFeatRtFloat | abi::kPipeFeatTexMs | abi::kPipeFeatSrgb | abi::kPipeFeatTexOffset;
    // Mesa agx_pipe.c: 16384 2D and cube, 2048 layers and 3D
    c.max_tex_size = c.max_cube_size = 16384, c.max_tex3d_size = 2048, c.max_layers = 2048;
    c.max_fs_units = c.max_vs_units = kMaxTexUnits, c.max_targets = kMaxRenderTargets, c.max_attribs = kMaxAttribs;
    c.max_varyings = 16, c.max_cbuf_vec4s = 4096;
    c.max_vs_insts = c.max_fs_insts = c.max_temps = 0;
    c.max_point_size = fbits(511.95f), c.max_line_width = fbits(16.0f); // agx_pipe.c, 4:4 line width
    c.sample_counts = 1 | 2 | 4; // agx_pipe.c: 2 and 4 samples at the standard positions (agx_state.c:3258)
    c.samples_bits = 0;          // no occlusion query hooks yet
    c.max_aniso = 16;
    // Storage buffers and images in both graphics stages through device loads, stores and atomics, texture_load
    // and image_write
    c.features2 = abi::kPipeFeat2FragmentStores | abi::kPipeFeat2VertexStores | abi::kPipeFeat2FloatExchange |
                  abi::kPipeFeat2CullDistance; // cull distances by discard (agx_nir_lower_cull_distance.c)
    c.max_gfx_storage_bufs = pp::kMaxGfxStorageBufs, c.max_gfx_images = pp::kMaxGfxImages;
    if (g_pipe->b.submit_compute) {
        c.features |= abi::kPipeFeatCompute;
        c.max_cs_threads = c.max_cs_size_x = c.max_cs_size_y = c.max_cs_size_z = enc::kMaxCsThreads;
        c.max_cs_shared = enc::kMaxCsShared;
        c.max_cs_storage_bufs = pp::kMaxStorageBufs, c.max_cs_images = pp::kMaxImages;
    }
}

uint32_t fmt_caps(FbDev*, abi::PipeFmt f) {
    uint32_t caps = enc::vertex_format(f) ? abi::kFmtCapVertex : 0u;
    fmt::Info fi;
    if (f == abi::PipeFmt::kS8Uint) return abi::kFmtCapTexture; // stencil views of driver-layout BOs
    if (!fmt::info(f, fi)) return caps;
    // Driver layout (pipe_zs_size, multisampled pipe_tex_size)
    if (fi.depth) return caps | abi::kFmtCapRender | abi::kFmtCapFilter | abi::kFmtCapMultisample;
    if (fi.renderable) caps |= abi::kFmtCapRender | abi::kFmtCapMultisample;
    if (fi.type != desc::TexType::kUint && fi.type != desc::TexType::kSint) caps |= abi::kFmtCapFilter;
    return caps;
}

pp::Shader* shader_create(FbDev*, const sh::Module& m) {
    return reinterpret_cast<pp::Shader*>(enc::shader_create(m));
}

void shader_destroy(FbDev*, pp::Shader* s) { enc::shader_destroy(g_pipe->b.gpu, reinterpret_cast<enc::Shader*>(s)); }

bool draw_supported(FbDev*, const pp::State& st, const pp::Draw& d) {
    const char* why = nullptr;
    return enc::supported(g_pipe->b.gpu, st, d, &why);
}

bool draw(FbDev*, pp::State& st, const pp::Draw& d) {
    const char* why = nullptr;
    return open_pass(st) && enc::draw(g_pipe->b.gpu, g_pipe->pass, st, d, &why);
}

bool clear(FbDev*, pp::State& st, const pp::Clear& c) {
    PipeState& p = *g_pipe;
    if (p.open && enc::pass_matches(p.pass, st) && enc::pass_clear(p.pass, st, c)) return true;
    if (!flush() || !open_pass(st)) return false;
    return enc::pass_clear(p.pass, st, c);
}

// Resolves and unscaled colour copies as a pass without draws (enc::pass_blit), in order with the queued passes
bool blit_region(FbDev*, const pp::Surface& ds, const pp::Surface& ss, const pp::Blit& b) {
    PipeState& p = *g_pipe;
    const char* why = nullptr;
    bool empty = false;
    if (!flush() || !enc::pass_blit(ds, ss, b, p.pass, empty, &why)) return false;
    if (empty) return true;
    enc::PassWords w;
    uint64_t seq = 0;
    if (!enc::pass_end(p.b.gpu, p.pass, w, &why) || !p.b.submit(p.b.gpu.ctx, p.pass, w, seq)) return false;
    p.seq = seq;
    return true;
}

bool dispatch_supported(FbDev*, const pp::State& st, const pp::Dispatch& d) {
    const char* why = nullptr;
    return enc::dispatch_supported(g_pipe->b.gpu, st, d, &why);
}

bool dispatch(FbDev*, pp::State& st, const pp::Dispatch& d) {
    const char* why = nullptr;
    return flush_render() && enc::dispatch(g_pipe->b.gpu, g_pipe->cpass, st, d, &why);
}

void wait_idle(FbDev*) {
    PipeState& p = *g_pipe;
    if (flush() && p.seq) p.b.wait(p.b.gpu.ctx, p.seq);
}

uint64_t fence(FbDev*) { return flush() ? g_pipe->seq : 0; }
bool fence_passed(FbDev*, uint64_t token) { return !token || g_pipe->b.passed(g_pipe->b.gpu.ctx, token); }
void hw_flush(FbDev*) { (void)flush(); }

uint64_t tex_size(FbDev*, const pp::Texture& t) {
    layout::Layout l;
    enc::ZsLayout z;
    if (enc::zs_ms_layout(t, z)) return z.size;
    return enc::tex_layout(t, l) ? l.size : 0;
}
uint64_t tex_align(FbDev*, const pp::Texture&) { return layout::kPage; }

uint64_t zs_size(FbDev*, abi::PipeFmt f, uint32_t w, uint32_t h, uint32_t) {
    enc::ZsLayout l;
    return enc::zs_layout(f, w, h, l) ? l.size : 0;
}
uint64_t zs_align(FbDev*, abi::PipeFmt, uint32_t, uint32_t, uint32_t) { return layout::kPage; }

// CPU copies between packed rows and the depth/stencil planes, after the queued GPU work
bool zs_copy(FbDev* self, const pp::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
             uint32_t h, const uint8_t* src, uint8_t* dst) {
    enc::ZsLayout l;
    if (level || layer || !enc::zs_layout(t.fmt, t.width, t.height, l)) return false;
    uint8_t* image = g_pipe->b.cpu(g_pipe->b.gpu.ctx, t.mem.vram);
    if (!image) return false;
    wait_idle(self);
    return enc::zs_copy(l, t.fmt, image, x, y, w, h, src, dst);
}

// CPU copies between packed rows and the twiddled layout, after the queued GPU work
bool tex_copy(FbDev* self, const pp::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h, const uint8_t* src, uint8_t* dst) {
    if (t.driver_zs) return zs_copy(self, t, level, layer, x, y, w, h, src, dst);
    layout::Layout l;
    fmt::Info fi;
    if (!enc::tex_layout(t, l) || !fmt::info(t.fmt, fi) || level >= l.levels) return false;
    uint8_t* image = g_pipe->b.cpu(g_pipe->b.gpu.ctx, t.mem.vram);
    if (!image) return false;
    wait_idle(self);
    const uint32_t bw = fi.block_w, bh = fi.block_h;
    const uint32_t xe = x / bw, ye = y / bh, we = (w + bw - 1) / bw, he = (h + bh - 1) / bh;
    if (src) layout::tile(l, image, layer, level, src, we * fi.bytes, xe, ye, we, he);
    else layout::detile(l, image, layer, level, dst, we * fi.bytes, xe, ye, we, he);
    return true;
}

} // namespace

bool attach_pipe(FbDev& dev, const Backend& b) {
    if (!b.gpu.alloc || !b.gpu.code_alloc || !b.gpu.va || !b.gpu.cpu || !b.submit || !b.passed || !b.wait || !b.cpu)
        return false;
    if (!g_pipe) {
        g_pipe = usr::make<PipeState>();
        if (!g_pipe) return false;
    }
    g_pipe->b = b;
    dev.pipe_caps = caps, dev.pipe_fmt_caps = fmt_caps;
    dev.pipe_shader_create = shader_create, dev.pipe_shader_destroy = shader_destroy;
    dev.pipe_draw = draw, dev.pipe_draw_supported = draw_supported, dev.pipe_clear = clear;
    dev.pipe_blit_region = blit_region;
    if (b.submit_compute) dev.pipe_dispatch = dispatch, dev.pipe_dispatch_supported = dispatch_supported;
    dev.hw_fence = fence, dev.hw_fence_passed = fence_passed, dev.hw_wait_idle = wait_idle, dev.hw_flush = hw_flush;
    dev.pipe_tex_size = tex_size, dev.pipe_tex_align = tex_align, dev.pipe_tex_views = true;
    dev.pipe_zs_size = zs_size, dev.pipe_zs_align = zs_align;
    dev.pipe_tex_write = [](FbDev* self, const pp::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                            uint32_t w, uint32_t h, const void* data) {
        return tex_copy(self, t, level, layer, x, y, w, h, static_cast<const uint8_t*>(data), nullptr);
    };
    dev.pipe_tex_read = [](FbDev* self, const pp::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                           uint32_t w, uint32_t h, void* data) {
        return tex_copy(self, t, level, layer, x, y, w, h, nullptr, static_cast<uint8_t*>(data));
    };
    dev.pipe_native_only = true; // twiddled textures cannot be drawn in software
    return true;
}

} // namespace fb::apple_agx
