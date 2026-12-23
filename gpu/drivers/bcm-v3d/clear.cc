// Broadcom V3D clears drawn as a rectangle: parts of targets, channel and stencil write masks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/mem.h"
#include "drivers/bcm-v3d/draw.h"
#include "drivers/bcm-v3d/format.h"
#include "drivers/bcm-v3d/pipe.h"

namespace fb::v3d {

namespace P = gpu::pipe;
namespace S = gpu::shader;

namespace {

// Vertex shader: the position of attribute 0; fragment shader: render target i writes constant vec4 i
struct ClearProgs {
    S::Module vs, fs;
    P::Shader *vs_obj = nullptr, *fs_obj = nullptr;
    P::State st;
    uint32_t consts[kMaxRts * 4] = {};
};
ClearProgs* g_clear = nullptr;

bool build(FbDev* self, ClearProgs& c) {
    S::Module& v = c.vs;
    v.stage = S::Stage::kVertex;
    const uint32_t pos = v.input(S::Sem::kGeneric, 0), out = v.output(S::Sem::kPosition);
    v.emit(S::Op::kMov, S::odst(out), S::isrc(pos));
    S::Module& f = c.fs;
    f.stage = S::Stage::kFragment;
    f.cbuf(0, kMaxRts);
    for (uint32_t i = 0; i < kMaxRts; ++i) {
        const uint32_t o = f.output(S::Sem::kColor, static_cast<uint8_t>(i));
        f.emit(S::Op::kMov, S::odst(o), S::csrc(0, i));
    }
    if (v.failed() || f.failed()) return false;
    c.vs_obj = shader_new(self, v), c.fs_obj = shader_new(self, f);
    return c.vs_obj && c.fs_obj;
}

bool is_int(abi::PipeFmt f) {
    const Numeric n = rt_format(f).num;
    return n == kSint || n == kUint;
}

} // namespace

bool shader_clear(FbDev* self, const P::State& in, const P::Clear& c) {
    if (!g_clear) {
        g_clear = gpu::make<ClearProgs>();
        if (!g_clear || !build(self, *g_clear)) return false;
    }
    ClearProgs& cp = *g_clear;
    const bool masks = !(c.mask & abi::kPipeClearNoMasks);
    const bool color = c.mask & abi::kPipeClearColor, depth = c.mask & abi::kPipeClearDepth;
    const bool stencil = c.mask & abi::kPipeClearStencil;
    P::State& st = cp.st;
    new (&st) P::State(); // in place: the state is too large for the stack
    for (uint32_t i = 0; i < in.ncolor; ++i) st.color[i] = in.color[i];
    st.ncolor = in.ncolor, st.zs = in.zs, st.stencil = in.stencil;
    uint32_t w = ~0u, h = ~0u;
    auto fit = [&](const P::Surface& s) {
        if (s.valid()) w = s.width < w ? s.width : w, h = s.height < h ? s.height : h;
    };
    for (uint32_t i = 0; i < st.ncolor; ++i) fit(st.color[i]);
    fit(st.zs);
    if (w == ~0u) return true;
    st.vp = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    st.scissor_en = in.scissor_en, st.scissor = in.scissor;
    for (uint32_t i = 0; i < st.ncolor; ++i) {
        st.blend[i].color_mask = color ? (masks ? in.blend[i].color_mask : 0xfu) : 0u;
        for (uint32_t k = 0; k < 4; ++k)
            cp.consts[4 * i + k] = is_int(st.color[i].fmt) ? c.color_bits[k] : __builtin_bit_cast(uint32_t, c.color[k]);
    }
    st.ds.depth_test = depth, st.ds.depth_func = abi::PipeCompare::kAlways;
    st.ds.depth_write = depth && (!masks || in.ds.depth_write);
    if (stencil) {
        st.ds.stencil = true;
        P::Stencil* side[2] = {&st.ds.front, &st.ds.back};
        const P::Stencil* from[2] = {&in.ds.front, &in.ds.back};
        for (uint32_t i = 0; i < 2; ++i) {
            *side[i] = {};
            side[i]->func = abi::PipeCompare::kAlways, side[i]->zpass = abi::PipeStencilOp::kReplace;
            side[i]->ref = c.stencil, side[i]->writemask = masks ? from[i]->writemask : 0xffu;
        }
    }
    st.rs.flags |= abi::kPipeRsClipHalfZ; // clip z is window z
    st.vs = cp.vs_obj, st.fs = cp.fs_obj, st.vs_ir = &cp.vs, st.fs_ir = &cp.fs;
    st.cb[1][0].cpu = reinterpret_cast<const uint8_t*>(cp.consts), st.cb[1][0].bytes = sizeof cp.consts;

    // The four corners of clip space at the clear depth, a strip
    uint8_t* cpu = nullptr;
    uint32_t gpu = 0;
    if (!g_pipe.arena.alloc(*g_pipe.dev, 4 * 16, 16, cpu, gpu)) return false;
    const float z = depth ? c.depth : 0.0f;
    const float v[16] = {-1, -1, z, 1, 1, -1, z, 1, -1, 1, z, 1, 1, 1, z, 1};
    __builtin_memcpy(cpu, v, sizeof v);
    st.vb[0].mem = {gpu - kVaBase, sizeof v}, st.vb[0].stride = 16;
    st.attrib[0].location = 0, st.attrib[0].slot = 0, st.attrib[0].fmt = abi::PipeFmt::kR32G32B32A32Float;
    st.nattrib = 1;
    P::Draw dr;
    dr.prim = abi::PipePrim::kTriangleStrip, dr.count = 4;
    return draw_state(self, st, dr);
}

void clear_release(FbDev* self) {
    if (!g_clear) return;
    shader_free(self, g_clear->vs_obj), shader_free(self, g_clear->fs_obj);
    gpu::destroy(g_clear);
    g_clear = nullptr;
}

bool clear_hook(FbDev* self, P::State& st, const P::Clear& c) {
    Device& d = *g_pipe.dev;
    display_sync(self);
    if (!state_reachable(st, false)) return false;
    if (!batch_clear(d, g_pipe.queue, g_pipe.arena, g_pipe.batch, st, c)) return shader_clear(self, st, c);
    targets_used(st);
    return true;
}

} // namespace fb::v3d
