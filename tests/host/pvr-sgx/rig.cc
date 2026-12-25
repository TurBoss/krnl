// A pvr-sgx device and pipe on the register model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "rig.h"
#include <cstdarg>
#include <map>

namespace rig {

int fails = 0, checks = 0;
void check(bool ok, const char* fmt, ...) {
    ++checks;
    if (ok || fails++ >= 40) return;
    va_list ap;
    va_start(ap, fmt);
    std::printf("FAIL ");
    std::vprintf(fmt, ap);
    std::printf("\n");
    va_end(ap);
}

pvr::sgx::PlatformOps ops_for(model::Sgx& m) {
    pvr::sgx::PlatformOps o{};
    if (m.gen() == 540) o.core = &pvr::sgx::kSgx540, o.page_wc = o.stale_reads = true;
    o.mmio_base = m.mmio();
    o.mmio_size = m.mmio_size();
    o.ctx = &m;
    o.now_us = [](void* c) { return static_cast<model::Sgx*>(c)->now_us(); };
    o.delay_us = [](void* c, uint32_t us) { static_cast<model::Sgx*>(c)->delay_us(us); };
    o.dma_alloc_page = [](void* c, uint32_t& pa, uintptr_t& va) { return static_cast<model::Sgx*>(c)->alloc_page(pa, va); };
    o.dma_free_page = [](void* c, uintptr_t va) { static_cast<model::Sgx*>(c)->free_page(va); };
    o.dma_alloc_buf = [](void* c, uint32_t n, uint32_t* pas, uintptr_t& va, uint32_t& h, bool wc) {
        return static_cast<model::Sgx*>(c)->alloc_buf(n, pas, va, h, wc);
    };
    o.dma_free_buf = [](void* c, uint32_t h, uintptr_t, uint32_t) { static_cast<model::Sgx*>(c)->free_buf(h); };
    o.cache_clean = [](void* c, const void* a, size_t n) { static_cast<model::Sgx*>(c)->cache_sync(a, n); };
    o.cache_invalidate = o.cache_clean; // write back and invalidate, as the kernel's flush
    return o;
}

const Program& program(const char* vs, const char* fs) {
    static std::map<std::pair<const char*, const char*>, std::unique_ptr<Program>> all;
    auto& p = all[{vs, fs}];
    if (!p) {
        p = std::make_unique<Program>();
        S::glsl::Shader v, f;
        check(S::glsl::compile(S::Stage::kVertex, vs, std::strlen(vs), {}, v) &&
              S::glsl::compile(S::Stage::kFragment, fs, std::strlen(fs), {}, f) && S::glsl::link(v, f, nullptr, 0, *p), "shader: %s", fs);
    }
    return *p;
}

Image::Image(uint32_t w, uint32_t h, F fmt, uint32_t samples) : px(size_t{w} * h * samples) {
    s.mem = {reinterpret_cast<uintptr_t>(px.data()), px.size() * 4};
    s.fmt = fmt, s.width = w, s.height = h, s.pitch = w * 4, s.samples = samples, s.sample_stride = uint64_t{w} * h * 4;
}

Rig::Rig(uint32_t gen, uint32_t rev, uint32_t w_, uint32_t h_, bool scanout)
    : m(gen, rev), pipe(std::make_unique<pvr::sgx::Pipe>()), fb(std::make_unique<fb::FbDev>()), w(w_), h(h_) {
    check(dev.init(ops_for(m)), "SGX%u init", gen);
    const uint32_t pages = (w * h * 4 * 2 + 4095) / 4096; // two frames
    uintptr_t va = 0;
    scanout_pa = m.add_contiguous(pages, va);
    fb->pixels = reinterpret_cast<decltype(fb->pixels)>(va);
    fb->width = w, fb->height = h, fb->pitch = w * 4, fb->fb_bytes = w * h * 4, fb->vram_bytes = pages * 4096;
    bool mapped = false;
    if (scanout) {
        mapped = dev.map_surface_range(0, scanout_pa, pages * 4096);
        dev.commit_mmu();
        check(mapped, "scanout in the surface window");
    }
    check(dev.init_3d(), "SGX%u 3D: outside %08x inside %08x error %u", gen, dev.self_test_outside(), dev.self_test_inside(), dev.last_3d_err());
    check(pipe->init(&dev, mapped), "pipe");
    pipe->attach(*fb);
}

Rig::~Rig() {
    dev.stop();
    for (const auto& e : m.errors) check(false, "stop: %s", e.c_str());
    check(m.live_allocs() == 1, "%u DMA allocations left", m.live_allocs() - 1);
}

P::State Rig::state(const Image& color, const Image* zs) {
    P::State st;
    st.color[0] = color.s, st.ncolor = 1;
    if (zs) st.zs = zs->s, st.ds.depth_test = st.ds.depth_write = true;
    st.vp = {0, 0, static_cast<float>(color.s.width), static_cast<float>(color.s.height), 0, 1};
    return st;
}

void clear_on(fb::FbDev& fb, const P::State& st, uint32_t mask, uint32_t argb, float depth, uint8_t stencil) {
    P::Clear c;
    c.mask = mask | abi::kPipeClearNoMasks, c.depth = depth, c.stencil = stencil;
    for (int i = 0; i < 4; ++i) c.color[i] = static_cast<float>(argb >> (i == 3 ? 24 : 16 - 8 * i) & 255) / 255.0f;
    check(fb.pipe_raster_clear(&fb, st, c) == fb::FbDev::RasterResult::kSubmitted, "clear %x declined", mask);
}

void Rig::clear(const P::State& st, uint32_t mask, uint32_t argb, float depth, uint8_t stencil) { clear_on(*fb, st, mask, argb, depth, stencil); }

fb::FbDev::RasterResult draw_on(fb::FbDev& fb, P::State& st, const Program& p, const std::vector<Vtx>& v, abi::PipePrim prim, const float* mvp,
                                const std::vector<float>* fc) {
    static const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    st.vs_ir = &p.vs, st.fs_ir = &p.fs;
    st.vb[0].mem = {reinterpret_cast<uintptr_t>(v.data()), v.size() * sizeof(Vtx)}, st.vb[0].stride = sizeof(Vtx);
    st.attrib[0] = {0, 0, F::kR32G32B32Float, 0};
    st.attrib[1] = {3, 0, F::kR8G8B8A8Unorm, offsetof(Vtx, col)};
    st.attrib[2] = {8, 0, F::kR32G32Float, offsetof(Vtx, uv)};
    st.nattrib = 3;
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(mvp ? mvp : ident), st.cb[0][0].bytes = 64;
    if (fc) st.cb[1][0].cpu = reinterpret_cast<const uint8_t*>(fc->data()), st.cb[1][0].bytes = static_cast<uint32_t>(fc->size() * 4);
    P::Draw d;
    d.prim = prim, d.count = static_cast<uint32_t>(v.size());
    return fb.pipe_raster(&fb, st, d);
}

void Rig::draw(P::State& st, const Program& p, const std::vector<Vtx>& v, abi::PipePrim prim, const float* mvp, const std::vector<float>* fc) {
    const auto r = draw_on(*fb, st, p, v, prim, mvp, fc);
    check(r == fb::FbDev::RasterResult::kSubmitted, "draw declined: mask %x detail %x", pipe->decline_mask(), pipe->decline_detail());
}

void Rig::finish(const char* what) {
    for (const auto& e : m.errors) check(false, "%s: %s", what, e.c_str());
    m.errors.clear();
    check(!dev.fault_count(), "%s: %u faults, last at %08x", what, dev.fault_count(), dev.last_fault_addr());
}

std::vector<Vtx> quad(float x0, float y0, float x1, float y1, float z, uint32_t c) {
    auto v = [&](float x, float y, float u, float t) {
        return Vtx{{x, y, z}, {u, t}, {static_cast<uint8_t>(c >> 24), static_cast<uint8_t>(c >> 16), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c)}};
    };
    return {v(x0, y0, 0, 0), v(x1, y0, 1, 0), v(x1, y1, 1, 1), v(x0, y0, 0, 0), v(x1, y1, 1, 1), v(x0, y1, 0, 1)};
}

P::TexBinding texture(const std::vector<uint32_t>& px, uint32_t w, uint32_t h, uint32_t levels, abi::PipeTexTarget target, uint32_t depth) {
    P::TexBinding b;
    b.tex.mem = {reinterpret_cast<uintptr_t>(px.data()), px.size() * 4};
    b.tex.fmt = F::kB8G8R8A8Unorm, b.tex.target = target, b.tex.width = w, b.tex.height = h, b.tex.depth = depth, b.tex.levels = levels;
    b.tex.serial = 1;
    b.samp.mip = levels > 1 ? abi::PipeMipFilter::kLinear : abi::PipeMipFilter::kNone;
    return b;
}

} // namespace rig
