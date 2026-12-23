// Broadcom V3D fixed-function draw state in the binning list
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/state.h"

// Packet usage after Mesa src/gallium/drivers/v3d/v3dx_emit.c and v3dx_state.c
namespace fb::v3d {

namespace P = gpu::pipe;
using abi::PipeBlendFactor;

namespace {

constexpr uint32_t stencil_op(abi::PipeStencilOp o) {
    // V3D: ZERO 0, KEEP 1, then as the pipe from REPLACE on
    return o == abi::PipeStencilOp::kKeep ? 1u : o == abi::PipeStencilOp::kZero ? 0u : static_cast<uint32_t>(o);
}

// Targets without alpha read 1 for the destination alpha (Mesa v3dx_state.c v3d_get_blend_factor)
uint32_t factor(PipeBlendFactor f, bool dst_alpha_one) {
    if (dst_alpha_one) {
        if (f == PipeBlendFactor::kDstAlpha) return static_cast<uint32_t>(PipeBlendFactor::kOne);
        if (f == PipeBlendFactor::kOneMinusDstAlpha) return static_cast<uint32_t>(PipeBlendFactor::kZero);
        if (f == PipeBlendFactor::kSrcAlphaSaturate) return static_cast<uint32_t>(PipeBlendFactor::kZero);
    }
    return static_cast<uint32_t>(f); // the order of the pipe is that of V3D up to kSrcAlphaSaturate
}

bool has_alpha(abi::PipeFmt f) {
    const P::FmtInfo& fi = P::fmt_info(f);
    return fi.comps == 4 && f != abi::PipeFmt::kX8B8G8R8Unorm;
}

} // namespace

float viewport_z(const P::State& st, float& offset) {
    const float n = st.vp.znear, f = st.vp.zfar;
    if (st.rs.flags & abi::kPipeRsClipHalfZ) return offset = n, f - n;
    return offset = (n + f) * 0.5f, (f - n) * 0.5f;
}

bool prim_of(abi::PipePrim p, uint32_t& out) {
    using abi::PipePrim;
    switch (p) {
    case PipePrim::kPoints: case PipePrim::kLines: case PipePrim::kLineLoop: case PipePrim::kLineStrip:
    case PipePrim::kTriangles: case PipePrim::kTriangleStrip: case PipePrim::kTriangleFan:
        out = static_cast<uint32_t>(p); // the V3D Primitive enum starts the same way
        return true;
    default: return false;
    }
}

bool state_supported(uint32_t ver, const P::State& st) {
    if (st.rs.poly_front != st.rs.poly_back && st.rs.cull == abi::PipeCull::kNone) return false;
    if (st.views > 1 || st.ms.alpha_to_coverage || st.ms.alpha_to_one) return false;
    if (st.ds.bounds && ver < 71) return false;
    for (uint32_t i = 0; i < st.ncolor; ++i) {
        if (st.blend[i].logic || st.blend[i].dual_source()) return false;
        // One blend configuration per render target needs blend_cfg per target: available on both
    }
    if (st.rs.flags & (abi::kPipeRsLineStipple | abi::kPipeRsPolyStipple)) return false;
    return true;
}

bool emit_state(ClStream& s, uint32_t ver, const P::State& st, const Batch& b, bool points_or_lines, bool early_z,
                DrawBounds& bounds) {
    const P::Raster& rs = st.rs;
    const bool discard = rs.flags & abi::kPipeRsDiscard;
    cl::CfgBits c;
    c.front = !discard && (points_or_lines || !(rs.cull == abi::PipeCull::kFront || rs.cull == abi::PipeCull::kFrontAndBack));
    c.back = !discard && !(rs.cull == abi::PipeCull::kBack || rs.cull == abi::PipeCull::kFrontAndBack);
    c.clockwise = rs.flags & abi::kPipeRsFrontCcw; // as Mesa: the framebuffer's y points down
    c.depth_offset = rs.flags & abi::kPipeRsOffsetFill;
    c.oversample = (rs.flags & abi::kPipeRsMultisample) || (st.ms.mask & 0xfu) != 0xfu ? 1u : 0u;
    c.d3d_provoking = rs.flags & abi::kPipeRsFlatFirst;
    const abi::PipePolyMode poly = c.front ? rs.poly_front : rs.poly_back;
    c.wireframe = poly != abi::PipePolyMode::kFill, c.point_fill = poly == abi::PipePolyMode::kPoint;
    c.line_raster = rs.flags & abi::kPipeRsLineSmooth ? 1u : 0u; // perpendicular end caps, else diamond exit
    const bool depth = b.zs_key.addr && st.ds.depth_test;
    c.depth_func = depth ? static_cast<uint32_t>(st.ds.depth_func) : 7u;
    c.z_updates = depth && st.ds.depth_write;
    c.early_z_updates = early_z, c.early_z = early_z && depth; // Mesa v3dx_emit.c
    c.stencil = b.zs_key.addr && st.ds.stencil;
    bool blend = false;
    for (uint32_t i = 0; i < b.rts; ++i) blend |= b.color_key[i].addr && st.blend[i].enable;
    c.blend = blend;
    c.depth_bounds = st.ds.bounds;
    c.z_clamp = rs.flags & abi::kPipeRsDepthClamp;
    c.z_clip = rs.flags & abi::kPipeRsDepthClamp ? 0u : rs.flags & abi::kPipeRsClipHalfZ ? 2u : 1u; // Z Clip Mode
    cl::cfg_bits(s.w(), ver, c);

    // Depth offset in units of the depth buffer: 4.2 counts them for 24 bits (Mesa v3dx_state.c)
    if (c.depth_offset) {
        float units = rs.offset_units;
        const abi::PipeFmt zf = b.zs_key.fmt;
        if (zf == abi::PipeFmt::kZ24UnormS8Uint) units *= 2.0f;
        else if (zf == abi::PipeFmt::kZ16Unorm && ver < 71) units *= 256.0f;
        cl::depth_offset(s.w(), ver, rs.offset_factor, units, rs.offset_clamp);
    }
    cl::point_size(s.w(), ver, rs.point_size > 0.125f ? rs.point_size : 0.125f);
    cl::line_width(s.w(), ver, rs.line_width);

    // Viewport: framebuffer coordinates, origin top-left (core/pipe.h)
    const float hw = st.vp.w * 0.5f, hh = st.vp.h * 0.5f;
    cl::clipper_xy(s.w(), ver, hw, hh);
    float zoff = 0.0f;
    const float zscale = viewport_z(st, zoff);
    cl::clipper_z(s.w(), ver, zscale, zoff, zscale < 0.01f && zscale > -0.01f);
    const float zmin = st.vp.znear < st.vp.zfar ? st.vp.znear : st.vp.zfar;
    const float zmax = st.vp.znear < st.vp.zfar ? st.vp.zfar : st.vp.znear;
    cl::clipper_z_minmax(s.w(), ver, zmin, zmax);
    cl::viewport_offset(s.w(), ver, st.vp.x + hw, st.vp.y + hh);

    // Clip window: the viewport inside the targets, cut by the scissor
    auto clampi = [](float v, uint32_t hi) { return v <= 0.0f ? 0u : v >= static_cast<float>(hi) ? hi : static_cast<uint32_t>(v); };
    const float vx0 = hw < 0 ? st.vp.x + st.vp.w : st.vp.x, vy0 = hh < 0 ? st.vp.y + st.vp.h : st.vp.y;
    const float vx1 = vx0 + (hw < 0 ? -st.vp.w : st.vp.w), vy1 = vy0 + (hh < 0 ? -st.vp.h : st.vp.h);
    uint32_t x0 = clampi(vx0, b.frame.width), y0 = clampi(vy0, b.frame.height);
    uint32_t x1 = clampi(vx1, b.frame.width), y1 = clampi(vy1, b.frame.height);
    if (st.scissor_en) {
        const P::Rect& r = st.scissor;
        x0 = r.x > x0 ? r.x : x0, y0 = r.y > y0 ? r.y : y0;
        x1 = r.x + r.w < x1 ? r.x + r.w : x1, y1 = r.y + r.h < y1 ? r.y + r.h : y1;
    }
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    cl::clip_window(s.w(), ver, x0, y0, x1 - x0, y1 - y0);
    bounds = {x0, y0, x1, y1};

    if (c.stencil) {
        const P::Stencil* side[2] = {&st.ds.front, &st.ds.back};
        for (uint32_t i = 0; i < 2; ++i) {
            const P::Stencil& t = *side[i];
            cl::Stencil sc;
            sc.ref = t.ref, sc.test_mask = t.mask, sc.write_mask = t.writemask;
            sc.func = static_cast<uint32_t>(t.func);
            sc.sfail = stencil_op(t.fail), sc.zfail = stencil_op(t.zfail), sc.pass = stencil_op(t.zpass);
            sc.front = i == 0, sc.back = i == 1;
            cl::stencil_cfg(s.w(), ver, sc);
        }
    }

    uint32_t enables = 0, masks = 0;
    for (uint32_t i = 0; i < b.rts; ++i) {
        const P::Blend& bl = st.blend[i];
        masks |= ((~bl.color_mask & 0xfu) | rt_format(b.color_key[i].fmt).keep) << (4 * i);
        if (!b.color_key[i].addr || !bl.enable) continue;
        enables |= 1u << i;
        const bool one = !has_alpha(b.color_key[i].fmt);
        cl::Blend cfg;
        cfg.rt_mask = 1u << i;
        cfg.color_mode = static_cast<uint32_t>(bl.eq_rgb), cfg.alpha_mode = static_cast<uint32_t>(bl.eq_a);
        cfg.color_src = factor(bl.src_rgb, one), cfg.color_dst = factor(bl.dst_rgb, one);
        cfg.alpha_src = factor(bl.src_a, one), cfg.alpha_dst = factor(bl.dst_a, one);
        cl::blend_cfg(s.w(), ver, cfg);
    }
    if (enables) {
        cl::blend_enables(s.w(), ver, enables);
        uint16_t cc[4];
        for (uint32_t i = 0; i < 4; ++i) cc[i] = half(st.blend_color[i]);
        cl::blend_constant(s.w(), ver, cc);
    }
    cl::color_write_masks(s.w(), ver, masks);
    if (ver >= 71 && st.ds.bounds) {
        const cl::Bits p = s.w().emit(ver, cl::kDepthBoundsTestLimits);
        p.f32(0, st.ds.zmin), p.f32(32, st.ds.zmax);
    }
    return s.ok();
}

} // namespace fb::v3d
