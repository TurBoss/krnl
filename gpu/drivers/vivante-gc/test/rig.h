// Host test rig of the vivante-gc driver: the device functions as stubs over the core model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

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
    int halti = -1;
    uint32_t instructions = 256, streams = 1;
    bool npot = true, dxt = false, tex_halign = false, super_tex = false;
    bool wide_line = false, line_loop = false, wideline_emu = false;
    bool seamless = false;
    bool msaa = false, small_msaa = false;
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
        if (c.msaa) d.id.feat[0] |= 1u << 7;
        if (c.small_msaa) d.id.feat[5] |= 1u << 18;
        // Shader cores: SIGN_FLOOR_CEIL, SQRT_TRIG, half floats, 32-bit indices, non-power-of-two, the HALTI levels
        d.id.feat[0] |= 1u << 31, d.id.feat[1] |= 1u << 16 | 1u << 20, d.id.feat[2] |= 1u << 11;
        // Textures: NON_POWER_OF_TWO, DXT_TEXTURE_COMPRESSION, TEXTURE_HALIGN, SUPERTILED_TEXTURE
        if (c.npot) d.id.feat[2] |= 1u << 21;
        if (c.dxt) d.id.feat[0] |= 1u << 3;
        if (c.tex_halign) d.id.feat[2] |= 1u << 20;
        if (c.super_tex) d.id.feat[3] |= 1u << 3;
        if (c.wide_line) d.id.feat[2] |= 1u << 29;
        if (c.line_loop) d.id.feat[3] |= 1u << 0;
        if (c.wideline_emu) d.id.feat[11] |= 1u << 31;
        if (c.seamless) d.id.feat[3] |= 1u << 2;
        if (c.halti >= 0) d.id.feat[2] |= 1u << 23;
        if (c.halti >= 1) d.id.feat[3] |= 1u << 11;
        if (c.halti >= 2) d.id.feat[5] |= 1u << 16;
        d.id.register_max = 64, d.id.num_constants = 168, d.id.instruction_count = c.instructions;
        d.id.varyings_count = c.halti >= 0 ? 12 : 8, d.id.stream_count = c.streams;
        g.pixel_pipes = c.pipes, g.single_buffer = c.single, g.ts_bits = d.id.ts_bits_per_tile();
        g.core.halti = c.halti, g.core.streams = c.streams, g.core.instructions = c.instructions;
        g.core.pipe_addr = c.pipes > 1;
        g.core.npot = c.npot, g.core.dxt = c.dxt, g.core.tex_halign = c.tex_halign, g.core.super_tex = c.super_tex;
        g.core.wide_line = c.wide_line && !c.wideline_emu, g.core.line_loop = c.line_loop;
        g.core.seamless = c.seamless, g.core.rts = c.halti >= 2 ? 8 : c.halti >= 0 ? 4 : 1;
        g.core.ps_units = c.halti >= 1 ? 16 : 8, g.core.vs_units = c.halti >= 1 ? 16 : 4;
        g.core.vs_unit_base = c.halti >= 1 ? 16 : 8;
        g.core.sh.halti = c.halti, g.core.sh.sign_floor_ceil = g.core.sh.sqrt_trig = true;
        g.core.sh.temps = 64, g.core.sh.uniforms = 168;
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

} // namespace
