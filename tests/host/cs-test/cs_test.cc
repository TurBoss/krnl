// Host test: compute shaders from SPIR-V through the IR, run by the software pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/spirv.h"
#include "core/util/sw_pipe.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace gpu;
using namespace gpu::shader;
using abi::PipeFmt;

#include "cs_blobs.inc"

static int fails, checks;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                                                         \
            ++fails;                                                                                                   \
        }                                                                                                              \
    } while (0)

static pipe::Mem mem(const void* p, size_t n) { return {reinterpret_cast<uint64_t>(p), n}; }

struct Kernel {
    Module m;
    SpirvReflection r;
    pipe::State st;
    std::vector<uint32_t> sizes; // hidden storage buffer sizes cbuf
    bool ok = false;

    Kernel(const unsigned char* spv, unsigned len, const SpecEntry* spec = nullptr, uint32_t nspec = 0, const void* sd = nullptr,
           size_t ss = 0) {
        std::vector<uint32_t> w(len / 4);
        memcpy(w.data(), spv, len);
        SpirvOptions o;
        o.stage = Stage::kCompute, o.spec = spec, o.spec_count = nspec, o.spec_data = sd, o.spec_size = ss;
        SpirvError e;
        ok = spirv_to_ir(w.data(), w.size(), o, m, &r, &e);
        if (!ok) printf("translate: %s (word %u op %u)\n", e.msg, e.word, e.opcode);
        const char* ve = nullptr;
        if (ok && !validate(m, &ve)) printf("validate: %s\n", ve), ok = false;
        st.cs_ir = &m;
    }
    void sbuf(uint32_t binding, void* p, size_t n) {
        for (const SbufBinding& b : r.sbufs)
            if (b.binding == binding) {
                st.sbuf[b.unit] = mem(p, n);
                if (b.size_offset != kNoBinding) {
                    if (sizes.size() <= b.size_offset / 4) sizes.resize(b.size_offset / 4 + 4);
                    sizes[b.size_offset / 4] = static_cast<uint32_t>(n);
                }
            }
    }
    void image(uint32_t binding, void* p, PipeFmt f, uint32_t w, uint32_t h, uint32_t layers = 1) {
        pipe::Texture t;
        t.mem = mem(p, size_t{w} * h * layers * pipe::fmt_info(f).bytes), t.fmt = f, t.width = w, t.height = h;
        t.depth = layers, t.target = layers > 1 ? abi::PipeTexTarget::k2DArray : abi::PipeTexTarget::k2D;
        for (const ImageBinding& b : r.images)
            if (b.binding == binding) {
                st.img[b.unit].tex = t;
                if (b.size_offset != kNoBinding) {
                    if (sizes.size() < b.size_offset / 4 + 4) sizes.resize(b.size_offset / 4 + 4);
                    sizes[b.size_offset / 4] = w, sizes[b.size_offset / 4 + 1] = h, sizes[b.size_offset / 4 + 2] = layers;
                }
            }
        for (const TexBinding& b : r.textures)
            if (b.image_binding == binding) {
                st.tex[2][b.unit].tex = t;
                st.tex[2][b.unit].samp.min = st.tex[2][b.unit].samp.mag = abi::PipeFilter::kNearest;
            }
    }
    void push(const void* p, uint32_t n) { st.cb[2][0].cpu = static_cast<const uint8_t*>(p), st.cb[2][0].bytes = n; }
    bool run(uint32_t x, uint32_t y = 1, uint32_t z = 1, const pipe::Mem* ind = nullptr) {
        if (r.sizes_cbuf) {
            st.cb[2][r.sizes_cbuf].cpu = reinterpret_cast<const uint8_t*>(sizes.data());
            st.cb[2][r.sizes_cbuf].bytes = static_cast<uint32_t>(sizes.size() * 4);
        }
        pipe::Dispatch d;
        d.groups[0] = x, d.groups[1] = y, d.groups[2] = z;
        if (ind) d.indirect = *ind;
        return ok && sw::sw_pipe_dispatch(nullptr, ~0ull, st, d);
    }
};

static void test_ssbo() {
    Kernel k(spv_ssbo, spv_ssbo_len);
    CHECK(k.ok);
    CHECK(k.r.local_size[0] == 64 && k.r.sbufs.size() == 2);
    std::vector<uint32_t> in(200), out(1 + 256, 0xdeadbeef);
    for (uint32_t i = 0; i < in.size(); ++i) in[i] = i * 3;
    const uint32_t add = 5;
    k.sbuf(0, in.data(), in.size() * 4), k.sbuf(1, out.data(), out.size() * 4), k.push(&add, 4);
    CHECK(k.run(4));
    CHECK(out[0] == 200);
    bool good = true;
    for (uint32_t i = 0; i < 256; ++i) good &= out[1 + i] == (i < 200 ? i * 6 + 5 : 0xdeadbeef);
    CHECK(good);
}

static void test_reduce() {
    Kernel k(spv_reduce, spv_reduce_len);
    CHECK(k.ok && k.r.shared_bytes == 512);
    std::vector<float> v(128 * 3), sum(3, -1.0f);
    for (uint32_t i = 0; i < v.size(); ++i) v[i] = float(i % 17);
    k.sbuf(0, v.data(), v.size() * 4), k.sbuf(1, sum.data(), sum.size() * 4);
    CHECK(k.run(3));
    for (uint32_t g = 0; g < 3; ++g) {
        float e = 0;
        for (uint32_t i = 0; i < 128; ++i) e += v[g * 128 + i];
        CHECK(sum[g] == e);
    }
}

static void test_atomics() {
    Kernel k(spv_atomics, spv_atomics_len);
    CHECK(k.ok);
    struct C {
        uint32_t count;
        int32_t mn, mx;
        uint32_t orv, andv, xorv, swaps, xchg, grp[6];
    } c = {0, 1000, -1000, 0, ~0u, 0, 0, 0, {}};
    k.sbuf(0, &c, sizeof(c));
    CHECK(k.run(3, 2));
    // 192 invocations, ids 0..191 (x 0..23 per row of 32, y 0..7)
    uint32_t n = 0, x = 0, orv = 0, andv = ~0u;
    int mn = 1000, mx = -1000;
    for (uint32_t y = 0; y < 8; ++y)
        for (uint32_t xx = 0; xx < 24; ++xx) {
            const int id = int(y * 32 + xx);
            ++n, x ^= uint32_t(id), orv |= 1u << (id & 31), andv &= ~(1u << (id & 15));
            mn = std::min(mn, 100 - id), mx = std::max(mx, id - 7);
        }
    CHECK(c.count == n && c.mn == mn && c.mx == mx && c.orv == orv && c.andv == andv && c.xorv == x);
    CHECK(c.swaps != 0 && c.xchg == 77);
    for (uint32_t g = 0; g < 6; ++g) CHECK(c.grp[g] == 64); // invocation 0 adds 0 before the 32 * 2
}

static void test_image() {
    Kernel k(spv_image, spv_image_len);
    CHECK(k.ok && k.r.images.size() == 4);
    const uint32_t w = 8, h = 4;
    std::vector<uint8_t> src(w * h * 4);
    for (uint32_t i = 0; i < w * h; ++i) src[i * 4] = uint8_t(i * 8), src[i * 4 + 1] = 0, src[i * 4 + 2] = 255, src[i * 4 + 3] = 255;
    std::vector<float> lum(w * h, -1);
    std::vector<uint32_t> hist(4 * 1, 0), arr(w * h * 2 * 4, 0);
    k.image(0, src.data(), PipeFmt::kR8G8B8A8Unorm, w, h);
    k.image(1, lum.data(), PipeFmt::kR32Float, w, h);
    k.image(2, hist.data(), PipeFmt::kR32Uint, 4, 1);
    k.image(3, arr.data(), PipeFmt::kR32G32B32A32Uint, w, h, 2);
    CHECK(k.run(2, 1));
    uint32_t eh[4] = {};
    bool good = true;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t i = y * w + x;
            const float r = src[i * 4] / 255.0f;
            good &= std::fabs(lum[i] - (r + 1.0f)) < 1e-6f;
            ++eh[int(r * 3.0f + 0.5f)];
            const uint32_t* a = &arr[(w * h + i) * 4];
            good &= a[0] == x && a[1] == y && a[2] == (y % 4) * 4 + x % 4 && a[3] == 9;
        }
    CHECK(good);
    for (int i = 0; i < 4; ++i) CHECK(hist[i] == eh[i]);
    CHECK(arr[0] == w && arr[1] == h);
}

static void test_layout() {
    const uint32_t lx = 16;
    const SpecEntry se = {3, 0, 4};
    Kernel k(spv_layout, spv_layout_len, &se, 1, &lx, 4);
    CHECK(k.ok && k.r.local_size[0] == 16 && k.r.shared_bytes == 16 * 16);
    // std430: S = vec3 a (0), float b (12), mat2 m (16, 8-byte columns) -> 32 bytes; r at 128 (row major, 16-byte
    // rows) -> 48 bytes; t at 176, stride 16
    std::vector<float> b(44 + 16 * 4, 0.0f);
    for (uint32_t i = 0; i < 4; ++i) {
        float* s = &b[i * 8];
        s[0] = 1 + i, s[1] = 2, s[2] = 3, s[4] = 1, s[5] = 2, s[6] = 3, s[7] = 4;
    }
    for (uint32_t i = 0; i < 12; ++i) b[32 + i] = float(i);
    k.sbuf(0, b.data(), b.size() * 4);
    CHECK(k.run(1));
    bool good = true;
    for (uint32_t i = 0; i < 4; ++i) {
        const float* s = &b[i * 8];
        good &= s[0] == 2 * (1 + i) && s[1] == 4 && s[2] == 6 && s[3] == 16 && s[4] == 2 && s[7] == 8;
    }
    CHECK(good);
    // transpose of the row-major matrix plus identity, stored row major again: element (row, col)
    for (uint32_t r = 0; r < 3; ++r)
        for (uint32_t c = 0; c < 3; ++c) CHECK(b[32 + r * 4 + c] == float(c * 4 + r) + (r == c ? 1.0f : 0.0f));
    good = true;
    for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t j = (i + 1) % 16;
        const float* t = &b[44 + i * 4];
        good &= t[0] == float(j + 10 * j) && t[1] == float(2 * j + 10 * j) && t[2] == float(3 * j + 10 * j);
    }
    CHECK(good);
}

static void test_indirect() {
    Kernel k(spv_indirect, spv_indirect_len);
    CHECK(k.ok);
    std::vector<uint32_t> o(2 * 3 * 1 * 8 * 4, 0);
    const uint32_t ind[4] = {0, 2, 3, 1};
    k.sbuf(0, o.data(), o.size() * 4);
    const pipe::Mem im = mem(ind + 1, 12);
    CHECK(k.run(0, 0, 0, &im));
    bool good = true;
    for (uint32_t g = 0; g < 6; ++g)
        for (uint32_t l = 0; l < 8; ++l) {
            const uint32_t* v = &o[(g * 8 + l) * 4];
            good &= v[0] == (g % 2) * 2 + l % 2 && v[1] == (g / 2) * 2 + (l / 2) % 2 && v[2] == l / 4 && v[3] == 6;
        }
    CHECK(good);
}

int main() {
    test_ssbo();
    test_reduce();
    test_atomics();
    test_image();
    test_layout();
    test_indirect();
    if (fails) printf("CS TEST FAILED (%d of %d)\n", fails, checks);
    else printf("CS TEST PASS (%d checks)\n", checks);
    return fails != 0;
}
