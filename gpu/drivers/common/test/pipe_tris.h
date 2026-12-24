// Fixed-function rig scenes on a programmable driver: the draw_tris gpusrv::pipe_fixed_tris calls goes through the
// driver's pipe_shader_create/pipe_draw with the program libGL generates (build_ff_sources) for the state, as GL 1.x on
// the GPU; soft_card.h's GLSL for states libGL has no program for.
// Not covered here, as vertices come after tnl: ff_state_key from GL state and libGL's lighting and texgen vertex
// code; gl_glsl_test covers them on the libGL side
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "gpu-srv/test/soft_card.h"
#include "gl/gl_glsl_int.h"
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
    bool gl = false; // libGL's program: built-in uniforms in its constant buffers
};
inline uint64_t g_gl_draws = 0, g_soft_draws = 0; // batches drawn with libGL's and with soft_card's programs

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

// The FfKey of ff_state_key for GL state that is st on GL_COMBINE units; false if libGL has no program for it.
// Vertices come after tnl: the fog factor is the fog coordinate, GL_LINEAR fog with end 0 and scale -1 keeps it
inline bool ff_key(const P::Fixed& f, uint32_t used, const abi::PipeTexTarget* targets, glint::FfKey& k) {
    using Op = abi::PipeEnvOp;
    using Src = abi::PipeEnvSrc;
    k.reset();
    if (!k.unit.resize(used ? 32u - static_cast<uint32_t>(__builtin_clz(used)) : 0u)) return false;
    auto op = [](uint32_t o) -> GLenum {
        static const GLenum kOps[] = {GL_REPLACE, GL_MODULATE, GL_ADD, GL_ADD_SIGNED, GL_INTERPOLATE, GL_SUBTRACT, GL_DOT3_RGB, GL_DOT3_RGBA};
        return o < static_cast<uint32_t>(Op::kBump) ? kOps[o] : 0u;
    };
    auto src = [](uint32_t v) -> GLenum {
        switch (static_cast<Src>(v)) {
        case Src::kTexture: return GL_TEXTURE;
        case Src::kConstant: return GL_CONSTANT;
        case Src::kPrimary: return GL_PRIMARY_COLOR;
        case Src::kPrevious: return GL_PREVIOUS;
        default: return GL_TEXTURE0 + (v - static_cast<uint32_t>(Src::kTexture0));
        }
    };
    static const GLenum kOperand[] = {GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA};
    for (uint32_t u = 0; u < k.units(); ++u) {
        if (!(used >> u & 1)) continue;
        const abi::PipeTexEnv& e = f.unit[u].env;
        glint::FfUnitKey& x = k.unit[u];
        const auto t = static_cast<uint32_t>(targets[u]);
        x.mode = GL_COMBINE, x.base = GL_RGBA, x.target = t <= static_cast<uint32_t>(abi::PipeTexTarget::kCube) ? t : uint32_t{glint::kTgtRect};
        x.comb_rgb = op(e.op_rgb), x.comb_a = op(e.op_a);
        if (!x.comb_rgb || !x.comb_a) return false;
        x.rgb_scale = static_cast<float>(1u << e.shift_rgb), x.a_scale = static_cast<float>(1u << e.shift_a);
        for (int i = 0; i < 3; ++i) {
            x.src_rgb[i] = src(e.src_rgb[i]), x.src_a[i] = src(e.src_a[i]);
            x.op_rgb[i] = kOperand[e.operand_rgb[i] & 3], x.op_a[i] = kOperand[2 | (e.operand_a[i] & 1)];
        }
    }
    const auto af = static_cast<uint32_t>(f.alpha_func);
    const uint64_t code = af == static_cast<uint32_t>(abi::PipeCompare::kAlways) ? 0u : af + 1u; // ff_alpha_code
    k.state = code << glint::kFfAlphaShift | (P::color_sum(f) ? glint::kFfColorSum : 0u);
    if (f.fog != abi::PipeFog::kOff) k.state |= uint64_t{1} << glint::kFfFogShift | glint::kFfFogCoord;
    return true;
}

// Built-in uniforms of libGL's program as gl_glsl.cc fills them, for vertices after tnl: identity matrices
inline void ff_uniforms(const soft::Prog& pr, const P::Fixed& f, std::vector<uint32_t> (&cb)[2]) {
    const auto& p = pr.p;
    for (uint32_t s = 0; s < 2; ++s) cb[s].assign(p.defaults[s].begin(), p.defaults[s].end());
    for (const auto& u : p.uniforms) {
        const std::string n = p.str(u.name);
        const std::string base = n.substr(0, n.find('['));
        const uint32_t first = n.find('[') == std::string::npos ? 0u : static_cast<uint32_t>(atoi(n.c_str() + n.find('[') + 1));
        for (uint32_t k = 0; k < u.array; ++k) {
            float v[16] = {};
            const uint32_t el = first + k;
            if (u.sampler != gpu::shader::glsl::kNoSlot) continue;
            if (base == "gl_ModelViewProjectionMatrix" || base == "gl_ModelViewMatrix" || base == "gl_TextureMatrix")
                v[0] = v[5] = v[10] = v[15] = 1.0f;
            else if (base == "gl_TextureEnvColor") memcpy(v, f.unit[el].env.constant, 16);
            else if (base == "gl_Fog.color") memcpy(v, f.fog_color, 12), v[3] = 1.0f;
            else if (base == "gl_Fog.end") v[0] = 0.0f;
            else if (base == "gl_Fog.scale") v[0] = -1.0f;
            else if (base == "gl_Fog.density") v[0] = f.fog_density; // not read by GL_LINEAR
            else if (base == "gl_Fog.start") v[0] = f.fog_start;
            else if (base == "ff_alpha_ref") v[0] = f.alpha_ref;
            else printf("pipe_tris: uniform %s of libGL's program not set\n", n.c_str()), abort();
            for (uint32_t s = 0; s < 2; ++s) {
                if (u.offset[s] == gpu::shader::glsl::kNoSlot) continue;
                for (uint32_t c = 0; c < u.cols; ++c)
                    for (uint32_t r = 0; r < u.rows; ++r)
                        memcpy(&cb[s][u.offset[s] + (k * u.cols + c) * u.col_slots() * 4 + r], &v[c * 4 + r], 4);
            }
        }
    }
}

// libGL's program for key, its samplers ff_tex<u> as unit u
inline std::unique_ptr<soft::Prog> ff_build(const glint::FfKey& key) {
    gpu::Vec<char> vs, fs;
    glint::build_ff_sources(key, vs, fs);
    vs.push(0), fs.push(0);
    return soft::build(vs.data(), fs.data(), "ff_tex");
}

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
    glint::FfKey key;
    const bool gl = ff_key(*st.ff, used, targets, key);
    std::string id;
    if (gl) {
        id.assign(reinterpret_cast<const char*>(&key.state), sizeof(key.state));
        id.append(reinterpret_cast<const char*>(key.gen), sizeof(key.gen));
        id.append(reinterpret_cast<const char*>(key.unit.data()), key.units() * sizeof(glint::FfUnitKey));
    } else {
        id = soft::fragment_glsl(*st.ff, used, targets);
    }
    if (cache().size() > 64 && !cache().count(id)) forget();
    Program& e = cache()[id];
    if (!e.prog) {
        e.prog = gl ? ff_build(key) : soft::build(soft::vertex_glsl(), id);
        e.gl = gl;
        e.sh[0] = dev->pipe_shader_create(dev, e.prog->p.vs), e.sh[1] = dev->pipe_shader_create(dev, e.prog->p.fs);
    }
    if (!e.sh[0] || !e.sh[1]) return false;
    ++(gl ? g_gl_draws : g_soft_draws);
    std::vector<float> data;
    soft::pack_vertices(b, data);
    const uint64_t bytes = data.size() * 4;
    if (bytes > g_target.vtx_bytes) return false;
    if (g_target.idle) g_target.idle();
    memcpy(g_target.vram + g_target.vtx_at, data.data(), bytes);
    auto s = std::make_unique<P::State>(st);
    soft::pass_state(*s, b);
    s->vs = e.sh[0], s->fs = e.sh[1], s->vs_ir = &e.prog->p.vs, s->fs_ir = &e.prog->p.fs;
    static std::vector<uint32_t> cb[2];
    if (e.gl) {
        ff_uniforms(*e.prog, *st.ff, cb);
        for (uint32_t i = 0; i < 2; ++i)
            s->cb[i][0] = {cb[i].empty() ? nullptr : reinterpret_cast<const uint8_t*>(cb[i].data()), {}, static_cast<uint32_t>(cb[i].size() * 4)};
    }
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
