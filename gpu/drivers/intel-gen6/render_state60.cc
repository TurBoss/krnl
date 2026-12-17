// Intel Sandy Bridge 3D pipeline state: one complete Gen6 state set and 3DPRIMITIVE per draw
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Sections are those of the Sandy Bridge PRM: V2P1 (3D pipeline), V4P1 (surfaces, samplers, data port). All addresses are in
// the global GTT, whose entries choose the caching: the memory object control fields stay 0.

#include "render_cmd60.h"
#include "regs.h"
#include "render_gen.h"
#include "core/mem.h"
#include "core/util/sw_fmt.h"

namespace fb::gen6 {

namespace {

using namespace gx60;

constexpr uint32_t kEdgeVb = 30;      // vertex buffer slot of the polygon edge flags
constexpr uint32_t kConstVb = 31;     // of constant attributes and the element with the vertex and instance id
static_assert(P::kMaxVertexBuffers <= kEdgeVb);
constexpr uint32_t kSlotBytes = 16;   // constant attribute bytes per location
constexpr uint32_t kRectList = 15;    // 3DPRIM_RECTLIST
constexpr uint32_t kClInvocations = 0x2338, kSoPrimsWritten = 0x2288;

// Threads and URB of a GT (PRM volume 1 part 1, 3.2.1.1; volume 2 part 1, 1.4.7, 3DSTATE_VS, GS and WM; volume 4 part 2, 2.1).
// With RenderingEnabled the GS has at most 28 threads.
struct Limits {
    uint32_t vs_threads, gs_threads, wm_threads, urb_kb, vs_entries, gs_entries;
};
constexpr Limits kLimits[2] = {{24, 21, 40, 32, 128, 252}, {60, 28, 80, 64, 256, 256}};
const Limits& limits(const Device& d) { return kLimits[d.chip->gt - 1]; }

// Writes after the pipeline go to addr, relative to the batch when local.
void flush(Batch& b, PIPE_CONTROL pc, uint64_t addr = 0, bool local = false) {
    if (pc.PostSyncOperation) pc.DestinationAddressType = PIPE_CONTROL::DAT_GGTT, pc.Address = addr;
    if (uint32_t* p = put_cmd(b, pc); p && local) b.reloc_cmd(p + 2);
}

// Has to come before flushes of the render cache and depth stalls, also those of state commands (V2P1 1.7.4, workarounds).
void before_flush(Batch& b) {
    PIPE_CONTROL stall, write;
    stall.CommandStreamerStallEnable = stall.StallAtPixelScoreboard = true;
    flush(b, stall);
    uint32_t* q = nullptr;
    write.PostSyncOperation = PIPE_CONTROL::WriteImmediateData;
    flush(b, write, b.alloc(8, 8, &q), true);
}

void store_reg(Batch& b, uint32_t reg, uint64_t addr) {
    MI_STORE_REGISTER_MEM m;
    m.UseGlobalGTT = true, m.RegisterAddress = reg, m.MemoryAddress = addr;
    put_cmd(b, m);
}

// Stalls the command streamer until the pipeline is done with pc
void sync(Batch& b, PIPE_CONTROL pc) {
    uint32_t* q = nullptr;
    before_flush(b);
    pc.CommandStreamerStallEnable = true, pc.PostSyncOperation = PIPE_CONTROL::WriteImmediateData;
    flush(b, pc, b.alloc(8, 8, &q), true);
}

} // namespace

void snb::end_of_pipe(Batch& b) {
    PIPE_CONTROL pc;
    pc.RenderTargetCacheFlushEnable = pc.DepthCacheFlushEnable = true;
    sync(b, pc);
}

namespace {

using namespace snb;

void store_count(Batch& b, uint32_t kind, uint64_t addr) {
    if (!addr) return;
    if (kind == kCountSamples) {
        before_flush(b);
        PIPE_CONTROL pc;
        pc.DepthStallEnable = true, pc.PostSyncOperation = PIPE_CONTROL::WritePSDepthCount;
        return flush(b, pc, addr);
    }
    const uint32_t reg = kind >= kCountStats ? stat_register(kind) : kind == kCountGenerated ? kClInvocations : kSoPrimsWritten;
    for (uint32_t k = 0; k < 8; k += 4) store_reg(b, reg + k, addr + k);
}

// The registers are read when the draws before are done, the samples as they pass. stream: where the written primitives go, too
void store_counts(Batch& b, const DrawSetup& s, bool end, uint64_t stream) {
    bool done = false;
    const auto store = [&](uint32_t k, uint64_t addr) {
        if (addr && k != kCountSamples && !done) {
            before_flush(b);
            PIPE_CONTROL pc;
            pc.CommandStreamerStallEnable = pc.StallAtPixelScoreboard = true;
            flush(b, pc), done = true;
        }
        store_count(b, k, addr);
    };
    for (uint32_t k = 0; k < kCountKinds; ++k) store(k, end ? s.count[k].end : s.count[k].begin);
    store(kCountWritten, stream);
}

// Elements of pitch bytes, one less in three fields (V4P1 2.11.2.1.1)
void buffer_size(RENDER_SURFACE_STATE& r, uint32_t elements) {
    const uint32_t n = elements - 1;
    r.Width = n & 0x7f, r.Height = n >> 7 & 0x1fff, r.Depth = n >> 20 & 0x7f;
}

void raw_surface(uint32_t* p, uint64_t addr, uint32_t bytes, bool read_write) {
    constexpr uint32_t kRgba32Float = 0, kVec4 = 16;
    RENDER_SURFACE_STATE r;
    r.SurfaceType = kSurftypeBuffer, r.SurfaceFormat = kRgba32Float, r.SurfaceBaseAddress = addr, r.SurfacePitch = kVec4 - 1;
    r.RenderCacheReadWriteMode = read_write;
    buffer_size(r, (bytes + kVec4 - 1) / kVec4);
    r.pack(p);
}

} // namespace

// V4P1 2.11.2.1.1. The shaders select the channels.
void snb::fill_surface(uint32_t* p, const HwSurf& h, bool rt) {
    constexpr uint32_t kMaxExtent = 512; // of the slices of a volume
    constexpr uint32_t kRgba8Unorm = 0xc7; // the only format of null surfaces
    RENDER_SURFACE_STATE r;
    r.SurfaceType = h.type;
    if (h.type == kSurftypeNull) {
        r.SurfaceFormat = kRgba8Unorm;
        r.TiledSurface = true, r.TileWalk = RENDER_SURFACE_STATE::TILEWALK_YMAJOR;
        r.Width = h.width - 1, r.Height = h.height - 1, r.Depth = r.RenderTargetViewExtent = h.depth - 1, r.MIPCountLOD = h.lod;
        r.SurfaceBaseAddress = h.addr;
        return r.pack(p);
    }
    r.SurfaceFormat = h.format, r.SurfacePitch = h.pitch - 1, r.SurfaceBaseAddress = h.addr;
    if (h.type == kSurftypeBuffer) {
        buffer_size(r, h.width);
        return r.pack(p);
    }
    r.TiledSurface = h.tiled_y || h.tiled_x;
    r.TileWalk = h.tiled_y ? RENDER_SURFACE_STATE::TILEWALK_YMAJOR : RENDER_SURFACE_STATE::TILEWALK_XMAJOR;
    r.SurfaceVerticalAlignment = h.valign == 4 ? RENDER_SURFACE_STATE::VALIGN_4 : RENDER_SURFACE_STATE::VALIGN_2;
    r.Width = h.width - 1, r.Height = h.height - 1;
    if (rt && h.samples > 1 && h.height % 4 == 1) ++r.Height; // same distance of the layers as for the sampler (isl)
    r.NumberofMultisamples = static_cast<uint32_t>(__builtin_ctz(h.samples));
    if (h.type == kSurftypeCube) {
        r.CubeFaceEnablePositiveX = r.CubeFaceEnableNegativeX = r.CubeFaceEnablePositiveY = true;
        r.CubeFaceEnableNegativeY = r.CubeFaceEnablePositiveZ = r.CubeFaceEnableNegativeZ = true;
    }
    r.MinimumArrayElement = h.layer, r.XOffset = h.x_off / 4, r.YOffset = h.y_off / 2;
    r.Depth = h.type == kSurftypeCube ? h.depth / 6 - 1 : (rt && h.volume ? h.volume : h.depth) - 1;
    if (rt) r.MIPCountLOD = h.lod, r.RenderTargetViewExtent = (h.depth < kMaxExtent ? h.depth : kMaxExtent) - 1;
    else r.MIPCountLOD = h.levels - 1, r.SurfaceMinLOD = h.min_lod;
    r.pack(p);
}

// Pulled constants are fetched as vec4 elements (cg.h).
void snb::fill_raw(uint32_t* p, uint64_t addr, uint32_t bytes) { raw_surface(p, addr, bytes, false); }

// V4P1 3.9.3, 3.9.7: reads through the render cache need its read/write mode, which is reserved for the sampler (2.11.2.1.1)
void snb::fill_storage(uint32_t* p, uint64_t addr, uint32_t bytes) { raw_surface(p, addr, bytes, true); }

bool snb::unbound_surfaces(Batch& b, const StageBind& bind, const eu::Program& p, const StageState& st) {
    uint32_t surface = 0; // one for all
    const auto put = [&](uint32_t bti) {
        uint32_t* q = nullptr;
        if (!surface) {
            const uint32_t none = b.alloc(16, 16, &q);
            if (q) surface = b.alloc(Hw::kSurf, Hw::kSurf, &q);
            if (!q) return false;
            Hw::storage(q, none, 16), b.reloc_state(surface + Hw::kAddr);
        }
        b.state[st.bt / 4 + bti] = surface;
        return true;
    };
    for (uint32_t k = 0; k < eu::kMaxBufs; ++k)
        if (p.sbuf_mask >> k & 1 && !bind.buf[k].bytes && !put(eu::kBtBuf + k)) return false;
    for (uint32_t k = eu::kBtImage; k < bind.image_end; ++k) {
        bool bound = false;
        for (const ImageSurf& i : bind.images) bound |= i.bti == k;
        if (!bound && !put(k)) return false;
    }
    return true;
}

// The colour in every encoding a texel may have
uint32_t snb::border_color(Batch& b, const P::Sampler& s, const HwSurf&) {
    SAMPLER_BORDER_COLOR_STATE bc;
#define CHANNEL(c, v)                                                                                 \
    bc.BorderColorFloat##c = v, bc.BorderColorFloat16##c = gpu::sw::f2h(v);                           \
    bc.BorderColorUnorm##c = gpu::sw::unorm(v, 0xff), bc.BorderColorUnorm16##c = gpu::sw::unorm(v, 0xffff); \
    bc.BorderColorSnorm16##c = static_cast<int32_t>(roundf_(gpu::fmath::clamp(v, -1.0f, 1.0f) * 32767.0f));      \
    bc.BorderColorSnorm8##c = bc.BorderColorSnorm16##c >> 8
    CHANNEL(Red, s.border[0]);
    CHANNEL(Green, s.border[1]);
    CHANNEL(Blue, s.border[2]);
    CHANNEL(Alpha, s.border[3]);
#undef CHANNEL
    return b.state_of(bc, 32);
}

void snb::fill_sampler(uint32_t* p, const P::Sampler& s, const HwSurf& t, uint32_t border_off) {
    constexpr uint32_t kWrap = 0, kClamp = 2;
    constexpr float kMaxLod = 13.0f;
    auto x = sampler_state<SAMPLER_STATE>(s, t, border_off);
    x.MinLOD = minf(x.MinLOD, kMaxLod), x.MaxLOD = minf(x.MaxLOD, kMaxLod);
    x.BaseMipLevel = static_cast<float>(t.min_lod), x.MinandMagStateNotEqual = x.MinModeFilter != x.MagModeFilter;
    x.LODPreClampEnable = SAMPLER_STATE::CLAMP_ENABLE_OGL;
    if (t.type == kSurftype1D) x.TCYAddressControlMode = kWrap; // it is looked at
    if (t.type == kSurftypeCube && s.cube_faces) // all three have to agree
        x.TCXAddressControlMode = x.TCYAddressControlMode = x.TCZAddressControlMode = kClamp;
    x.pack(p);
}

// Flush, then the state base addresses of the batch, then nothing cached from before is valid
void snb::emit_base(Batch& b) {
    constexpr uint32_t kTop = 0xfffff000;
    end_of_pipe(b);
    STATE_BASE_ADDRESS a;
    a.GeneralStateBaseAddressModifyEnable = a.SurfaceStateBaseAddressModifyEnable = a.DynamicStateBaseAddressModifyEnable = true;
    a.IndirectObjectBaseAddressModifyEnable = a.InstructionBaseAddressModifyEnable = true;
    a.GeneralStateAccessUpperBoundModifyEnable = a.DynamicStateAccessUpperBoundModifyEnable = true;
    a.IndirectObjectAccessUpperBoundModifyEnable = a.InstructionAccessUpperBoundModifyEnable = true;
    a.DynamicStateAccessUpperBound = kTop; // without a bound border colours are rejected
    if (uint32_t* p = put_cmd(b, a)) b.reloc_cmd(p + 2), b.reloc_cmd(p + 3);
    PIPE_CONTROL inv;
    inv.InstructionCacheInvalidateEnable = inv.TextureCacheInvalidationEnable = true;
    inv.ConstantCacheInvalidationEnable = inv.StateCacheInvalidationEnable = inv.VFCacheInvalidationEnable = true;
    sync(b, inv);
}

namespace {

uint32_t scratch_code(uint32_t bytes) { return static_cast<uint32_t>(__builtin_ctz(bytes)) - 10; } // 1 KiB << code

uint32_t cull_mode(abi::PipeCull c) {
    switch (c) {
    case abi::PipeCull::kNone: return T3DSTATE_SF::CULLMODE_NONE;
    case abi::PipeCull::kFront: return T3DSTATE_SF::CULLMODE_FRONT;
    case abi::PipeCull::kBack: return T3DSTATE_SF::CULLMODE_BACK;
    case abi::PipeCull::kFrontAndBack: return T3DSTATE_SF::CULLMODE_BOTH;
    }
    return T3DSTATE_SF::CULLMODE_NONE;
}

// What all draws of a batch share besides the targets
void emit_shared(Batch& b, const DrawSetup& s, uint32_t pixel) {
    T3DSTATE_DRAWING_RECTANGLE dr;
    dr.ClippedDrawingRectangleXMax = s.fb_width - 1, dr.ClippedDrawingRectangleYMax = s.fb_height - 1;
    put_cmd(b, dr);
    put_cmd(b, T3DSTATE_AA_LINE_PARAMETERS{});
    put_cmd(b, T3DSTATE_POLY_STIPPLE_OFFSET{});
    T3DSTATE_MULTISAMPLE ms;
    ms.PixelLocation = pixel, ms.NumberofMultisamples = static_cast<uint32_t>(__builtin_ctz(s.samples));
    const auto* at = P::sample_positions(4);
    ms.Sample0XOffset = at[0][0], ms.Sample0YOffset = at[0][1], ms.Sample1XOffset = at[1][0], ms.Sample1YOffset = at[1][1];
    ms.Sample2XOffset = at[2][0], ms.Sample2YOffset = at[2][1], ms.Sample3XOffset = at[3][0], ms.Sample3YOffset = at[3][1];
    put_cmd(b, ms);

}

void put_vb(Batch& b, uint32_t slot, const HwVb& v) {
    VERTEX_BUFFER_STATE x;
    x.VertexBufferIndex = slot, x.BufferPitch = v.stride, x.NullVertexBuffer = !v.size;
    if (!x.NullVertexBuffer) x.BufferStartingAddress = v.addr, x.EndAddress = v.addr + v.size - 1;
    if (v.divisor) x.BufferAccessType = VERTEX_BUFFER_STATE::INSTANCEDATA, x.InstanceDataStepRate = v.divisor;
    if (uint32_t* p = put_cmd(b, x); p && v.local) b.reloc_cmd(p + 1), b.reloc_cmd(p + 2);
}

void put_element(Batch& b, uint32_t vb, uint32_t format, uint32_t offset, const uint32_t c[4], bool edge = false) {
    VERTEX_ELEMENT_STATE e;
    e.Valid = true, e.VertexBufferIndex = vb, e.SourceElementFormat = format, e.SourceElementOffset = offset, e.EdgeFlagEnable = edge;
    e.Component0Control = c[0], e.Component1Control = c[1], e.Component2Control = c[2], e.Component3Control = c[3];
    put_cmd(b, e);
}

// The vertex shader must not take URB space of the geometry shader without a draw in between that has the URB for itself
// (PRM volume 2 part 1, 1.4.7). Nothing of it gets past the clipper; the viewport state has to be set.
void emit_gs_fence(Batch& b) {
    constexpr uint32_t k0 = 2, k1f = 3, kRgba32Float = 0, kMinEntries = 24, kPointList = 1; // VFCOMP_STORE_*
    const uint32_t header[4] = {k0, k0, k0, k0}, position[4] = {k0, k0, k0, k1f};
    T3DSTATE_URB u;
    u.VSNumberofURBEntries = kMinEntries;
    put_cmd(b, u);
    put_cmd(b, T3DSTATE_CONSTANT_VS{}), put_cmd(b, T3DSTATE_VS{});
    put_cmd(b, T3DSTATE_CONSTANT_GS{}), put_cmd(b, T3DSTATE_GS{});
    T3DSTATE_CLIP c;
    c.ClipEnable = true, c.ClipMode = T3DSTATE_CLIP::CLIPMODE_REJECT_ALL;
    put_cmd(b, c);
    T3DSTATE_VERTEX_BUFFERS vbs;
    vbs.DWordLength = VERTEX_BUFFER_STATE::kLength + 1 - T3DSTATE_VERTEX_BUFFERS::kBias;
    put_cmd(b, vbs);
    put_vb(b, kConstVb, {});
    T3DSTATE_VERTEX_ELEMENTS ves;
    ves.DWordLength = VERTEX_ELEMENT_STATE::kLength * 2 + 1 - T3DSTATE_VERTEX_ELEMENTS::kBias;
    put_cmd(b, ves);
    put_element(b, kConstVb, kRgba32Float, 0, header), put_element(b, kConstVb, kRgba32Float, 0, position);
    T3DPRIMITIVE p;
    p.PrimitiveTopologyType = kPointList, p.VertexAccessType = T3DPRIMITIVE::SEQUENTIAL;
    p.VertexCountPerInstance = p.InstanceCount = 1;
    put_cmd(b, p);
    end_of_pipe(b);
}

// Halves with a geometry program. Returns Device::gs_urb with this batch.
uint32_t emit_urb(const Device& d, Batch& b, const UrbRows& rows) {
    constexpr uint32_t kRowsPerUnit = 2;
    const Limits& l = limits(d);
    const uint32_t space = l.urb_kb * 1024 / (rows.gs ? 2 : 1);
    const auto units = [](uint32_t r) { return (r + kRowsPerUnit - 1) / kRowsPerUnit; };
    const auto entries = [&](uint32_t size, uint32_t most) { return (space / (size * 128) < most ? space / (size * 128) : most) & ~3u; };
    const uint32_t vs = units(rows.vs), gs = rows.gs ? units(rows.gs) : vs; // the size counts without entries too
    T3DSTATE_URB u;
    u.VSURBEntryAllocationSize = vs - 1, u.GSURBEntryAllocationSize = gs - 1;
    u.VSNumberofURBEntries = entries(vs, l.vs_entries), u.GSNumberofURBEntries = rows.gs ? entries(gs, l.gs_entries) : 0;
    const uint32_t vs_end = vs * u.VSNumberofURBEntries;
    uint32_t gs_urb = d.gs_urb;
    if (gs_urb && vs_end > gs_urb) emit_gs_fence(b), gs_urb = 0;
    put_cmd(b, u);
    return rows.gs && (!gs_urb || vs_end < gs_urb) ? vs_end : gs_urb;
}

// Stencil is in a buffer of its own exactly with hierarchical depth, else in that of D24_UNORM_S8_UINT or D32_FLOAT_S8X24_UINT
void emit_depth(Batch& b, const DrawSetup& s) {
    PIPE_CONTROL wait, clean;
    wait.DepthStallEnable = true, clean.DepthCacheFlushEnable = true;
    flush(b, wait), flush(b, clean), flush(b, wait);

    T3DSTATE_DEPTH_BUFFER db;
    db.SurfaceType = T3DSTATE_DEPTH_BUFFER::SURFTYPE_NULL, db.SurfaceFormat = T3DSTATE_DEPTH_BUFFER::D32_FLOAT;
    db.TiledSurface = true, db.TileWalk = T3DSTATE_DEPTH_BUFFER::TILEWALK_YMAJOR;
    T3DSTATE_HIER_DEPTH_BUFFER hz;
    T3DSTATE_STENCIL_BUFFER sb;
    T3DSTATE_CLEAR_PARAMS clear;
    if (s.has_depth) {
        const HwSurf* zs = &s.depth;
        db.SurfaceType = T3DSTATE_DEPTH_BUFFER::SURFTYPE_2D, db.SurfaceFormat = zs->format;
        db.SurfacePitch = zs->pitch - 1, db.SurfaceBaseAddress = zs->addr;
        db.Width = zs->width - 1, db.Height = zs->height - 1, db.LOD = zs->lod, db.MinimumArrayElement = zs->layer;
        db.Depth = db.RenderTargetViewExtent = zs->depth - 1;
        if (zs->hiz.bound()) {
            db.HierarchicalDepthBufferEnable = db.SeparateStencilBufferEnable = true;
            hz.SurfacePitch = zs->hiz.pitch - 1, hz.SurfaceBaseAddress = zs->hiz.addr;
            clear.DepthClearValue = clear_value<T3DSTATE_DEPTH_BUFFER>(*zs), clear.DepthClearValueValid = true;
        }
    }
    if (s.has_stencil) sb.SurfacePitch = s.stencil.pitch - 1, sb.SurfaceBaseAddress = s.stencil.addr;
    put_cmd(b, db);
    put_cmd(b, hz);
    put_cmd(b, sb);
    put_cmd(b, clear);
}

void emit_viewports(Batch& b, const DrawSetup& s) {
    constexpr float kGuardband = 8192.0f;
    struct SfClip : SF_VIEWPORT, CLIP_VIEWPORT {};
    const bool clamp = s.rs.flags & abi::kPipeRsDepthClamp;
    T3DSTATE_VIEWPORT_STATE_POINTERS p;
    p.CLIPViewportStateChange = p.SFViewportStateChange = p.CCViewportStateChange = 1;
    p.PointertoCLIP_VIEWPORT = b.states_of(s.views, 32, [&](uint32_t i) -> CLIP_VIEWPORT { return sf_viewport<SfClip>(s, s.view[i].vp, kGuardband); });
    p.PointertoSF_VIEWPORT = b.states_of(s.views, 32, [&](uint32_t i) -> SF_VIEWPORT { return sf_viewport<SfClip>(s, s.view[i].vp, kGuardband); });
    p.PointertoCC_VIEWPORT = b.states_of(s.views, 32, [&](uint32_t i) {
        const P::Viewport& v = s.view[i].vp;
        CC_VIEWPORT cc;
        cc.MinimumDepth = clamp ? minf(v.znear, v.zfar) : 0.0f, cc.MaximumDepth = clamp ? maxf(v.znear, v.zfar) : 1.0f;
        return cc;
    });
    put_cmd(b, p);
    T3DSTATE_SCISSOR_STATE_POINTERS scp;
    scp.ScissorRectPointer = b.states_of(s.views, 64, [&](uint32_t i) { return scissor_rect<SCISSOR_RECT>(s.view[i], true); });
    put_cmd(b, scp);
}

bool one_buffer(const HwSurf& zs) {
    return zs.format == T3DSTATE_DEPTH_BUFFER::D24_UNORM_S8_UINT || zs.format == T3DSTATE_DEPTH_BUFFER::D32_FLOAT_S8X24_UINT;
}

// V2P1 7.5.3.1 to 7.5.3.3
DEPTH_STENCIL_STATE op_depth(const DrawSetup& s, HizOp op) {
    DEPTH_STENCIL_STATE ds;
    ds.DepthBufferWriteEnable = true, ds.DepthTestEnable = op == HizOp::kResolve;
    ds.DepthTestFunction = cmp_func(abi::PipeCompare::kNever, kCmp);
    if (s.has_stencil) {
        ds.StencilTestEnable = ds.StencilBufferWriteEnable = true;
        ds.StencilTestFunction = cmp_func(abi::PipeCompare::kAlways, kCmp);
        ds.StencilPassDepthPassOp = stencil_op(abi::PipeStencilOp::kReplace);
        ds.StencilTestMask = ds.StencilWriteMask = 0xff;
    }
    return ds;
}

bool emit_blend(Batch& b, const DrawSetup& s, const HizOp* op) {
    constexpr uint32_t kEntry = BLEND_STATE_ENTRY::kLength;
    const bool a2c = s.ms.alpha_to_coverage, to_one = s.ms.alpha_to_one;
    const uint32_t n = s.nrt ? s.nrt : 1;
    uint32_t* q = nullptr;
    T3DSTATE_CC_STATE_POINTERS p;
    p.BLEND_STATEChange = p.DEPTH_STENCIL_STATEChange = p.ColorCalcStatePointerValid = true;
    p.PointertoBLEND_STATE = b.alloc(4 * kEntry * n, 64, &q);
    if (!q) return false;
    for (uint32_t i = 0; i < n; ++i) {
        BLEND_STATE_ENTRY e;
        if (i < s.nrt) {
            blend_entry(e, s.blend[i], s.rt[i].integer, s.rt_alpha_one[i], to_one);
            e.IndependentAlphaBlendEnable = indep_alpha(s.blend[i]);
        } else {
            e.WriteDisableRed = e.WriteDisableGreen = e.WriteDisableBlue = e.WriteDisableAlpha = true;
        }
        e.AlphaToCoverageEnable = a2c, e.AlphaToOneEnable = to_one;
        e.pack(q + kEntry * i);
    }
    COLOR_CALC_STATE cc;
    cc.BlendConstantColorRed = s.blend_color[0], cc.BlendConstantColorGreen = s.blend_color[1];
    cc.BlendConstantColorBlue = s.blend_color[2], cc.BlendConstantColorAlpha = s.blend_color[3];
    cc.StencilReferenceValue = s.ds.front.ref, cc.BackfaceStencilReferenceValue = s.ds.back.ref;
    p.ColorCalcStatePointer = b.state_of(cc, 64);

    DEPTH_STENCIL_STATE ds;
    ds.DepthTestEnable = s.has_depth && s.ds.depth_test;
    ds.DepthBufferWriteEnable = ds.DepthTestEnable && s.ds.depth_write;
    ds.DepthTestFunction = cmp_func(s.ds.depth_func, kCmp);
    if (s.ds.stencil && (s.has_stencil || (s.has_depth && one_buffer(s.depth)))) {
        const P::Stencil &f = s.ds.front, &k = s.ds.back;
        ds.StencilTestEnable = ds.DoubleSidedStencilEnable = true;
        ds.StencilBufferWriteEnable = f.writemask || k.writemask;
        ds.StencilTestFunction = cmp_func(f.func, kCmp), ds.BackfaceStencilTestFunction = cmp_func(k.func, kCmp);
        ds.StencilFailOp = stencil_op(f.fail), ds.BackfaceStencilFailOp = stencil_op(k.fail);
        ds.StencilPassDepthFailOp = stencil_op(f.zfail), ds.BackfaceStencilPassDepthFailOp = stencil_op(k.zfail);
        ds.StencilPassDepthPassOp = stencil_op(f.zpass), ds.BackfaceStencilPassDepthPassOp = stencil_op(k.zpass);
        ds.StencilTestMask = f.mask, ds.BackfaceStencilTestMask = k.mask;
        ds.StencilWriteMask = f.writemask, ds.BackfaceStencilWriteMask = k.writemask;
    }
    p.PointertoDEPTH_STENCIL_STATE = b.state_of(op ? op_depth(s, *op) : ds, 64);
    put_cmd(b, p);
    return !b.oom;
}

bool gather_constants(Batch& b, const DrawSetup& s, StageState st[3]) {
    const uint32_t base = s.draw.indexed ? static_cast<uint32_t>(s.draw.base_vertex) : s.draw.first;
    const uint32_t vdrv[4] = {base, 0, 0, 0};
    const P::CoordRows fc = P::coord_rows(s.rs.flags, s.rs.coord_row, s.fb_height);
    const uint32_t fdrv[4] = {fbits(fc.scale), fbits(fc.offset), 0, 0};
    bool copied = false;
    const auto none = [](Batch&, uint32_t, uint64_t) {}; // what is in GPU memory is pulled (HwCaps::copy_consts)
    return push_constants(b, s.vs->prog, s.stage[0], vdrv, st[0].push, copied, none) &&
           push_constants(b, s.fs->prog, s.stage[1], fdrv, st[1].push, copied, none) &&
           (!s.gs || push_constants(b, s.gs->prog, *s.gs_stage, vdrv, st[2].push, copied, none)) && !copied;
}

// Buffer 0 is relative to the dynamic state.
template <class T> void put_constants(Batch& b, uint32_t regs, uint32_t data) {
    T c;
    if (regs) c.Buffer0Valid = true, c.ConstantBody.ConstantBuffer0ReadLength = regs - 1, c.ConstantBody.PointertoConstantBuffer0 = data;
    put_cmd(b, c);
}

// A typed buffer per output, as many elements as fit completely (V4P1 3.9.11)
bool stream_surfaces(Batch& b, const DrawSetup& s, const StageState& st) {
    constexpr uint32_t kFloat[4] = {216, 133, 64, 0}; // R32_FLOAT, R32G32_FLOAT, R32G32B32_FLOAT, R32G32B32A32_FLOAT
    for (uint32_t k = 0; k < s.so.ndecl; ++k) {
        const P::StreamDecl& o = s.so.decl[k];
        const P::StreamBuffer& buf = s.so.buf[o.buffer];
        const uint32_t bytes = 4u * o.count;
        if (buf.mem.size < o.offset + bytes) continue; // without room, which the stream index limit tells the program
        const uint64_t n = (buf.mem.size - o.offset - bytes) / buf.stride + 1;
        HwSurf h;
        h.type = kSurftypeBuffer, h.format = kFloat[o.count - 1], h.pitch = buf.stride, h.addr = s.so_addr[o.buffer] + o.offset;
        h.width = n < kMaxTexelBuffer ? static_cast<uint32_t>(n) : kMaxTexelBuffer;
        uint32_t* q = nullptr;
        const uint32_t off = b.alloc(Hw::kSurf, Hw::kSurf, &q);
        if (!q) return false;
        fill_surface(q, h, false);
        b.state[st.bt / 4 + eu::kBtStream + k] = off;
    }
    return true;
}

// The vertex to go on with and the room in all buffers; the other indices count without a limit
void emit_stream_index(Batch& b, const DrawSetup& s) {
    uint32_t room = 0xffffffff;
    for (uint32_t i = 0; i < s.so.nbuf; ++i) {
        const uint64_t n = s.so.buf[i].stride ? s.so.buf[i].mem.size / s.so.buf[i].stride : 0;
        if (n < room) room = static_cast<uint32_t>(n);
    }
    for (uint32_t k = 0; k < 4; ++k) {
        T3DSTATE_GS_SVB_INDEX x;
        x.IndexNumber = k, x.StreamedVertexBufferIndex = k ? 0 : s.so_first, x.MaximumIndex = k ? 0xffffffff : room;
        put_cmd(b, x);
    }
}

bool emit_tables(Batch& b, const DrawSetup& s, StageState st[3], uint32_t null_ss) {
    if (!stage_surfaces<Hw>(b, s, s.stage[0], s.vs->prog, null_ss, st[0]) ||
        !stage_surfaces<Hw>(b, s, s.stage[1], s.fs->prog, null_ss, st[1]) ||
        !unbound_surfaces(b, s.stage[1], s.fs->prog, st[1]) ||
        (s.gs && !stage_surfaces<Hw>(b, s, *s.gs_stage, s.gs->prog, null_ss, st[2])) || !stream_surfaces(b, s, st[2]))
        return false;
    T3DSTATE_BINDING_TABLE_POINTERS bt;
    bt.VSBindingTableChange = bt.GSBindingTableChange = bt.PSBindingTableChange = true;
    bt.PointertoVSBindingTable = st[0].bt, bt.PointertoPSBindingTable = st[1].bt, bt.PointertoGSBindingTable = st[2].bt;
    put_cmd(b, bt);
    T3DSTATE_SAMPLER_STATE_POINTERS sp;
    sp.VSSamplerStateChange = sp.GSSamplerStateChange = sp.PSSamplerStateChange = 1;
    sp.PointertoVSSamplerState = st[0].samplers, sp.PointertoPSSamplerState = st[1].samplers, sp.PointertoGSSamplerState = st[2].samplers;
    put_cmd(b, sp);
    return true;
}

void emit_geometry_stages(Device& d, Batch& b, const DrawSetup& s, const StageState st[3]) {
    const Render& r = *d.r3d;
    const eu::Program& vs = s.vs->prog;
    put_constants<T3DSTATE_CONSTANT_VS>(b, vs.push_regs, st[0].push);
    T3DSTATE_VS x;
    x.KernelStartPointer = s.vs->ksp, x.BindingTableEntryCount = st[0].nbt, x.SamplerCount = sampler_count(st[0].nsamp);
    x.DispatchGRFStartRegisterForURBData = vs.grf_start, x.VertexURBEntryReadLength = vs.urb_read_regs;
    x.Enable = true, x.StatisticsEnable = s.statistics, x.MaximumNumberofThreads = limits(d).vs_threads - 1;
    if (vs.scratch) x.PerThreadScratchSpace = scratch_code(r.scratch_thread[0]), x.ScratchSpaceBasePointer = r.scratch[0].gtt;
    put_cmd(b, x);
    PIPE_CONTROL pc; // the constants of the vertex shader take effect
    pc.DepthStallEnable = pc.InstructionCacheInvalidateEnable = pc.StateCacheInvalidationEnable = true;
    flush(b, pc);

    if (s.so.nbuf) emit_stream_index(b, s);
    put_constants<T3DSTATE_CONSTANT_GS>(b, s.gs ? s.gs->prog.push_regs : 0, st[2].push);
    T3DSTATE_GS g;
    g.DispatchGRFStartRegisterForURBData = 1, g.StatisticsEnable = s.statistics, g.RenderingEnabled = 1;
    if (s.gs) {
        const eu::Program& gs = s.gs->prog;
        g.Enable = g.VectorMaskEnable = g.SOStatisticsEnable = g.SVBIPayloadEnable = true;
        g.KernelStartPointer = s.gs->ksp, g.BindingTableEntryCount = st[2].nbt, g.SamplerCount = sampler_count(st[2].nsamp);
        g.DispatchGRFStartRegisterForURBData = gs.grf_start, g.VertexURBEntryReadLength = gs.urb_read_regs;
        g.MaximumNumberofThreads = limits(d).gs_threads - 1;
        if (gs.scratch) g.PerThreadScratchSpace = scratch_code(r.scratch_thread[2]), g.ScratchSpaceBasePointer = r.scratch[2].gtt;
    }
    put_cmd(b, g);
}

// op: a rectangle in pixels, for which clipping and the viewport are off (V2P1, RECTLIST)
bool emit_raster(Batch& b, const DrawSetup& s, const eu::Program& last, bool op) {
    const eu::Program& fs = s.fs->prog;
    const bool last_pv = !(s.rs.flags & abi::kPipeRsFlatFirst), multisample = s.samples > 1 && (s.rs.flags & abi::kPipeRsMultisample);
    T3DSTATE_CLIP c;
    c.ClipEnable = c.GuardbandClipTestEnable = true, c.StatisticsEnable = s.statistics;
    c.APIMode = s.rs.flags & abi::kPipeRsClipHalfZ ? T3DSTATE_CLIP::APIMODE_D3D : T3DSTATE_CLIP::APIMODE_OGL;
    c.ViewportXYClipTestEnable = !points_or_lines(s), c.ViewportZClipTestEnable = !(s.rs.flags & abi::kPipeRsDepthClamp);
    c.MinimumPointWidth = kMinPointSize, c.MaximumPointWidth = kMaxPointSize;
    c.UserClipDistanceClipTestEnableBitmask = s.rs.clip_mask & last.clip_mask;
    c.UserClipDistanceCullTestEnableBitmask = last.cull_mask;
    c.NonPerspectiveBarycentricEnable = (fs.bary_mask & kBaryNonPersp) != 0;
    c.ForceZeroRTAIndexEnable = s.layers == 1 || !last.layer;
    c.MaximumVPIndex = last.viewport ? s.views - 1 : 0; // indices above it read as 0
    if (s.rs.flags & abi::kPipeRsDiscard) c.ClipMode = T3DSTATE_CLIP::CLIPMODE_REJECT_ALL;
    c.TriangleStripListProvokingVertexSelect = last_pv ? 2 : 0, c.TriangleFanProvokingVertexSelect = last_pv ? 2 : 1;
    c.LineStripListProvokingVertexSelect = last_pv ? 1 : 0;
    if (op) c = {}, c.ForceZeroRTAIndexEnable = true;
    put_cmd(b, c);

    T3DSTATE_SF f;
    f.NumberofSFOutputAttributes = static_cast<uint32_t>(fs.fs_inputs.size());
    const auto prim_id = [](uint32_t, SF_OUTPUT_ATTRIBUTE_DETAIL& a) {
        a.ComponentOverrideX = a.ComponentOverrideY = a.ComponentOverrideZ = a.ComponentOverrideW = true;
        a.ConstantSource = SF_OUTPUT_ATTRIBUTE_DETAIL::PRIM_ID;
    };
    if (!sbe_attributes(s, last, fs, f, f.Attribute, prim_id)) return false;
    if (op) {
        f.CullMode = T3DSTATE_SF::CULLMODE_NONE;
        put_cmd(b, f);
        return true;
    }
    f.ViewportTransformEnable = true, f.StatisticsEnable = s.statistics;
    f.FrontWinding = s.rs.flags & abi::kPipeRsFrontCcw ? T3DSTATE_SF::FRONTWINDING_CCW : T3DSTATE_SF::FRONTWINDING_CW;
    f.CullMode = cull_mode(s.rs.cull), f.ScissorRectangleEnable = true;
    f.FrontFaceFillMode = fill_mode(s.rs.poly_front), f.BackFaceFillMode = fill_mode(s.rs.poly_back);
    f.GlobalDepthOffsetEnableSolid = s.rs.flags & abi::kPipeRsOffsetFill;
    f.GlobalDepthOffsetEnableWireframe = s.rs.flags & abi::kPipeRsOffsetLine;
    f.GlobalDepthOffsetEnablePoint = s.rs.flags & abi::kPipeRsOffsetPoint;
    f.GlobalDepthOffsetConstant = s.rs.offset_units * 2.0f, f.GlobalDepthOffsetScale = s.rs.offset_factor;
    f.GlobalDepthOffsetClamp = s.rs.offset_clamp;
    if (multisample) f.MultisampleRasterizationMode = T3DSTATE_SF::MSRASTMODE_ON_PATTERN;
    const bool smooth = (s.rs.flags & abi::kPipeRsLineSmooth) && !multisample;
    f.AntialiasingEnable = smooth, f.AALineDistanceMode = T3DSTATE_SF::AALINEDISTANCE_TRUE;
    f.LineEndCapAntialiasingRegionWidth = smooth ? T3DSTATE_SF::_10pixels : T3DSTATE_SF::_05pixels;
    const float width = smooth || multisample ? s.rs.line_width : roundf_(s.rs.line_width);
    f.LineWidth = width < 1.5f && !multisample ? 0.0f : minf(width, kMaxLineWidth); // 0: one pixel wide
    const bool prog = (s.rs.flags & abi::kPipeRsProgPointSize) && last.point_size;
    f.PointWidthSource = prog ? T3DSTATE_SF::Vertex : T3DSTATE_SF::State;
    f.PointWidth = clampf(s.rs.point_size, kMinPointSize, kMaxPointSize);
    f.TriangleStripListProvokingVertexSelect = c.TriangleStripListProvokingVertexSelect;
    f.TriangleFanProvokingVertexSelect = c.TriangleFanProvokingVertexSelect;
    f.LineStripListProvokingVertexSelect = c.LineStripListProvokingVertexSelect;
    put_cmd(b, f);
    if (s.rs.flags & abi::kPipeRsPolyStipple) {
        T3DSTATE_POLY_STIPPLE_PATTERN pp;
        const bool ll = s.rs.flags & abi::kPipeRsFragCoordLowerLeft;
        for (uint32_t k = 0; k < 32; ++k) pp.PatternRow[k] = s.rs.poly_stipple[(ll ? s.fb_height - 1 - k : k) & 31];
        put_cmd(b, pp);
    }
    if (s.rs.flags & abi::kPipeRsLineStipple) {
        T3DSTATE_LINE_STIPPLE ls;
        ls.LineStipplePattern = s.rs.line_pattern, ls.LineStippleRepeatCount = s.rs.line_factor;
        ls.LineStippleInverseRepeatCount = 1.0f / static_cast<float>(s.rs.line_factor);
        put_cmd(b, ls);
    }
    return true;
}

void emit_pixel(Device& d, Batch& b, const DrawSetup& s, const StageState& st, const HizOp* op) {
    const eu::Program& fs = s.fs->prog;
    const Render& r = *d.r3d;
    const bool a2c = s.ms.alpha_to_coverage;
    bool writable = false;
    for (uint32_t i = 0; i < s.nrt; ++i) writable |= s.blend[i].color_mask != 0;
    T3DSTATE_SAMPLE_MASK sm;
    sm.SampleMask = s.ms.mask & ((1u << s.samples) - 1);
    put_cmd(b, sm);
    put_constants<T3DSTATE_CONSTANT_PS>(b, fs.push_regs, st.push);

    T3DSTATE_WM x;
    x.StatisticsEnable = s.statistics;
    if (op) {
        x.DepthBufferClear = *op == HizOp::kClear, x.DepthBufferResolveEnable = *op == HizOp::kResolve;
        x.HierarchicalDepthBufferResolveEnable = *op == HizOp::kAmbiguate;
    }
    x.KernelStartPointer0 = s.fs->ksp, x.BindingTableEntryCount = st.nbt, x.SamplerCount = sampler_count(st.nsamp);
    // Sample masks need SIMD16 and depth that for pixels, so a program with both runs for samples
    const bool by_sample = s.samples > 1 && (fs.per_sample || (fs.sample_mask && fs.writes_depth));
    const bool wide = fs.simd == 16 || (by_sample && fs.simd16); // samples have one kernel, as has SIMD16 alone
    x._8PixelDispatchEnable = !wide, x._16PixelDispatchEnable = wide;
    x.DispatchGRFStartRegisterForConstantSetupData0 = wide && fs.simd16 ? fs.grf_start16 : fs.grf_start;
    if (wide) x.KernelStartPointer0 = s.fs->ksp + fs.simd16;
    if (fs.simd16) { // beside SIMD8 the 16 pixel kernel is number 2
        x._16PixelDispatchEnable = true, x.KernelStartPointer2 = s.fs->ksp + fs.simd16;
        x.DispatchGRFStartRegisterForConstantSetupData2 = fs.grf_start16;
    }
    if (fs.scratch) x.PerThreadScratchSpace = scratch_code(r.scratch_thread[1]), x.ScratchSpaceBasePointer = r.scratch[1].gtt;
    x.MaximumNumberofThreads = limits(d).wm_threads - 1;
    x.NumberofSFOutputAttributes = static_cast<uint32_t>(fs.fs_inputs.size());
    x.BarycentricInterpolationMode = fs.bary_mask;
    x.PointRasterizationRule = T3DSTATE_WM::RASTRULE_UPPER_RIGHT;
    x.LineAntialiasingRegionWidth = T3DSTATE_WM::_10pixels, x.LineEndCapAntialiasingRegionWidth = T3DSTATE_WM::_05pixels;
    x.LineStippleEnable = s.rs.flags & abi::kPipeRsLineStipple, x.PolygonStippleEnable = s.rs.flags & abi::kPipeRsPolyStipple;
    x.PixelShaderUsesSourceDepth = fs.src_depth, x.PixelShaderUsesSourceW = fs.src_w, x.PixelShaderComputedDepth = fs.writes_depth;
    if (fs.pos_offset) x.PositionXYOffsetSelect = T3DSTATE_WM::POSOFFSET_SAMPLE;
    if (fs.at_sample) x.PositionZWInterpolationMode = T3DSTATE_WM::INTERP_SAMPLE;
    x.oMaskPresenttoRenderTarget = fs.sample_mask;
    x.PixelShaderKillsPixel = fs.kills || a2c || fs.sample_mask;
    x.ThreadDispatchEnable = writable || fs.writes_depth || x.PixelShaderKillsPixel || fs.stores;
    x.DualSourceBlendEnable = fs.dual_source && s.nrt && s.blend[0].enable && s.blend[0].dual_source();
    if (s.samples > 1) {
        if (s.rs.flags & abi::kPipeRsMultisample) x.MultisampleRasterizationMode = T3DSTATE_WM::MSRASTMODE_ON_PATTERN;
        x.MultisampleDispatchMode = by_sample ? T3DSTATE_WM::MSDISPMODE_PERSAMPLE : T3DSTATE_WM::MSDISPMODE_PERPIXEL;
    }
    put_cmd(b, x);
}

void emit_vertex_fetch(Batch& b, const DrawSetup& s, const eu::Program& vs) {
    constexpr uint32_t kSrc = 1, k0 = 2, k1f = 3, k1i = 4, kVid = 5, kIid = 6; // VFCOMP_STORE_*
    constexpr uint32_t kRgba32Uint = 2, kRg32Uint = 135, kR8Uint = 323;
    HwVb cvb;
    cvb.local = true, cvb.size = P::kMaxAttribs * kSlotBytes;
    cvb.addr = b.put(s.elem_const, cvb.size, 64);

    const auto nattr = static_cast<uint32_t>(vs.vs_attrs.size());
    const bool ids = vs.vertex_id || vs.instance_id || !nattr; // at least one element
    uint32_t used = 0;
    for (const eu::VsAttr& a : vs.vs_attrs)
        if (a.index < P::kMaxAttribs && s.elem_valid[a.index]) used |= 1u << s.elem[a.index].vb;
    const uint32_t nvb = static_cast<uint32_t>(__builtin_popcount(used)) + 1 + s.edge_flags;
    T3DSTATE_VERTEX_BUFFERS vbs;
    vbs.DWordLength = VERTEX_BUFFER_STATE::kLength * nvb + 1 - T3DSTATE_VERTEX_BUFFERS::kBias;
    put_cmd(b, vbs);
    for (uint32_t i = 0; i < P::kMaxVertexBuffers; ++i)
        if (used >> i & 1) put_vb(b, i, s.vb[i]);
    if (s.edge_flags) put_vb(b, kEdgeVb, s.edge);
    put_vb(b, kConstVb, cvb);

    T3DSTATE_VERTEX_ELEMENTS ves;
    ves.DWordLength = VERTEX_ELEMENT_STATE::kLength * (nattr + ids + s.edge_flags) + 1 - T3DSTATE_VERTEX_ELEMENTS::kBias;
    put_cmd(b, ves);
    for (const eu::VsAttr& a : vs.vs_attrs) {
        uint32_t c[4] = {kSrc, kSrc, kSrc, kSrc};
        if (a.index < P::kMaxAttribs && s.elem_valid[a.index]) {
            const HwElem& h = s.elem[a.index];
            for (uint32_t k = h.comps; k < 4; ++k) c[k] = k < 3 ? k0 : h.integer ? k1i : k1f;
            put_element(b, h.vb, h.format, h.offset, c);
        } else {
            put_element(b, kConstVb, kRgba32Uint, (a.index < P::kMaxAttribs ? a.index : 0) * kSlotBytes, c);
        }
    }
    if (ids) {
        const uint32_t c[4] = {k0, k0, vs.vertex_id ? kVid : k0, vs.instance_id ? kIid : k0};
        put_element(b, kConstVb, kRg32Uint, 0, c);
    }
    if (s.edge_flags) { // has to be the last element
        const uint32_t c[4] = {kSrc, k0, k0, k0};
        put_element(b, kEdgeVb, kR8Uint, 0, c, true);
    }
}

// DevSNBCO+: set where hierarchical depth is on without depth statistics and operation, only with an idle pipeline (V2P1,
// 3DSTATE_WM, Statistics Enable)
void no_depth_count(Batch& b, bool on) {
    constexpr uint32_t kBit = 1u << 7;
    end_of_pipe(b);
    MI_LOAD_REGISTER_IMM l;
    l.RegisterOffset = reg::kChicken3d, l.DataDWord = on ? intel::masked_en(kBit) : intel::masked_dis(kBit);
    put_cmd(b, l);
}

// pixel: T3DSTATE_MULTISAMPLE::PixelLocation; op: the operation that the rectangle is for
bool draw_at(Device& d, Batch& b, const DrawSetup& s, bool next, const UrbRows& rows, uint32_t pixel, const HizOp* op = nullptr) {
    if (!s.vs || !s.fs || (s.so.nbuf && !s.gs) || s.vs->prog.vue_slots > 4 * rows.vs) return false;
    if (s.gs && s.gs->prog.gs_entry_rows > rows.gs) return false;
    if (s.has_stencil && !(s.has_depth && s.depth.hiz.bound())) return false;
    const eu::Program& vs = s.vs->prog;
    StageState st[3]; // VS, PS, GS

    // binding tables first: their pointers are 64 KB offsets from the surface state base
    st[0].nbt = bt_entries(vs, false, 0), st[1].nbt = bt_entries(s.fs->prog, true, s.nrt, s.stage[1].image_end);
    if (s.gs) st[2].nbt = s.so.ndecl ? eu::kBtStream + s.so.ndecl : bt_entries(s.gs->prog, false, 0);
    for (StageState& x : st) {
        uint32_t* q = nullptr;
        x.bt = b.alloc((x.nbt ? x.nbt : 1) * 4, 32, &q);
        if (!q || x.bt >= 0x10000) return false;
    }
    HwSurf none;
    none.width = s.fb_width, none.height = s.fb_height, none.depth = s.layers;
    if (s.has_depth) none = s.depth; // has to agree in size and level
    none.type = kSurftypeNull, none.addr = 0;
    uint32_t* nq = nullptr;
    const uint32_t null_ss = b.alloc(Hw::kSurf, Hw::kSurf, &nq);
    if (!nq) return false;
    fill_surface(nq, none, true);

    if (!next) emit_base(b);
    const bool uncounted = !op && !s.statistics && s.has_depth && s.depth.hiz.bound();
    if (uncounted) no_depth_count(b, true);
    before_flush(b);
    if (!next) emit_shared(b, s, pixel), emit_depth(b, s);
    emit_viewports(b, s);
    const uint32_t gs_urb = next ? d.gs_urb : emit_urb(d, b, rows);
    if (!emit_blend(b, s, op) || !gather_constants(b, s, st) || !emit_tables(b, s, st, null_ss)) return false;
    emit_geometry_stages(d, b, s, st);
    if (!emit_raster(b, s, s.gs ? s.gs->prog : vs, op != nullptr)) return false;
    emit_pixel(d, b, s, st[1], op);
    emit_vertex_fetch(b, s, vs);

    if (s.draw.indexed) {
        if (!s.ib_size) return false;
        T3DSTATE_INDEX_BUFFER ib;
        ib.IndexFormat = s.ib_bytes / 2, ib.CutIndexEnable = s.ib_restart;
        ib.BufferStartingAddress = s.ib_addr, ib.BufferEndingAddress = s.ib_addr + s.ib_size - 1;
        put_cmd(b, ib);
    }
    T3DSTATE_VF_STATISTICS vst;
    vst.StatisticsEnable = s.statistics;
    put_cmd(b, vst);
    store_counts(b, s, false, s.so_count);
    if (s.passed.gtt) { // the program adds to the second value
        before_flush(b);
        PIPE_CONTROL zero;
        zero.PostSyncOperation = PIPE_CONTROL::WriteImmediateData;
        flush(b, zero, s.passed.gtt), flush(b, zero, s.passed.gtt + 8);
    }
    T3DPRIMITIVE p;
    p.PrimitiveTopologyType = op ? kRectList : topology(s);
    p.VertexAccessType = s.draw.indexed ? T3DPRIMITIVE::RANDOM : T3DPRIMITIVE::SEQUENTIAL;
    p.InstanceCount = s.draw.instances, p.StartInstanceLocation = s.draw.base_instance;
    p.BaseVertexLocation = s.draw.indexed ? s.draw.base_vertex : 0;
    const DrawPart all{s.draw.first, s.draw.count};
    for (uint32_t i = 0; i < (s.parts ? s.parts : 1); ++i) {
        const DrawPart& part = s.parts ? s.part[i] : all;
        p.VertexCountPerInstance = part.count, p.StartVertexLocation = part.first;
        put_cmd(b, p);
    }
    store_counts(b, s, true, s.so_count ? s.so_count + 8 : 0);
    if (uncounted) no_depth_count(b, false);
    if (b.oom) return false;
    d.gs_urb = gs_urb;
    return true;
}

bool draw(Device& d, Batch& b, const DrawSetup& s, bool next, const UrbRows& rows) {
    return draw_at(d, b, s, next, rows, T3DSTATE_MULTISAMPLE::CENTER);
}

// Written once the commands before it have finished and their targets are flushed
void timestamp(Batch& b, uint64_t addr) {
    before_flush(b);
    PIPE_CONTROL pc;
    pc.RenderTargetCacheFlushEnable = pc.DepthCacheFlushEnable = pc.CommandStreamerStallEnable = true;
    pc.PostSyncOperation = PIPE_CONTROL::WriteTimestamp;
    flush(b, pc, addr);
}

void threads(const Device& d, uint32_t n[3]) {
    const Limits& l = limits(d);
    n[0] = l.vs_threads, n[1] = l.wm_threads, n[2] = l.gs_threads;
}

} // namespace

bool emit_hiz60(Device& d, Batch& b, const HwSurf& depth, HizOp op, const HwSurf* stencil, uint8_t value) {
    auto* s = gpu::make<DrawSetup>();
    if (!s) return false;
    const uint32_t w = (depth.level_w() + 7) & ~7u, h = (depth.level_h() + 3) & ~3u;
    const float x = static_cast<float>(w), y = static_cast<float>(h);
    const float v[3][4] = {{x, y, 0, 1}, {0, y, 0, 1}, {0, 0, 0, 1}};
    s->vb[0].addr = b.put(v, sizeof(v), 64), s->vb[0].size = sizeof(v), s->vb[0].stride = sizeof(v[0]), s->vb[0].local = true;
    s->elem_valid[0] = true; // R32G32B32A32_FLOAT
    s->vs = d.r3d->rect_vs, s->fs = d.r3d->empty_fs;
    s->draw.prim = abi::PipePrim::kTriangles, s->draw.count = 3, s->draw.instances = 1;
    s->view[0].vp = {0, 0, x, y, 0, 1}, s->fb_width = w, s->fb_height = h;
    s->has_depth = true, s->depth = depth, s->depth.depth = 1;
    if (!depth.lod) s->depth.width = w, s->depth.height = h;
    if (stencil) s->has_stencil = true, s->stencil = *stencil, s->ds.front.ref = s->ds.back.ref = value;
    const bool ok = draw_at(d, b, *s, false, {}, T3DSTATE_MULTISAMPLE::CENTER, &op);
    gpu::destroy(s);
    PIPE_CONTROL wait, clean;
    wait.DepthStallEnable = true, clean.DepthCacheFlushEnable = true;
    before_flush(b), flush(b, wait), flush(b, clean);
    return ok && !b.oom;
}

constexpr StateGen kState60 = {draw, end_of_pipe, timestamp, threads};

// The first draw after the graphics voltage was 0, so neither a reset nor RC6 needs it again: a point at 0, 0 that tests depth
// and writes nothing (PRM volume 2 part 1, chapter 8, BK83 and BJ84). The manual gives the addresses, every GTT entry is valid.
void power_up60(Device& d) {
    constexpr uint32_t kSize = 32, kColorAt = 0x10000, kDepthAt = 0x20000; // a page of Y tiles
    const uint32_t black[4] = {};
    const float at[4] = {-1.0f, -1.0f, 0.0f, 1.0f};
    auto* s = gpu::make<DrawSetup>();
    if (!s) return;
    s->vs = d.r3d->rect_vs, s->fs = d.r3d->rect_const;
    __builtin_memcpy(s->elem_const[0], at, sizeof(at));
    s->nrt = 1, s->rt[0].type = kSurftypeNull;
    s->rt[0].addr = kColorAt, s->rt[0].pitch = kSize * 4, s->rt[0].width = s->rt[0].height = kSize;
    s->has_depth = true, s->depth.format = T3DSTATE_DEPTH_BUFFER::D32_FLOAT;
    s->depth.addr = kDepthAt, s->depth.pitch = kSize * 4, s->depth.width = s->depth.height = kSize;
    s->ds.depth_test = true, s->ds.depth_write = false, s->ds.depth_func = abi::PipeCompare::kAlways;
    s->view[0].vp = {0, 0, kSize, kSize, 0, 1}, s->fb_width = s->fb_height = kSize;
    s->stage[1].cb[0].cpu = reinterpret_cast<const uint8_t*>(black), s->stage[1].cb[0].bytes = sizeof(black);
    s->draw.prim = abi::PipePrim::kPoints, s->draw.count = s->draw.instances = 1;
    Batch b;
    uint32_t* end = draw_at(d, b, *s, false, {}, T3DSTATE_MULTISAMPLE::UL_CORNER) ? b.dw(2) : nullptr;
    gpu::destroy(s);
    const uint64_t state = (b.state.size() * 4 + 63) & ~uint64_t{63};
    const Mem m = end ? mem_alloc(d, state + b.cmd.size() * 4, true) : Mem{};
    if (!m) return d.log("render: no draw after power up");
    end[0] = kMiBatchEnd;
    for (uint32_t at : b.relocs) (at & kRelocState ? b.state[at & ~kRelocState] : b.cmd[at]) += static_cast<uint32_t>(m.gtt);
    auto* p = reinterpret_cast<volatile uint32_t*>(mem_cpu(d, m));
    for (size_t i = 0; i < b.state.size(); ++i) p[i] = abi::cpu_to_le32(b.state[i]);
    for (size_t i = 0; i < b.cmd.size(); ++i) p[state / 4 + i] = abi::cpu_to_le32(b.cmd[i]);
    d.rcs->prologue = m.gtt + state;
}

} // namespace fb::gen6
