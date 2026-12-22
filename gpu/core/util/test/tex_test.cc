// Host test of the software texture units: threads sampling one stage at once
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/util/sw_tex.h"
#include "core/shader/interp.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
void* realloc(void* p, size_t n) { return ::realloc(p, n); }
} // namespace usr

using namespace gpu;
namespace ip = gpu::shader::interp;

namespace {

constexpr uint32_t kW = 8, kH = 8, kThreads = 4, kRounds = 300;
int g_fail = 0, g_checks = 0;
uint8_t g_vram[kW * kH * 4];
pipe::TexBinding g_binds[pipe::kMaxUnits];
sw::TexStage* g_stage;
pthread_barrier_t g_start, g_done;

uint32_t texel(uint32_t x, uint32_t y) { return 0xff000000u | (x * 31) << 16 | (y * 29) << 8 | (x ^ y) * 17; }

float bits_f(uint32_t v) {
    float f;
    memcpy(&f, &v, 4);
    return f;
}
uint32_t f_bits(float f) {
    uint32_t v;
    memcpy(&v, &f, 4);
    return v;
}

// Each thread samples the texel centres of its own row, the first lookup of the round sets the unit up
void* worker(void* arg) {
    const uint32_t row = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg));
    for (uint32_t r = 0; r < kRounds; ++r) {
        pthread_barrier_wait(&g_start);
        ip::Reg c{}, out{};
        for (uint32_t l = 0; l < ip::kLanes; ++l)
            c.v[0][l] = f_bits((static_cast<float>(l) + 0.5f) / kW), c.v[1][l] = f_bits((static_cast<float>(row) + 0.5f) / kH);
        const ip::TexReq q{shader::Op::kTex, 0, shader::TexTarget::k2D, shader::TexRet::kFloat, ip::kAllLanes, false, {&c, nullptr, nullptr}, &out};
        sw::tex_sample(g_stage, q);
        for (uint32_t l = 0; l < ip::kLanes; ++l) {
            const uint32_t t = texel(l, row);
            bool ok = true;
            for (uint32_t k = 0; k < 4; ++k) {
                const uint32_t want = t >> (k == 3 ? 24 : 16 - 8 * k) & 0xff;
                ok = ok && static_cast<uint32_t>(bits_f(out.v[k][l]) * 255.0f + 0.5f) == want;
            }
            if (!ok && __atomic_fetch_add(&g_fail, 1, __ATOMIC_RELAXED) < 10)
                printf("FAIL round %u: texel %u,%u is %g %g %g %g\n", r, l, row, bits_f(out.v[0][l]), bits_f(out.v[1][l]), bits_f(out.v[2][l]), bits_f(out.v[3][l]));
            __atomic_fetch_add(&g_checks, 1, __ATOMIC_RELAXED);
        }
        pthread_barrier_wait(&g_done);
    }
    return nullptr;
}

} // namespace

int main() {
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
            const uint32_t t = texel(x, y);
            uint8_t* p = g_vram + (y * kW + x) * 4;
            p[0] = t >> 16 & 0xff, p[1] = t >> 8 & 0xff, p[2] = t & 0xff, p[3] = t >> 24;
        }
    pipe::Texture& t = g_binds[0].tex;
    t.mem = {0, sizeof(g_vram)}, t.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t.width = kW, t.height = kH;
    g_binds[0].samp.mag = g_binds[0].samp.min = abi::PipeFilter::kNearest, g_binds[0].samp.mip = abi::PipeMipFilter::kNone;
    g_stage = static_cast<sw::TexStage*>(malloc(sizeof(sw::TexStage)));
    pthread_barrier_init(&g_start, nullptr, kThreads + 1), pthread_barrier_init(&g_done, nullptr, kThreads + 1);
    pthread_t th[kThreads];
    for (uint32_t i = 0; i < kThreads; ++i) pthread_create(&th[i], nullptr, worker, reinterpret_cast<void*>(uintptr_t{i}));
    for (uint32_t r = 0; r < kRounds; ++r) {
        sw::tex_stage_init(*g_stage, g_vram, sizeof(g_vram), g_binds); // a new draw
        pthread_barrier_wait(&g_start);
        pthread_barrier_wait(&g_done);
    }
    for (pthread_t& h : th) pthread_join(h, nullptr);
    printf("tex_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail != 0;
}
