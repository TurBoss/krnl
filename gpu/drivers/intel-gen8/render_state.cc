// Intel Gen8 to Gen11 3D pipeline state: one complete state set and 3DPRIMITIVE per batch, the stores and timestamps
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The order of the commands follows the intel-xe driver; fields and restrictions come from the PRMs: BDW vol 2b and 7,
// SKL vol 2a and 7, ICL vol 2a and 9 (field references by command name).

#include "render_cmd.h"

namespace fb::gen8 {

namespace {

using namespace gx;

// BDW vol 2c: CL_INVOCATION_COUNT, SO_PRIM_STORAGE_NEEDED0..3, SO_NUM_PRIMS_WRITTEN0..3 (64 bits each)
constexpr uint32_t kClInvocationCount = 0x2338, kSoPrimStorageNeeded0 = 0x5240, kSoNumPrimsWritten0 = 0x5200;

// BDW vol 2d SURFACE_FORMAT: BC1-7, FXT1, ETC1/2 and EAC, whose QPitch BDW counts in pixel rows (RENDER_SURFACE_STATE)
bool bdw_compressed(uint32_t f) {
    return f == 0x180 || (f >= 0x186 && f <= 0x18d) || f == 0x191 || f == 0x192 || f == 0x199 || f == 0x19a ||
           (f >= 0x1a1 && f <= 0x1a4) || (f >= 0x1a9 && f <= 0x1af) || (f >= 0x1c0 && f <= 0x1c3);
}

// CS stall with the pixel scoreboard, which a CS stall needs one of (PIPE_CONTROL Command Streamer Stall Enable)
template <uint32_t G> void cs_stall(Batch& b) {
    PIPE_CONTROL<G> pc;
    pc.CommandStreamerStallEnable = pc.StallAtPixelScoreboard = true;
    put_cmd(b, pc);
}

} // namespace

template <uint32_t G> void pipe_control(Batch& b, PIPE_CONTROL<G> pc, uint32_t scratch) {
    pc.DestinationAddressType = PIPE_CONTROL<G>::DAT_PPGTT;
    if (pc.PostSyncOperation) pc.Address = scratch;
    if (uint32_t* p = put_cmd(b, pc); p && pc.PostSyncOperation) b.reloc_cmd(p + 2);
}

// Caches written back and the pipeline drained
template <uint32_t G> void end_of_pipe(Batch& b, uint32_t scratch) {
    PIPE_CONTROL<G> pc;
    pc.CommandStreamerStallEnable = pc.RenderTargetCacheFlushEnable = pc.DepthCacheFlushEnable = pc.DCFlushEnable = true;
    pc.TileCacheFlushEnable = G >= 110; // ICL: with CS stall, render target and depth flush
    pc.PostSyncOperation = PIPE_CONTROL<G>::WriteImmediateData;
    pipe_control(b, pc, scratch);
}

// STATE_BASE_ADDRESS (16, 19, 22 dwords) with surface and dynamic state at the chunk, everything else at 0
template <uint32_t G> void base_addresses(Batch& b, uint32_t scratch) {
    end_of_pipe<G>(b, scratch);
    STATE_BASE_ADDRESS<G> a;
    a.GeneralStateBaseAddressModifyEnable = a.SurfaceStateBaseAddressModifyEnable = true;
    a.DynamicStateBaseAddressModifyEnable = a.IndirectObjectBaseAddressModifyEnable = true;
    a.InstructionBaseAddressModifyEnable = true;
    a.GeneralStateMOCS = a.StatelessDataPortAccessMOCS = a.SurfaceStateMOCS = a.DynamicStateMOCS = kMocs<G>;
    a.IndirectObjectMOCS = a.InstructionMOCS = kMocs<G>;
    // BDW vol 14: General State Buffer Size must not be 0
    a.GeneralStateBufferSizeModifyEnable = a.DynamicStateBufferSizeModifyEnable = true;
    a.IndirectObjectBufferSizeModifyEnable = a.InstructionBuffersizeModifyEnable = true;
    a.GeneralStateBufferSize = a.DynamicStateBufferSize = a.IndirectObjectBufferSize = a.InstructionBufferSize = 0xfffff;
    // SKL vol 14 WaBindlessSurfaceStateModifyEnable: the command keeps its length only with the bindless bases modified
    a.BindlessSurfaceStateBaseAddressModifyEnable = G >= 90, a.BindlessSurfaceStateMOCS = kMocs<G>;
    a.BindlessSamplerStateBaseAddressModifyEnable = G >= 110, a.BindlessSamplerStateMOCS = kMocs<G>;
    if (uint32_t* p = put_cmd(b, a)) b.reloc_cmd(p + 4), b.reloc_cmd(p + 6);
    // SKL/KBL WaPipeControlBeforeVFCacheInvalidation: an empty PIPE_CONTROL first
    if constexpr (G == 90) put_cmd(b, PIPE_CONTROL<G>{});
    PIPE_CONTROL<G> inv; // VF invalidation needs a post-sync operation (PIPE_CONTROL VF Cache Invalidation Enable)
    inv.CommandStreamerStallEnable = inv.TextureCacheInvalidationEnable = inv.ConstantCacheInvalidationEnable = true;
    inv.StateCacheInvalidationEnable = inv.VFCacheInvalidationEnable = inv.InstructionCacheInvalidateEnable = true;
    inv.PostSyncOperation = PIPE_CONTROL<G>::WriteImmediateData;
    pipe_control(b, inv, scratch);
}

template <uint32_t G> void lri(Batch& b, uint32_t reg, uint32_t v) {
    MI_LOAD_REGISTER_IMM<G> l;
    l.RegisterOffset = reg, l.DataDWord = v;
    put_cmd(b, l);
}

// A 64-bit counter of the command streamer, by CountKind; only stream 0 reaches the clipper
template <uint32_t G> void store_counter(Batch& b, uint32_t kind, uint64_t addr) {
    const uint32_t reg = kind >= kCountStats       ? stat_register(kind)
                         : kind == kCountGenerated ? kClInvocationCount
                         : kind < kCountWritten    ? kSoPrimStorageNeeded0 + 8 * (kind - kCountGenerated)
                                                   : kSoNumPrimsWritten0 + 8 * (kind - kCountWritten);
    for (uint32_t k = 0; k < 8; k += 4) {
        MI_STORE_REGISTER_MEM<G> m;
        m.RegisterAddress = reg + k, m.MemoryAddress = addr + k;
        put_cmd(b, m);
    }
}

template <uint32_t G> void copy_dword(Batch& b, uint32_t to, uint64_t from) {
    MI_COPY_MEM_MEM<G> m;
    m.DestinationMemoryAddress = to, m.SourceMemoryAddress = from;
    if (uint32_t* x = put_cmd(b, m)) b.reloc_cmd(x + 1);
}

// RENDER_SURFACE_STATE of the subset the driver uses
template <uint32_t G> void fill_rss(uint32_t* p, const HwSurf& h, bool rt) {
    using R = RENDER_SURFACE_STATE<G>;
    R r;
    r.SurfaceType = h.type;
    if (h.type == kSurftypeNull) {
        r.SurfaceFormat = 0xd7; // R32_UINT
        r.TileMode = R::YMAJOR;
        r.Width = h.width - 1, r.Height = h.height - 1;
        r.Depth = r.RenderTargetViewExtent = h.depth - 1, r.SurfaceArray = h.depth > 1;
        r.pack(p);
        return;
    }
    r.SurfaceFormat = h.format, r.MOCS = kMocs<G>;
    r.ShaderChannelSelectRed = h.swizzle[0], r.ShaderChannelSelectGreen = h.swizzle[1];
    r.ShaderChannelSelectBlue = h.swizzle[2], r.ShaderChannelSelectAlpha = h.swizzle[3];
    r.SurfaceBaseAddress = h.addr;
    if (h.type == kSurftypeBuffer) { // elements of pitch bytes: width 6:0, height 20:7, depth from bit 21 of n
        const uint32_t n = h.width - 1;
        r.SurfaceVerticalAlignment = R::VALIGN_4, r.SurfaceHorizontalAlignment = R::HALIGN_4;
        r.Width = n & 0x7f, r.Height = (n >> 7) & 0x3fff, r.Depth = n >> 21;
        r.SurfacePitch = h.pitch - 1;
        r.pack(p);
        return;
    }
    // SKL vol 5: 1D surfaces are linear, a tiled one is described as 2D (WaDisable1DDepthStencil)
    if (G >= 90 && h.type == kSurftype1D && (h.tiled_y || h.tiled_x)) r.SurfaceType = kSurftype2D;
    r.TileMode = h.tiled_y ? R::YMAJOR : h.tiled_x ? R::XMAJOR : R::LINEAR;
    r.SurfaceHorizontalAlignment = static_cast<uint32_t>(__builtin_ctz(h.halign)) - 1; // HALIGN_4 is 1, 8 and 16 follow
    r.SurfaceVerticalAlignment = static_cast<uint32_t>(__builtin_ctz(h.valign)) - 1;
    r.Width = h.width - 1, r.Height = h.height - 1;
    r.SurfacePitch = r.SurfaceType == kSurftype1D && r.TileMode == R::LINEAR ? 0 : h.pitch - 1; // ignored for linear 1D
    // BDW counts the QPitch of compressed formats in pixel rows, the layouts in rows of blocks
    r.SurfaceQPitch = (G == 80 && bdw_compressed(h.format) ? h.qpitch * 4 : h.qpitch) >> 2;
    r.NumberofMultisamples = static_cast<uint32_t>(__builtin_ctz(h.samples)); // MSFMT_MSS: a slice per sample
    if (h.interleaved) r.MultisampledSurfaceStorageFormat = R::MSFMT_DEPTH_STENCIL;
    r.EnableUnormPathInColorPipe = !h.integer;
    r.CubeFaceEnablePositiveZ = r.CubeFaceEnableNegativeZ = r.CubeFaceEnablePositiveY = true;
    r.CubeFaceEnableNegativeY = r.CubeFaceEnablePositiveX = r.CubeFaceEnableNegativeX = true;
    r.MipTailStartLOD = 15; // no tiled resources
    const uint32_t layers = h.type == kSurftypeCube ? h.depth / 6 : h.depth;
    r.SurfaceArray = h.type != kSurftype3D && layers > 1;
    r.MinimumArrayElement = h.layer;
    if (rt) {
        r.MIPCountLOD = h.lod;
        r.Depth = h.type == kSurftype3D && h.volume ? h.volume - 1 : h.depth - 1;
    } else {
        r.MIPCountLOD = h.levels - 1, r.SurfaceMinLOD = h.min_lod;
        r.Depth = layers ? layers - 1 : 0;
    }
    r.RenderTargetViewExtent = h.depth - 1; // also of typed access
    r.pack(p);
}

// RAW buffer for pulled constants and storage: bytes rounded up to dwords, elements of one byte
template <uint32_t G> void fill_raw(uint32_t* p, uint64_t addr, uint32_t bytes) {
    using R = RENDER_SURFACE_STATE<G>;
    R r;
    const uint32_t a = (bytes + 3) & ~3u, n = a + (a - bytes) - 1;
    r.SurfaceType = R::SURFTYPE_BUFFER, r.SurfaceFormat = 0x1ff; // RAW
    r.SurfaceVerticalAlignment = R::VALIGN_4, r.SurfaceHorizontalAlignment = R::HALIGN_4;
    r.Width = n & 0x7f, r.Height = (n >> 7) & 0x3fff, r.Depth = n >> 21;
    r.MOCS = kMocs<G>;
    r.ShaderChannelSelectRed = 4, r.ShaderChannelSelectGreen = 5, r.ShaderChannelSelectBlue = 6, r.ShaderChannelSelectAlpha = 7;
    r.SurfaceBaseAddress = addr;
    r.pack(p);
}

// SAMPLER_BORDER_COLOR_STATE: the 32 bits of each channel, which integer formats read as integers
template <uint32_t G> uint32_t border_color(Batch& b, const P::Sampler& s, const HwSurf&) {
    SAMPLER_BORDER_COLOR_STATE<G> bc;
    bc.BorderColorFloatRed = s.border[0], bc.BorderColorFloatGreen = s.border[1];
    bc.BorderColorFloatBlue = s.border[2], bc.BorderColorFloatAlpha = s.border[3];
    return b.state_of(bc, 64);
}

template <uint32_t G> void fill_sampler(uint32_t* p, const P::Sampler& s, const HwSurf& t, uint32_t border_off) {
    auto x = sampler_state<SAMPLER_STATE<G>>(s, t, border_off);
    x.LODPreClampMode = SAMPLER_STATE<G>::CLAMP_MODE_OGL;
    x.pack(p);
}

// The sample positions of the API. ICL vol 2a 3DSTATE_SAMPLE_PATTERN: 32 PIPE_CONTROLs with post-sync writes follow.
template <uint32_t G> void sample_pattern(Batch& b, uint32_t scratch) {
    T3DSTATE_SAMPLE_PATTERN<G> p;
    p._1xSample0XOffset = p._1xSample0YOffset = 0.5f;
#define GEN8_SAMPLE(n, s) p._##n##xSample##s##XOffset = P::sample_positions(n)[s][0], p._##n##xSample##s##YOffset = P::sample_positions(n)[s][1]
    GEN8_SAMPLE(2, 0), GEN8_SAMPLE(2, 1);
    GEN8_SAMPLE(4, 0), GEN8_SAMPLE(4, 1), GEN8_SAMPLE(4, 2), GEN8_SAMPLE(4, 3);
    GEN8_SAMPLE(8, 0), GEN8_SAMPLE(8, 1), GEN8_SAMPLE(8, 2), GEN8_SAMPLE(8, 3);
    GEN8_SAMPLE(8, 4), GEN8_SAMPLE(8, 5), GEN8_SAMPLE(8, 6), GEN8_SAMPLE(8, 7);
    GEN8_SAMPLE(16, 0), GEN8_SAMPLE(16, 1), GEN8_SAMPLE(16, 2), GEN8_SAMPLE(16, 3);
    GEN8_SAMPLE(16, 4), GEN8_SAMPLE(16, 5), GEN8_SAMPLE(16, 6), GEN8_SAMPLE(16, 7);
    GEN8_SAMPLE(16, 8), GEN8_SAMPLE(16, 9), GEN8_SAMPLE(16, 10), GEN8_SAMPLE(16, 11);
    GEN8_SAMPLE(16, 12), GEN8_SAMPLE(16, 13), GEN8_SAMPLE(16, 14), GEN8_SAMPLE(16, 15);
#undef GEN8_SAMPLE
    put_cmd(b, p);
    if constexpr (G >= 110) {
        PIPE_CONTROL<G> pc;
        pc.PostSyncOperation = PIPE_CONTROL<G>::WriteImmediateData;
        for (uint32_t i = 0; i < 32; ++i) pipe_control(b, pc, scratch);
    }
}

// L3 allocation from a batch (L3CNTLREG is in the BDW/SKL vol 6 batch whitelist): data written back and read caches
// invalidated before (vol 7 L3 Cache and URB), a stall after
template <uint32_t G> void l3_config(Batch& b, uint32_t value, uint32_t scratch) {
    PIPE_CONTROL<G> pc;
    pc.CommandStreamerStallEnable = pc.DCFlushEnable = true;
    pc.TextureCacheInvalidationEnable = pc.ConstantCacheInvalidationEnable = pc.StateCacheInvalidationEnable = true;
    pc.InstructionCacheInvalidateEnable = true;
    put_cmd(b, pc);
    PIPE_CONTROL<G> wb;
    wb.CommandStreamerStallEnable = wb.DCFlushEnable = true;
    put_cmd(b, wb);
    lri<G>(b, kL3Cntl, value);
    PIPE_CONTROL<G> after;
    after.CommandStreamerStallEnable = true, after.PostSyncOperation = PIPE_CONTROL<G>::WriteImmediateData;
    pipe_control(b, after, scratch);
}

namespace {

// PS_DEPTH_COUNT with a depth stall and nothing else (PIPE_CONTROL Depth Stall Enable, Render Target Cache Flush
// Enable); ICL vol 2a: a PIPE_CONTROL with only a depth stall before it
template <uint32_t G> void depth_count(Batch& b, uint64_t addr) {
    PIPE_CONTROL<G> pc;
    pc.DepthStallEnable = true;
    if constexpr (G >= 110) put_cmd(b, pc);
    pc.PostSyncOperation = PIPE_CONTROL<G>::WritePSDepthCount, pc.Address = addr;
    put_cmd(b, pc);
}

// Values before or after the draw. The registers are read once the draws before are done.
template <uint32_t G> void store_counts(Batch& b, const DrawSetup& s, bool end) {
    bool stalled = false;
    for (uint32_t k = 0; k < kCountKinds; ++k) {
        const uint64_t addr = end ? s.count[k].end : s.count[k].begin;
        if (!addr) continue;
        if (k == kCountSamples) {
            depth_count<G>(b, addr);
            continue;
        }
        if (!stalled) cs_stall<G>(b), stalled = true;
        store_counter<G>(b, k, addr);
    }
}

// ICL vol 2a: the non-pipelined state commands of 3D are followed by a PIPE_CONTROL with CS stall
template <uint32_t G, class C> void put_np(Batch& b, const C& c) {
    put_cmd(b, c);
    if constexpr (G >= 110) cs_stall<G>(b);
}

// Stream output stage. Off, it would pass the points of all vertex streams on to the rasterizer.
template <uint32_t G> bool emit_streamout(Batch& b, const DrawSetup& s, const eu::Program& vs) {
    const P::StreamOut& so = s.so;
    if (!so.nbuf && vs.gs_streams == 1) {
        T3DSTATE_STREAMOUT<G> off;
        off.RenderingDisable = (s.rs.flags & abi::kPipeRsDiscard) && !s.count[kCountGenerated].end;
        put_cmd(b, off);
        return !b.oom;
    }
    uint32_t off = abi::kPipeMaxStreamBuffers; // a disabled buffer
    for (uint32_t i = 0; i < abi::kPipeMaxStreamBuffers; ++i) {
        T3DSTATE_SO_BUFFER<G> x;
        x.SOBufferIndex = i;
        if (i < so.nbuf && so.buf[i].mem.size) {
            x.SOBufferEnable = true, x.MOCS = kMocs<G>;
            x.SurfaceBaseAddress = s.so_addr[i], x.SurfaceSize = static_cast<uint32_t>(so.buf[i].mem.size / 4 - 1);
            // all ones: go on from the offset stored at the offset address (3DSTATE_SO_BUFFER Stream Offset)
            x.StreamOffsetWriteEnable = true, x.StreamOffset = so.append ? 0xffffffffu : 0;
            x.StreamOutputBufferOffsetAddressEnable = true, x.StreamOutputBufferOffsetAddress = s.so_offset[i];
        } else {
            off = i;
        }
        put_np<G>(b, x);
    }
    gpu::Vec<SO_DECL<G>> decls[S::kMaxVertexStreams];
    uint32_t used[S::kMaxVertexStreams] = {}, entries = 0;
    for (uint32_t k = 0; k < S::kMaxVertexStreams; ++k) {
        if (!stream_decls(so, vs, decls[k], used[k], k)) return false;
        // A stream without declarations is ignored: with one for a disabled buffer its primitives are counted
        if (k && k < vs.gs_streams && !decls[k].size() && off < abi::kPipeMaxStreamBuffers) {
            SO_DECL<G> none;
            none.OutputBufferSlot = off, none.HoleFlag = true, none.ComponentMask = 1;
            if (!decls[k].push(none)) return false;
            used[k] = 1u << off;
        }
        if (decls[k].size() > entries) entries = static_cast<uint32_t>(decls[k].size());
    }
    T3DSTATE_SO_DECL_LIST<G> l;
    l.DWordLength = 1 + 2 * entries;
    l.StreamtoBufferSelects0 = used[0], l.NumEntries0 = static_cast<uint32_t>(decls[0].size());
    l.StreamtoBufferSelects1 = used[1], l.NumEntries1 = static_cast<uint32_t>(decls[1].size());
    l.StreamtoBufferSelects2 = used[2], l.NumEntries2 = static_cast<uint32_t>(decls[2].size());
    l.StreamtoBufferSelects3 = used[3], l.NumEntries3 = static_cast<uint32_t>(decls[3].size());
    put_cmd(b, l);
    const auto entry = [&](uint32_t k, uint32_t i) { return i < decls[k].size() ? decls[k][i] : SO_DECL<G>{}; };
    for (uint32_t i = 0; i < entries; ++i) {
        SO_DECL_ENTRY<G> e;
        e.Stream0Decl = entry(0, i), e.Stream1Decl = entry(1, i), e.Stream2Decl = entry(2, i), e.Stream3Decl = entry(3, i);
        put_cmd(b, e);
    }
    if constexpr (G >= 110) cs_stall<G>(b);
    T3DSTATE_STREAMOUT<G> x;
    x.SOFunctionEnable = x.SOStatisticsEnable = true;
    // Without rendering nothing reaches the clipper, whose counter the primitive query reads; it discards then
    x.RenderingDisable = (s.rs.flags & abi::kPipeRsDiscard) && !s.count[kCountGenerated].end;
    x.ReorderMode = s.rs.flags & abi::kPipeRsFlatFirst ? T3DSTATE_STREAMOUT<G>::LEADING : T3DSTATE_STREAMOUT<G>::TRAILING;
    x.Stream0VertexReadLength = x.Stream1VertexReadLength = (vs.vue_slots + 1) / 2 - 1; // RenderStreamSelect stays 0
    x.Stream2VertexReadLength = x.Stream3VertexReadLength = x.Stream0VertexReadLength;
    x.Buffer0SurfacePitch = so.buf[0].stride, x.Buffer1SurfacePitch = so.nbuf > 1 ? so.buf[1].stride : 0;
    x.Buffer2SurfacePitch = so.nbuf > 2 ? so.buf[2].stride : 0, x.Buffer3SurfacePitch = so.nbuf > 3 ? so.buf[3].stride : 0;
    put_cmd(b, x);
    return !b.oom;
}

template <uint32_t G> bool emit_sbe(Batch& b, const DrawSetup& s, const eu::Program& vs, const eu::Program& fs) {
    using A = SF_OUTPUT_ATTRIBUTE_DETAIL<G>;
    T3DSTATE_SBE<G> sbe;
    T3DSTATE_SBE_SWIZ<G> sw;
    uint32_t nattr = static_cast<uint32_t>(fs.fs_inputs.size());
    // One attribute at least: without inputs and push constants (eu/cg.h), and always on BDW (WaForcenonzeroSBEOutputAttributeCount)
    if (!nattr && (!fs.push_regs || G == 80)) {
        nattr = 1;
        sw.Attribute[0].ComponentOverrideX = sw.Attribute[0].ComponentOverrideY = true;
        sw.Attribute[0].ComponentOverrideZ = sw.Attribute[0].ComponentOverrideW = true;
        sw.Attribute[0].ConstantSource = A::CONST_0000;
    }
    const auto prim_id = [&](uint32_t k, A&) {
        sbe.PrimitiveIDOverrideAttributeSelect = k;
        sbe.PrimitiveIDOverrideComponentX = sbe.PrimitiveIDOverrideComponentY = true;
        sbe.PrimitiveIDOverrideComponentZ = sbe.PrimitiveIDOverrideComponentW = true;
    };
    if (!sbe_attributes<A>(s, vs, fs, sbe, sw.Attribute, prim_id)) return false;
    sbe.NumberofSFOutputAttributes = nattr;
    sbe.ForceVertexURBEntryReadOffset = sbe.ForceVertexURBEntryReadLength = true;
    for (uint32_t& f : sbe.AttributeActiveComponentFormat) f = T3DSTATE_SBE<G>::ACTIVE_COMPONENT_XYZW; // SKL+
    put_cmd(b, sbe);
    put_cmd(b, sw);
    return true;
}

template <uint32_t G> void emit_vb(Batch& b, uint32_t slot, const HwVb& v, bool reloc) {
    VERTEX_BUFFER_STATE<G> x;
    x.VertexBufferIndex = slot, x.AddressModifyEnable = true, x.MOCS = kMocs<G>;
    x.BufferPitch = v.stride, x.BufferStartingAddress = v.addr, x.BufferSize = v.size, x.NullVertexBuffer = !v.size;
    if (uint32_t* p = put_cmd(b, x); p && reloc) b.reloc_cmd(p + 1);
}

template <uint32_t G> void emit_vertex_fetch(Batch& b, const DrawSetup& s, const eu::Program& vs) {
    using E = VERTEX_ELEMENT_STATE<G>;
    // constant attribute values and the SGVS element source
    HwVb cvb;
    cvb.size = P::kMaxAttribs * kSlotBytes, cvb.addr = b.put(s.elem_const, cvb.size, 64);
    if (b.oom) return;
    const uint32_t nattr = static_cast<uint32_t>(vs.vs_attrs.size());
    const bool sgvs = vs.vertex_id || vs.instance_id;
    uint32_t nel = nattr + (sgvs ? 1 : 0);
    const bool dummy = nel == 0;
    if (dummy) nel = 1;
    if (s.edge_flags) ++nel;
    uint32_t used = 0; // vertex buffers referenced by the elements
    for (const eu::VsAttr& a : vs.vs_attrs)
        if (a.index < P::kMaxAttribs && s.elem_valid[a.index]) used |= 1u << s.elem[a.index].vb;
    const uint32_t nvb = static_cast<uint32_t>(__builtin_popcount(used)) + 1 + (s.edge_flags ? 1 : 0);
    T3DSTATE_VERTEX_BUFFERS<G> vbs;
    vbs.DWordLength = VERTEX_BUFFER_STATE<G>::kLength * nvb + 1 - T3DSTATE_VERTEX_BUFFERS<G>::kBias;
    put_cmd(b, vbs);
    for (uint32_t i = 0; i < P::kMaxVertexBuffers; ++i)
        if (used >> i & 1) emit_vb<G>(b, i, s.vb[i], s.vb[i].local);
    if (s.edge_flags) emit_vb<G>(b, kEdgeVb, s.edge, s.edge.local);
    emit_vb<G>(b, kConstVb, cvb, true);

    T3DSTATE_VERTEX_ELEMENTS<G> ves;
    ves.DWordLength = E::kLength * nel + 1 - T3DSTATE_VERTEX_ELEMENTS<G>::kBias;
    put_cmd(b, ves);
    for (uint32_t i = 0; i < nattr; ++i) {
        const uint32_t l = vs.vs_attrs[i].index;
        E e;
        e.Valid = true;
        if (l < P::kMaxAttribs && s.elem_valid[l]) {
            const HwElem& h = s.elem[l];
            e.VertexBufferIndex = h.vb, e.SourceElementOffset = h.offset, e.SourceElementFormat = h.format;
            uint32_t cc[4];
            for (uint32_t c = 0; c < 4; ++c)
                cc[c] = c < h.comps ? E::VFCOMP_STORE_SRC : c < 3 ? E::VFCOMP_STORE_0 : h.integer ? E::VFCOMP_STORE_1_INT : E::VFCOMP_STORE_1_FP;
            e.Component0Control = cc[0], e.Component1Control = cc[1], e.Component2Control = cc[2], e.Component3Control = cc[3];
        } else {
            e.VertexBufferIndex = kConstVb, e.SourceElementOffset = (l < P::kMaxAttribs ? l : 0) * kSlotBytes;
            e.SourceElementFormat = 2; // R32G32B32A32_UINT: raw bits
            e.Component0Control = e.Component1Control = e.Component2Control = e.Component3Control = E::VFCOMP_STORE_SRC;
        }
        put_cmd(b, e);
    }
    if (sgvs || dummy) { // 3DSTATE_VF_SGVS writes the ids into components 2 and 3
        E e;
        e.Valid = true, e.VertexBufferIndex = kConstVb;
        e.SourceElementFormat = dummy ? 0 : 135; // R32G32B32A32_FLOAT / R32G32_UINT, nothing is read
        e.Component0Control = e.Component1Control = e.Component2Control = E::VFCOMP_STORE_0;
        e.Component3Control = dummy ? E::VFCOMP_STORE_1_FP : E::VFCOMP_STORE_0;
        put_cmd(b, e);
    }
    if (s.edge_flags) { // has to be the last element
        E e;
        e.Valid = true, e.EdgeFlagEnable = true, e.VertexBufferIndex = kEdgeVb, e.SourceElementFormat = 323; // R8_UINT
        e.Component0Control = E::VFCOMP_STORE_SRC;
        e.Component1Control = e.Component2Control = e.Component3Control = E::VFCOMP_STORE_0;
        put_cmd(b, e);
    }
    for (uint32_t i = 0; i < nel; ++i) {
        T3DSTATE_VF_INSTANCING<G> vi;
        vi.VertexElementIndex = i;
        if (i < nattr) {
            const uint32_t l = vs.vs_attrs[i].index;
            if (l < P::kMaxAttribs && s.elem_valid[l] && s.vb[s.elem[l].vb].divisor)
                vi.InstancingEnable = true, vi.InstanceDataStepRate = s.vb[s.elem[l].vb].divisor;
        }
        put_cmd(b, vi);
    }
    T3DSTATE_VF_SGVS<G> sg;
    if (sgvs) {
        sg.VertexIDEnable = vs.vertex_id, sg.VertexIDComponentNumber = T3DSTATE_VF_SGVS<G>::COMP_2, sg.VertexIDElementOffset = nattr;
        sg.InstanceIDEnable = vs.instance_id, sg.InstanceIDComponentNumber = T3DSTATE_VF_SGVS<G>::COMP_3;
        sg.InstanceIDElementOffset = nattr;
    }
    put_cmd(b, sg);
}

template <uint32_t G> bool emit_draw_g(Device& d, Batch& b, const DrawSetup& s, bool next, const UrbRows& rows) {
    using L = GenLimits<G>;
    Render& r = *d.r3d;
    // tessellation is not implemented: the shader compiler has no control and evaluation programs for Gfx8 to Gfx11
    if (!s.vs || !s.fs || s.tes || s.tcs || (s.gs && (!s.gs_stage || s.gs->prog.gs_entry_rows > rows.gs)) ||
        s.vs->prog.vue_slots > 4 * rows.vs)
        return false;
    const eu::Program& vs = s.vs->prog;
    const eu::Program& fs = s.fs->prog;
    const eu::Program* gs = s.gs ? &s.gs->prog : nullptr;
    const eu::Program& last = s.last()->prog;
    if (gs && G < 110 && gs->grf_start > 15) return false; // 4 bits of dispatch GRF start before ICL
    const UrbSplit urb = urb_split(urb_limits(d), rows);
    if (!urb.fits) return false;
    StageState st[3]; // VS, PS, GS

    // binding tables first: their pointers are 64 KB offsets from the surface state base
    st[0].nbt = bt_entries(vs, false, 0, s.stage[0].image_end), st[1].nbt = bt_entries(fs, true, s.nrt, s.stage[1].image_end);
    if (gs) st[2].nbt = bt_entries(*gs, false, 0, s.gs_stage->image_end);
    for (StageState& x : st) {
        uint32_t* q = nullptr;
        x.bt = b.alloc((x.nbt ? x.nbt : 1) * 4, 32, &q);
        if (!q) return false;
    }
    uint32_t* q = nullptr;
    const uint32_t scratch = b.alloc(16, 16, &q); // post-sync writes
    HwSurf null_surf;
    null_surf.type = kSurftypeNull;
    null_surf.width = s.fb_width, null_surf.height = s.fb_height, null_surf.depth = s.layers;
    const uint32_t null_ss = b.alloc(64, 64, &q);
    if (!q) return false;
    fill_rss<G>(q, null_surf, true);

    if (!next) {
        base_addresses<G>(b, scratch);
        T3DSTATE_DRAWING_RECTANGLE<G> dr;
        dr.ClippedDrawingRectangleXMax = s.fb_width - 1, dr.ClippedDrawingRectangleYMax = s.fb_height - 1;
        put_cmd(b, dr);
        sample_pattern<G>(b, scratch);
        put_np<G>(b, T3DSTATE_AA_LINE_PARAMETERS<G>{});
        put_cmd(b, T3DSTATE_WM_CHROMAKEY<G>{});
        put_cmd(b, T3DSTATE_WM_HZ_OP<G>{});
        put_np<G>(b, T3DSTATE_POLY_STIPPLE_OFFSET<G>{});
        // push constants: KB offsets and sizes, even, in 32 KB (3DSTATE_PUSH_CONSTANT_ALLOC_*)
        const auto alloc = [&b](auto a, uint32_t at, uint32_t kb) {
            a.ConstantBufferOffset = at, a.ConstantBufferSize = kb;
            put_np<G>(b, a);
        };
        alloc(T3DSTATE_PUSH_CONSTANT_ALLOC_VS<G>{}, 0, 8);
        alloc(T3DSTATE_PUSH_CONSTANT_ALLOC_HS<G>{}, 8, 0);
        alloc(T3DSTATE_PUSH_CONSTANT_ALLOC_DS<G>{}, 8, 0);
        alloc(T3DSTATE_PUSH_CONSTANT_ALLOC_GS<G>{}, 8, 8);
        alloc(T3DSTATE_PUSH_CONSTANT_ALLOC_PS<G>{}, 16, 16);
    }

    // viewports and depth ranges; SF_CLIP_VIEWPORT extents cut what the guardband lets through
    auto sf_clip = [&](uint32_t i) {
        const P::Viewport& v = s.view[i].vp;
        auto vp = sf_viewport<SF_CLIP_VIEWPORT<G>>(s, v);
        const float fw = static_cast<float>(s.fb_width), fh = static_cast<float>(s.fb_height);
        const float vx0 = minf(v.x, v.x + v.w), vx1 = maxf(v.x, v.x + v.w);
        const float vy0 = minf(v.y, v.y + v.h), vy1 = maxf(v.y, v.y + v.h);
        vp.XMinViewPort = clampf(vx0, 0, fw - 1), vp.XMaxViewPort = clampf(vx1, 0, fw) - 1;
        vp.YMinViewPort = clampf(vy0, 0, fh - 1), vp.YMaxViewPort = clampf(vy1, 0, fh) - 1;
        return vp;
    };
    T3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP<G> vpp;
    vpp.SFClipViewportPointer = b.states_of(s.views, 64, sf_clip);
    T3DSTATE_VIEWPORT_STATE_POINTERS_CC<G> ccp;
    ccp.CCViewportPointer = b.states_of(s.views, 32, [&](uint32_t i) { return cc_viewport<CC_VIEWPORT<G>>(s, i); });
    put_cmd(b, ccp);
    put_cmd(b, vpp);

    if (!next) { // entries of one slice, the hardware multiplies them by the slices
        T3DSTATE_URB_VS<G> u;
        u.VSNumberofURBEntries = urb.vs, u.VSURBEntryAllocationSize = rows.vs - 1, u.VSURBStartingAddress = urb.vs_start;
        put_cmd(b, u);
        T3DSTATE_URB_HS<G> h; // disabled stages start in the valid range too
        h.HSURBStartingAddress = urb.hs_start;
        put_cmd(b, h);
        T3DSTATE_URB_DS<G> e;
        e.DSURBStartingAddress = urb.ds_start;
        put_cmd(b, e);
        T3DSTATE_URB_GS<G> g;
        g.GSNumberofURBEntries = urb.gs, g.GSURBEntryAllocationSize = rows.gs ? rows.gs - 1 : 0, g.GSURBStartingAddress = urb.gs_start;
        put_cmd(b, g);
    }

    const bool multisample = s.samples > 1 && (s.rs.flags & abi::kPipeRsMultisample);
    const bool a2c = s.ms.alpha_to_coverage, to_one = s.ms.alpha_to_one;
    { // blend and colour calculator state
        const uint32_t n = s.nrt ? s.nrt : 1;
        BLEND_STATE<G> h;
        for (uint32_t i = 0; i < s.nrt; ++i) h.IndependentAlphaBlendEnable |= indep_alpha(s.blend[i]);
        h.AlphaToCoverageEnable = a2c, h.AlphaToOneEnable = to_one;
        const uint32_t off = b.alloc(4 + 8 * n, 64, &q);
        if (!q) return false;
        h.pack(&b.state[off / 4]);
        for (uint32_t i = 0; i < n; ++i) {
            BLEND_STATE_ENTRY<G> e;
            if (i < s.nrt) blend_entry(e, s.blend[i], s.rt[i].integer, s.rt_alpha_one[i], to_one);
            else e.WriteDisableRed = e.WriteDisableGreen = e.WriteDisableBlue = e.WriteDisableAlpha = true;
            e.pack(&b.state[off / 4 + 1 + 2 * i]);
        }
        T3DSTATE_BLEND_STATE_POINTERS<G> bp;
        bp.BlendStatePointer = off, bp.BlendStatePointerValid = true;
        put_cmd(b, bp);
        COLOR_CALC_STATE<G> cc; // BDW has the stencil references here, SKL+ in 3DSTATE_WM_DEPTH_STENCIL
        cc.BlendConstantColorRed = s.blend_color[0], cc.BlendConstantColorGreen = s.blend_color[1];
        cc.BlendConstantColorBlue = s.blend_color[2], cc.BlendConstantColorAlpha = s.blend_color[3];
        cc.StencilReferenceValue = s.ds.front.ref, cc.BackfaceStencilReferenceValue = s.ds.back.ref;
        T3DSTATE_CC_STATE_POINTERS<G> cp;
        cp.ColorCalcStatePointer = b.state_of(cc, 64), cp.ColorCalcStatePointerValid = true;
        put_cmd(b, cp);
    }

    { // constants in buffer 3, a graphics address (3DSTATE_CONSTANT_BODY Buffer 1-3)
        const uint32_t base = s.draw.indexed ? static_cast<uint32_t>(s.draw.base_vertex) : s.draw.first;
        const uint32_t vdrv[4] = {base, 0, 0, 0};
        const P::CoordRows fc = P::coord_rows(s.rs.flags, s.rs.coord_row, s.fb_height);
        const uint32_t fdrv[4] = {fbits(fc.scale), fbits(fc.offset), 0, 0};
        bool copied = false;
        if (!push_constants(b, vs, s.stage[0], vdrv, st[0].push, copied, copy_dword<G>) ||
            !push_constants(b, fs, s.stage[1], fdrv, st[1].push, copied, copy_dword<G>) ||
            (gs && !push_constants(b, *gs, *s.gs_stage, fdrv, st[2].push, copied, copy_dword<G>)))
            return false;
        if (copied) { // the copies land before the constant fetch
            PIPE_CONTROL<G> pc;
            pc.CommandStreamerStallEnable = pc.ConstantCacheInvalidationEnable = true;
            pc.PostSyncOperation = PIPE_CONTROL<G>::WriteImmediateData;
            pipe_control(b, pc, scratch);
        }
        const auto constants = [&b](auto c, const eu::Program* p, uint32_t push) {
            const uint32_t n = p ? p->push_regs : 0;
            // BDW: "Constant Buffer Object Control State must be always programmed to zero" (vol 2b 3DSTATE_CONSTANT_*)
            if (n) c.MOCS = G == 80 ? 0 : kMocs<G>, c.ConstantBody.ReadLength[3] = n, c.ConstantBody.Buffer[3] = push;
            if (uint32_t* x = put_cmd(b, c); x && n) b.reloc_cmd(x + 9);
        };
        constants(T3DSTATE_CONSTANT_VS<G>{}, &vs, st[0].push);
        constants(T3DSTATE_CONSTANT_HS<G>{}, nullptr, 0);
        constants(T3DSTATE_CONSTANT_DS<G>{}, nullptr, 0);
        constants(T3DSTATE_CONSTANT_GS<G>{}, gs, st[2].push);
        constants(T3DSTATE_CONSTANT_PS<G>{}, &fs, st[1].push);
    }

    // surfaces, binding tables and samplers; the constants of a stage are committed by its binding table pointer
    if (!stage_surfaces<Hw<G>>(b, s, s.stage[0], vs, null_ss, st[0]) || !stage_surfaces<Hw<G>>(b, s, s.stage[1], fs, null_ss, st[1]))
        return false;
    if (gs && !stage_surfaces<Hw<G>>(b, s, *s.gs_stage, *gs, null_ss, st[2])) return false;
    {
        T3DSTATE_BINDING_TABLE_POINTERS_VS<G> bv;
        bv.PointertoVSBindingTable = st[0].bt;
        put_cmd(b, bv);
        T3DSTATE_BINDING_TABLE_POINTERS_HS<G> bh;
        bh.PointertoHSBindingTable = st[2].bt;
        put_cmd(b, bh);
        T3DSTATE_BINDING_TABLE_POINTERS_DS<G> bd;
        bd.PointertoDSBindingTable = st[2].bt;
        put_cmd(b, bd);
        T3DSTATE_BINDING_TABLE_POINTERS_GS<G> bg;
        bg.PointertoGSBindingTable = st[2].bt;
        put_cmd(b, bg);
        T3DSTATE_BINDING_TABLE_POINTERS_PS<G> bp;
        bp.PointertoPSBindingTable = st[1].bt;
        put_cmd(b, bp);
        if (!next) { // render targets of other surface states: RT flush with a scoreboard stall (PIPE_CONTROL RT flush)
            PIPE_CONTROL<G> rtc;
            rtc.RenderTargetCacheFlushEnable = rtc.StallAtPixelScoreboard = true;
            put_cmd(b, rtc);
        }
        if (st[0].nsamp) {
            T3DSTATE_SAMPLER_STATE_POINTERS_VS<G> sv;
            sv.PointertoVSSamplerState = st[0].samplers;
            put_cmd(b, sv);
        }
        if (st[2].nsamp) {
            T3DSTATE_SAMPLER_STATE_POINTERS_GS<G> sg;
            sg.PointertoGSSamplerState = st[2].samplers;
            put_cmd(b, sg);
        }
        if (st[1].nsamp) {
            T3DSTATE_SAMPLER_STATE_POINTERS_PS<G> sps;
            sps.PointertoPSSamplerState = st[1].samplers;
            put_cmd(b, sps);
        }
    }
    if (!next) {
        T3DSTATE_MULTISAMPLE<G> ms;
        ms.PixelLocation = T3DSTATE_MULTISAMPLE<G>::CENTER;
        ms.NumberofMultisamples = static_cast<uint32_t>(__builtin_ctz(s.samples));
        put_cmd(b, ms);
    }
    T3DSTATE_SAMPLE_MASK<G> sm;
    sm.SampleMask = s.ms.mask & ((1u << s.samples) - 1);
    put_cmd(b, sm);

    // shader stages
    const bool last_pv = !(s.rs.flags & abi::kPipeRsFlatFirst);
    const uint32_t clip_mask = s.rs.clip_mask & last.clip_mask;
    {
        T3DSTATE_VS<G> x;
        x.KernelStartPointer = s.vs->ksp;
        x.BindingTableEntryCount = st[0].nbt, x.SamplerCount = sampler_count(st[0].nsamp);
        x.DispatchGRFStartRegisterForURBData = vs.grf_start;
        x.VertexURBEntryReadLength = vs.urb_read_regs, x.VertexURBEntryReadOffset = 0;
        x.Enable = x.SIMD8DispatchEnable = true, x.StatisticsEnable = s.statistics;
        x.MaximumNumberofThreads = L::vs;
        if (vs.scratch) x.PerThreadScratchSpace = scratch_code(r.scratch_thread[kScratchVs]), x.ScratchSpaceBasePointer = r.scratch[kScratchVs].gtt;
        if (&last == &vs) x.UserClipDistanceClipTestEnableBitmask = clip_mask, x.UserClipDistanceCullTestEnableBitmask = vs.cull_mask;
        put_cmd(b, x);
        put_cmd(b, T3DSTATE_HS<G>{});
        put_cmd(b, T3DSTATE_TE<G>{});
        put_cmd(b, T3DSTATE_DS<G>{});
        T3DSTATE_GS<G> g;
        if (gs) { // SIMD8 dispatch: at most 6 vertices an object and 8 URB entries on BDW (3DSTATE_GS Dispatch Mode)
            g.KernelStartPointer = s.gs->ksp;
            g.BindingTableEntryCount = st[2].nbt, g.SamplerCount = sampler_count(st[2].nsamp);
            g.Enable = g.IncludeVertexHandles = true, g.StatisticsEnable = s.statistics, g.IncludePrimitiveID = gs->gs_prim_id;
            g.DispatchMode = T3DSTATE_GS<G>::DISPATCH_MODE_SIMD8, g.MaximumNumberofThreads = L::gs;
            g.DispatchGRFStartRegisterForURBData = gs->grf_start & 15, g.DispatchGRFStartRegisterForURBData54 = gs->grf_start >> 4;
            g.ExpectedVertexCount = S::gs_prim_vertices(s.gs_in), g.InstanceControl = gs->gs_invocations - 1;
            g.OutputTopology = s.gs_out == S::GsPrim::kPoints ? 1 : s.gs_out == S::GsPrim::kLines ? 3 : 5; // list or strips
            g.OutputVertexSize = (gs->vue_slots + 1) / 2 * 2 - 1;
            g.ControlDataFormat = s.gs_out == S::GsPrim::kPoints ? T3DSTATE_GS<G>::SID : T3DSTATE_GS<G>::CUT;
            g.ControlDataHeaderSize = gs->gs_ctl_hwords;
            g.StaticOutput = gs->gs_fixed, g.StaticOutputVertexCount = gs->gs_fixed ? gs->gs_vertices : 0;
            g.ReorderMode = last_pv ? T3DSTATE_GS<G>::TRAILING : T3DSTATE_GS<G>::LEADING;
            const uint32_t out = (gs->vue_slots + 1) / 2 - 1;
            g.VertexURBEntryOutputReadOffset = 1, g.VertexURBEntryOutputLength = out ? out : 1;
            g.UserClipDistanceClipTestEnableBitmask = clip_mask, g.UserClipDistanceCullTestEnableBitmask = gs->cull_mask;
            if (gs->scratch) g.PerThreadScratchSpace = scratch_code(r.scratch_thread[kScratchGs]), g.ScratchSpaceBasePointer = r.scratch[kScratchGs].gtt;
        }
        put_cmd(b, g);
        if (!emit_streamout<G>(b, s, last)) return false;
    }
    {
        T3DSTATE_CLIP<G> c;
        c.ClipEnable = c.EarlyCullEnable = c.GuardbandClipTestEnable = true, c.StatisticsEnable = s.statistics;
        c.APIMode = s.rs.flags & abi::kPipeRsClipHalfZ ? T3DSTATE_CLIP<G>::APIMODE_D3D : T3DSTATE_CLIP<G>::APIMODE_OGL;
        c.ViewportXYClipTestEnable = !points_or_lines(s);
        c.MinimumPointWidth = kMinPointSize, c.MaximumPointWidth = kMaxPointSize;
        c.UserClipDistanceClipTestEnableBitmask = clip_mask, c.ForceUserClipDistanceClipTestEnableBitmask = true;
        c.UserClipDistanceCullTestEnableBitmask = last.cull_mask, c.ForceUserClipDistanceCullTestEnableBitmask = true;
        c.NonPerspectiveBarycentricEnable = (fs.bary_mask & kBaryNonPersp) != 0;
        c.ForceZeroRTAIndexEnable = s.layers == 1 || !last.layer;
        c.MaximumVPIndex = last.viewport ? s.views - 1 : 0; // indices above it read as 0
        if (s.rs.flags & abi::kPipeRsDiscard) c.ClipMode = T3DSTATE_CLIP<G>::CLIPMODE_REJECT_ALL;
        c.TriangleStripListProvokingVertexSelect = last_pv ? 2 : 0;
        c.TriangleFanProvokingVertexSelect = last_pv ? 2 : 1;
        c.LineStripListProvokingVertexSelect = last_pv ? 1 : 0;
        put_cmd(b, c);
    }
    const bool smooth = (s.rs.flags & abi::kPipeRsLineSmooth) && !multisample;
    {
        using R = T3DSTATE_RASTER<G>;
        R rr;
        rr.FrontWinding = s.rs.flags & abi::kPipeRsFrontCcw ? R::CounterClockwise : R::Clockwise;
        rr.CullMode = cull_mode<R>(s.rs.cull);
        rr.FrontFaceFillMode = fill_mode(s.rs.poly_front), rr.BackFaceFillMode = fill_mode(s.rs.poly_back);
        rr.GlobalDepthOffsetEnableSolid = s.rs.flags & abi::kPipeRsOffsetFill;
        rr.GlobalDepthOffsetEnableWireframe = s.rs.flags & abi::kPipeRsOffsetLine;
        rr.GlobalDepthOffsetEnablePoint = s.rs.flags & abi::kPipeRsOffsetPoint;
        rr.GlobalDepthOffsetConstant = s.rs.offset_units * 2.0f, rr.GlobalDepthOffsetScale = s.rs.offset_factor;
        rr.GlobalDepthOffsetClamp = s.rs.offset_clamp;
        for (uint32_t i = 0; i < s.views; ++i) rr.ScissorRectangleEnable |= s.view[i].scissor_en;
        const bool zclip = !(s.rs.flags & abi::kPipeRsDepthClamp); // BDW one bit, SKL+ near and far
        rr.ViewportZClipTestEnable = rr.ViewportZNearClipTestEnable = rr.ViewportZFarClipTestEnable = zclip;
        rr.AntialiasingEnable = smooth, rr.DXMultisampleRasterizationEnable = multisample;
        put_cmd(b, rr);
        using F = T3DSTATE_SF<G>;
        F sf;
        sf.ViewportTransformEnable = true, sf.StatisticsEnable = s.statistics;
        sf.AALineDistanceMode = F::AALINEDISTANCE_TRUE;
        sf.LineEndCapAntialiasingRegionWidth = smooth ? F::_10pixels : F::_05pixels;
        const float width = smooth || multisample ? s.rs.line_width : roundf_(s.rs.line_width);
        sf.LineWidth = width < 1.5f && !multisample ? 0.0f : minf(width, kMaxLineWidth); // 0: one pixel wide
        const bool prog_ps = (s.rs.flags & abi::kPipeRsProgPointSize) && last.point_size;
        sf.PointWidthSource = prog_ps ? F::Vertex : F::State;
        sf.PointWidth = clampf(s.rs.point_size, kMinPointSize, kMaxPointSize);
        sf.TriangleStripListProvokingVertexSelect = last_pv ? 2 : 0;
        sf.TriangleFanProvokingVertexSelect = last_pv ? 2 : 1;
        sf.LineStripListProvokingVertexSelect = last_pv ? 1 : 0;
        put_cmd(b, sf);
    }
    {
        using W = T3DSTATE_WM<G>;
        W wm;
        wm.StatisticsEnable = s.statistics;
        wm.BarycentricInterpolationMode = fs.bary_mask;
        wm.ForceThreadDispatchEnable = !fs.early_tests && (fs.kills || fs.sample_mask || fs.stores) ? W::ForceON : 0;
        wm.EarlyDepthStencilControl = fs.early_tests ? W::EDSC_PREPS : fs.stores ? W::EDSC_PSEXEC : W::EDSC_NORMAL;
        wm.PointRasterizationRule = W::RASTRULE_UPPER_RIGHT;
        wm.LineAntialiasingRegionWidth = W::_10pixels;
        wm.LineStippleEnable = s.rs.flags & abi::kPipeRsLineStipple;
        wm.PolygonStippleEnable = s.rs.flags & abi::kPipeRsPolyStipple;
        put_cmd(b, wm);
        if (wm.PolygonStippleEnable) emit_poly_stipple<T3DSTATE_POLY_STIPPLE_PATTERN<G>>(b, s);
        if (wm.LineStippleEnable) {
            emit_line_stipple<T3DSTATE_LINE_STIPPLE<G>>(b, s);
            if constexpr (G >= 110) cs_stall<G>(b);
        }
    }
    if (!emit_sbe<G>(b, s, last, fs)) return false;
    {
        using X = T3DSTATE_PS<G>;
        X x;
        x.KernelStartPointer0 = s.fs->ksp;
        x.VectorMaskEnable = true;
        x.BindingTableEntryCount = st[1].nbt, x.SamplerCount = sampler_count(st[1].nsamp);
        x.MaximumNumberofThreadsPerPSD = L::ps;
        if (fs.scratch) x.PerThreadScratchSpace = scratch_code(r.scratch_thread[kScratchFs]), x.ScratchSpaceBasePointer = r.scratch[kScratchFs].gtt;
        x.PushConstantEnable = fs.push_regs > 0;
        x._8PixelDispatchEnable = true;
        x.DispatchGRFStartRegisterForConstantSetupData0 = fs.grf_start;
        if (fs.pos_offset) x.PositionXYOffsetSelect = X::POSOFFSET_SAMPLE;
        // vol 7 Variable Pixel Dispatch: per sample only one width (BDW SIMD8); with 8 and 16 the 16 pixel kernel is KSP[2]
        const bool per_sample = fs.per_sample && s.samples > 1;
        if (per_sample && fs.simd16 && G >= 90) {
            x._8PixelDispatchEnable = false, x._16PixelDispatchEnable = true;
            x.KernelStartPointer0 = s.fs->ksp + fs.simd16;
            x.DispatchGRFStartRegisterForConstantSetupData0 = fs.grf_start16;
        } else if (fs.simd16 && !per_sample) {
            x._16PixelDispatchEnable = true;
            x.KernelStartPointer2 = s.fs->ksp + fs.simd16;
            x.DispatchGRFStartRegisterForConstantSetupData2 = fs.grf_start16;
        }
        put_cmd(b, x);
        using E = T3DSTATE_PS_EXTRA<G>;
        E e;
        e.PixelShaderValid = true; // not in the ICL vol 2d text, the packer leaves bit 31 out there
        e.PixelShaderComputedDepthMode = fs.writes_depth ? E::PSCDEPTH_ON : E::PSCDEPTH_OFF;
        e.PixelShaderKillsPixel = fs.kills, e.PixelShaderHasUAV = fs.stores;
        e.PixelShaderUsesSourceDepth = fs.src_depth, e.PixelShaderUsesSourceW = fs.src_w;
        e.PixelShaderIsPerSample = fs.per_sample, e.PixelShaderPullsBary = fs.pulls_bary;
        e.PixelShaderUsesInputCoverageMask = fs.sample_mask_in; // BDW, SKL+ the state below
        e.InputCoverageMaskState = fs.sample_mask_in ? E::ICMS_NORMAL : E::ICMS_NONE;
        e.oMaskPresenttoRenderTarget = fs.sample_mask;
        e.AttributeEnable = fs.fs_inputs.size() || !fs.push_regs || G == 80; // as the SBE attribute count (vol 2b PS_EXTRA bit 8)
        put_cmd(b, e);
    }
    {
        T3DSTATE_PS_BLEND<G> pb;
        bool writable = false;
        for (uint32_t i = 0; i < s.nrt; ++i) writable |= s.blend[i].color_mask != 0;
        pb.HasWriteableRT = writable, pb.AlphaToCoverageEnable = a2c;
        if (s.nrt) {
            BLEND_STATE_ENTRY<G> e;
            blend_entry(e, s.blend[0], s.rt[0].integer, s.rt_alpha_one[0], to_one);
            pb.ColorBufferBlendEnable = e.ColorBufferBlendEnable;
            pb.SourceBlendFactor = e.SourceBlendFactor, pb.DestinationBlendFactor = e.DestinationBlendFactor;
            pb.SourceAlphaBlendFactor = e.SourceAlphaBlendFactor, pb.DestinationAlphaBlendFactor = e.DestinationAlphaBlendFactor;
            for (uint32_t i = 0; i < s.nrt; ++i) pb.IndependentAlphaBlendEnable |= indep_alpha(s.blend[i]);
        }
        put_cmd(b, pb);
    }
    { // SKL WaDisableStencilBufferTestOnStencilBufferDisable: no stencil test without a stencil buffer
        auto ds = fill_depth_stencil<T3DSTATE_WM_DEPTH_STENCIL<G>>(s, s.has_stencil && s.ds.stencil);
        ds.StencilReferenceValue = s.ds.front.ref, ds.BackfaceStencilReferenceValue = s.ds.back.ref; // SKL+
        put_cmd(b, ds);
    }
    {
        T3DSTATE_SCISSOR_STATE_POINTERS<G> scp;
        scp.ScissorRectPointer = b.states_of(s.views, 64, [&](uint32_t i) { return scissor_rect<SCISSOR_RECT<G>>(s.view[i]); });
        put_cmd(b, scp);
    }
    if (!next && !depth_buffers<G>(b, s.has_depth ? &s.depth : nullptr, s.has_stencil ? &s.stencil : nullptr)) return false;

    // vertex fetch and the draw
    T3DSTATE_VF_TOPOLOGY<G> t;
    t.PrimitiveTopologyType = topology(s);
    put_cmd(b, t);
    emit_vertex_fetch<G>(b, s, vs);
    T3DSTATE_VF<G> vf;
    vf.IndexedDrawCutIndexEnable = s.draw.indexed && s.ib_restart, vf.CutIndex = s.restart_index;
    put_cmd(b, vf);
    T3DSTATE_VF_STATISTICS<G> vst;
    vst.StatisticsEnable = s.statistics;
    put_cmd(b, vst);
    if (s.draw.indexed) {
        T3DSTATE_INDEX_BUFFER<G> ib;
        ib.IndexFormat = s.ib_bytes == 1 ? 0 : s.ib_bytes == 2 ? 1 : 2;
        ib.MOCS = kMocs<G>, ib.BufferStartingAddress = s.ib_addr, ib.BufferSize = s.ib_size;
        put_cmd(b, ib);
    }
    store_counts<G>(b, s, false);
    {
        T3DPRIMITIVE<G> p;
        p.PrimitiveTopologyType = topology(s);
        p.VertexAccessType = s.draw.indexed ? T3DPRIMITIVE<G>::RANDOM : T3DPRIMITIVE<G>::SEQUENTIAL;
        p.VertexCountPerInstance = s.draw.count, p.StartVertexLocation = s.draw.first;
        p.InstanceCount = s.draw.instances, p.StartInstanceLocation = s.draw.base_instance;
        p.BaseVertexLocation = s.draw.indexed ? s.draw.base_vertex : 0;
        put_cmd(b, p);
    }
    if (s.so.nbuf) { // later batches and the CPU read the buffers
        PIPE_CONTROL<G> pc;
        pc.PipeControlFlushEnable = pc.DCFlushEnable = pc.CommandStreamerStallEnable = true;
        pc.PostSyncOperation = PIPE_CONTROL<G>::WriteImmediateData;
        pipe_control(b, pc, scratch);
    }
    store_counts<G>(b, s, true);
    for (const StageState& x : st)
        if (x.bt >= 0x10000) return false;
    return !b.oom;
}

// MI_STORE_DATA_IMM with dword writes (BDW vol 14 WaPipeControlUpperDwordCorruption keeps qwords away), at most 1021 a command
template <uint32_t G> bool store_rows(Batch& b, uint64_t va, uint64_t pitch, const void* data, uint32_t row, uint32_t rows, bool first) {
    using M = MI_STORE_DATA_IMM<G>;
    constexpr uint32_t kHeader = 3, kMaxDwords = 0x3fe - 1; // DWord Length at most 0x3FE
    uint32_t* q = nullptr;
    if (first) end_of_pipe<G>(b, b.alloc(16, 16, &q));
    const auto* s = static_cast<const uint8_t*>(data);
    for (uint32_t r = 0; r < rows; ++r, va += pitch) {
        uint64_t at = va;
        for (uint32_t bytes = row; bytes;) {
            const uint32_t n = bytes / 4 < kMaxDwords ? bytes / 4 : kMaxDwords;
            uint32_t* p = b.dw(kHeader + n);
            if (!p) return false;
            M c;
            uint32_t w[M::kLength];
            c.DWordLength = kHeader + n - M::kBias, c.Address = at;
            c.pack(w);
            for (uint32_t i = 0; i < kHeader; ++i) p[i] = w[i];
            for (uint32_t i = 0; i < n; ++i, s += 4) p[kHeader + i] = abi::rd_le32(s);
            at += n * 4, bytes -= n * 4;
        }
    }
    return !b.oom;
}

// The time the commands before it completed: a read fence without flushes (PIPE_CONTROL Render Target Cache Flush Enable,
// Depth Cache Flush Enable, Stall At Pixel Scoreboard: not with TIMESTAMP)
template <uint32_t G> void timestamp_g(Batch& b, uint64_t addr) {
    PIPE_CONTROL<G> pc;
    pc.CommandStreamerStallEnable = true;
    pc.PostSyncOperation = PIPE_CONTROL<G>::WriteTimestamp, pc.Address = addr;
    put_cmd(b, pc);
}

} // namespace

// Grows a stage's scratch memory to what a program needs; runs before its batch is built
bool scratch_grow(Device& d, ScratchStage k, uint32_t need) {
    Render& r = *d.r3d;
    if (need <= r.scratch_thread[k]) return true;
    uint32_t bytes = 1024;
    while (bytes < need) bytes *= 2;
    if (r.scratch[k]) {
        if (!gpu_idle(d)) return false;
        mem_free(d, r.scratch[k]);
        r.scratch_thread[k] = 0;
    }
    r.scratch[k] = driver_alloc(d, uint64_t{bytes} * scratch_ids(d, k));
    if (!r.scratch[k]) return false;
    r.scratch_thread[k] = bytes;
    return true;
}

bool scratch_ready(Device& d, const DrawSetup& s) {
    return scratch_grow(d, kScratchVs, s.vs->prog.scratch) && scratch_grow(d, kScratchFs, s.fs->prog.scratch) &&
           (!s.gs || scratch_grow(d, kScratchGs, s.gs->prog.scratch));
}

bool emit_draw(Device& d, Batch& b, const DrawSetup& s, bool next, const UrbRows& rows) {
    return by_gen(d, [&](auto g) { return emit_draw_g<decltype(g)::kG>(d, b, s, next, rows); });
}

// The fence behind the batch flushes; the stall keeps the next batch from overtaking its draws
void emit_finish(Device&, Batch& b) {
    uint32_t* p = b.dw(PIPE_CONTROL<80>::kLength);
    if (!p) return;
    PIPE_CONTROL<80> fin; // the same bits on all three
    fin.CommandStreamerStallEnable = fin.StallAtPixelScoreboard = true;
    fin.pack(p);
}

bool emit_store(Device& d, Batch& b, uint64_t va, uint64_t pitch, const void* data, uint32_t row, uint32_t rows, bool first) {
    return by_gen(d, [&](auto g) { return store_rows<decltype(g)::kG>(b, va, pitch, data, row, rows, first); });
}

void timestamp(Device& d, Batch& b, uint64_t addr) {
    by_gen(d, [&](auto g) { timestamp_g<decltype(g)::kG>(b, addr); });
}

#define GEN8_STATE(G)                                                                               \
    template void pipe_control<G>(Batch&, PIPE_CONTROL<G>, uint32_t);                              \
    template void end_of_pipe<G>(Batch&, uint32_t);                                                \
    template void base_addresses<G>(Batch&, uint32_t);                                             \
    template void lri<G>(Batch&, uint32_t, uint32_t);                                              \
    template void store_counter<G>(Batch&, uint32_t, uint64_t);                                    \
    template void copy_dword<G>(Batch&, uint32_t, uint64_t);                                       \
    template void fill_rss<G>(uint32_t*, const HwSurf&, bool);                                     \
    template void fill_raw<G>(uint32_t*, uint64_t, uint32_t);                                      \
    template void fill_sampler<G>(uint32_t*, const P::Sampler&, const HwSurf&, uint32_t);          \
    template uint32_t border_color<G>(Batch&, const P::Sampler&, const HwSurf&);                   \
    template void sample_pattern<G>(Batch&, uint32_t);                                             \
    template void l3_config<G>(Batch&, uint32_t, uint32_t);
GEN8_STATE(80)
GEN8_STATE(90)
GEN8_STATE(110)
#undef GEN8_STATE

} // namespace fb::gen8
