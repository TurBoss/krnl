// Host test of the vivante-gc pipe hooks: memory, fences, layouts, clears and CPU views, run on the core model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vivante-gc/test/rig.h"

namespace {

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

// Scratch BOs of copies: none twice in the open batch, the smallest idle one that holds the copy, else a new one
// after the idle ones are freed
void test_scratch(const Chip& c) {
    Rig r(c);
    auto place = [&](uint64_t bytes) {
        Target t;
        t.bytes = bytes;
        check(cmds(kRsWords) && scratch_place(t), "scratch placed", bytes);
        const SysBo* b = sys_find(t.gpu, t.bytes);
        check(b && b->in_batch, "the scratch BO holds the copy, the open batch uses it", bytes);
        return t.off;
    };
    const uint64_t a = place(8192), b = place(8192);
    check(a != b, "no scratch BO twice in one batch");
    r.fb.hw_wait_idle(&r.fb);
    const uint64_t big = place(20000);
    check(g_pipe.scratch.size() == 1, "idle BOs too small freed for a larger copy", g_pipe.scratch.size());
    r.fb.hw_wait_idle(&r.fb);
    const uint64_t c1 = place(4096), c2 = place(4096);
    check(c1 == big && c2 != big, "an idle BO reused, a busy one not");
    r.fb.hw_wait_idle(&r.fb);
    check(place(4096) == c2, "the smallest idle BO");
    // the GPU behind the submit that used it
    r.fb.hw_flush(&r.fb);
    r.d.done_seq = r.d.next_seq - 2;
    check(place(4096) == big, "no BO of a submit the GPU has not passed");
    r.d.done_seq = r.d.next_seq - 1;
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
        test_scratch(c);
        for (F f : {F::kB8G8R8A8Unorm, F::kR8G8B8A8Unorm, F::kB5G6R5Unorm, F::kB4G4R4A4Unorm, F::kB5G5R5A1Unorm})
            test_color(c, f, rng);
        test_depth(c, F::kZ24UnormS8Uint);
        test_depth(c, F::kZ16Unorm);
        test_2d(c);
    }
    std::printf("vivante-gc pipe: %u checks, %u failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
