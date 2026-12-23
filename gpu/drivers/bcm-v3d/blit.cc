// Broadcom V3D blits drawn as a textured rectangle: scaling, format conversion, mirroring
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/mem.h"
#include "drivers/bcm-v3d/draw.h"
#include "drivers/bcm-v3d/format.h"
#include "drivers/bcm-v3d/pipe.h"
#include "drivers/bcm-v3d/texture.h"

namespace fb::v3d {

namespace P = gpu::pipe;
namespace S = gpu::shader;

namespace {

// Vertex shader: position and texture coordinate; fragment shaders: one sample per return type
struct BlitProgs {
    S::Module vs, fs[3];
    P::Shader* vs_obj = nullptr;
    P::Shader* fs_obj[3] = {};
    P::State st;
};
BlitProgs* g_blit = nullptr;

bool build(FbDev* self, BlitProgs& b) {
    S::Module& v = b.vs;
    v.stage = S::Stage::kVertex;
    const uint32_t pos = v.input(S::Sem::kGeneric, 0), uv = v.input(S::Sem::kGeneric, 1);
    v.emit(S::Op::kMov, S::odst(v.output(S::Sem::kPosition)), S::isrc(pos));
    v.emit(S::Op::kMov, S::odst(v.output(S::Sem::kGeneric, 0)), S::isrc(uv));
    b.vs_obj = shader_new(self, v);
    for (uint32_t r = 0; r < 3; ++r) {
        S::Module& f = b.fs[r];
        f.stage = S::Stage::kFragment;
        const S::TexRet ret = static_cast<S::TexRet>(r);
        f.sampler(0, S::TexTarget::k2D, ret);
        const uint32_t in = f.input(S::Sem::kGeneric, 0, S::Interp::kNoPerspective);
        const uint32_t t = f.temp();
        S::Inst& i = f.emit(S::Op::kTex, S::rdst(t), S::isrc(in));
        i.unit = 0, i.target = S::TexTarget::k2D;
        f.emit(S::Op::kMov, S::odst(f.output(S::Sem::kColor, 0)), S::rsrc(t));
        if (f.failed()) return false;
        b.fs_obj[r] = shader_new(self, f);
        if (!b.fs_obj[r]) return false;
    }
    return !v.failed() && b.vs_obj;
}

// The source as a texture of one level; only tiled sources (the TMU reads no raster layout here)
bool source(const P::Surface& s, P::Texture& t, float& w, float& h) {
    t = {};
    t.mem = s.mem, t.fmt = s.fmt;
    if (s.tiling == kColorTiling) {
        t.width = s.width, t.height = s.height, t.tiling = kColorTiling;
    } else if (!s.pitch && !s.driver_zs && s.target == abi::PipeTexTarget::k2D && s.layer == 0) {
        t.width = s.tex_width, t.height = s.tex_height, t.levels = s.levels, t.driver_layout = true;
        t.base_level = t.max_level = s.level;
    } else {
        return false;
    }
    w = static_cast<float>(s.width), h = static_cast<float>(s.height);
    return true;
}

uint32_t ret_of(abi::PipeFmt f) {
    const Numeric n = rt_format(f).num;
    return n == kSint ? 1u : n == kUint ? 2u : 0u;
}

} // namespace

bool blit_hook(FbDev* self, const P::Surface& dst, const P::Rect& dr, const P::Surface& src, const P::Rect& sr,
               abi::PipeFilter filter, bool mirror_x, bool mirror_y) {
    if (!dst.valid() || !src.valid() || dst.samples != 1 || src.samples != 1) return false;
    display_sync(self);
    if (!reachable(dst.mem.vram, dst.mem.size) || !reachable(src.mem.vram, src.mem.size)) return false;
    if (P::fmt_info(dst.fmt).kind == P::kDepth || P::fmt_info(src.fmt).kind == P::kDepth) return false;
    // Same pixels in both: a copy through the tile buffer, which also reads linear sources
    const bool same = !mirror_x && !mirror_y && dr.x == sr.x && dr.y == sr.y && dr.w == sr.w && dr.h == sr.h;
    TargetKey dk, sk;
    const uint32_t ver = g_pipe.dev->ver();
    if (same && key_of(ver, dst, dk) && key_of(ver, src, sk) && tlb_copy(dk, sk, dr)) return true;
    const uint32_t ret = ret_of(src.fmt);
    if (ret != ret_of(dst.fmt) || (ret && filter != abi::PipeFilter::kNearest)) return false;
    if (!rt_format(dst.fmt).ok() || !tex::format(src.fmt).ok()) return false;
    if (!g_blit) {
        g_blit = gpu::make<BlitProgs>();
        if (!g_blit || !build(self, *g_blit)) return false;
    }
    BlitProgs& bp = *g_blit;
    P::State& st = bp.st;
    new (&st) P::State(); // in place: the state is too large for the stack
    float sw = 0, sh = 0;
    if (!source(src, st.tex[1][0].tex, sw, sh)) return false;
    P::Sampler& smp = st.tex[1][0].samp;
    smp.wrap[0] = smp.wrap[1] = smp.wrap[2] = abi::PipeWrap::kClampToEdge;
    smp.min = smp.mag = filter, smp.mip = abi::PipeMipFilter::kNone;
    st.color[0] = dst, st.ncolor = 1;
    const float dw = static_cast<float>(dst.width), dh = static_cast<float>(dst.height);
    st.vp = {0, 0, dw, dh, 0, 1};
    st.scissor_en = true, st.scissor = dr;
    st.vs = bp.vs_obj, st.fs = bp.fs_obj[ret], st.vs_ir = &bp.vs, st.fs_ir = &bp.fs[ret];

    // Corners in clip space and their source coordinates, a strip
    const float x0 = 2.0f * static_cast<float>(dr.x) / dw - 1.0f, x1 = 2.0f * static_cast<float>(dr.x + dr.w) / dw - 1.0f;
    const float y0 = 2.0f * static_cast<float>(dr.y) / dh - 1.0f, y1 = 2.0f * static_cast<float>(dr.y + dr.h) / dh - 1.0f;
    float s0 = static_cast<float>(sr.x) / sw, s1 = static_cast<float>(sr.x + sr.w) / sw;
    float t0 = static_cast<float>(sr.y) / sh, t1 = static_cast<float>(sr.y + sr.h) / sh;
    if (mirror_x) { const float s = s0; s0 = s1, s1 = s; }
    if (mirror_y) { const float t = t0; t0 = t1, t1 = t; }
    const float v[24] = {x0, y0, 0, 1, s0, t0, x1, y0, 0, 1, s1, t0, x0, y1, 0, 1, s0, t1, x1, y1, 0, 1, s1, t1};
    uint8_t* cpu = nullptr;
    uint32_t gpu = 0;
    if (!g_pipe.arena.alloc(*g_pipe.dev, sizeof v, 16, cpu, gpu)) return false;
    __builtin_memcpy(cpu, v, sizeof v);
    st.vb[0].mem = {gpu - kVaBase, sizeof v}, st.vb[0].stride = 24;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0};
    st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32Float, 16};
    st.nattrib = 2;
    P::Draw d;
    d.prim = abi::PipePrim::kTriangleStrip, d.count = 4;
    return draw_state(self, st, d);
}

void blit_release(FbDev* self) {
    if (!g_blit) return;
    shader_free(self, g_blit->vs_obj);
    for (P::Shader* f : g_blit->fs_obj) shader_free(self, f);
    gpu::destroy(g_blit);
    g_blit = nullptr;
}

} // namespace fb::v3d
