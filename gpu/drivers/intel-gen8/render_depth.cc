// Intel Gen8 to Gen11 depth, stencil and hierarchical depth buffers, and the operations on the latter (3DSTATE_WM_HZ_OP)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// BDW vol 7 Separate Stencil Buffer: the stencil buffer takes type, size, LOD and array range from 3DSTATE_DEPTH_BUFFER.
// The HiZ operation is the sequence of BDW vol 7 Depth Buffer Clear / Resolve, SKL vol 7 and ICL vol 9 (Hierarchical Depth).

#include "render_cmd.h"

namespace fb::gen8 {

namespace {

using namespace gx;

uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

// Depth stall, depth flush, depth stall before other depth and stencil buffers (BDW vol 2b 3DSTATE_STENCIL_BUFFER)
template <uint32_t G> void depth_drain(Batch& b) {
    PIPE_CONTROL<G> stall, flush;
    stall.DepthStallEnable = true, flush.DepthCacheFlushEnable = true;
    put_cmd(b, stall);
    put_cmd(b, flush);
    put_cmd(b, stall);
}

template <uint32_t G> bool emit_hiz_g(Batch& b, const HwSurf& depth, HizOp op, const HwSurf* stencil, uint8_t value, bool first) {
    uint32_t* q = nullptr;
    const uint32_t scratch = b.alloc(16, 16, &q);
    if (!q) return false;
    if (first) base_addresses<G>(b, scratch), sample_pattern<G>(b, scratch);
    else depth_drain<G>(b);
    const uint32_t w = align(depth.level_w(), 8), h = align(depth.level_h(), 4); // blocks of 8 x 4 (Depth Buffer Clear)
    const uint32_t ms = static_cast<uint32_t>(__builtin_ctz(depth.samples ? depth.samples : 1));
    if (op == HizOp::kClear) { // the clear value has to be in the range of the viewport
        CC_VIEWPORT<G> v;
        v.MinimumDepth = 0.0f, v.MaximumDepth = 1.0f;
        T3DSTATE_VIEWPORT_STATE_POINTERS_CC<G> p;
        p.CCViewportPointer = b.state_of(v, 32);
        put_cmd(b, p);
    }
    put_cmd(b, T3DSTATE_PS<G>{});
    put_cmd(b, T3DSTATE_PS_EXTRA<G>{});
    put_cmd(b, T3DSTATE_WM<G>{});
    HwSurf z = depth, s = stencil ? *stencil : HwSurf{};
    z.depth = s.depth = 1;
    if (!z.lod) z.width = s.width = w, z.height = s.height = h; // whole blocks, where the pitch has room for them
    if (!depth_buffers<G>(b, &z, stencil ? &s : nullptr)) return false;
    T3DSTATE_DRAWING_RECTANGLE<G> dr; // before the operation, not clipping its rectangle
    dr.ClippedDrawingRectangleXMax = w - 1, dr.ClippedDrawingRectangleYMax = h - 1;
    put_cmd(b, dr);
    T3DSTATE_MULTISAMPLE<G> m;
    m.NumberofMultisamples = ms;
    put_cmd(b, m);
    // BDW vol 14 WaFastClearZ16K: rectangles below 16K, in parts of 4K then and not the full surface
    const uint32_t part = G == 80 && (w >= 16384 || h >= 16384) ? 4096 : 16384;
    for (uint32_t y = 0; y < h; y += part)
        for (uint32_t x = 0; x < w; x += part) {
            T3DSTATE_WM_HZ_OP<G> o;
            o.DepthBufferClearEnable = op == HizOp::kClear, o.FullSurfaceDepthandStencilClear = op == HizOp::kClear && part > w && part > h;
            o.DepthBufferResolveEnable = op == HizOp::kResolve, o.HierarchicalDepthBufferResolveEnable = op == HizOp::kAmbiguate;
            o.StencilBufferClearEnable = stencil != nullptr, o.StencilClearValue = value;
            o.NumberofMultisamples = ms;
            o.ClearRectangleXMin = x, o.ClearRectangleYMin = y; // Max is exclusive (3DSTATE_WM_HZ_OP)
            o.ClearRectangleXMax = x + part < w ? x + part : w, o.ClearRectangleYMax = y + part < h ? y + part : h;
            o.SampleMask = 0xffff;
            put_cmd(b, o);
            PIPE_CONTROL<G> pc; // only a post-sync write between the operation and the empty one
            pc.PostSyncOperation = PIPE_CONTROL<G>::WriteImmediateData;
            pipe_control(b, pc, scratch);
            put_cmd(b, T3DSTATE_WM_HZ_OP<G>{});
        }
    // depth stall and flush before draws read a cleared depth buffer; a CS stall before MMIO writes after WM_HZ_OP
    if (op == HizOp::kClear) depth_drain<G>(b);
    PIPE_CONTROL<G> cs;
    cs.CommandStreamerStallEnable = cs.StallAtPixelScoreboard = true;
    put_cmd(b, cs);
    return !b.oom;
}

} // namespace

template <uint32_t G> bool depth_buffers(Batch& b, const HwSurf* depth, const HwSurf* stencil) {
    using D = T3DSTATE_DEPTH_BUFFER<G>;
    D db;
    T3DSTATE_HIER_DEPTH_BUFFER<G> hz;
    T3DSTATE_STENCIL_BUFFER<G> sb;
    T3DSTATE_CLEAR_PARAMS<G> clear;
    db.SurfaceType = D::SURFTYPE_NULL, db.SurfaceFormat = D::D32_FLOAT, db.MOCS = kMocs<G>;
    if (const HwSurf* z = depth ? depth : stencil) {
        // 2D or cube, never 1D (SKL vol 14 WaDisable1DDepthStencil); stencil alone takes its size from here
        const bool cube = z->type == kSurftypeCube;
        if ((z->layer || z->depth > 1 || cube) && z->qpitch < 4) return false; // QPitch [4h, 1FFFCh] for arrays and cubes
        db.SurfaceType = cube ? D::SURFTYPE_CUBE : D::SURFTYPE_2D;
        db.Width = z->width - 1, db.Height = z->height - 1, db.LOD = z->lod;
        db.Depth = db.RenderTargetViewExtent = cube ? 0 : z->depth - 1, db.MinimumArrayElement = z->layer;
        db.SurfaceQPitch = z->qpitch >> 2;
        db.SurfacePitch = z->pitch - 1;
    }
    if (depth) {
        db.SurfaceFormat = depth->format, db.SurfaceBaseAddress = depth->addr, db.DepthWriteEnable = true;
        if (depth->hiz.bound()) { // CLEAR_PARAMS valid with hierarchical depth (3DSTATE_CLEAR_PARAMS)
            db.HierarchicalDepthBufferEnable = true;
            hz.SurfaceBaseAddress = depth->hiz.addr, hz.SurfacePitch = depth->hiz.pitch - 1;
            hz.SurfaceQPitch = depth->hiz.qpitch >> 2, hz.MOCS = kMocs<G>;
            clear.DepthClearValue = depth->hiz.clear, clear.DepthClearValueValid = true;
        }
    }
    if (stencil) { // W tiles, the pitch counts two rows (3DSTATE_STENCIL_BUFFER Surface Pitch)
        db.StencilWriteEnable = true;
        sb.StencilBufferEnable = true, sb.MOCS = kMocs<G>;
        sb.SurfacePitch = stencil->pitch - 1, sb.SurfaceBaseAddress = stencil->addr, sb.SurfaceQPitch = stencil->qpitch >> 2;
    }
    put_cmd(b, db);
    put_cmd(b, hz);
    put_cmd(b, sb);
    put_cmd(b, clear);
    return !b.oom;
}

// On one layer of depth, with everything around it
bool emit_hiz(Device& d, Batch& b, const HwSurf& depth, HizOp op, const HwSurf* stencil, uint8_t value, bool first) {
    return by_gen(d, [&](auto g) { return emit_hiz_g<decltype(g)::kG>(b, depth, op, stencil, value, first); });
}

template bool depth_buffers<80>(Batch&, const HwSurf*, const HwSurf*);
template bool depth_buffers<90>(Batch&, const HwSurf*, const HwSurf*);
template bool depth_buffers<110>(Batch&, const HwSurf*, const HwSurf*);

} // namespace fb::gen8
