// Fixed-function rig scenes on a programmable driver: the draw_tris gpusrv::pipe_fixed_tris calls goes through the
// driver's pipe_shader_create/pipe_draw with the GLSL soft_card.h draws the reference with, as GL 1.x state on the GPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "gpu-srv/test/soft_card.h"
#include <functional>

namespace pipe_tris {

namespace P = gpu::pipe;

struct Target {
    fb::FbDev* dev = nullptr;
    uint8_t* vram = nullptr;        // CPU view of VRAM offset 0
    uint64_t vtx_at = 0, vtx_bytes = 0; // VRAM the vertices of a draw go to
    std::function<void()> idle;     // the GPU has finished reading the vertices of earlier draws
    uint64_t heap_at = 0, heap_bytes = 0; // VRAM of FbDev::vram_take (programs), as gpu-srv gives it
};
inline Target g_target;
inline std::map<uint64_t, uint64_t> g_free; // offset, bytes

inline bool vram_take(fb::FbDev*, uint64_t bytes, uint64_t align, uint64_t& off) {
    for (auto it = g_free.begin(); it != g_free.end(); ++it) {
        const uint64_t at = (it->first + align - 1) & ~(align - 1), end = it->first + it->second;
        if (at + bytes > end) continue;
        const uint64_t start = it->first;
        g_free.erase(it);
        if (at > start) g_free[start] = at - start;
        if (end > at + bytes) g_free[at + bytes] = end - at - bytes;
        return off = at, true;
    }
    return false;
}

inline void vram_give(fb::FbDev*, uint64_t off, uint64_t bytes) {
    auto it = g_free.emplace(off, bytes).first;
    auto next = std::next(it);
    if (next != g_free.end() && off + bytes == next->first) it->second += next->second, g_free.erase(next);
    if (it != g_free.begin()) {
        auto prev = std::prev(it);
        if (prev->first + prev->second == it->first) prev->second += it->second, g_free.erase(it);
    }
}

struct Program {
    std::unique_ptr<soft::Prog> prog;
    P::Shader* sh[2] = {};
};

inline std::map<std::string, Program>& cache() {
    static std::map<std::string, Program> c;
    return c;
}

inline void forget() {
    fb::FbDev* d = g_target.dev;
    for (auto& e : cache())
        for (P::Shader* s : e.second.sh)
            if (s && d && d->pipe_shader_destroy) d->pipe_shader_destroy(d, s);
    cache().clear();
}

inline bool draw(fb::FbDev* dev, const P::State& st, const fb::tnl::Batch& b);

// A new card: its draw_tris goes through its pipe, earlier cards' shaders are gone with them
inline void attach(const Target& t) {
    g_target = t;
    cache().clear();
    g_free.clear();
    if (t.heap_bytes) g_free[t.heap_at] = t.heap_bytes;
    t.dev->vram_take = vram_take, t.dev->vram_give = vram_give, t.dev->draw_tris = draw;
}

// FbDev::draw_tris of the rig: the batch as a triangle list of vertex_glsl() and fragment_glsl() programs
inline bool draw(fb::FbDev* dev, const P::State& st, const fb::tnl::Batch& b) {
    const uint32_t used = fb::tnl::tex_units(st);
    abi::PipeTexTarget targets[soft::kUnits];
    for (uint32_t u = 0; u < soft::kUnits; ++u) targets[u] = st.tex[1][u].tex.target;
    const std::string fs = soft::fragment_glsl(*st.ff, used, targets);
    if (cache().size() > 64 && !cache().count(fs)) forget();
    Program& e = cache()[fs];
    if (!e.prog) {
        e.prog = soft::build(soft::vertex_glsl(), fs);
        e.sh[0] = dev->pipe_shader_create(dev, e.prog->p.vs), e.sh[1] = dev->pipe_shader_create(dev, e.prog->p.fs);
    }
    if (!e.sh[0] || !e.sh[1]) return false;
    std::vector<float> data;
    soft::pack_vertices(b, data);
    const uint64_t bytes = data.size() * 4;
    if (bytes > g_target.vtx_bytes) return false;
    if (g_target.idle) g_target.idle();
    memcpy(g_target.vram + g_target.vtx_at, data.data(), bytes);
    auto s = std::make_unique<P::State>(st);
    soft::pass_state(*s, b);
    s->vs = e.sh[0], s->fs = e.sh[1], s->vs_ir = &e.prog->p.vs, s->fs_ir = &e.prog->p.fs;
    s->vb[0].mem = {g_target.vtx_at, bytes};
    for (uint32_t u = 0; u < soft::kUnits; ++u) s->tex[1][u] = {};
    for (uint32_t u = 0; u < soft::kUnits; ++u)
        if (e.prog->unit[u] >= 0) s->tex[1][e.prog->unit[u]] = st.tex[1][u];
    s->sync_gens();
    P::Draw d;
    d.prim = abi::PipePrim::kTriangles, d.first = 0, d.count = b.verts, d.instances = 1;
    return dev->pipe_draw(dev, *s, d);
}

} // namespace pipe_tris
