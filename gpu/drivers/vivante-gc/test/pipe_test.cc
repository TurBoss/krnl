// Host test of the vivante-gc pipe hooks: memory, fences, layouts, clears and CPU views, run on the core model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

#include "drivers/vivante-gc/test/model.h"
#include "drivers/fb_drv.h"
#include "drivers/vivante-gc/pipe.h"

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
void* realloc(void* p, size_t n) { return ::realloc(p, n); }
} // namespace usr

using namespace fb::viv;
using fb::FbDev;
namespace P = gpu::pipe;
using F = abi::PipeFmt;

namespace {

uint32_t g_checks = 0, g_fails = 0;
void check(bool ok, const char* what, uint64_t a = 0, uint64_t b = 0) {
    ++g_checks;
    if (!ok && ++g_fails < 40) std::printf("FAIL %s (0x%llx 0x%llx)\n", what, (unsigned long long)a, (unsigned long long)b);
}

// The model sees host memory at GPU addresses (MMUv1 linear window, base 0): a GPU address is its bus address
gcm::Gpu* g_model = nullptr;
std::vector<std::unique_ptr<uint8_t[]>> g_host;
uint64_t g_dma_next = 0x60000000;
uint8_t* g_display = nullptr;
uint64_t g_display_bus = 0;

uint8_t* host_bytes(uint64_t n) {
    g_host.emplace_back(new uint8_t[n]());
    return g_host.back().get();
}

} // namespace

namespace fb::viv {

bool dma_alloc(abi::IoRing&, uint64_t bytes, uint64_t, Dma& out) {
    out.cpu = host_bytes(bytes), out.bus = g_dma_next, out.bytes = bytes;
    g_dma_next += (bytes + 0xffffu) & ~uint64_t{0xffff};
    g_model->mem.attach(out.bus, out.cpu, bytes);
    return true;
}

bool Device::fe_addr(const Dma& m, uint32_t& gpu) { return gpu = static_cast<uint32_t>(m.bus), true; }

// Runs the batch at once: the two words left for the LINK end it
uint64_t submit(Device& d, uint32_t* cmd_cpu, uint32_t cmd_gpu, uint32_t cmd_words) {
    cmd_cpu[cmd_words - 2] = 2u << 27, cmd_cpu[cmd_words - 1] = 0;
    g_model->wr(0x0654, cmd_gpu);
    g_model->wr(0x0658, 0x10000u | (cmd_words + 1) / 2);
    check(!g_model->fe_on, "batch reaches its END");
    const uint64_t seq = d.next_seq++;
    d.done_seq = seq;
    return seq;
}

void progress(Device&) {}
bool passed(const Device& d, uint64_t seq) { return seq <= d.done_seq; }
bool wait(Device& d, uint64_t seq, uint64_t) { return passed(d, seq); }
bool recover(Device&, const char*) { return true; }

bool bo_alloc(Device& d, uint32_t bytes, Bo& out, uint32_t align) {
    const uint32_t size = (bytes + kPage - 1) & ~(kPage - 1);
    const uint64_t gpu = d.va.alloc(size, align);
    if (!gpu) return false;
    out.cpu = host_bytes(size), out.gpu = static_cast<uint32_t>(gpu), out.bytes = size;
    g_model->mem.attach(gpu, out.cpu, size);
    return true;
}

void bo_free(Device& d, Bo& bo) {
    g_model->mem.detach(bo.gpu);
    d.va.release(bo.gpu, bo.bytes);
    bo = {};
}

bool map_at(Device&, uint32_t gpu, const uint64_t* bus, uint32_t count) {
    if (!g_display || bus[0] != g_display_bus) return false;
    g_model->mem.attach(gpu, g_display, uint64_t{count} * kPage);
    return true;
}

void unmap_at(Device&, uint32_t gpu, uint64_t) { g_model->mem.detach(gpu); }

} // namespace fb::viv

namespace {

struct Chip {
    const char* name;
    uint32_t model, revision, pipes;
    bool super, fast_clear, single;
};

constexpr uint64_t kDisplayBytes = 1u << 20;

// A device on the model with the pipe hooks attached
struct Rig {
    gcm::Gpu g;
    Device d;
    FbDev fb;
    std::vector<uint8_t> display = std::vector<uint8_t>(kDisplayBytes);

    explicit Rig(const Chip& c) {
        g_pipe.~Pipe();
        new (&g_pipe) Pipe();
        g_model = &g;
        d.id.model = c.model, d.id.revision = c.revision, d.id.pixel_pipes = c.pipes;
        d.id.feat[0] = (c.fast_clear ? 1u : 0u) | 4u;
        d.id.feat[1] = 1u << 10 | (c.super ? 1u << 12 : 0u);
        if (c.single) d.id.feat[5] |= 1u << 6;
        g.pixel_pipes = c.pipes, g.single_buffer = c.single, g.ts_bits = d.id.ts_bits_per_tile();
        static abi::IoRing ring{};
        d.ring = &ring;
        d.va.init(0x01000000, 0x3f000000);
        g_display = display.data(), g_display_bus = 0x08000000;
        fb.pixels = reinterpret_cast<uint32_t*>(display.data()), fb.vram_bytes = kDisplayBytes, fb.vram_bus = g_display_bus;
        check(attach_pipe(fb, d), "attach");
    }
    ~Rig() { g_display = nullptr, d.va.reset(); }
    uint64_t take(uint64_t bytes, uint8_t*& cpu) {
        uint64_t off = 0;
        check(fb.hw_sys_take(&fb, bytes, off, cpu), "sys take", bytes);
        return off;
    }
    void errors(const char* chip) {
        check(g.errors.empty(), "model reports no error");
        for (const std::string& e : g.errors) std::printf("  %s: %s\n", chip, e.c_str());
        g.errors.clear();
    }
};

void test_memory(const Chip& c) {
    Rig r(c);
    check(r.fb.sys_reach > 0x10000000u, "sys reach", r.fb.sys_reach);
    uint8_t *a = nullptr, *b = nullptr, *e = nullptr;
    const uint64_t oa = r.take(10000, a), ob = r.take(4096, b), oe = r.take(70000, e);
    check(oa >= kDisplayBytes && ob >= kDisplayBytes && oe >= kDisplayBytes, "sys BOs after display memory", oa, ob);
    check(r.fb.hw_sys_cpu(&r.fb, oa + 100, 16) == a + 100 && r.fb.hw_sys_cpu(&r.fb, oe + 69990, 10) == e + 69990,
          "CPU view of sys BOs");
    check(!r.fb.hw_sys_cpu(&r.fb, ob + 4000, 200), "no CPU view across a BO end");
    check(r.fb.hw_sys_cpu(&r.fb, 64, 8) == r.display.data() + 64, "CPU view of display memory");
    const char msg[] = "vivante";
    check(r.fb.pipe_write(&r.fb, oa + 8, msg, sizeof msg) && !std::memcmp(a + 8, msg, sizeof msg), "pipe_write");
    check(r.fb.pipe_copy(&r.fb, oe + 1000, oa + 8, sizeof msg) && !std::memcmp(e + 1000, msg, sizeof msg), "pipe_copy");
    check(r.fb.pipe_copy(&r.fb, 4096, oa + 8, sizeof msg) && !std::memcmp(r.display.data() + 4096, msg, sizeof msg),
          "pipe_copy to display memory");
    // The model reads what the CPU wrote at the GPU address of the offset
    check(r.g.mem.rd32(gpu_addr(oa + 8)) == 0x61766976u && r.g.mem.rd32(gpu_addr(4096)) == 0x61766976u,
          "GPU addresses of offsets");
    r.fb.hw_sys_give(&r.fb, ob);
    uint8_t* b2 = nullptr;
    const uint64_t ob2 = r.take(4096, b2);
    check(ob2 >= kDisplayBytes && r.fb.hw_sys_cpu(&r.fb, ob2, 4096) == b2, "sys BO after a give");
    const uint64_t f0 = r.fb.hw_fence(&r.fb);
    uint8_t* cpu = nullptr;
    fb::ColorSurf cs;
    cs.fmt = F::kB8G8R8A8Unorm, cs.width = 16, cs.height = 16, cs.use = abi::kTexUseTarget;
    check(r.fb.color_layout(&r.fb, cs), "layout");
    cs.vram_off = r.take(cs.bytes, cpu);
    P::State st;
    st.color[0].mem = {cs.vram_off, cs.bytes}, st.color[0].fmt = cs.fmt, st.color[0].width = 16, st.color[0].height = 16;
    st.color[0].tiling = cs.tiling, st.color[0].pitch = cs.pitch, st.ncolor = 1;
    P::Clear cl;
    cl.mask = abi::kPipeClearColor;
    check(r.fb.pipe_clear(&r.fb, st, cl), "clear");
    const uint64_t f1 = r.fb.hw_fence(&r.fb);
    check(f1 > f0 && r.fb.hw_fence_passed(&r.fb, f1), "fence of a clear", f0, f1);
    fb::GpuWork w;
    check(r.fb.hw_work(&r.fb, 0, w) && w.done == f1 && w.last == f1 && !r.fb.hw_work(&r.fb, 1, w), "work counters");
    r.errors(c.name);
}

uint32_t px_read(const uint8_t* p, uint32_t cpp) { return cpp == 2 ? uint32_t{p[0]} | p[1] << 8 : p[0] | p[1] << 8 | p[2] << 16 | uint32_t{p[3]} << 24; }

// The clear colour in the format's memory bits
uint32_t expect_color(F f, const float* c) {
    auto u = [](float v, uint32_t m) { return static_cast<uint32_t>(v * static_cast<float>(m) + 0.5f); };
    switch (f) {
    case F::kB8G8R8A8Unorm: return u(c[3], 255) << 24 | u(c[0], 255) << 16 | u(c[1], 255) << 8 | u(c[2], 255);
    case F::kR8G8B8A8Unorm: return u(c[3], 255) << 24 | u(c[2], 255) << 16 | u(c[1], 255) << 8 | u(c[0], 255);
    case F::kB5G6R5Unorm: return u(c[0], 31) << 11 | u(c[1], 63) << 5 | u(c[2], 31);
    case F::kB4G4R4A4Unorm: return u(c[3], 15) << 12 | u(c[0], 15) << 8 | u(c[1], 15) << 4 | u(c[2], 15);
    default: return u(c[3], 1) << 15 | u(c[0], 31) << 10 | u(c[1], 31) << 5 | u(c[2], 31);
    }
}

struct ColorBo {
    fb::ColorSurf cs;
    uint8_t* cpu = nullptr;
    uint32_t cpp = 4;
    P::Surface surf() const {
        P::Surface s;
        s.mem = {cs.vram_off, cs.bytes}, s.fmt = cs.fmt, s.width = cs.width, s.height = cs.height;
        s.tiling = cs.tiling, s.pitch = cs.pitch;
        return s;
    }
    std::vector<uint8_t> read(Rig& r) const {
        std::vector<uint8_t> v(size_t{cs.width} * cs.height * cpp);
        check(r.fb.color_read(&r.fb, cs, {0, 0, cs.width, cs.height}, v.data(), cs.width * cpp), "color_read");
        return v;
    }
};

ColorBo color_bo(Rig& r, F fmt, uint32_t w, uint32_t h) {
    ColorBo b;
    b.cs.fmt = fmt, b.cs.width = w, b.cs.height = h, b.cs.use = abi::kTexUseTarget;
    check(r.fb.color_layout(&r.fb, b.cs) && (b.cs.tiling & ~0xffu) == kTilingTag, "colour layout");
    b.cs.vram_off = r.take(b.cs.bytes, b.cpu);
    b.cpp = fmt == F::kB8G8R8A8Unorm || fmt == F::kR8G8B8A8Unorm ? 4 : 2;
    return b;
}

// The model's own pixel addressing of the layout
gcm::Layout model_layout(const Rig& r, const ColorBo& b, const Target& t) {
    gcm::Layout l;
    l.tiled = tiled(t.s.tiling), l.super = super(t.s.tiling), l.multi = multi(t.s.tiling);
    l.stride = t.s.stride, l.cpp = b.cpp;
    l.base0 = t.gpu, l.base1 = t.gpu1;
    (void)r;
    return l;
}

void test_color(const Chip& c, F fmt, std::mt19937& rng) {
    Rig r(c);
    const uint32_t w = 100, h = 60;
    ColorBo b = color_bo(r, fmt, w, h);
    Target t;
    check(target_of(b.surf(), false, t), "target of the BO");
    check(t.s.tiling == target_tiling(r.d) && b.cs.pitch == t.s.stride, "native layout", static_cast<uint32_t>(t.s.tiling));
    check(c.fast_clear == (t.ts != 0), "tile status where the core clears fast");
    // CPU writes through a view, the model finds the pixels at its own addresses
    std::vector<uint8_t> pat(size_t{w} * h * b.cpp);
    for (uint8_t& v : pat) v = static_cast<uint8_t>(rng());
    fb::CpuRows rows;
    check(r.fb.color_cpu_begin(&r.fb, b.cs, {0, 0, w, h}, false, rows) && rows.pitch == w * b.cpp, "CPU view");
    for (uint32_t y = 0; y < h; ++y) std::memcpy(rows.at + size_t{y} * rows.pitch, &pat[size_t{y} * w * b.cpp], w * b.cpp);
    r.fb.color_cpu_end(&r.fb, b.cs, {0, 0, w, h}, true);
    const gcm::Layout ml = model_layout(r, b, t);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t px[4];
            r.g.vrd(ml.addr(x, y), px, b.cpp);
            bad += std::memcmp(px, &pat[(size_t{y} * w + x) * b.cpp], b.cpp) != 0;
        }
    check(!bad, "CPU writes land at the model's pixel addresses", bad);
    check(b.read(r) == pat, "read back");
    // A sub-rectangle through a view that keeps the old pixels
    check(r.fb.color_cpu_begin(&r.fb, b.cs, {13, 7, 21, 9}, true, rows), "partial view");
    check(!std::memcmp(rows.at, &pat[(size_t{7} * w + 13) * b.cpp], 21 * b.cpp), "view keeps the pixels");
    std::memset(rows.at + rows.pitch * 3, 0x5a, 21 * b.cpp);
    r.fb.color_cpu_end(&r.fb, b.cs, {13, 7, 21, 9}, true);
    std::memset(&pat[(size_t{10} * w + 13) * b.cpp], 0x5a, 21 * b.cpp);
    check(b.read(r) == pat, "partial write back");

    // Full clear: tile status where there is one, then the CPU sees the colour everywhere
    P::State st;
    st.color[0] = b.surf(), st.ncolor = 1;
    P::Clear cl;
    cl.mask = abi::kPipeClearColor;
    const float col[4] = {0.2f, 0.4f, 0.6f, 1.0f};
    std::memcpy(cl.color, col, sizeof col);
    check(r.fb.pipe_clear(&r.fb, st, cl), "full clear");
    r.fb.hw_flush(&r.fb);
    if (t.ts) {
        check(ts_meta(t)->dirty == 1, "fast clear marks the tile status");
        check(r.g.mem.rd32(t.ts) == r.d.id.ts_clear_value() && r.g.mem.rd32(t.ts + t.s.ts_size - 4) == r.d.id.ts_clear_value(),
              "tile status cleared", r.g.mem.rd32(t.ts));
        uint8_t px[4];
        r.g.vrd(ml.addr(50, 30), px, b.cpp);
        check(!std::memcmp(px, &pat[(size_t{30} * w + 50) * b.cpp], b.cpp), "fast clear leaves the pixels");
    }
    const uint32_t want = expect_color(fmt, col);
    auto all = [&](const std::vector<uint8_t>& v, auto f) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < w * h; ++i) n += px_read(&v[size_t{i} * b.cpp], b.cpp) != f(i);
        return n;
    };
    std::vector<uint8_t> got = b.read(r);
    check(!all(got, [&](uint32_t) { return want; }), "cleared colour", want, px_read(got.data(), b.cpp));
    if (t.ts) check(ts_meta(t)->dirty == 0, "CPU access resolves the tile status");

    // Component masks: byte lanes of 32-bit targets, declined on 16-bit ones
    st.blend[0].color_mask = 0x9; // red, alpha
    const float col2[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    std::memcpy(cl.color, col2, sizeof col2);
    if (b.cpp == 4) {
        check(r.fb.pipe_clear(&r.fb, st, cl), "masked clear");
        const uint32_t rmask = fmt == F::kB8G8R8A8Unorm ? 0x00ff0000u : 0xffu, keep = ~(rmask | 0xff000000u);
        got = b.read(r);
        check(!all(got, [&](uint32_t) { return (want & keep) | rmask; }), "masked clear keeps green and blue",
              px_read(got.data(), 4));
        // Fast clear again, then a masked clear after it resolves the tile status first
        st.blend[0].color_mask = 0xf;
        std::memcpy(cl.color, col, sizeof col);
        check(r.fb.pipe_clear(&r.fb, st, cl), "full clear again");
        st.blend[0].color_mask = 0x9;
        std::memcpy(cl.color, col2, sizeof col2);
        check(r.fb.pipe_clear(&r.fb, st, cl), "masked clear after a fast clear");
        got = b.read(r);
        check(!all(got, [&](uint32_t) { return (want & keep) | rmask; }), "masked clear over a fast clear");
    } else {
        r.fb.pipe_reason = nullptr;
        check(!r.fb.pipe_clear(&r.fb, st, cl) && r.fb.pipe_reason, "masked clear of 16 bits declined");
    }
    st.blend[0].color_mask = 0xf;
    st.scissor_en = true, st.scissor = {0, 0, w, h - 1};
    r.fb.pipe_reason = nullptr;
    check(!r.fb.pipe_clear(&r.fb, st, cl) && r.fb.pipe_reason, "scissored clear declined");
    st.scissor = {0, 0, w + 20, h};
    check(r.fb.pipe_clear(&r.fb, st, cl), "scissor beyond the target");
    r.errors(c.name);
}

P::Texture zs_tex(F fmt, uint32_t w, uint32_t h, uint64_t off, uint64_t bytes) {
    P::Texture t;
    t.fmt = fmt, t.width = w, t.height = h, t.driver_zs = true, t.mem = {off, bytes};
    return t;
}

void test_depth(const Chip& c, F fmt) {
    Rig r(c);
    const uint32_t w = 70, h = 33;
    check(!r.fb.pipe_zs_size(&r.fb, F::kZ32Float, w, h, w * 4), "no driver layout of Z32F");
    const uint64_t bytes = r.fb.pipe_zs_size(&r.fb, fmt, w, h, w * 4);
    check(bytes >= uint64_t{w} * h * 2, "depth layout", bytes);
    uint8_t* cpu = nullptr;
    const uint64_t off = r.take(bytes, cpu);
    const P::Texture tex = zs_tex(fmt, w, h, off, bytes);
    const bool d24 = fmt == F::kZ24UnormS8Uint;
    const uint32_t cpp = d24 ? 4 : 2;
    std::vector<uint8_t> pat(size_t{w} * h * cpp), back(pat.size());
    for (size_t i = 0; i < pat.size(); ++i) pat[i] = static_cast<uint8_t>(i * 7 + 3);
    check(r.fb.pipe_tex_write(&r.fb, tex, 0, 0, 0, 0, w, h, pat.data()), "depth write");
    check(r.fb.pipe_tex_read(&r.fb, tex, 0, 0, 0, 0, w, h, back.data()) && back == pat, "depth read back");
    P::Surface zs;
    zs.mem = tex.mem, zs.fmt = fmt, zs.width = w, zs.height = h, zs.driver_zs = true;
    Target t;
    check(target_of(zs, true, t), "depth target");
    // Memory holds the PE's D24S8: depth in bits 8-31, stencil in 0-7
    gcm::Layout l;
    l.tiled = true, l.super = super(t.s.tiling), l.multi = multi(t.s.tiling), l.stride = t.s.stride, l.cpp = cpp;
    l.base0 = t.gpu, l.base1 = t.gpu1;
    uint32_t v = 0, abi_v = 0;
    std::memcpy(&abi_v, &pat[(size_t{5} * w + 9) * cpp], cpp);
    r.g.vrd(l.addr(9, 5), reinterpret_cast<uint8_t*>(&v), cpp);
    check(v == (d24 ? (abi_v << 8 | abi_v >> 24) : abi_v), "PE depth word", v, abi_v);

    P::State st;
    st.zs = zs;
    st.ds.depth_write = true;
    P::Clear cl;
    cl.mask = abi::kPipeClearDepth | abi::kPipeClearStencil, cl.depth = 0.25f, cl.stencil = 0x3c;
    check(r.fb.pipe_clear(&r.fb, st, cl), "depth and stencil clear");
    const uint32_t dv = d24 ? static_cast<uint32_t>(0.25f * 0xffffff + 0.5f) : static_cast<uint32_t>(0.25f * 0xffff + 0.5f);
    auto all = [&](auto f) {
        check(r.fb.pipe_tex_read(&r.fb, tex, 0, 0, 0, 0, w, h, back.data()), "depth read");
        uint32_t n = 0;
        for (uint32_t i = 0; i < w * h; ++i) {
            uint32_t x = 0;
            std::memcpy(&x, &back[size_t{i} * cpp], cpp);
            if (x != f(i) && !n++) std::printf("  pixel %u: 0x%x, want 0x%x\n", i, x, f(i));
        }
        return n;
    };
    const uint32_t full = d24 ? dv | 0x3cu << 24 : dv;
    check(!all([&](uint32_t) { return full; }), "cleared depth and stencil");
    if (!d24) return r.errors(c.name);
    // Depth only keeps the stencil, stencil only keeps the depth
    cl.mask = abi::kPipeClearDepth, cl.depth = 1.0f;
    check(r.fb.pipe_clear(&r.fb, st, cl), "depth clear");
    check(!all([&](uint32_t) { return 0xffffffu | 0x3cu << 24; }), "depth clear keeps the stencil");
    cl.mask = abi::kPipeClearStencil, cl.stencil = 0x81;
    check(r.fb.pipe_clear(&r.fb, st, cl), "stencil clear");
    check(!all([&](uint32_t) { return 0xffffffu | 0x81u << 24; }), "stencil clear keeps the depth");
    st.ds.depth_write = false;
    cl.mask = abi::kPipeClearDepth | abi::kPipeClearStencil, cl.depth = 0.0f, cl.stencil = 2;
    check(r.fb.pipe_clear(&r.fb, st, cl), "clear with depth writes off");
    check(!all([&](uint32_t) { return 0xffffffu | 2u << 24; }), "depth write mask applies");
    st.ds.front.writemask = 0x0f;
    r.fb.pipe_reason = nullptr;
    check(!r.fb.pipe_clear(&r.fb, st, cl) && r.fb.pipe_reason, "partial stencil mask declined");
    r.errors(c.name);
}

// Whole-surface copies of tiled BOs to linear rows (presentation) and fills through the RS
void test_2d(const Chip& c) {
    Rig r(c);
    const uint32_t w = 64, h = 128; // the padded height of every layout
    ColorBo b = color_bo(r, F::kB8G8R8A8Unorm, w, h);
    P::State st;
    st.color[0] = b.surf(), st.ncolor = 1;
    P::Clear cl;
    cl.mask = abi::kPipeClearColor;
    cl.color[0] = 1.0f, cl.color[3] = 1.0f;
    check(r.fb.pipe_clear(&r.fb, st, cl), "clear before the copy");
    fb::ColorSurf lin;
    lin.vram_off = 0x10000, lin.fmt = b.cs.fmt, lin.width = w, lin.height = h, lin.pitch = w * 4 + 64, lin.bytes = lin.pitch * h;
    fb::ColorOp op;
    op.kind = fb::ColorOpKind::kCopy, op.dst = &lin, op.src = &b.cs, op.w = w, op.h = h, op.bytes = 4;
    check(r.fb.color_2d(&r.fb, op), "RS copy to linear display memory");
    r.fb.hw_wait_idle(&r.fb);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t v;
            std::memcpy(&v, r.display.data() + lin.vram_off + y * lin.pitch + x * 4, 4);
            bad += v != 0xffff0000u;
        }
    check(!bad, "copy through the tile status", bad);
    op.kind = fb::ColorOpKind::kFill, op.src = nullptr, op.dst = &b.cs, op.pixel = 0x12345678u;
    check(r.fb.color_2d(&r.fb, op), "RS fill");
    std::vector<uint8_t> got = b.read(r);
    bad = 0;
    for (uint32_t i = 0; i < w * h; ++i) bad += px_read(&got[i * 4], 4) != 0x12345678u;
    check(!bad, "filled", bad);
    // A copy from a CPU-written image
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t v = x | y << 8 | 0xab000000u;
            std::memcpy(&got[(y * w + x) * 4], &v, 4);
        }
    fb::CpuRows rows;
    check(r.fb.color_cpu_begin(&r.fb, b.cs, {0, 0, w, h}, false, rows), "view");
    std::memcpy(rows.at, got.data(), got.size());
    r.fb.color_cpu_end(&r.fb, b.cs, {0, 0, w, h}, true);
    op.kind = fb::ColorOpKind::kCopy, op.dst = &lin, op.src = &b.cs;
    check(r.fb.color_2d(&r.fb, op), "copy");
    r.fb.hw_wait_idle(&r.fb);
    bad = 0;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t v;
            std::memcpy(&v, r.display.data() + lin.vram_off + y * lin.pitch + x * 4, 4);
            bad += v != (x | y << 8 | 0xab000000u);
        }
    check(!bad, "copied picture", bad);
    op.w = 60;
    check(!r.fb.color_2d(&r.fb, op), "unaligned window declined");
    r.errors(c.name);
}

} // namespace

int main() {
    const Chip chips[] = {
        {"GC2000", 0x2000, 0x5108, 2, true, true, false},
        {"GC880", 0x880, 0x5106, 1, false, true, false},
        {"GC3000", 0x3000, 0x5450, 2, true, true, true},
        {"GC600", 0x600, 0x4653, 1, false, false, false},
    };
    std::mt19937 rng(7);
    for (const Chip& c : chips) {
        test_memory(c);
        for (F f : {F::kB8G8R8A8Unorm, F::kR8G8B8A8Unorm, F::kB5G6R5Unorm, F::kB4G4R4A4Unorm, F::kB5G5R5A1Unorm})
            test_color(c, f, rng);
        test_depth(c, F::kZ24UnormS8Uint);
        test_depth(c, F::kZ16Unorm);
        test_2d(c);
    }
    std::printf("vivante-gc pipe: %u checks, %u failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
