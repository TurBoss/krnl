// AMD Radeon GCN (GFX6 SI / GFX7 CIK / GFX8 VI) gpu::pipe programmable pipeline backend
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-gcn/gcn_pipe_internal.h"

namespace fb::gcn {

constexpr size_t kTraceOpsBytes = 65536u;

size_t gcn_settings_str(const GcnDev* d, char* buf, size_t p) {
    const struct {
        const char* key;
        bool on;
    } set[] = {{" upload_gpu=", d->upload_gpu}, {" ring_write=", d->ring_write}, {" tex_2d=", d->tex_2d},
               {" fast_clear=", d->fast_clear}, {" hiz=", d->hiz}, {" dma_clear=", d->dma_clear}, {" blit_draw=", d->blit_draw},
               {" gfx_stores=", d->gfx_stores}, {" msaa=", d->msaa_caps}, {" tess=", d->tess}, {" compute=", d->compute},
               {" fences=", d->base.hw_fence != nullptr}};
    for (const auto& s : set) p = usr::append_str(buf, p, s.key), buf[p++] = s.on ? '1' : '0';
    return p;
}

// Keeps the newest entries: the oldest whole ones make room
void gcn_trace_op(GcnDev* d, const char* name, const uint32_t* v, uint32_t n, bool ok) {
    if (!d->dbg_trace || (d->trace_copies && name[0] != 'b' && name[0] != 't')) return;
    char b[256];
    size_t p = usr::append_str(b, 0, " op=");
    p = usr::append_str(b, p, name);
    for (uint32_t i = 0u; i < n && p < sizeof(b) - 16u; ++i) b[p++] = i ? ',' : ':', p = usr::append_uint(b, p, v[i]);
    p = usr::append_str(b, p, ok ? "/ok" : "/no");
    if (!ok && d->base.pipe_reason && p < sizeof(b) - 80u)
        b[p++] = '(', p = usr::append_str(b, p, d->base.pipe_reason), b[p++] = ')';
    gpu::Vec<char>& t = d->trace_ops;
    if (t.size() + p > kTraceOpsBytes) {
        size_t cut = t.size() + p - kTraceOpsBytes;
        while (cut < t.size() && t[cut] != ' ') ++cut;
        for (size_t i = cut; i < t.size(); ++i) t[i - cut] = t[i];
        (void)t.resize(t.size() - cut);
    }
    for (size_t i = 0; i < p; ++i) (void)t.push(b[i] == ' ' && i ? '_' : b[i]);
}

} // namespace fb::gcn

namespace fb::gcn::pipe_priv {

// --- gpu::pipe shader code: the 64 KiB tail pool, then video memory from gpu-srv, least recently drawn evicted ---

bool code_alloc(GcnDev* d, GcnPipeShader* sh) {
    if (!d->pipe_heap) {
        d->pipe_heap = gpu::make<gpu::RangeHeap>();
        if (!d->pipe_heap || !d->pipe_heap->init(d->shader_vram_off + kShPipeBase, kShPipeBlocks * 256u)) {
            gpu::destroy(d->pipe_heap);
            d->pipe_heap = nullptr;
            return false;
        }
    }
    uint64_t off = d->pipe_heap->alloc(sh->code_bytes, 256u);
    sh->code_tail = off != 0;
    if (!off && (!d->base.vram_take || !d->base.vram_take(&d->base, sh->code_bytes, 256u, off))) return false;
    sh->code_off = off, sh->resident = true;
    return true;
}

// The GPU may still run the code: callers wait for idle first
void code_free(GcnDev* d, GcnPipeShader* sh) {
    if (!sh->resident) return;
    if (sh->code_tail) d->pipe_heap->release(sh->code_off, sh->code_bytes);
    else if (d->base.vram_give) d->base.vram_give(&d->base, sh->code_off, sh->code_bytes);
    sh->resident = false;
}

// Evicts the least recently drawn resident shader other than keep (tail pool ones only when tail is set)
bool code_evict(GcnDev* d, GcnPipeShader* const* keep, uint32_t nkeep, bool tail) {
    GcnPipeShader* victim = nullptr;
    for (GcnPipeShader* sh : d->pipe_shaders) {
        bool kept = false;
        for (uint32_t i = 0; i < nkeep; ++i) kept |= keep[i] == sh;
        if (sh->resident && !kept && (tail || !sh->code_tail) && (!victim || sh->last_use < victim->last_use))
            victim = sh;
    }
    if (!victim) return false;
    if (d->ring_ready) gcn_wait_idle(&d->base);
    code_free(d, victim);
    return true;
}

// Writes the code and invalidates the shader caches
void code_upload(GcnDev* d, const GcnPipeShader* sh) {
    auto* dst = reinterpret_cast<volatile uint32_t*>(vram_cpu(d, sh->code_off));
    for (uint32_t i = 0; i < sh->code_bytes / 4u; ++i) dst[i] = abi::cpu_to_le32(sh->code[i]);
    d->sh_ic_dirty = true;
    gcn_hdp_flush(d);
    if (gcn_ring_wait_space(d, 20u)) {
        gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 1u));
        gcn_ring_emit(d, (4u << 8) | 0x0Fu); // VS_PARTIAL_FLUSH
        gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 1u));
        gcn_ring_emit(d, (4u << 8) | 0x10u); // PS_PARTIAL_FLUSH
        gcn_emit_cache_sync(d, kCoherTcActionEna | kCoherTcl1ActionEna | kCoherShIcActionEna | kCoherShKcActionEna);
        gcn_ring_commit(d);
    }
}

// Code in video memory for a draw that also uses keep
// Makes the shaders of a draw resident (null entries skipped), none evicting another
bool code_resident(GcnDev* d, GcnPipeShader* const* set, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i)
        if (set[i]) set[i]->last_use = d->draw_serial;
    for (uint32_t i = 0; i < n; ++i) {
        GcnPipeShader* sh = set[i];
        if (!sh || sh->resident) continue;
        while (!code_alloc(d, sh))
            if (!code_evict(d, set, n, true)) return false;
        code_upload(d, sh);
    }
    return true;
}

// Scratch ring for lane_bytes per invocation: WAVESIZE as Mesa's ac_compute_scratch_wavesize (1 KiB units, odd),
// WAVES as many as video memory gives up to 32 per CU of the largest GFX6-8 parts, at least Mesa's 32
constexpr uint32_t kScratchMinWaves = 32u;

// Scratch ring records as radeonsi: 32 waves per active CU, at least 32. The Kabini locks up with WAVES 1024 and
// 2048 (1023 and 1100 run): no multiple of 1024
uint32_t scratch_waves(const GcnDev* d) {
    uint32_t w = 32u * d->num_cu;
    if (w < kScratchMinWaves) w = kScratchMinWaves;
    if (!(w & 1023u)) w -= 32u;
    return w;
}
// Runs before the draw's shaders are made resident: any shader outside the tail pool may go
bool scratch_release(GcnDev* d) {
    if (!d->scratch_waves) return false;
    if (d->ring_ready) gcn_wait_idle(&d->base);
    if (d->base.vram_give) d->base.vram_give(&d->base, d->scratch_off, uint64_t{d->scratch_waves} * d->scratch_wave_bytes);
    d->scratch_waves = d->scratch_wave_bytes = 0u;
    return true;
}

bool scratch_ring(GcnDev* d, uint32_t lane_bytes) {
    const uint64_t wave = ((uint64_t{lane_bytes} * 64u + 1023u) & ~uint64_t{1023}) | (d->scratch_even ? 0u : 1024u);
    if (wave > 0x1FFFu * 1024u || !d->base.vram_take) return false;
    if (d->scratch_waves && d->scratch_wave_bytes >= wave && (!d->scratch_cap || d->scratch_waves <= d->scratch_cap)) return true;
    scratch_release(d); // WAVESIZE only changes while the ring is idle
    uint32_t waves = scratch_waves(d);
    while (waves > kScratchMinWaves && waves * wave > d->base.vram_bytes / 4u) waves /= 2u; // a quarter at most
    if (d->scratch_cap) waves = d->scratch_cap;
    for (;;) {
        uint64_t off = 0;
        if (d->base.vram_take(&d->base, waves * wave, 256u, off)) {
            d->scratch_off = off, d->scratch_waves = waves, d->scratch_wave_bytes = static_cast<uint32_t>(wave);
            return true;
        }
        if (waves > kScratchMinWaves && !d->scratch_cap) waves /= 2u;
        else if (!code_evict(d, nullptr, 0u, false)) return false;
    }
}

// gpu-srv is out of video memory: the scratch ring goes first, the geometry rings next, then evicted shaders give
// theirs back
bool query_pages_release(GcnDev* d);
void gs_rings_release(GcnDev* d);
void tess_rings_release(GcnDev* d);

bool gcn_vram_reclaim(FbDev* self) {
    GcnDev* d = gcn_dev(self);
    if (query_pages_release(d)) return true;
    if (scratch_release(d)) return true;
    if (d->esgs_bytes || d->gsvs_bytes) {
        gs_rings_release(d);
        return true;
    }
    if (d->tess_bytes) {
        tess_rings_release(d);
        return true;
    }
    return code_evict(d, nullptr, 0u, false);
}

// --- Compute dispatches (Mesa si_emit_dispatch_packets, GFX6-8) ---

// Storage buffer V#s: raw dwords with num_records = size & ~3; unbound buffers have none
uint64_t build_sbuf_table(GcnDev* d, const P::State& st, uint32_t mask) {
    if (mask == 0u) return 0u;
    volatile uint32_t* t = nullptr;
    const uint64_t mc = gcn_alloc_vb(d, P::kMaxStorageBufs * 16u, &t);
    for (uint32_t i = 0u; i < P::kMaxStorageBufs * 4u; ++i) t[i] = 0u;
    const uint8_t swz[4] = {4u, 5u, 6u, 7u};
    for (uint32_t b = 0u; b < P::kMaxStorageBufs; ++b) {
        const P::Mem& m = st.sbuf[b];
        if (!((mask >> b) & 1u) || m.size == 0u) continue;
        const uint32_t n = static_cast<uint32_t>(m.size > 0xFFFFFFFCu ? 0xFFFFFFFCu : m.size & ~uint64_t{3});
        write_vsharp(t + b * 4u, d->vram_mc_base + m.vram, 0u, n, kGcnBufFmt32, kGcnBufNumFloat, swz);
    }
    return mc;
}

// Image table entry of a bound level, as gpu::sw addresses it (linear layout) or in the colour chain; levels sw
// leaves inaccessible stay zero (no texel inside); nullptr or the reason the GPU cannot access the texels (val:
// the format when it is the reason)
// Storage image T# of one level as radeonsi on GFX6-8: the base at the level (BASE_LEVEL 0), PERF_MOD 4
struct ImgLevel {
    uint64_t mc;
    uint32_t w, h, depth, pitch_px, tile, type, first, last;
    bool pow2;
};
void write_img_tsharp(uint32_t desc[8], const ImgFmtDesc& tf, const ImgLevel& v) {
    uint32_t sw = 0u;
    for (uint32_t k = 0u; k < 4u; ++k) sw |= uint32_t{compose_swz(tf.swz, static_cast<uint8_t>(abi::kPipeSwzR + k))} << (3u * k);
    const uint64_t b256 = v.mc >> 8;
    desc[0] = abi::cpu_to_le32(static_cast<uint32_t>(b256));
    desc[1] = abi::cpu_to_le32(static_cast<uint32_t>(b256 >> 32 & 0xFFu) | (tf.data_fmt & 0x3Fu) << 20 | (tf.num_fmt & 0xFu) << 26);
    desc[2] = abi::cpu_to_le32(((v.w - 1u) & 0x3FFFu) | ((v.h - 1u) & 0x3FFFu) << 14 | 4u << 28);
    desc[3] = abi::cpu_to_le32(sw | (v.tile & 0x1Fu) << 20 | (v.pow2 ? 1u : 0u) << 25 | v.type << 28);
    desc[4] = abi::cpu_to_le32(((v.depth - 1u) & 0x1FFFu) | ((v.pitch_px - 1u) & 0x3FFFu) << 13);
    desc[5] = abi::cpu_to_le32((v.first & 0x1FFFu) | (v.last & 0x1FFFu) << 13);
    desc[6] = desc[7] = 0u;
}

const char* img_entry(const GcnDev* d, const P::Image& im, GcnImgEntry& e, uint32_t& val) {
    e = {};
    const P::Texture& t = im.tex;
    if (!im.bound() || t.samples > 1u || im.level >= t.levels) return nullptr;
    const VtxFmtDesc f = map_img_fmt(t.fmt);
    if (!f.valid) return val = pipe_ev(t.fmt), "storage image format";
    const P::FmtInfo& fi = P::fmt_info(t.fmt);
    const bool packed = f.data_fmt == 9u || f.data_fmt == 6u;
    const uint32_t bpp = fi.bytes, align = packed ? 4u : fi.bytes / fi.comps; // whole components
    const bool is3d = t.target == abi::PipeTexTarget::k3D;
    const uint32_t l = im.level;
    auto mip = [l](uint32_t v) { return v >> l ? v >> l : 1u; };
    const uint32_t w = mip(t.width), h = mip(t.height), n = is3d ? mip(t.depth ? t.depth : 1u) : P::view_layers(t);
    uint64_t off, pitch, slice;
    if (t.driver_layout) {
        GcnTexLevel cl;
        if (!col_chain(t) || !col_chain_level(d, t, l, is3d ? 0u : t.first_layer, cl)) return "storage image layout";
        off = cl.off, pitch = uint64_t{cl.pitch_px} * bpp, slice = cl.slice_bytes;
    } else {
        off = P::linear_offset(t, l, is3d ? 0u : t.first_layer);
        slice = P::level_bytes(t.fmt, t.width, t.height, l), pitch = uint64_t{w} * bpp;
        if (t.pitch && t.levels <= 1u && t.target == abi::PipeTexTarget::k2D && t.pitch >= pitch)
            slice = uint64_t{t.pitch} * (h - 1u) + pitch, pitch = t.pitch;
    }
    if (!n || off > t.mem.size || slice * n > t.mem.size - off) return nullptr;
    const uint64_t va = t.mem.vram + off;
    if (slice * n > 0xFFFFFFFFu) return "storage image size";
    if ((va | pitch | slice) % align) return "storage image alignment";
    // T# as radeonsi on GFX6-8: the base at the level (BASE_LEVEL 0, the level's pitch and tile, POW2_PAD of the
    // chain), 3D as 2D_ARRAY of its slices, the view's layers from BASE_ARRAY; driver chains and linear levels the
    // texture unit addresses as LINEAR_GENERAL (256-byte base and rows, layers pitch * rows apart); others the V#
    const ImgFmtDesc tf = map_tex_fmt(t.fmt);
    const bool cube = t.target == abi::PipeTexTarget::kCube || t.target == abi::PipeTexTarget::kCubeArray;
    const uint32_t type = t.target == abi::PipeTexTarget::kBuffer ? 0u : is3d || cube ? kGcnImgType2DArray : img_type(t);
    GcnTexLevel cl;
    const bool chain = t.driver_layout && col_chain_level(d, t, l, 0u, cl);
    const bool lin = !t.driver_layout && !(va & 255u) && !(pitch % bpp) && !(pitch / bpp % lin_pitch_align(bpp)) &&
                     (n <= 1u || slice == pitch * h) && pitch / bpp <= 0x4000u;
    if (tf.valid && !tf.internal && (type == kGcnImgType1D || type == kGcnImgType2D || type == kGcnImgType1DArray ||
                                     type == kGcnImgType2DArray) && (chain || lin)) {
        const uint32_t first = chain && !is3d ? t.first_layer : 0u;
        write_img_tsharp(e.desc, tf, {d->vram_mc_base + (chain ? t.mem.vram + cl.off : va), w, h,
                                      chain && !is3d ? (t.depth ? t.depth : 1u) : n,
                                      chain ? cl.pitch_px : static_cast<uint32_t>(pitch / bpp),
                                      chain ? cl.tile_index : kGcnTileLinearGeneral, type, first, first + n - 1u,
                                      chain && t.levels > 1u});
        e.tsharp = abi::cpu_to_le32(1u);
    } else if (chain && cl.tile_index != kGcnTileLinearAligned) {
        return "storage image layout"; // the V# addresses linear rows
    } else {
        write_vsharp(e.desc, d->vram_mc_base + va, 0u, static_cast<uint32_t>(slice * n), f.data_fmt, f.num_fmt, f.swz);
    }
    e.w = abi::cpu_to_le32(w);
    e.h = abi::cpu_to_le32(h), e.d = abi::cpu_to_le32(n), e.pitch = abi::cpu_to_le32(static_cast<uint32_t>(pitch));
    e.slice = abi::cpu_to_le32(static_cast<uint32_t>(slice));
    uint32_t sh = 0u;
    while ((1u << sh) < bpp) ++sh;
    e.shift = abi::cpu_to_le32(sh);
    const bool i32 = t.fmt == P::PipeFmt::kR32Uint || t.fmt == P::PipeFmt::kR32Sint;
    e.atomics = abi::cpu_to_le32(i32 ? 1u : t.fmt == P::PipeFmt::kR32Float ? 2u : 0u);
    return nullptr;
}

// Storage image table of the shader's images (GcnImgEntry each), 0 without images; false: refused
bool build_img_table(GcnDev* d, const P::Image* imgs, const GcnPipeShader* cs, uint64_t& mc) {
    mc = 0u;
    if (!cs || !cs->img_count) return true;
    GcnImgEntry e[kGcnMaxImages];
    for (uint32_t i = 0u; i < cs->img_count; ++i) {
        uint32_t val = FbDev::kPipeNoReasonVal;
        if (const char* why = img_entry(d, imgs[cs->img_units[i]], e[i], val))
            return no(d, why, val != FbDev::kPipeNoReasonVal ? val : cs->img_units[i]);
    }
    volatile uint32_t* t = nullptr;
    mc = gcn_alloc_vb(d, cs->img_count * kGcnImgEntryBytes, &t);
    const auto* src = reinterpret_cast<const uint32_t*>(e);
    for (uint32_t i = 0u; i < cs->img_count * kGcnImgEntryBytes / 4u; ++i) t[i] = src[i];
    return true;
}

// One dispatch of a resident compute shader: groups, or (groups null) DISPATCH_INDIRECT of the counts at ng_mc,
// which the shader reads as its workgroup counts; its writes reach memory before the next command
bool cs_launch(GcnDev* d, const P::State& st, const GcnPipeShader* cs, const uint32_t* groups, uint64_t ng_mc,
               uint64_t img_mc = 0u) {
    const uint64_t tex_mc = build_tex_table(d, st, 2u, cs->tex_mask, cs->uses_scratch);
    const uint64_t cb_mc = build_cbuf_table(d, st, 2u, cs->cbuf_mask);
    const uint64_t sb_mc = build_sbuf_table(d, st, cs->sbuf_mask);
    if (!gcn_ring_wait_space(d, 168u)) return false;
    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };
    emit_border_base(d, true, emit);

    gcn_hdp_flush(d);
    uint32_t coher = coher_l2(d) | kCoherShKcActionEna;
    if (d->sh_ic_dirty) coher |= kCoherShIcActionEna, d->sh_ic_dirty = false;
    d->tc_dirty = false;
    gcn_emit_cache_sync(d, coher);

    // all CUs of every shader engine (the CIK / VI compute queue default of amdgpu's MQD)
    const uint32_t cu_en[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
    pm4_set_sh_reg_seq(emit, kShComputeStaticThreadMgmtSe0, cu_en, 2u);
    if (d->gen != GcnGen::kSi) pm4_set_sh_reg_seq(emit, kShComputeStaticThreadMgmtSe2, cu_en, 2u);
    pm4_set_sh_reg(emit, kShComputeTmpringSize, cs->uses_scratch ? d->scratch_waves | (d->scratch_wave_bytes >> 10) << 12 : 0u);
    const uint64_t pc = (d->vram_mc_base + cs->code_off) >> 8;
    const uint32_t pgm[2] = {static_cast<uint32_t>(pc), static_cast<uint32_t>(pc >> 32)};
    pm4_set_sh_reg_seq(emit, kShComputePgmLo, pgm, 2u);
    // LDS_SIZE in granules of 64 dwords (SI) or 128 dwords (CIK / VI), ac_shader_encode_lds_size
    const uint32_t lds_gran = d->gen == GcnGen::kSi ? 256u : 512u;
    const uint32_t lds = (cs->lds_bytes + lds_gran - 1u) / lds_gran;
    const uint32_t rsrc[2] = {
        (((cs->num_vgprs - 1u) >> 2) & 0x3Fu) | ((((cs->num_sgprs - 1u) >> 3) & 0xFu) << 6) | (0xC0u << 12) |
            (1u << 21), // FLOAT_MODE as the graphics stages, DX10_CLAMP
        (cs->uses_scratch ? 1u : 0u) | (kGcnCsUserSgprs << 1) | (7u << 7) | // SCRATCH_EN, USER_SGPR, TGID_X/Y/Z_EN
            ((cs->tid_comps - 1u) << 11) | (lds << 15),                    // TIDIG_COMP_CNT, LDS_SIZE
    };
    pm4_set_sh_reg_seq(emit, kShComputePgmRsrc1, rsrc, 2u);
    const uint32_t threads = cs->local_size[0] * cs->local_size[1] * cs->local_size[2];
    const uint32_t waves = (threads + 63u) / 64u;
    pm4_set_sh_reg(emit, kShComputeResourceLimits, waves % 4u == 0u ? 1u << 22 : 0u); // SIMD_DEST_CNTL
    const uint32_t ud[kGcnCsUserSgprs] = {
        static_cast<uint32_t>(tex_mc), static_cast<uint32_t>(tex_mc >> 32),
        static_cast<uint32_t>(cb_mc),  static_cast<uint32_t>(cb_mc >> 32),
        static_cast<uint32_t>(sb_mc),  static_cast<uint32_t>(sb_mc >> 32),
        static_cast<uint32_t>(ng_mc),  static_cast<uint32_t>(ng_mc >> 32),
        static_cast<uint32_t>(img_mc), static_cast<uint32_t>(img_mc >> 32),
    };
    pm4_set_sh_reg_seq(emit, kShComputeUserData0, ud, kGcnCsUserSgprs);
    pm4_set_sh_reg_seq(emit, kShComputeNumThreadX, cs->local_size, 3u);

    // COMPUTE_SHADER_EN, FORCE_START_AT_000, ORDER_MODE (CIK / VI)
    const uint32_t initiator = 1u | (1u << 2) | (d->gen != GcnGen::kSi ? 1u << 6 : 0u);
    if (groups) {
        emit(pm4_type3(kPm4DispatchDirect, 4u) | kPm4ShaderTypeCompute);
        for (uint32_t c = 0u; c < 3u; ++c) emit(groups[c]);
        emit(initiator);
    } else { // the CP reads the counts from memory, not through L2
        emit(pm4_type3(kPm4PfpSyncMe, 1u));
        emit(0u);
        emit(pm4_type3(kPm4SetBase, 3u) | kPm4ShaderTypeCompute);
        emit(1u); // DISPATCH_INDIRECT base
        emit(static_cast<uint32_t>(ng_mc));
        emit(static_cast<uint32_t>(ng_mc >> 32));
        emit(pm4_type3(kPm4DispatchIndirect, 2u) | kPm4ShaderTypeCompute);
        emit(0u);
        emit(initiator);
    }
    emit(pm4_type3(kPm4EventWrite, 1u));
    emit((4u << 8) | kEventCsPartialFlush);
    gcn_emit_cache_sync(d, coher_l2(d));
    if (((d->ring_wptr - d->ring_committed_wptr) & kRingMaskDw) >= 2048u) gcn_ring_commit(d);
    d->pipe_active = true;
    gcn_invalidate_cache(d);
    return true;
}

// One dispatch of the copy shader cs over w x h invocations: image entries e (T#s, bounds), offset off in cbuf 0
bool img_copy_launch(GcnDev* d, GcnPipeShader* cs, GcnImgEntry e[2], const uint32_t off[4], uint32_t w, uint32_t h) {
    e[0].tsharp = e[1].tsharp = abi::cpu_to_le32(1u);
    volatile uint32_t* it = nullptr;
    const uint64_t img_mc = gcn_alloc_vb(d, cs->img_count * kGcnImgEntryBytes, &it);
    for (uint32_t i = 0u; i < cs->img_count; ++i) {
        const auto* src = reinterpret_cast<const uint32_t*>(&e[cs->img_units[i] ? 1 : 0]);
        for (uint32_t k = 0u; k < kGcnImgEntryBytes / 4u; ++k) it[i * kGcnImgEntryBytes / 4u + k] = src[k];
    }
    if (!d->up_st && !(d->up_st = gpu::make<P::State>())) return no(d, "out of memory");
    P::State* ms = new (d->up_st) P::State();
    ms->cb[2][0].cpu = reinterpret_cast<const uint8_t*>(off), ms->cb[2][0].bytes = 16u;
    if (!d->pipeline_inited) gcn_emit_static_init(d);
    ++d->draw_serial;
    GcnPipeShader* const set[1] = {cs};
    if (!code_resident(d, set, 1u)) return no(d, "shader pool full");
    const uint32_t groups[3] = {(w + 7u) / 8u, (h + 7u) / 8u, 1u};
    volatile uint32_t* ng = nullptr;
    const uint64_t ng_mc = gcn_alloc_vb(d, 16u, &ng);
    for (uint32_t c = 0u; c < 4u; ++c) ng[c] = abi::cpu_to_le32(c < 3u ? groups[c] : 0u);
    return cs_launch(d, *ms, cs, groups, ng_mc, img_mc);
}

// Uploads a region of a colour chain level and layer on the GPU, ordered on the ring after the work that may still
// read it: rows staged in the vertex pool, then CP DMA for whole rows of linear levels, else image_store through the
// level's T# (tiled levels; blocks as UINT texels as radeonsi). done unset: the caller copies with the CPU (no ring,
// texel sizes without a UINT format, rows the pool cannot stage). The staging copy remains until the source can be
// a shared BO of the client in the GART (hw_sys_map).
bool col_upload(GcnDev* d, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                uint32_t h, const uint8_t* data, bool& done) {
    done = false;
    const uint32_t bpe = P::fmt_info(t.fmt).bytes, blk = tex_blk(t.fmt);
    const P::PipeFmt uf = bpe == 1u ? P::PipeFmt::kR8Uint : bpe == 2u ? P::PipeFmt::kR16Uint : bpe == 4u ? P::PipeFmt::kR32Uint
                        : bpe == 8u ? P::PipeFmt::kR32G32Uint : bpe == 16u ? P::PipeFmt::kR32G32B32A32Uint : P::PipeFmt::kNone;
    GcnTexLevel cl;
    if (!d->ring_ready || !d->upload_gpu || uf == P::PipeFmt::kNone || !col_chain_level(d, t, level, 0u, cl) ||
        !gcn_mem_gpu(d, t.mem.vram, cl.total))
        return true;
    auto mip = [level](uint32_t v) { return v >> level ? v >> level : 1u; };
    const bool is3d = t.target == abi::PipeTexTarget::k3D;
    const uint32_t lw = mip(t.width), lh = mip(t.height), n = is3d ? mip(t.depth ? t.depth : 1u) : (t.depth ? t.depth : 1u);
    if (x > lw || w > lw - x || y > lh || h > lh - y || (x | y) % blk || layer >= n) return true; // col_copy refuses
    done = true;
    if (!w || !h) return true;
    const uint32_t ex = x / blk, ey = y / blk, ew = (w + blk - 1u) / blk, eh = (h + blk - 1u) / blk;
    const uint32_t lew = (lw + blk - 1u) / blk, leh = (lh + blk - 1u) / blk;
    const bool dma = cl.tile_index == kGcnTileLinearAligned && ex == 0u && ew == lew;
    const uint32_t row = ew * bpe, pitch = dma ? cl.pitch_px * bpe : lin_pitch_bytes(row, bpe);
    const uint32_t band = zs_band_rows(d, pitch, eh);
    GcnPipeShader* cs = dma ? nullptr : meta_shader(d, kMetaUpload);
    if (!band || (!dma && (!cs || pitch / bpe > 0x4000u))) return done = false, true;
    const uint64_t lvl_mc = d->vram_mc_base + t.mem.vram + cl.off;
    const bool pow2 = t.levels > 1u;
    gcn_pipe_flush_rt(d);
    if (!gcn_ring_wait_space(d, 8u)) return no(d, "no command ring");
    const uint32_t evs[3] = {0x0Fu, 0x10u, kEventCsPartialFlush}; // VS, PS and CS partial flush: readers of the old texels
    for (uint32_t ev : evs) {
        gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 1u));
        gcn_ring_emit(d, 4u << 8 | ev);
    }
    for (uint32_t r = 0u; r < eh; r += band) {
        const uint32_t nr = eh - r < band ? eh - r : band;
        volatile uint32_t* stg = nullptr;
        const uint64_t sv = zs_staging(d, pitch * nr, &stg);
        auto* s8 = reinterpret_cast<volatile uint8_t*>(stg);
        for (uint32_t i = 0u; i < nr; ++i)
            for (uint32_t b = 0u; b < row; ++b) s8[size_t{i} * pitch + b] = data[size_t{r + i} * row + b];
        gcn_hdp_flush(d);
        if (dma) {
            const uint64_t at = lvl_mc + uint64_t{layer} * cl.slice_bytes + uint64_t{ey + r} * pitch;
            if (!gcn_emit_dma_copy(d, at, d->vram_mc_base + sv, (nr - 1u) * pitch + row)) return no(d, "no command ring");
            continue;
        }
        const VbHold hold(d);
        const ImgFmtDesc tf = map_tex_fmt(uf);
        GcnImgEntry e[2] = {};
        write_img_tsharp(e[0].desc, tf, {lvl_mc, lew, leh, n, cl.pitch_px, cl.tile_index, kGcnImgType2DArray, 0u, n - 1u,
                                         pow2});
        write_img_tsharp(e[1].desc, tf, {d->vram_mc_base + sv, ew, nr, 1u, pitch / bpe, kGcnTileLinearGeneral,
                                         kGcnImgType2DArray, 0u, 0u, false});
        // the target's lanes end at the region: x, y, layer below w, h, d
        e[0].w = abi::cpu_to_le32(ex + ew), e[0].h = abi::cpu_to_le32(ey + r + nr), e[0].d = abi::cpu_to_le32(layer + 1u);
        e[1].w = abi::cpu_to_le32(ew), e[1].h = abi::cpu_to_le32(nr), e[1].d = abi::cpu_to_le32(1u);
        const uint32_t off[4] = {ex, ey + r, layer, 0u};
        if (!img_copy_launch(d, cs, e, off, ew, nr)) return false;
    }
    if (dma) gcn_emit_cache_sync(d, kCoherTcActionEna | kCoherTcl1ActionEna);
    gcn_ring_commit(d);
    d->tc_dirty = true;
    return true;
}

// Reads a region of a tiled colour chain level and layer through the GPU: image loads through the level's T# into
// linear staging rows in the vertex pool, then rows to data. done unset: the caller detiles with the CPU (linear
// levels, no ring, texel sizes without a UINT format). The copy out of staging remains while the hook takes a CPU
// pointer.
bool col_download(GcnDev* d, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                  uint32_t h, uint8_t* data, bool& done) {
    done = false;
    const uint32_t bpe = P::fmt_info(t.fmt).bytes, blk = tex_blk(t.fmt);
    const P::PipeFmt uf = bpe == 1u ? P::PipeFmt::kR8Uint : bpe == 2u ? P::PipeFmt::kR16Uint : bpe == 4u ? P::PipeFmt::kR32Uint
                        : bpe == 8u ? P::PipeFmt::kR32G32Uint : bpe == 16u ? P::PipeFmt::kR32G32B32A32Uint : P::PipeFmt::kNone;
    GcnTexLevel cl;
    if (!d->ring_ready || !d->upload_gpu || uf == P::PipeFmt::kNone || !col_chain_level(d, t, level, 0u, cl) ||
        cl.tile_index == kGcnTileLinearAligned || !gcn_mem_gpu(d, t.mem.vram, cl.total))
        return true;
    auto mip = [level](uint32_t v) { return v >> level ? v >> level : 1u; };
    const bool is3d = t.target == abi::PipeTexTarget::k3D;
    const uint32_t lw = mip(t.width), lh = mip(t.height), n = is3d ? mip(t.depth ? t.depth : 1u) : (t.depth ? t.depth : 1u);
    if (x > lw || w > lw - x || y > lh || h > lh - y || (x | y) % blk || layer >= n || !w || !h) return true;
    const uint32_t ex = x / blk, ey = y / blk, ew = (w + blk - 1u) / blk, eh = (h + blk - 1u) / blk;
    const uint32_t lew = (lw + blk - 1u) / blk, leh = (lh + blk - 1u) / blk;
    const uint32_t row = ew * bpe, pitch = lin_pitch_bytes(row, bpe);
    const uint32_t band = zs_band_rows(d, pitch, eh);
    GcnPipeShader* cs = meta_shader(d, kMetaDownload);
    if (!band || !cs || pitch / bpe > 0x4000u) return true;
    const uint64_t lvl_mc = d->vram_mc_base + t.mem.vram + cl.off;
    const ImgFmtDesc tf = map_tex_fmt(uf);
    gcn_pipe_flush_rt(d); // draws that rendered to it
    for (uint32_t r = 0u; r < eh; r += band) {
        const uint32_t nr = eh - r < band ? eh - r : band;
        volatile uint32_t* stg = nullptr;
        const uint64_t sv = zs_staging(d, pitch * nr, &stg);
        const VbHold hold(d);
        GcnImgEntry e[2] = {};
        write_img_tsharp(e[0].desc, tf, {d->vram_mc_base + sv, ew, nr, 1u, pitch / bpe, kGcnTileLinearGeneral,
                                         kGcnImgType2DArray, 0u, 0u, false});
        write_img_tsharp(e[1].desc, tf, {lvl_mc, lew, leh, n, cl.pitch_px, cl.tile_index, kGcnImgType2DArray, 0u, n - 1u,
                                         t.levels > 1u});
        e[0].w = abi::cpu_to_le32(ew), e[0].h = abi::cpu_to_le32(nr), e[0].d = abi::cpu_to_le32(1u);
        e[1].w = abi::cpu_to_le32(lew), e[1].h = abi::cpu_to_le32(leh), e[1].d = abi::cpu_to_le32(n);
        const uint32_t off[4] = {ex, ey + r, layer, 0u};
        if (!img_copy_launch(d, cs, e, off, ew, nr)) return false;
        gcn_wait_idle(&d->base); // the staged rows reach memory (the hold keeps them)
        gcn_hdp_flush(d);
        const auto* s8 = reinterpret_cast<const volatile uint8_t*>(stg);
        for (uint32_t i = 0u; i < nr; ++i)
            for (uint32_t b = 0u; b < row; ++b) data[size_t{r + i} * row + b] = s8[size_t{i} * pitch + b];
    }
    done = true;
    return true;
}

// A region of a colour chain level and layer to or from rows of whole elements in GPU memory at vram_off, pitch bytes
// apart, on the GPU in order with its other work: CP DMA for whole rows of linear levels with the level's pitch, else
// image loads and stores through both T#s (the buffer rows 256-byte aligned in linear pitch steps). False leaves both
// alone: gpu-srv goes through pipe_tex_read and pipe_tex_write.
bool pipe_tex_copy_hook(FbDev* self, const P::Texture& t, uint32_t level, uint32_t layer, const P::Rect& r, uint32_t aspect,
                        uint64_t vram_off, uint32_t pitch, bool to_mem) {
    GcnDev* d = gcn_dev(self);
    gcn_op(d, 'C');
    const uint32_t bpe = P::fmt_info(t.fmt).bytes, blk = tex_blk(t.fmt);
    const P::PipeFmt uf = bpe == 1u ? P::PipeFmt::kR8Uint : bpe == 2u ? P::PipeFmt::kR16Uint : bpe == 4u ? P::PipeFmt::kR32Uint
                        : bpe == 8u ? P::PipeFmt::kR32G32Uint : bpe == 16u ? P::PipeFmt::kR32G32B32A32Uint : P::PipeFmt::kNone;
    GcnTexLevel cl;
    if (aspect || !t.driver_layout || P::fmt_info(t.fmt).kind == P::kDepth || !d->ring_ready || !d->upload_gpu ||
        uf == P::PipeFmt::kNone || !col_chain(t) || !col_chain_level(d, t, level, 0u, cl) || !gcn_mem_gpu(d, t.mem.vram, cl.total))
        return false;
    auto mip = [level](uint32_t v) { return v >> level ? v >> level : 1u; };
    const bool is3d = t.target == abi::PipeTexTarget::k3D;
    const uint32_t lw = mip(t.width), lh = mip(t.height), n = is3d ? mip(t.depth ? t.depth : 1u) : (t.depth ? t.depth : 1u);
    if (!r.w || !r.h || r.x > lw || r.w > lw - r.x || r.y > lh || r.h > lh - r.y || (r.x | r.y) % blk || layer >= n) return false;
    const uint32_t ex = r.x / blk, ey = r.y / blk, ew = (r.w + blk - 1u) / blk, eh = (r.h + blk - 1u) / blk;
    const uint32_t lew = (lw + blk - 1u) / blk, leh = (lh + blk - 1u) / blk, row = ew * bpe;
    if (pitch < row || pitch % bpe || !gcn_mem_gpu(d, vram_off, uint64_t{pitch} * (eh - 1u) + row)) return false;
    const uint64_t buf_mc = d->vram_mc_base + vram_off, lvl_mc = d->vram_mc_base + t.mem.vram + cl.off;
    const bool dma = cl.tile_index == kGcnTileLinearAligned && ex == 0u && ew == lew && pitch == cl.pitch_px * bpe;
    if (!dma && ((buf_mc & 255u) || pitch % (lin_pitch_align(bpe) * bpe) || pitch / bpe > 0x4000u || eh > 0x4000u)) return false;
    GcnPipeShader* cs = dma ? nullptr : meta_shader(d, to_mem ? kMetaDownload : kMetaUpload);
    if (!dma && !cs) return false;
    if (!level && !fc_eliminate(d, t.mem.vram)) return false;
    gcn_pipe_flush_rt(d);
    if (!gcn_ring_wait_space(d, 8u)) return no(d, "no command ring");
    const uint32_t evs[3] = {0x0Fu, 0x10u, kEventCsPartialFlush}; // VS, PS and CS partial flush: earlier users of both
    for (uint32_t ev : evs) {
        gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 1u));
        gcn_ring_emit(d, 4u << 8 | ev);
    }
    if (dma) {
        const uint64_t at = lvl_mc + uint64_t{layer} * cl.slice_bytes + uint64_t{ey} * pitch, bytes = uint64_t{pitch} * (eh - 1u) + row;
        gcn_emit_cache_sync(d, coher_l2(d)); // written-back L2 lines and no stale ones on either side
        if (bytes > 0xFFFFFFFFu || !gcn_emit_dma_copy(d, to_mem ? buf_mc : at, to_mem ? at : buf_mc, static_cast<uint32_t>(bytes)))
            return no(d, "no command ring");
        gcn_emit_cache_sync(d, kCoherTcActionEna | kCoherTcl1ActionEna);
    } else {
        const VbHold hold(d);
        const ImgFmtDesc tf = map_tex_fmt(uf);
        GcnImgEntry e[2] = {};
        GcnImgEntry& lv = e[to_mem ? 1 : 0];
        GcnImgEntry& buf = e[to_mem ? 0 : 1];
        write_img_tsharp(lv.desc, tf, {lvl_mc, lew, leh, n, cl.pitch_px, cl.tile_index, kGcnImgType2DArray, 0u, n - 1u, t.levels > 1u});
        write_img_tsharp(buf.desc, tf, {buf_mc, ew, eh, 1u, pitch / bpe, kGcnTileLinearGeneral, kGcnImgType2DArray, 0u, 0u, false});
        // uploads end the target's lanes at the region, downloads read the whole level
        lv.w = abi::cpu_to_le32(to_mem ? lew : ex + ew), lv.h = abi::cpu_to_le32(to_mem ? leh : ey + eh);
        lv.d = abi::cpu_to_le32(to_mem ? n : layer + 1u);
        buf.w = abi::cpu_to_le32(ew), buf.h = abi::cpu_to_le32(eh), buf.d = abi::cpu_to_le32(1u);
        const uint32_t off[4] = {ex, ey, layer, 0u};
        if (!img_copy_launch(d, cs, e, off, ew, eh)) return false;
    }
    gcn_ring_commit(d);
    d->tc_dirty = true;
    return true;
}

bool pipe_dispatch_hook(FbDev* self, P::State& st, const P::Dispatch& dp) {
    gcn_op(gcn_dev(self), 'X');
    GcnDev* d = gcn_dev(self);
    if (!d->ring_ready) return no(d, "no command ring");
    GcnPipeShader* cs = st.cs ? gcn_sh(st.cs) : nullptr;
    if (!cs || cs->stage != S::Stage::kCompute) return no(d, "compute shader");
    if (!d->compute) return no(d, "compute switched off");
    if (!fc_resolve_state(d, st) || !hz_resolve_state(d, st)) return false;
    const bool indirect = dp.indirect.size >= 12u;
    if (!indirect)
        for (uint32_t c = 0u; c < 3u; ++c)
            if (!dp.groups[c] || dp.groups[c] > P::kMaxGroups) return true; // nothing to run (sw_pipe_dispatch)
    // dword accesses need dword aligned buffers
    if (indirect && (dp.indirect.vram & 3u)) return no(d, "indirect buffer alignment");
    for (uint32_t b = 0u; b < P::kMaxStorageBufs; ++b)
        if ((cs->sbuf_mask >> b & 1u) && st.sbuf[b].size && (st.sbuf[b].vram & 3u))
            return no(d, "storage buffer alignment", b);
    if (!tex_stage_ok(d, st, 2u, cs)) return false;
    if (d->vb_write_off + 65536u > d->vb_pool_bytes) gcn_wait_idle(self);
    const VbHold hold(d);
    if (!d->pipeline_inited) gcn_emit_static_init(d);
    ++d->draw_serial;
    GcnPipeShader* clamp = indirect ? meta_shader(d, kMetaClampGroups) : nullptr;
    if (indirect && !clamp) return false;
    if (cs->uses_scratch && !scratch_ring(d, cs->scratch_lane_bytes)) return no(d, "scratch space", cs->scratch_lane_bytes);
    GcnPipeShader* const set[2] = {cs, clamp};
    if (!code_resident(d, set, 2u)) return no(d, "shader pool full");
    uint64_t img_mc = 0u;
    if (!build_img_table(d, st.img, cs, img_mc)) return false;
    gcn_pipe_flush_rt(d); // rendered targets the shader reads

    volatile uint32_t* ng = nullptr;
    const uint64_t ng_mc = gcn_alloc_vb(d, 16u, &ng);
    if (!indirect) {
        for (uint32_t c = 0u; c < 4u; ++c) ng[c] = abi::cpu_to_le32(c < 3u ? dp.groups[c] : 0u);
        return cs_launch(d, st, cs, dp.groups, ng_mc, img_mc);
    }
    // the counts stay on the GPU: an internal dispatch copies them, all 0 when one is above kMaxGroups
    P::State* ms = meta_state(d);
    if (!ms) return no(d, "out of memory");
    ms->sbuf[0] = {dp.indirect.vram, 12u};
    ms->sbuf[1] = {ng_mc - d->vram_mc_base, 16u};
    const uint32_t one[3] = {1u, 1u, 1u};
    return cs_launch(d, *ms, clamp, one, ng_mc) && cs_launch(d, st, cs, nullptr, ng_mc, img_mc);
}

// ---- Occlusion and fence queries (radeonsi si_query.c) ----
// A samples interval takes a slot: ZPASS_DONE writes each RB's 64-bit count with bit 63 set at rb * 16 when it
// begins and 8 bytes further when it ends. RBs that do not exist leave the zeroed pairs without that bit and
// add nothing. An EOP fence after the end writes the sequence at kQueryFence. Fence queries have only that.
constexpr uint32_t kQueryRbs = 16u; // RB slots of GFX6-8: up to 4 shader engines of 4 RBs
constexpr uint32_t kQueryFence = kQueryRbs * 16u;
constexpr uint32_t kQuerySlot = 512u;
constexpr uint32_t kQueryPage = 4096u;

// Primitive queries (radeonsi): SAMPLE_STREAMOUTSTATS writes {storage needed, written} of stream 0, 64 bits
// each with bit 63 set, at the start of the slot and 16 bytes further; generated needs STREAMOUT_0_EN in draws
// Statistics (radeonsi si_query_pipestat_dw_offset): SAMPLE_PIPELINESTAT writes 11 64-bit counters at the start
// of the slot and kQueryStatEnd further, in the order PS invocations, clipper primitives out and in, VS, GS
// invocations, GS primitives, IA primitives and vertices, HS, DS and CS invocations
constexpr uint32_t kQueryStatEnd = 11u * 8u;
struct GcnQuery {
    gpu::Vec<GcnQSlot> pend; // ended intervals whose writes are outstanding
    GcnQSlot open{};
    bool active = false;
    bool fence = false;
    int8_t prims = -1; // dword of the count in a SAMPLE_STREAMOUTSTATS record: 0 generated, 2 written
    int8_t stat = -1;  // dword of the counter in a SAMPLE_PIPELINESTAT record
    uint8_t stream = 0;
    uint64_t total = 0;
};
GcnQuery* gq(P::Query* q) { return reinterpret_cast<GcnQuery*>(q); }

volatile uint32_t* qmem(GcnDev* d, uint64_t off) { return reinterpret_cast<volatile uint32_t*>(vram_cpu(d, off)); }
bool slot_done(GcnDev* d, const GcnQSlot& s) { return abi::le32_to_cpu(qmem(d, s.off)[kQueryFence / 4u]) == s.seq; }

bool slot_alloc(GcnDev* d, GcnQSlot& s) {
    gcn_hdp_flush(d);
    for (size_t i = 0; i < d->qorphans.size();) {
        if (!slot_done(d, d->qorphans[i])) {
            ++i;
            continue;
        }
        if (!d->qfree.push(d->qorphans[i].off)) return false;
        d->qorphans[i] = d->qorphans.back();
        d->qorphans.pop();
    }
    if (d->qfree.empty()) {
        uint64_t off = 0;
        if (!d->base.vram_take || !d->base.vram_take(&d->base, kQueryPage, 256u, off)) return false;
        if (!d->qfree.reserve(d->qfree.size() + kQueryPage / kQuerySlot) || !d->qpages.push(off))
            return d->base.vram_give(&d->base, off, kQueryPage), false;
        for (uint32_t k = 0; k < kQueryPage / kQuerySlot; ++k) (void)d->qfree.push(off + k * kQuerySlot);
    }
    s.off = d->qfree.back();
    d->qfree.pop();
    if (!++d->qseq) ++d->qseq;
    s.seq = d->qseq;
    volatile uint32_t* p = qmem(d, s.off);
    for (uint32_t k = 0; k < kQueryFence / 4u; ++k) p[k] = 0u;
    p[kQueryFence / 4u] = abi::cpu_to_le32(~s.seq);
    gcn_hdp_flush(d);
    return true;
}

// All pages go back once no query holds a slot
bool query_pages_release(GcnDev* d) {
    if (d->qpages.empty() || !d->qorphans.empty() || d->qfree.size() != d->qpages.size() * (kQueryPage / kQuerySlot))
        return false;
    for (uint64_t off : d->qpages) d->base.vram_give(&d->base, off, kQueryPage);
    d->qpages.clear(), d->qfree.clear();
    return true;
}

bool emit_fence(GcnDev* d, const GcnQSlot& s);

// The slot keeping the write position of a stream buffer range: the range's own when appending, else one
// replacing those of overlapping ranges, which the draw starts over; the others return after an EOP fence
// GL moves the range of every draw without a GS: the least recently drawn ranges beyond kSoPosKeep go, so
// appending to them is refused
constexpr uint32_t kSoPosKeep = 64u;
bool so_position(GcnDev* d, uint64_t start, uint64_t end, bool append, uint64_t& off) {
    int64_t keep = -1;
    const uint32_t use = ++d->so_serial;
    for (size_t i = 0; i < d->so_pos.size();) {
        GcnDev::SoPos& p = d->so_pos[i];
        if (append && p.start == start) return p.use = use, off = p.slot.off, true;
        if (append || !(p.start < end && start < p.end)) {
            ++i;
            continue;
        }
        if (keep < 0) {
            p.start = start, p.end = end, p.use = use, keep = static_cast<int64_t>(i++);
            continue;
        }
        if (!d->qorphans.reserve(d->qorphans.size() + 1u) || !emit_fence(d, p.slot)) return no(d, "stream output position");
        (void)d->qorphans.push(p.slot);
        p = d->so_pos.back(), d->so_pos.pop();
    }
    if (keep >= 0) return off = d->so_pos[static_cast<size_t>(keep)].slot.off, true;
    if (append) return no(d, "stream output appended to nothing");
    if (d->so_pos.size() >= kSoPosKeep) {
        size_t old = 0;
        for (size_t i = 1; i < d->so_pos.size(); ++i)
            if (static_cast<int32_t>(d->so_pos[i].use - d->so_pos[old].use) < 0) old = i;
        if (!d->qorphans.reserve(d->qorphans.size() + 1u) || !emit_fence(d, d->so_pos[old].slot))
            return no(d, "stream output position");
        (void)d->qorphans.push(d->so_pos[old].slot);
        d->so_pos[old] = d->so_pos.back(), d->so_pos.pop();
    }
    GcnDev::SoPos p{start, end, {}, use};
    if (!d->so_pos.reserve(d->so_pos.size() + 1u) || !slot_alloc(d, p.slot)) return no(d, "stream output position");
    (void)d->so_pos.push(p);
    off = p.slot.off;
    return true;
}
bool so_appendable(const GcnDev* d, uint64_t start) {
    for (const GcnDev::SoPos& p : d->so_pos)
        if (p.start == start) return true;
    return false;
}
// Positions in freed memory: the slots return once the GPU is done with them
void so_forget(GcnDev* d, uint64_t start, uint64_t end) {
    bool idle = false;
    for (size_t i = 0; i < d->so_pos.size();) {
        if (!(d->so_pos[i].start < end && start < d->so_pos[i].end)) {
            ++i;
            continue;
        }
        if (!idle && d->ring_ready) gcn_wait_idle(&d->base), idle = true;
        (void)d->qfree.push(d->so_pos[i].slot.off); // reserved with the page
        d->so_pos[i] = d->so_pos.back();
        d->so_pos.pop();
    }
}

bool emit_zpass(GcnDev* d, uint64_t off) {
    if (!gcn_ring_wait_space(d, 4u)) return false;
    const uint64_t mc = d->vram_mc_base + off;
    gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 3u));
    gcn_ring_emit(d, kEventZpassDone | 1u << 8);
    gcn_ring_emit(d, static_cast<uint32_t>(mc));
    gcn_ring_emit(d, static_cast<uint32_t>(mc >> 32) & 0xFFFFu);
    return true;
}
// SAMPLE_STREAMOUTSTATS of stream 0, SAMPLE_STREAMOUTSTATS1..3 (event types 1..3) of the others
bool emit_streamstats(GcnDev* d, uint64_t off, uint8_t stream) {
    if (!gcn_ring_wait_space(d, 4u)) return false;
    const uint64_t mc = d->vram_mc_base + off;
    gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 3u));
    gcn_ring_emit(d, (stream ? uint32_t{stream} : kEventSampleStreamoutStats) | 3u << 8);
    gcn_ring_emit(d, static_cast<uint32_t>(mc));
    gcn_ring_emit(d, static_cast<uint32_t>(mc >> 32) & 0xFFFFu);
    return true;
}
// PIPELINESTAT_START before the sample, as radeonsi keeps the counters running while statistics queries are open
bool emit_pipestat(GcnDev* d, uint64_t off) {
    if (!gcn_ring_wait_space(d, 6u)) return false;
    const uint64_t mc = d->vram_mc_base + off;
    gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 1u));
    gcn_ring_emit(d, kEventPipelineStatStart);
    gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 3u));
    gcn_ring_emit(d, kEventSamplePipelineStat | 2u << 8);
    gcn_ring_emit(d, static_cast<uint32_t>(mc));
    gcn_ring_emit(d, static_cast<uint32_t>(mc >> 32) & 0xFFFFu);
    return true;
}
// With shared buffers the program may read what the GPU wrote once the fence passed: caches written back first
bool emit_fence(GcnDev* d, const GcnQSlot& s) {
    bool shared = false;
    for (const GcnSysMap& m : d->sys_maps) shared |= m.shared;
    if (!gcn_ring_wait_space(d, shared ? 16u : 6u)) return false;
    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };
    if (shared) gcn_emit_cache_sync(d, kCoherAll);
    pm4_event_write_eop(emit, shared ? kEventCacheFlushAndInvTs : kEventBottomOfPipeTs, kEventIdxEop,
                        d->vram_mc_base + s.off + kQueryFence, 1u, 0u, s.seq, 0u, shared ? gcn_eop_tc_cntl(d) : 0u);
    return true;
}

P::Query* query_create_hook(FbDev* self, abi::PipeQueryType type, uint32_t stream) {
    using T = abi::PipeQueryType;
    static constexpr int8_t kStatDw[abi::kPipeQueryStats] = {14, 12, 6, 8, 10, 4, 2, 0, 16, 18, 20};
    const uint32_t si = static_cast<uint32_t>(type) - abi::kPipeQueryStatFirst;
    const bool stat = si < abi::kPipeQueryStats;
    if (type != T::kSamplesPassed && type != T::kFence && type != T::kPrimsGenerated && type != T::kPrimsWritten && !stat)
        return no(gcn_dev(self), "query type", pipe_ev(type)), nullptr;
    if (stream >= S::kMaxVertexStreams || (stream && type != T::kPrimsGenerated && type != T::kPrimsWritten))
        return no(gcn_dev(self), "query of a vertex stream", stream), nullptr;
    GcnQuery* q = gpu::make<GcnQuery>();
    if (q) q->fence = type == T::kFence, q->prims = type == T::kPrimsGenerated ? 0 : type == T::kPrimsWritten ? 2 : -1;
    if (q) q->stream = static_cast<uint8_t>(stream), q->stat = stat ? kStatDw[si] : int8_t{-1};
    return reinterpret_cast<P::Query*>(q);
}

void query_destroy_hook(FbDev* self, P::Query* hq) {
    GcnDev* d = gcn_dev(self);
    GcnQuery* q = gq(hq);
    if (!q) return;
    // slots the GPU may still write are reused once their fence passes
    if (q->active && d->ring_ready && emit_fence(d, q->open)) gcn_ring_commit(d), (void)q->pend.push(q->open);
    for (const GcnQSlot& s : q->pend) (void)d->qorphans.push(s);
    gpu::destroy(q);
}

bool query_begin_hook(FbDev* self, P::Query* hq) {
    GcnDev* d = gcn_dev(self);
    GcnQuery* q = gq(hq);
    if (!d->ring_ready) return no(d, "no command ring");
    if (q->active || !q->pend.reserve(q->pend.size() + 1u)) return no(d, "query open");
    if (q->fence) return q->active = true;
    if (!slot_alloc(d, q->open)) return no(d, "query memory");
    if (!(q->stat >= 0 ? emit_pipestat(d, q->open.off) : q->prims < 0 ? emit_zpass(d, q->open.off) : emit_streamstats(d, q->open.off, q->stream)))
        return (void)d->qfree.push(q->open.off), no(d, "no command ring");
    gcn_ring_commit(d);
    return q->active = true;
}

bool query_end_hook(FbDev* self, P::Query* hq) {
    GcnDev* d = gcn_dev(self);
    GcnQuery* q = gq(hq);
    if (!q->active || !d->ring_ready) return false;
    if (q->fence && !slot_alloc(d, q->open)) return no(d, "query memory");
    const bool sample = q->fence || (q->stat >= 0      ? emit_pipestat(d, q->open.off + kQueryStatEnd)
                                     : q->prims < 0 ? emit_zpass(d, q->open.off + 8u)
                                                    : emit_streamstats(d, q->open.off + 16u, q->stream));
    if (!sample || !emit_fence(d, q->open)) return no(d, "no command ring");
    gcn_ring_commit(d);
    q->active = false;
    (void)q->pend.push(q->open); // reserved at begin
    return true;
}

QueryState query_result_hook(FbDev* self, P::Query* hq, bool wait, uint64_t& value) {
    GcnDev* d = gcn_dev(self);
    GcnQuery* q = gq(hq);
    auto collect = [&] {
        gcn_hdp_flush(d);
        for (size_t i = 0; i < q->pend.size();) {
            const GcnQSlot s = q->pend[i];
            if (!slot_done(d, s)) {
                ++i;
                continue;
            }
            volatile uint32_t* p = qmem(d, s.off);
            auto u64 = [&](uint32_t w) { return abi::le32_to_cpu(p[w]) | uint64_t{abi::le32_to_cpu(p[w + 1u])} << 32; };
            if (q->stat >= 0) q->total += u64(kQueryStatEnd / 4u + static_cast<uint32_t>(q->stat)) - u64(static_cast<uint32_t>(q->stat));
            for (uint32_t rb = 0; !q->fence && q->prims < 0 && q->stat < 0 && rb < kQueryRbs; ++rb) {
                const uint64_t b = u64(rb * 4u), e = u64(rb * 4u + 2u);
                if ((b >> 63) && (e >> 63)) q->total += e - b;
            }
            if (q->prims >= 0) {
                const uint64_t b = u64(static_cast<uint32_t>(q->prims)), e = u64(static_cast<uint32_t>(q->prims) + 4u);
                if ((b >> 63) && (e >> 63)) q->total += e - b;
            }
            (void)d->qfree.push(s.off);
            q->pend[i] = q->pend.back();
            q->pend.pop();
        }
        return q->pend.empty();
    };
    if (!collect()) {
        if (!wait && d->ring_ready) return QueryState::kPending;
        gcn_wait_idle(&d->base);
        if (!collect()) return (void)no(d, "query results lost"), QueryState::kLost;
    }
    value = q->total;
    return QueryState::kReady;
}


} // namespace fb::gcn::pipe_priv

namespace fb::gcn {

using namespace fb::gcn::pipe_priv;

void gcn_pipe_flush_rt(GcnDev* d) {
    if (!d || !d->ring_ready || !d->pipe_cb_dirty) return;
    if (!gcn_ring_wait_space(d, 26u)) return;
    const bool clean = gcn_track_clean(d); // it writes back what tracked draws rendered: their targets stay busy
    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };
    emit(pm4_type3(kPm4EventWrite, 1u));
    emit((4u << 8) | 0x0Fu); // VS_PARTIAL_FLUSH
    emit(pm4_type3(kPm4EventWrite, 1u));
    emit((4u << 8) | 0x10u); // PS_PARTIAL_FLUSH
    emit(pm4_type3(kPm4EventWrite, 1u));
    emit(kEventFlushAndInvCbMeta); // CMASK and FMASK too, as radeonsi on GFX6-8
    emit(pm4_type3(kPm4EventWrite, 1u));
    emit(kEventFlushAndInvDbMeta); // HTILE
    gcn_emit_cache_sync(d, kCoherCbActionEna | kCoherCb0DestBaseEna | kCoherDbActionEna | kCoherDbDestBaseEna);
    d->pipe_cb_dirty = false;
    d->tc_dirty = true;
    if (clean) d->tracked_work = d->ring_work;
}

// Debug settings of /dev/fb0/ctl "set <key> <value>": scratch_waves (cap, 0 = computed), scratch_even, sync, tex_2d,
// tex_nobc, cpu_flip, novsync, upload_gpu, ring_write, fast_clear, hiz, dma_clear, blit_draw, gfx_stores, msaa, tess and
// compute (caps of contexts created afterwards), fences (hw_fence and hw_fence_passed), trace
bool hw_set_hook(FbDev* self, const char* key, size_t len, uint32_t v) {
    GcnDev* d = gcn_dev(self);
    auto is = [&](const char* k) {
        size_t i = 0;
        while (i < len && k[i] && k[i] == key[i]) ++i;
        return i == len && !k[i];
    };
    if (is("scratch_waves")) return d->scratch_cap = v, scratch_release(d), true;
    if (is("scratch_even")) return d->scratch_even = v != 0u, scratch_release(d), true;
    if (is("sync")) return d->dbg_sync = v != 0u, true;
    if (is("tex_2d")) return d->tex_2d = v != 0u, true; // for textures sized afterwards
    if (is("tex_nobc")) return d->dbg_nobc = v != 0u, true;
    if (is("cpu_flip")) return d->dbg_cpu_flip = v != 0u, true;
    if (is("novsync")) return d->dbg_novsync = v != 0u, true;
    if (is("upload_gpu")) return d->upload_gpu = v != 0u, true;
    if (is("ring_write")) return d->ring_write = v != 0u, true;
    if (is("fast_clear")) { // pending clears are eliminated: CBs bind no CMASK once off
        bool ok = true;
        while (!v && d->fc.size()) ok = fc_eliminate(d, d->fc[0].surf.mem.vram) && ok;
        return d->fast_clear = v != 0u, ok;
    }
    if (is("hiz")) return d->hiz = v != 0u, true; // for depth BOs sized afterwards
    if (is("dma_clear")) return d->dma_clear = v != 0u, true;
    if (is("blit_draw")) return d->blit_draw = v != 0u, true;
    if (is("gfx_stores")) return d->gfx_stores = v != 0u, true;
    if (is("msaa")) return d->msaa_caps = v != 0u, true;
    if (is("tess")) return d->tess = v != 0u, true;
    if (is("compute")) return d->compute = v != 0u, true;
    if (is("fences")) { // off: gpu-srv waits for idle instead, and no token of the hooks is pending
        if (!v) gcn_wait_idle(self);
        self->hw_fence = v ? gcn_fence : nullptr, self->hw_fence_passed = v ? gcn_fence_passed : nullptr;
        return true;
    }
    if (is("trace")) {
        d->dbg_trace = v != 0u, d->trace_copies = v == 2u, d->trace_next = 0u, d->trace_parsed = d->ring_wptr, d->trace_ops.clear(), d->trace_vb.clear();
        return true;
    }
    return false;
}

void gcn_pipe_attach(GcnDev* d) {
    if (!d || !d->ring_ready) return;
    FbDev& b = d->base;
    b.hw_set              = hw_set_hook;
    b.pipe_caps           = pipe_caps_hook;
    b.pipe_fmt_caps       = pipe_fmt_caps_hook;
    b.pipe_shader_create  = pipe_shader_create_hook;
    b.pipe_shader_destroy = pipe_shader_destroy_hook;
    b.pipe_draw           = pipe_draw_hook;
    b.pipe_draw_supported = pipe_draw_supported_hook;
    b.pipe_dispatch       = pipe_dispatch_hook;
    b.pipe_clear          = pipe_clear_hook;
    b.pipe_blit           = pipe_blit_hook;
    b.pipe_blit_region    = pipe_blit_region_hook;
    b.pipe_zs_size        = pipe_zs_size_hook;
    b.pipe_tex_size       = pipe_tex_size_hook;
    b.pipe_tex_write      = pipe_tex_write_hook;
    b.pipe_tex_copy       = pipe_tex_copy_hook;
    b.pipe_tex_read       = pipe_tex_read_hook;
    b.hw_vram_free        = hw_vram_free_hook;
    b.hw_fence            = gcn_fence;
    b.hw_fence_passed     = gcn_fence_passed;
    b.hw_vram_reclaim     = gcn_vram_reclaim;
    b.hw_read_rect        = hw_read_rect_hook;
    b.pipe_write          = pipe_write_hook;
    b.pipe_write_rows     = pipe_write_rows_hook;
    b.pipe_copy           = pipe_copy_hook;
    b.pipe_query_create   = query_create_hook;
    b.pipe_query_destroy  = query_destroy_hook;
    b.pipe_query_begin    = query_begin_hook;
    b.pipe_query_end      = query_end_hook;
    b.pipe_query_result   = query_result_hook;
    // LINEAR_ALIGNED targets and LINEAR_GENERAL textures; each draw flushes HDP and syncs the texture cache
    b.pipe_2d_pitch = 256u, b.pipe_tex_linear = true, b.pipe_cpu_upload = true;
    b.pipe_tex_vram = true; // the GPU reaches VRAM and the GART only: a target or texture without either fails at creation
    b.pipe_tex_views = true; // view targets and layer ranges in the T#, FORCE_UNNORMALIZED samplers
}


} // namespace fb::gcn

namespace fb::gcn {
// Busy tracking of ring operations for CPU writes without ring_write (cpu_write_wait): an operation emits its
// bottom-of-pipe fence, adds the ranges it reads and writes, and is done. Read ranges leave once their fence
// passed; written ones stay until the next idle, which flushes the caches.
bool gcn_track_clean(const GcnDev* d) { return !d->untracked && d->ring_work == d->tracked_work; }

bool gcn_track_fence(GcnDev* d) {
    if (!d->wb_va) return false;
    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };
    ++d->draw_fence;
    pm4_event_write_eop(emit, kEventBottomOfPipeTs, kEventIdxEop, d->wb_mc + kWbDrawIdx * 4u, 1u, 0u, d->draw_fence, 0u, 0u);
    const uint32_t passed = abi::le32_to_cpu(reinterpret_cast<const volatile uint32_t*>(d->wb_va)[kWbDrawIdx]);
    size_t keep = 0u;
    for (size_t i = 0u; i < d->busy.size(); ++i)
        if (d->busy[i].write || static_cast<int32_t>(d->busy[i].seq - passed) > 0) d->busy[keep++] = d->busy[i];
    d->busy.resize(keep);
    return true;
}

bool gcn_track_add(GcnDev* d, uint64_t lo, uint64_t hi, bool write) {
    for (size_t i = 0u; i < d->busy.size(); ++i)
        if (d->busy[i].lo == lo && d->busy[i].hi == hi && d->busy[i].write == write) return d->busy[i].seq = d->draw_fence, true;
    return d->busy.push({lo, hi, d->draw_fence, write});
}

void gcn_track_done(GcnDev* d, bool ok) {
    d->untracked = !ok;
    d->tracked_work = d->ring_work;
}

// FbDev::hw_fence: amdgpu's gfx fence without a wait. Caches are flushed with it, so gpu-srv may reuse the memory of
// the work before once it passed. GFX7-8 send a first EOP with seq - 1 as amdgpu does against cache flush problems.
uint64_t gcn_fence(FbDev* self) {
    GcnDev* d = gcn_dev(self);
    if (!d->ring_ready || !d->wb_va) return 0u;
    if (d->ring_work == d->fence_work && d->ring_wptr == d->fence_wptr) return d->fence_seq;
    if (!gcn_ring_wait_space(d, 20u)) return 0u;
    const uint32_t seq = ++d->fence_seq, work = d->ring_work;
    const uint64_t at = d->wb_mc + kWbFenceIdx * 4u;
    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };
    if (d->gen == GcnGen::kSi) {
        gcn_emit_cache_sync(d, kCoherAll);
        pm4_event_write_eop(emit, kEventCacheFlushAndInvTs, kEventIdxEop, at, 1u, 0u, seq);
    } else {
        const uint32_t tc = kEopTcl1ActionEn | kEopTcActionEn | (d->gen == GcnGen::kVi ? kEopTcWbActionEn : 0u);
        pm4_event_write_eop(emit, kEventCacheFlushAndInvTs, kEventIdxEop, at, 1u, 0u, seq - 1u, 0u, tc);
        pm4_event_write_eop(emit, kEventCacheFlushAndInvTs, kEventIdxEop, at, 1u, 0u, seq, 0u, tc);
    }
    gcn_ring_commit(d);
    d->ring_work = work, d->fence_wptr = d->ring_wptr, d->fence_work = work;
    return seq;
}

// A miss flushes the HDP and reads again; a hung GPU is gpu-srv's to find (Pace::poll calls hw_wait_idle)
bool gcn_fence_passed(FbDev* self, uint64_t token) {
    const GcnDev* d = gcn_dev(self);
    const auto* wb = reinterpret_cast<const volatile uint32_t*>(d->wb_va);
    auto passed = [wb, token] { return static_cast<int32_t>(abi::le32_to_cpu(wb[kWbFenceIdx]) - static_cast<uint32_t>(token)) >= 0; };
    if (!wb || passed()) return true;
    gcn_hdp_flush(d);
    return passed();
}
} // namespace fb::gcn

namespace fb::gcn {
// 2D copies of 32-bit pixels as a blit draw (the CB copies faster than CP DMA, which also stalls the CP): large
// rectangles between distinct, aligned surfaces at a pitch the CB takes; false leaves the copy to CP DMA
bool gcn_blit_2d_draw(GcnDev* d, uint32_t dst_off, uint32_t src_off, uint32_t pitch_px, uint32_t dx, uint32_t dy,
                      uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    constexpr uint32_t kMinPixels = 16384u;
    if (!d->ring_ready || !d->pipeline_inited || uint64_t{w} * h < kMinPixels || ((dst_off | src_off) & 255u) || pitch_px % 16u ||
        pitch_px > 16384u || dx + w > pitch_px || sx + w > pitch_px || dy + h > 16384u || sy + h > 16384u)
        return false;
    const uint64_t pb = uint64_t{pitch_px} * 4u;
    const uint64_t d0 = dst_off + uint64_t{dy} * pb, d1 = dst_off + uint64_t{dy + h} * pb;
    const uint64_t s0 = src_off + uint64_t{sy} * pb, s1 = src_off + uint64_t{sy + h} * pb;
    if (d0 < s1 && s0 < d1) return false;
    auto surf = [&](uint32_t off, uint32_t rows) {
        P::Surface s;
        s.fmt = P::PipeFmt::kB8G8R8A8Unorm, s.width = pitch_px, s.height = rows, s.pitch = static_cast<uint32_t>(pb);
        s.mem = {off, pb * rows};
        return s;
    };
    const P::Surface ds = surf(dst_off, dy + h), ss = surf(src_off, sy + h);
    if (!gcn_mem_gpu(d, ds.mem.vram, ds.mem.size) || !gcn_mem_gpu(d, ss.mem.vram, ss.mem.size)) return false;
    uint32_t val = 0u;
    if (blit_draw_refusal(ds, ss, val)) return false;
    if (!blit_draw(d, ds, {dx, dy, w, h}, ss, {sx, sy, w, h}, abi::PipeFilter::kNearest, false, false)) return false;
    gcn_pipe_flush_rt(d); // complete in memory as the CP DMA copy (scanout, CPU)
    return true;
}
} // namespace fb::gcn
