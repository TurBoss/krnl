// AMD Radeon GCN (GFX6 SI / GFX7 CIK / GFX8 VI) gpu::pipe meta shaders, clears, and blits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-gcn/gcn_pipe_internal.h"

namespace fb::gcn::pipe_priv {

// --- Internal rectangle draws: clears and blits on the 3D engine (Mesa util_blitter) ---
// Passthrough VS, then FS (export formats follow the targets through fs_for_targets)

// Integer texel coordinates of the floored interpolated coordinate (generic 0) into temp t.xy, lod 0 in t.z
void meta_coords(S::Module& m, uint32_t t) {
    const uint32_t tc = m.input(S::Sem::kGeneric, 0);
    m.emit(S::Op::kFloor, S::rdst(t, 3), S::isrc(tc));
    m.emit(S::Op::kF2I, S::rdst(t, 3), S::rsrc(t));
    m.emit(S::Op::kMov, S::rdst(t, 4), S::msrc(m.imm_u(0, 0, 0, 0)));
}
S::Inst& meta_txf(S::Module& m, uint32_t dst, uint32_t coords, uint8_t unit) {
    S::Inst& f = m.emit(S::Op::kTxf, S::rdst(dst), S::rsrc(coords), S::rsrc(coords, S::swz_rep(2)));
    f.unit = unit, f.target = S::TexTarget::k2D;
    return f;
}

S::Module meta_module(MetaSh id) {
    S::Module m;
    if (id == kMetaDownload) { // texels of image 1 at the invocation plus cbuf 0 (x, y, layer) to image 0 there
        m.stage = S::Stage::kCompute;
        m.local_size[0] = m.local_size[1] = 8;
        m.image(0, S::TexTarget::k2DArray, S::TexRet::kUint, false);
        m.image(1, S::TexTarget::k2DArray, S::TexRet::kUint, false);
        m.images[0].writes = true;
        m.cbuf(0, 1);
        const uint32_t gid = m.input(S::Sem::kGlobalId), c = m.temp(), a = m.temp(), v = m.temp();
        m.emit(S::Op::kMov, S::rdst(c, 7), S::isrc(gid));
        m.emit(S::Op::kIAdd, S::rdst(a, 7), S::rsrc(c), S::csrc(0, 0));
        S::Inst& ld = m.emit(S::Op::kLdImg, S::rdst(v), S::rsrc(a));
        ld.unit = 1, ld.target = S::TexTarget::k2DArray;
        S::Inst& st = m.emit(S::Op::kStImg, S::Dst{S::File::kNone, 0xF, false, 0, 0, S::kNoRel}, S::rsrc(c), S::rsrc(v));
        st.unit = 0, st.target = S::TexTarget::k2DArray;
        return m;
    }
    if (id == kMetaUpload) { // texels of image 1 at the invocation to image 0 there plus cbuf 0 (x, y, layer)
        m.stage = S::Stage::kCompute;
        m.local_size[0] = m.local_size[1] = 8;
        m.image(0, S::TexTarget::k2DArray, S::TexRet::kUint, false);
        m.image(1, S::TexTarget::k2DArray, S::TexRet::kUint, false);
        m.images[0].writes = true;
        m.cbuf(0, 1);
        const uint32_t gid = m.input(S::Sem::kGlobalId), c = m.temp(), v = m.temp();
        m.emit(S::Op::kMov, S::rdst(c, 7), S::isrc(gid));
        S::Inst& ld = m.emit(S::Op::kLdImg, S::rdst(v), S::rsrc(c));
        ld.unit = 1, ld.target = S::TexTarget::k2DArray;
        m.emit(S::Op::kIAdd, S::rdst(c, 7), S::rsrc(c), S::csrc(0, 0));
        S::Inst& st = m.emit(S::Op::kStImg, S::Dst{S::File::kNone, 0xF, false, 0, 0, S::kNoRel}, S::rsrc(c), S::rsrc(v));
        st.unit = 0, st.target = S::TexTarget::k2DArray;
        return m;
    }
    if (id == kMetaClampGroups) { // indirect workgroup counts of buffer 0 to buffer 1, all 0 when one is above kMaxGroups
        m.stage = S::Stage::kCompute;
        m.sbuf(0, false), m.sbuf(1, true);
        const uint32_t n = m.temp(), in = m.temp();
        const S::Src addr = S::msrc(m.imm_u(0, 0, 0, 0));
        m.emit(S::Op::kLdG, S::rdst(n, 7), addr).unit = 0;
        m.emit(S::Op::kUGe, S::rdst(in, 7), S::msrc(m.imm_u(P::kMaxGroups, P::kMaxGroups, P::kMaxGroups, 0)), S::rsrc(n));
        m.emit(S::Op::kAnd, S::rdst(in, 1), S::rsrc(in, S::swz_rep(0)), S::rsrc(in, S::swz_rep(1)));
        m.emit(S::Op::kAnd, S::rdst(in, 1), S::rsrc(in, S::swz_rep(0)), S::rsrc(in, S::swz_rep(2)));
        m.emit(S::Op::kAnd, S::rdst(n, 7), S::rsrc(n), S::rsrc(in, S::swz_rep(0)));
        m.emit(S::Op::kStG, S::Dst{S::File::kNone, 7, false, 0, 0, S::kNoRel}, addr, S::rsrc(n)).unit = 1;
        return m;
    }
    if (id == kMetaVs) {
        m.stage = S::Stage::kVertex;
        const uint32_t pos = m.input(S::Sem::kGeneric, 0), tc = m.input(S::Sem::kGeneric, 1);
        const uint32_t opos = m.output(S::Sem::kPosition), otc = m.output(S::Sem::kGeneric, 0);
        m.emit(S::Op::kMov, S::odst(opos), S::isrc(pos));
        m.emit(S::Op::kMov, S::odst(otc), S::isrc(tc));
        return m;
    }
    m.stage = S::Stage::kFragment;
    if (id == kMetaEmpty) return m;
    if (id == kMetaDetileZS) { // packed Z24S8 = Z_24 word bits 0-23 | stencil << 24
        const uint32_t o = m.output(S::Sem::kColor), c = m.temp(), z = m.temp(), s = m.temp();
        m.sampler(0, S::TexTarget::k2D), m.sampler(1, S::TexTarget::k2D);
        meta_coords(m, c);
        meta_txf(m, z, c, 0);
        meta_txf(m, s, c, 1);
        m.emit(S::Op::kAnd, S::rdst(z, 1), S::rsrc(z), S::msrc(m.imm_u(0xFFFFFFu, 0, 0, 0)));
        m.emit(S::Op::kShl, S::rdst(s, 1), S::rsrc(s), S::msrc(m.imm_u(24u, 0, 0, 0)));
        m.emit(S::Op::kOr, S::odst(o, 1), S::rsrc(z), S::rsrc(s));
        return m;
    }
    if (id == kMetaStencilBit) { // discards texels whose stencil bit (cbuf 0: shift, bit) is clear
        const uint32_t c = m.temp(), s = m.temp();
        m.sampler(0, S::TexTarget::k2D);
        m.cbuf(0, 1);
        meta_coords(m, c);
        meta_txf(m, s, c, 0);
        m.emit(S::Op::kUShr, S::rdst(s, 1), S::rsrc(s), S::csrc(0, 0, S::swz_rep(0)));
        m.emit(S::Op::kAnd, S::rdst(s, 1), S::rsrc(s), S::csrc(0, 0, S::swz_rep(1)));
        m.emit(S::Op::kIEq, S::rdst(s, 1), S::rsrc(s), S::msrc(m.imm_u(0, 0, 0, 0)));
        m.emit(S::Op::kKill, S::Dst{}, S::rsrc(s));
        return m;
    }
    if (id >= kMetaFetchMs && id <= kMetaResolve8) { // multisampled sources: TXF of the samples (k2DMS)
        const uint32_t c = m.temp(), t = m.temp(), sum = m.temp();
        m.sampler(0, S::TexTarget::k2DMS);
        meta_coords(m, c);
        auto txf = [&](uint32_t dst) {
            S::Inst& f = m.emit(S::Op::kTxf, S::rdst(dst), S::rsrc(c), S::rsrc(c, S::swz_rep(2)));
            f.unit = 0, f.target = S::TexTarget::k2DMS;
        };
        if (id >= kMetaResolve2) { // the average of all samples
            const uint32_t n = 2u << (id - kMetaResolve2);
            for (uint32_t i = 0u; i < n; ++i) {
                m.emit(S::Op::kMov, S::rdst(c, 4), S::msrc(m.imm_u(0, 0, i, 0)));
                txf(i ? t : sum);
                if (i) m.emit(S::Op::kAdd, S::rdst(sum), S::rsrc(sum), S::rsrc(t));
            }
            const float k = 1.0f / static_cast<float>(n);
            m.emit(S::Op::kMul, S::odst(m.output(S::Sem::kColor)), S::rsrc(sum), S::msrc(m.imm_f(k, k, k, k)));
            return m;
        }
        m.cbuf(0, 1); // x: the sample; stencil bits: y shift, z bit
        m.emit(S::Op::kMov, S::rdst(c, 4), S::csrc(0, 0, S::swz_rep(0)));
        txf(t);
        if (id == kMetaStencilBitMs) {
            m.emit(S::Op::kUShr, S::rdst(t, 1), S::rsrc(t), S::csrc(0, 0, S::swz_rep(1)));
            m.emit(S::Op::kAnd, S::rdst(t, 1), S::rsrc(t), S::csrc(0, 0, S::swz_rep(2)));
            m.emit(S::Op::kIEq, S::rdst(t, 1), S::rsrc(t), S::msrc(m.imm_u(0, 0, 0, 0)));
            m.emit(S::Op::kKill, S::Dst{}, S::rsrc(t));
        } else if (id == kMetaFetchMsZ) {
            m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kDepth), 1), S::rsrc(t, S::swz_rep(0)));
        } else {
            m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor)), S::rsrc(t));
        }
        return m;
    }
    if (id == kMetaClear) {
        const uint32_t o = m.output(S::Sem::kColor);
        m.cbuf(0, 1);
        m.emit(S::Op::kMov, S::odst(o), S::csrc(0, 0));
        return m;
    }
    const bool depth = id == kMetaFetchZ || id == kMetaSampleZ;
    const bool fetch = id == kMetaFetch || id == kMetaFetchZ;
    const uint32_t tc = m.input(S::Sem::kGeneric, 0);
    const uint32_t o = m.output(depth ? S::Sem::kDepth : S::Sem::kColor);
    m.sampler(0, S::TexTarget::k2D);
    const uint32_t t = m.temp();
    if (fetch) { // texel at the floored unnormalized coordinate, as Mesa's TXF blit shader
        m.emit(S::Op::kFloor, S::rdst(t, 3), S::isrc(tc));
        m.emit(S::Op::kF2I, S::rdst(t, 3), S::rsrc(t));
        m.emit(S::Op::kMov, S::rdst(t, 4), S::msrc(m.imm_u(0, 0, 0, 0)));
        S::Inst& f = m.emit(S::Op::kTxf, S::rdst(t), S::rsrc(t), S::rsrc(t, S::swz_rep(2)));
        f.unit = 0, f.target = S::TexTarget::k2D;
    } else {
        S::Inst& f = m.emit(S::Op::kTex, S::rdst(t), S::isrc(tc));
        f.unit = 0, f.target = S::TexTarget::k2D;
    }
    m.emit(S::Op::kMov, S::odst(o, depth ? 1u : S::kMaskAll), S::rsrc(t, depth ? S::swz_rep(0) : S::kSwzId));
    return m;
}

GcnPipeShader* meta_shader(GcnDev* d, MetaSh id) {
    if (d->meta_sh[id]) return d->meta_sh[id];
    const S::Module m = meta_module(id);
    const char* err = nullptr;
    if (!S::validate(m, &err)) return no(d, "internal shader", id), nullptr;
    return d->meta_sh[id] = shader_upload(d, m, GcnCgOpts{});
}

// Fresh state for an internal draw, kept with the device (gpu::pipe::State is large)
P::State* meta_state(GcnDev* d) {
    if (!d->meta_st && !(d->meta_st = gpu::make<P::State>())) return nullptr;
    return new (d->meta_st) P::State();
}

float ndc(uint32_t v, uint32_t size) { return 2.0f * static_cast<float>(v) / static_cast<float>(size) - 1.0f; }

// Rectangle r of a w x h target as a triangle strip (util_blitter draw_rectangle): depth z through a viewport
// of z scale 1 and offset 0, texture coordinates tc = (x0, y0, x1, y1) at the corners
bool rect_draw(GcnDev* d, P::State& st, const P::Rect& r, uint32_t w, uint32_t h, float z, const float tc[4]) {
    if (!st.vs || !st.fs || !r.w || !r.h) return st.vs && st.fs;
    gcn_reserve_vb(d, 65536u + 256u); // the vertices and the draw's tables come from one pass over the pool
    const VbHold hold(d);
    volatile uint32_t* v = nullptr;
    const uint64_t mc = gcn_alloc_vb(d, 4u * 32u, &v);
    const float x0 = ndc(r.x, w), x1 = ndc(r.x + r.w, w), y0 = ndc(r.y, h), y1 = ndc(r.y + r.h, h);
    const float vtx[4][8] = {
        {x0, y0, z, 1.0f, tc[0], tc[1], 0.0f, 1.0f},
        {x1, y0, z, 1.0f, tc[2], tc[1], 0.0f, 1.0f},
        {x0, y1, z, 1.0f, tc[0], tc[3], 0.0f, 1.0f},
        {x1, y1, z, 1.0f, tc[2], tc[3], 0.0f, 1.0f},
    };
    for (uint32_t i = 0u; i < 32u; ++i) v[i] = abi::cpu_to_le32(f32_bits(vtx[i / 8u][i % 8u]));
    st.vb[0].mem = {mc - d->vram_mc_base, 4u * 32u}, st.vb[0].stride = 32u;
    st.attrib[0] = {0u, 0u, P::PipeFmt::kR32G32B32A32Float, 0u};
    st.attrib[1] = {1u, 0u, P::PipeFmt::kR32G32B32A32Float, 16u};
    st.nattrib = 2u;
    st.vp = {0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
    st.rs.flags |= abi::kPipeRsFrontCcw | abi::kPipeRsClipHalfZ | abi::kPipeRsFlatFirst;
    st.rs.cull = abi::PipeCull::kNone;
    P::Draw dr;
    dr.prim = abi::PipePrim::kTriangleStrip, dr.count = 4u;
    return pipe_draw_hook(&d->base, st, dr);
}

// Clear region of a w x h surface: the scissor rectangle within it, empty when outside
P::Rect clear_rect(const P::State& st, uint32_t w, uint32_t h) {
    if (!st.scissor_en) return {0u, 0u, w, h};
    const uint32_t x0 = st.scissor.x < w ? st.scissor.x : w, y0 = st.scissor.y < h ? st.scissor.y : h;
    const uint64_t ex = uint64_t{st.scissor.x} + st.scissor.w, ey = uint64_t{st.scissor.y} + st.scissor.h;
    const uint32_t x1 = ex < w ? static_cast<uint32_t>(ex) : w, y1 = ey < h ? static_cast<uint32_t>(ey) : h;
    return {x0, y0, x1 > x0 ? x1 - x0 : 0u, y1 > y0 ? y1 - y0 : 0u};
}

// Colour clear through the colour write mask m as a constant-colour rectangle (util_blitter_clear)
bool clear_color_draw(GcnDev* d, const P::Surface& s, uint8_t m, const P::Rect& r, const P::Clear& c) {
    P::State* st = meta_state(d);
    if (!st) return no(d, "out of memory");
    st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
    st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaClear));
    st->color[0] = s, st->ncolor = 1u;
    st->blend[0].color_mask = m;
    // integer targets take the words as sent
    const void* col = P::fmt_is_integer(s.fmt) ? static_cast<const void*>(c.color_bits) : c.color;
    st->cb[1][0].cpu = static_cast<const uint8_t*>(col), st->cb[1][0].bytes = 16u;
    const float tc[4] = {};
    return rect_draw(d, *st, r, s.width, s.height, 0.0f, tc);
}

// Writes the clear colour of a fast-cleared level 0 into its tiles (radeonsi's eliminate pass: a rectangle per layer
// with CB_ELIMINATE_FAST_CLEAR), its own state, so it may run while meta_st is in use
bool fc_eliminate(GcnDev* d, uint64_t vram) {
    const GcnFastClear* f = fc_find(d, vram);
    if (!f) return true;
    if (!d->fce_st && !(d->fce_st = gpu::make<P::State>())) return no(d, "out of memory");
    const P::Surface surf = f->surf;
    static const float zero[4] = {};
    bool ok = true;
    for (uint32_t z = 0u; ok && z < (surf.layers ? surf.layers : 1u); ++z) {
        P::State* st = new (d->fce_st) P::State();
        st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
        st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaClear));
        st->color[0] = surf, st->color[0].layer = z, st->color[0].layers = 1u, st->ncolor = 1u;
        st->blend[0].color_mask = 0xFu;
        st->cb[1][0].cpu = reinterpret_cast<const uint8_t*>(zero), st->cb[1][0].bytes = 16u;
        d->cb_eliminate = true;
        ok = rect_draw(d, *st, {0u, 0u, surf.width, surf.height}, surf.width, surf.height, 0.0f, zero);
        d->cb_eliminate = false;
    }
    fc_drop(d, vram, vram + 1u);
    return ok;
}

// Decompresses level 0 of the depth at vram in place when drawn since the last time (radeonsi's
// si_blit_decompress_zs_in_place: a rectangle per layer without tests, DEPTH_ and STENCIL_COMPRESS_DISABLE), its own state
bool hz_decompress(GcnDev* d, uint64_t vram) {
    GcnHiz* h = hz_find(d, vram);
    if (!h || !h->dirty) return true;
    if (!d->hz_st && !(d->hz_st = gpu::make<P::State>())) return no(d, "out of memory");
    const P::Surface surf = h->surf;
    h->dirty = false;
    static const float zero[4] = {};
    bool ok = true;
    d->db_decompress = true;
    for (uint32_t z = 0u; ok && z < surf.layers; ++z) {
        P::State* st = new (d->hz_st) P::State();
        st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
        st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaEmpty));
        st->zs = surf, st->zs.layer = z, st->zs.layers = 1u;
        ok = rect_draw(d, *st, {0u, 0u, surf.width, surf.height}, surf.width, surf.height, 0.0f, zero);
    }
    d->db_decompress = false;
    d->pipe_cb_dirty = true;
    gcn_pipe_flush_rt(d);
    return ok;
}

// Fast depth clear as radeonsi on GFX6-8: a clear of all of a level 0 with HTILE fills the HTILE with the clear code
// (HTILE_Z_CLEAR_REG; HTILE_ZS_CLEAR_REG with stencil, which has to be cleared unmasked too) and keeps the values for
// DB_DEPTH_CLEAR and DB_STENCIL_CLEAR. false: not this kind of clear
bool hz_clear(GcnDev* d, const P::State& st, const P::Clear& c, bool nomask) {
    const P::Surface& s = st.zs;
    const bool stencil = P::fmt_has_stencil(s.fmt);
    P::Surface z;
    uint32_t slices = 0u;
    if (!s.valid() || !(c.mask & abi::kPipeClearDepth) || !(nomask || st.ds.depth_write) ||
        (stencil && (!(c.mask & abi::kPipeClearStencil) || !(nomask || st.ds.front.writemask == 0xFFu))) || s.level ||
        s.layer || !hz_level0(s, z, slices) || (s.layers ? s.layers : 1u) != z.layers || s.width != z.width ||
        s.height != z.height)
        return false;
    const P::Rect r = clear_rect(st, s.width, s.height);
    if (r.x || r.y || r.w != s.width || r.h != s.height) return false;
    GcnHiz* h = hz_of(d, s, true, false);
    if (!h) return false;
    d->pipe_cb_dirty = true; // DB data and HTILE of earlier draws reach memory before the fill
    gcn_pipe_flush_rt(d);
    const float cl = !(c.depth > 0.0f) ? 0.0f : c.depth >= 1.0f ? 1.0f : c.depth;
    const uint32_t zr = static_cast<uint32_t>(cl * 16383.0f + 0.5f);
    if (!gcn_emit_dma_fill(d, d->vram_mc_base + s.mem.vram + h->off, stencil ? 0xF0u | zr << 18 : zr << 4 | zr << 18,
                           static_cast<uint32_t>(h->slice * h->slices)))
        return false;
    gcn_emit_cache_sync(d, kCoherDbActionEna | kCoherDbDestBaseEna);
    if (s.driver_zs) gcn_zs_seen(d, s.mem.vram, s.fmt, s.width, s.height, s.pitch);
    h->zclear = cl, h->dirty = true;
    if (stencil) h->sclear = static_cast<uint8_t>(c.stencil);
    return true;
}

// Fast clear of target i as radeonsi on GFX6-8: an unmasked clear of all of a tiled level 0 with a CMASK fills the
// CMASK with CLEAR_REG (0) and keeps the colour for CB_COLOR_CLEAR_WORD0/1; draws use it until an eliminate.
// false: not this kind of clear
bool fc_clear(GcnDev* d, const P::State& st, uint32_t i, const P::Clear& c, bool nomask) {
    const P::Surface& s = st.color[i];
    GcnTexLevel tl;
    GcnCmask cm;
    uint8_t px[16] = {};
    const uint32_t n = s.depth ? s.depth : 1u;
    const P::Rect r = clear_rect(st, s.width, s.height);
    if (!s.valid() || !col_layout(s) || s.level || s.layer || (s.layers ? s.layers : 1u) != n ||
        (nomask ? 0xFu : (st.blend[i].color_mask & 0xFu)) != 0xFu || s.width != s.tex_width ||
        s.height != s.tex_height || r.x || r.y || r.w != s.width || r.h != s.height || !map_cb_fmt(s.fmt).valid ||
        map_cb_fmt(s.fmt).internal || !col_tiled_level(d, s, tl) || !col_cmask(d, chain_tex(s), cm) ||
        !gpu::sw::sw_pack_clear(s.fmt, c, px))
        return false;
    d->pipe_cb_dirty = true; // CB data and metadata of earlier draws reach memory before the CMASK fill
    gcn_pipe_flush_rt(d);
    if (!gcn_emit_dma_fill(d, d->vram_mc_base + s.mem.vram + cm.off, 0u, static_cast<uint32_t>(cm.bytes))) return false;
    GcnFastClear* f = fc_find(d, s.mem.vram);
    if (!f) {
        if (!d->fc.push(GcnFastClear{})) return false;
        f = &d->fc.back();
    }
    f->surf = s, f->surf.layers = n;
    for (uint32_t k = 0u; k < 2u; ++k)
        f->words[k] = uint32_t{px[4u * k]} | uint32_t{px[4u * k + 1u]} << 8 | uint32_t{px[4u * k + 2u]} << 16 |
                      uint32_t{px[4u * k + 3u]} << 24;
    return true;
}

// Fast-cleared level 0s that a draw or dispatch samples, stores to as an image, or renders to in another texel size
bool fc_resolve_state(GcnDev* d, const P::State& st) {
    if (!d->fc.size() || &st == d->fce_st || &st == d->meta_st || &st == d->up_st) return true;
    for (const auto& stage : st.tex)
        for (const P::TexBinding& b : stage)
            if (b.tex.mem.size && !fc_resolve_tex(d, b.tex, b.tex.base_level)) return false;
    for (const P::Image& im : st.img)
        if (im.tex.mem.size && !fc_resolve_tex(d, im.tex, im.level)) return false;
    for (uint32_t i = 0u; i < st.ncolor; ++i) {
        const GcnFastClear* f = st.color[i].valid() && !st.color[i].level ? fc_find(d, st.color[i].mem.vram) : nullptr;
        if (f && P::fmt_info(f->surf.fmt).bytes != P::fmt_info(st.color[i].fmt).bytes &&
            !fc_eliminate(d, st.color[i].mem.vram))
            return false;
    }
    return true;
}

// Depth and stencil clear as a rectangle: depth ALWAYS with write, stencil REPLACE through the write mask
// (util_blitter dsa_write_depth_stencil, with the stencil write mask of the GL state as st/mesa's clear quad)
bool clear_zs_draw(GcnDev* d, const P::Surface& zs, bool cd, bool cs, uint8_t wmask, const P::Rect& r,
                   const P::Clear& c) {
    P::State* st = meta_state(d);
    if (!st) return no(d, "out of memory");
    st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
    st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaEmpty));
    st->zs = zs;
    st->ds.depth_test = st->ds.depth_write = cd;
    st->ds.depth_func = abi::PipeCompare::kAlways;
    st->ds.stencil = cs;
    P::Stencil& f = st->ds.front;
    f.func = abi::PipeCompare::kAlways;
    f.fail = f.zfail = f.zpass = abi::PipeStencilOp::kReplace;
    f.ref = c.stencil, f.mask = 0xFFu, f.writemask = wmask;
    st->ds.back = f;
    const float z = !(c.depth > 0.0f) ? 0.0f : c.depth >= 1.0f ? 1.0f : c.depth;
    const float tc[4] = {};
    return rect_draw(d, *st, r, zs.width, zs.height, z, tc);
}

uint8_t float_to_unorm8(float v) {
    if (!(v > 0.0f)) return 0u;
    if (v >= 1.0f) return 255u;
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

bool cb_linear_pitch_ok(const P::Surface& s);
bool pipe_clear_hook(FbDev* self, P::State& st, const P::Clear& c) {
    gcn_op(gcn_dev(self), 'C');
    GcnDev* d = gcn_dev(self);
    if (!d->ring_ready) return no(d, "no command ring");
    // fast clears first (all layers at once), the rest of the clear without those targets
    if (c.mask & abi::kPipeClearColor) {
        P::Surface keep[P::kMaxTargets];
        uint32_t fast = 0u;
        for (uint32_t i = 0u; i < st.ncolor; ++i)
            if (fc_clear(d, st, i, c, (c.mask & abi::kPipeClearNoMasks) != 0u)) fast |= 1u << i, keep[i] = st.color[i];
        if (fast) {
            for (uint32_t i = 0u; i < st.ncolor; ++i)
                if (fast >> i & 1u) st.color[i] = P::Surface{};
            const bool ok = pipe_clear_hook(self, st, c);
            for (uint32_t i = 0u; i < st.ncolor; ++i)
                if (fast >> i & 1u) st.color[i] = keep[i];
            return ok;
        }
    }
    // fast depth clear (all layers at once), the colour of the clear after it
    if ((c.mask & abi::kPipeClearDepth) && hz_clear(d, st, c, (c.mask & abi::kPipeClearNoMasks) != 0u)) {
        P::Clear rest = c;
        rest.mask &= ~(abi::kPipeClearDepth | abi::kPipeClearStencil);
        if (rest.mask & abi::kPipeClearColor) return pipe_clear_hook(self, st, rest);
        gcn_ring_commit(d);
        return true;
    }
    // layered targets: every layer is cleared, one rectangle each
    uint32_t layers = st.zs.valid() ? st.zs.layers : 1u;
    for (uint32_t i = 0u; i < st.ncolor; ++i)
        if (st.color[i].valid() && st.color[i].layers > layers) layers = st.color[i].layers;
    if (layers > 1u) {
        P::Surface col[P::kMaxTargets], zs = st.zs;
        for (uint32_t i = 0u; i < P::kMaxTargets; ++i) col[i] = st.color[i];
        bool ok = true;
        for (uint32_t k = 0u; ok && k < layers; ++k) {
            auto one = [k](P::Surface& t, const P::Surface& f) {
                t = f;
                if (!f.valid() || f.layers <= 1u) return;
                if (k >= f.layers) t = P::Surface{};
                else if (!f.pitch || f.tex_width) t.layer = f.layer + k, t.layers = 1u; // levels in a chain
                else t.mem = {f.mem.vram + k * f.layer_stride, f.layer_stride}, t.layers = 1u;
            };
            for (uint32_t i = 0u; i < st.ncolor; ++i) one(st.color[i], col[i]);
            one(st.zs, zs);
            ok = pipe_clear_hook(self, st, c);
        }
        for (uint32_t i = 0u; i < P::kMaxTargets; ++i) st.color[i] = col[i];
        st.zs = zs;
        return ok;
    }
    const ColorViews views(d, st);
    const bool nomask = (c.mask & abi::kPipeClearNoMasks) != 0u;
    const char* need_sw = nullptr; // why the clear runs on the CPU: targets the 3D engine cannot render to
    uint32_t sw_val = FbDev::kPipeNoReasonVal;

    if (c.mask & abi::kPipeClearColor) {
        for (uint32_t i = 0u; i < st.ncolor; ++i) {
            const P::Surface& s = st.color[i];
            if (!s.valid() || !(nomask ? 0xFu : (st.blend[i].color_mask & 0xFu))) continue;
            GcnTexLevel tl;
            if (col_layout(s) && !col_tiled_level(d, s, tl)) return no(d, "colour target layout", i);
            // the CPU clears linear rows only
            if (col_layout(s) && (!map_cb_fmt(s.fmt).valid || map_cb_fmt(s.fmt).internal))
                return no(d, "colour clear format", pipe_ev(s.fmt));
            if (!map_cb_fmt(s.fmt).valid || map_cb_fmt(s.fmt).internal) {
                need_sw = "colour clear format", sw_val = pipe_ev(s.fmt);
                break;
            }
            if (s.mem.vram & 255u) {
                need_sw = "colour target alignment";
                break;
            }
        }
    }
    const bool cd = st.zs.valid() && (c.mask & abi::kPipeClearDepth) && (nomask || st.ds.depth_write);
    const bool is_z24s8 = st.zs.fmt == P::PipeFmt::kZ24UnormS8Uint;
    const uint8_t swmask = nomask ? 0xFFu : st.ds.front.writemask;
    const bool cs = st.zs.valid() && (c.mask & abi::kPipeClearStencil) && P::fmt_has_stencil(st.zs.fmt) && swmask;
    GcnZsLayout l;
    uint32_t zs_val = FbDev::kPipeNoReasonVal;
    const char* zs_why = (cd || cs) ? zs_refusal(d, st.zs, l, zs_val) : nullptr;
    // Only linear depth may be cleared by the CPU; the DB layout is the GPU's alone
    if (zs_why && db_layout(st.zs)) return no(d, zs_why, zs_val);
    if (need_sw || zs_why) {
        P::Clear sc = c;
        if (!need_sw) sc.mask &= ~abi::kPipeClearColor;
        if (!zs_why) sc.mask &= ~(abi::kPipeClearDepth | abi::kPipeClearStencil);
        pipe_cpu_done(d->base, need_sw ? need_sw : zs_why, need_sw ? sw_val : zs_val);
        gcn_wait_idle(self);
        auto* base = reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels));
        const bool ok = gpu::sw::sw_pipe_clear(base, d->base.vram_bytes, st, sc);
        gcn_hdp_flush(d);
        d->tc_dirty = true;
        if (!ok) return false;
        if (need_sw && zs_why) return true;
    }
    const bool gpu_color = !need_sw && (c.mask & abi::kPipeClearColor);
    const bool gpu_zs = !zs_why && (cd || cs);
    gcn_pipe_flush_rt(d);

    // Clears draw rectangles as radeonsi's (the CB and DB write faster than CP DMA); whole unmasked single-sample RGBA8
    // rows fill by CP DMA with dma_clear and at linear pitches the CB does not take
    if (gpu_color) {
        for (uint32_t i = 0u; i < st.ncolor; ++i) {
            const P::Surface& s = st.color[i];
            if (!s.valid()) continue;
            const uint8_t m = nomask ? 0xFu : (st.blend[i].color_mask & 0xFu);
            if (m == 0u) continue;
            const P::Rect r = clear_rect(st, s.width, s.height);
            if (r.w == 0u || r.h == 0u) continue;
            if (!(d->dma_clear || !cb_linear_pitch_ok(s)) || m != 0xFu || col_layout(s) || s.samples > 1u ||
                (s.fmt != P::PipeFmt::kR8G8B8A8Unorm && s.fmt != P::PipeFmt::kB8G8R8A8Unorm)) {
                if (!clear_color_draw(d, s, m, r, c)) return false;
                continue;
            }
            const CbFmtDesc cf = map_cb_fmt(s.fmt);
            const uint8_t r8 = float_to_unorm8(c.color[0]);
            const uint8_t g8 = float_to_unorm8(c.color[1]);
            const uint8_t b8 = float_to_unorm8(c.color[2]);
            const uint8_t a8 = float_to_unorm8(c.color[3]);
            const uint32_t px = (cf.comp_swap == 1u)
                ? (static_cast<uint32_t>(b8) | (static_cast<uint32_t>(g8) << 8) |
                   (static_cast<uint32_t>(r8) << 16) | (static_cast<uint32_t>(a8) << 24))
                : (static_cast<uint32_t>(r8) | (static_cast<uint32_t>(g8) << 8) |
                   (static_cast<uint32_t>(b8) << 16) | (static_cast<uint32_t>(a8) << 24));
            const uint32_t stride_bytes = (s.pitch >= s.width * 4u) ? s.pitch : (s.width * 4u);
            if (r.x == 0u && r.w * 4u == stride_bytes) {
                const uint64_t dst_mc = d->vram_mc_base + s.mem.vram + static_cast<uint64_t>(r.y) * stride_bytes;
                if (!gcn_emit_dma_fill(d, dst_mc, px, stride_bytes * r.h)) return false;
            } else {
                for (uint32_t row = 0u; row < r.h; ++row) {
                    const uint64_t dst_mc = d->vram_mc_base + s.mem.vram +
                                            static_cast<uint64_t>(r.y + row) * stride_bytes + r.x * 4u;
                    if (!gcn_emit_dma_fill(d, dst_mc, px, r.w * 4u)) return false;
                    if ((row & 63u) == 63u) gcn_ring_commit(d);
                }
            }
            gcn_emit_cache_sync(d, kCoherCbActionEna | kCoherCb0DestBaseEna);
        }
    }

    // Whole planes of multisampled depth and with dma_clear fill by CP DMA (a constant does not depend on the
    // tiling); others, scissored or stencil-masked clears and level 0s with HTILE (the DB keeps it current) draw
    if (gpu_zs) {
        if (st.zs.driver_zs) gcn_zs_seen(d, st.zs.mem.vram, st.zs.fmt, st.zs.width, st.zs.height, st.zs.pitch);
        const P::Rect r = clear_rect(st, st.zs.width, st.zs.height);
        const bool whole = r.x == 0u && r.y == 0u && r.w == st.zs.width && r.h == st.zs.height;
        if (r.w == 0u || r.h == 0u) {
        } else if (!(d->dma_clear || st.zs.samples > 1u) || !whole || (cs && swmask != 0xFFu) || hz_of(d, st.zs, true)) {
            if (!clear_zs_draw(d, st.zs, cd, cs, swmask, r, c)) return false;
        } else {
            const uint64_t db_mc = d->vram_mc_base + st.zs.mem.vram;
            const float cl = !(c.depth > 0.0f) ? 0.0f : (c.depth >= 1.0f ? 1.0f : c.depth);
            uint32_t zval = f32_bits(c.depth);
            if (st.zs.fmt == P::PipeFmt::kZ16Unorm) {
                const uint32_t z16 = static_cast<uint32_t>(cl * 65535.0f + 0.5f);
                zval = z16 | (z16 << 16);
            } else if (is_z24s8) {
                // Z_24 words hold the depth in bits 0-23 (Mesa samples them as IMG_DATA_FORMAT_8_24)
                zval = static_cast<uint32_t>(static_cast<double>(cl) * 16777215.0 + 0.5);
            }
            uint64_t z_off = l.z_off, z_bytes = l.z_bytes, s_off = l.s_off, s_bytes = l.s_bytes;
            GcnMsLayout ml;
            if (ms_surf_layout(d, st.zs, ml)) { // the bound layers' depth and stencil slices of the 2D planes
                const uint64_t first = ml.start(db_mc), n = st.zs.layers ? st.zs.layers : 1u;
                z_off = first + ml.c.slice_bytes * st.zs.layer, z_bytes = ml.c.slice_bytes * n;
                s_off = first + ml.s_off + ml.s.slice_bytes * st.zs.layer, s_bytes = ml.s.slice_bytes * n;
            }
            if (cd && !gcn_emit_dma_fill(d, db_mc + z_off, zval, static_cast<uint32_t>(z_bytes))) return false;
            const uint32_t sb = c.stencil;
            if (cs && !gcn_emit_dma_fill(d, db_mc + s_off, sb * 0x01010101u, static_cast<uint32_t>(s_bytes)))
                return false;
            gcn_emit_cache_sync(d, kCoherDbActionEna | kCoherDbDestBaseEna);
        }
    }

    gcn_ring_commit(d);
    return true;
}

// Ring-ordered writes as radeonsi's buffer uploads: the shaders of earlier draws drained, then the bytes inline in
// WRITE_DATA (small) or staged in the vertex pool and copied by CP DMA; the pool waits for idle only when it wraps.
// Dword aligned destinations and sizes only.
constexpr uint32_t kRingWriteInline = 1024u;
bool ring_write_ok(const GcnDev* d, uint64_t dst, uint64_t pitch, uint32_t row, uint32_t rows) {
    return d->ring_ready && d->ring_write && !((dst | pitch | row) & 3u) && row && rows &&
           uint64_t{row} * rows <= (d->vb_pool_bytes >> 2) && gcn_mem_gpu(d, dst, pitch * (rows - 1u) + row);
}
bool ring_write(GcnDev* d, uint64_t dst, uint64_t pitch, const uint8_t* s, uint32_t row, uint32_t rows) {
    const uint32_t bytes = row * rows;
    const bool inline_data = bytes <= kRingWriteInline;
    if (!gcn_ring_wait_space(d, 8u + (inline_data ? rows * 5u + bytes / 4u : 0u))) return false;
    gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 1u));
    gcn_ring_emit(d, (4u << 8) | 0x0Fu); // VS_PARTIAL_FLUSH
    gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 1u));
    gcn_ring_emit(d, (4u << 8) | 0x10u); // PS_PARTIAL_FLUSH
    gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 1u));
    gcn_ring_emit(d, (4u << 8) | 0x07u); // CS_PARTIAL_FLUSH
    if (inline_data) {
        for (uint32_t r = 0u; r < rows; ++r) {
            const uint64_t mc = d->vram_mc_base + dst + pitch * r;
            gcn_ring_emit(d, pm4_type3(kPm4WriteData, 3u + row / 4u));
            gcn_ring_emit(d, (5u << 8) | (1u << 20)); // DST_SEL memory, WR_CONFIRM, ENGINE_SEL ME
            gcn_ring_emit(d, static_cast<uint32_t>(mc));
            gcn_ring_emit(d, static_cast<uint32_t>(mc >> 32));
            for (uint32_t i = 0u; i < row; i += 4u) gcn_ring_emit(d, abi::rd_le32(s + size_t{r} * row + i));
        }
    } else {
        volatile uint32_t* stg = nullptr;
        const uint64_t stg_mc = gcn_alloc_vb(d, bytes, &stg);
        for (uint32_t i = 0u; i < bytes; i += 4u) {
            uint32_t v;
            __builtin_memcpy(&v, s + i, 4u);
            stg[i / 4u] = v;
        }
        gcn_hdp_flush(d);
        for (uint32_t r = 0u; r < rows; ++r)
            if (!gcn_emit_dma_copy(d, d->vram_mc_base + dst + pitch * r, stg_mc + uint64_t{r} * row, row)) return false;
    }
    gcn_ring_commit(d);
    d->tc_dirty = true;
    return true;
}

bool pipe_write_rows_hook(FbDev* self, uint64_t dst, uint64_t pitch, const void* data, uint32_t row, uint32_t rows) {
    gcn_op(gcn_dev(self), 'W');
    GcnDev* d = gcn_dev(self);
    if (!row || !rows) return true;
    if (ring_write_ok(d, dst, pitch, row, rows)) return ring_write(d, dst, pitch, static_cast<const uint8_t*>(data), row, rows);
    volatile uint8_t* p = gcn_mem_cpu(d, dst, pitch * (rows - 1u) + row);
    if (!p) return false;
    cpu_write_wait(d, dst, dst + pitch * (rows - 1u) + row);
    const auto* s = static_cast<const uint8_t*>(data);
    for (uint32_t r = 0u; r < rows; ++r)
        for (uint32_t i = 0u; i < row; ++i) p[pitch * r + i] = s[size_t{r} * row + i];
    gcn_hdp_flush(d);
    d->tc_dirty = true;
    return true;
}

bool pipe_write_hook(FbDev* self, uint64_t dst, const void* data, uint32_t bytes) {
    gcn_op(gcn_dev(self), 'W');
    GcnDev* d = gcn_dev(self);
    if (bytes && ring_write_ok(d, dst, bytes, bytes, 1u)) return ring_write(d, dst, bytes, static_cast<const uint8_t*>(data), bytes, 1u);
    volatile uint8_t* p = gcn_mem_cpu(d, dst, bytes);
    if (!p) return false;
    if (bytes == 0u) return true;
    cpu_write_wait(d, dst, dst + bytes);
    const auto* s = static_cast<const uint8_t*>(data);
    const uint32_t dw = ((dst & 3u) == 0u) ? (bytes >> 2) : 0u;
    if (dw > 0u) {
        auto* p32 = reinterpret_cast<volatile uint32_t*>(p);
        for (uint32_t i = 0u; i < dw; ++i) {
            uint32_t v;
            __builtin_memcpy(&v, s + i * 4u, 4u);
            p32[i] = v;
        }
    }
    for (uint32_t i = dw * 4u; i < bytes; ++i) p[i] = s[i];
    gcn_hdp_flush(d);
    d->tc_dirty = true;
    return true;
}

bool pipe_copy_hook(FbDev* self, uint64_t dst, uint64_t src, uint64_t bytes) {
    gcn_op(gcn_dev(self), 'Y');
    GcnDev* d = gcn_dev(self);
    if (bytes == 0u) return true;
    if (!gcn_mem_gpu(d, dst, bytes) || !gcn_mem_gpu(d, src, bytes)) return false;
    if (!d->ring_ready || bytes > 0xFFFFFFFFu) return false;
    gcn_pipe_flush_rt(d);
    if (!gcn_emit_dma_copy(d, d->vram_mc_base + dst, d->vram_mc_base + src, static_cast<uint32_t>(bytes))) {
        return false;
    }
    gcn_emit_cache_sync(d, kCoherTcActionEna | kCoherTcl1ActionEna | kCoherCbActionEna | kCoherCb0DestBaseEna);
    gcn_ring_commit(d);
    d->tc_dirty = true;
    return true;
}

// Blit as a rectangle sampling the source (util_blitter_blit_generic): texel fetch when unscaled, filtered
// normalized samples when scaled; depth surfaces of one format copy depth through the Z export
bool is_draw_depth(P::PipeFmt f) { return f == P::PipeFmt::kZ16Unorm || f == P::PipeFmt::kZ32Float; }

// Why a blit cannot draw: formats the CB or the texture unit lacks, depth the DB does not hold
// The uint format of an element size, kNone without one
P::PipeFmt raw_uint_fmt(uint32_t bytes) {
    switch (bytes) {
    case 1u: return P::PipeFmt::kR8Uint;
    case 2u: return P::PipeFmt::kR16Uint;
    case 4u: return P::PipeFmt::kR32Uint;
    case 8u: return P::PipeFmt::kR32G32Uint;
    case 16u: return P::PipeFmt::kR32G32B32A32Uint;
    default: return P::PipeFmt::kNone;
    }
}
const char* blit_draw_refusal(const P::Surface& ds, const P::Surface& ss, uint32_t& val) {
    const bool depth = P::fmt_info(ds.fmt).kind == P::kDepth;
    GcnZsLayout l;
    if (depth) {
        if (ss.fmt != ds.fmt) return val = pipe_ev(ss.fmt), "depth blit between formats";
        if (!is_draw_depth(ds.fmt)) return val = pipe_ev(ds.fmt), "depth blit format";
        if (const char* why = zs_refusal(nullptr, ds, l, val)) return why;
        if (db_layout(ss) && zs_refusal(nullptr, ss, l, val)) return "depth blit source layout";
    } else if (!map_cb_fmt(ds.fmt).valid || map_cb_fmt(ds.fmt).internal) {
        return val = pipe_ev(ds.fmt), "blit destination format";
    }
    if (!map_tex_fmt(ss.fmt).valid || map_tex_fmt(ss.fmt).internal) return val = pipe_ev(ss.fmt), "blit source format";
    // integer texels pass through as raw words: both sides integer or neither
    if (!depth && P::fmt_is_integer(ss.fmt) != P::fmt_is_integer(ds.fmt))
        return val = pipe_ev(ss.fmt), "blit between integer and other formats";
    // linear colour destinations off the CB's 256-byte base alignment take the staged draw (CP DMA rows of dwords)
    if ((ds.mem.vram & 255u) && (depth || !ds.pitch || col_layout(ds) || ((ds.mem.vram | ds.pitch) & 3u)))
        return "blit destination alignment";
    if (depth && (ss.mem.vram & 255u)) return "blit source alignment";
    return nullptr;
}

// Staging of internal copies in the vertex pool: rows of 256-byte aligned pitch, bands that leave room for
// the copy's draws (rect_draw reserves 64 KiB each) so the pool does not wrap under them
constexpr uint32_t kZsDrawReserve = 11u * (65536u + 256u) + 512u;
uint32_t zs_band_rows(const GcnDev* d, uint32_t row_bytes, uint32_t h) {
    const uint32_t room = d->vb_pool_bytes > kZsDrawReserve ? d->vb_pool_bytes - kZsDrawReserve : 0u;
    const uint32_t rows = row_bytes ? room / row_bytes : 0u;
    return rows < h ? rows : h;
}
uint64_t zs_staging(GcnDev* d, uint32_t bytes, volatile uint32_t** cpu) {
    gcn_reserve_vb(d, bytes + kZsDrawReserve);
    d->vb_write_off = (d->vb_write_off + 255u) & ~255u;
    return gcn_alloc_vb(d, bytes, cpu) - d->vram_mc_base;
}

// Linear colour targets the CB takes: pitch in pixels a multiple of max(8, 64 / bpe) (AddrLib SiLib's linear
// pitch alignment); tiled chains and multisampled layouts are pitch 0
bool cb_linear_pitch_ok(const P::Surface& s) {
    const uint32_t bpe = P::fmt_info(s.fmt).bytes, a = 64u / bpe > 8u ? 64u / bpe : 8u;
    return !s.pitch || !bpe || (s.pitch % bpe == 0u && (s.pitch / bpe) % a == 0u);
}
bool blit_draw_tc(GcnDev* d, const P::Surface& ds, const P::Rect& dr, const P::Surface& ss, const float tc_px[4],
                  abi::PipeFilter filter, bool scaled);
// Blit draws into targets of other pitches: bands drawn into staging rows of the vertex pool, then copied to the
// destination rows by CP DMA (radeonsi blits to such pitches through a temporary as well)
bool blit_draw_staged(GcnDev* d, const P::Surface& ds, const P::Rect& dr, const P::Surface& ss, const float tc_px[4],
                      abi::PipeFilter filter, bool scaled) {
    const uint32_t bpe = P::fmt_info(ds.fmt).bytes, row = dr.w * bpe, sp = (row + 255u) & ~255u;
    const uint32_t band = zs_band_rows(d, sp, dr.h);
    if (!band) return no(d, "blit staging width", dr.w);
    for (uint32_t r = 0u; r < dr.h; r += band) {
        const uint32_t n = dr.h - r < band ? dr.h - r : band;
        volatile uint32_t* stg = nullptr;
        P::Surface ls = ds;
        ls.width = dr.w, ls.height = n, ls.pitch = sp, ls.layers = 1u, ls.layer_stride = 0u;
        ls.mem = {zs_staging(d, sp * n, &stg), uint64_t{sp} * n};
        const float dy = tc_px[3] - tc_px[1];
        const float tc[4] = {tc_px[0], tc_px[1] + dy * static_cast<float>(r) / static_cast<float>(dr.h), tc_px[2],
                             tc_px[1] + dy * static_cast<float>(r + n) / static_cast<float>(dr.h)};
        if (!blit_draw_tc(d, ls, {0u, 0u, dr.w, n}, ss, tc, filter, scaled)) return false;
        d->pipe_cb_dirty = true;
        gcn_pipe_flush_rt(d);
        for (uint32_t i = 0u; i < n; ++i) {
            const uint64_t dmc = d->vram_mc_base + ds.mem.vram + uint64_t{dr.y + r + i} * ds.pitch + uint64_t{dr.x} * bpe;
            if (!gcn_emit_dma_copy(d, dmc, d->vram_mc_base + ls.mem.vram + uint64_t{i} * sp, row)) return false;
            if ((i & 63u) == 63u) gcn_ring_commit(d);
        }
        gcn_emit_cache_sync(d, kCoherTcActionEna | kCoherTcl1ActionEna);
        d->tc_dirty = true;
    }
    return true;
}

// tc: source pixels at the rectangle's corners (x0, y0, x1, y1)
bool blit_draw_tc(GcnDev* d, const P::Surface& ds, const P::Rect& dr, const P::Surface& ss, const float tc_px[4],
                  abi::PipeFilter filter, bool scaled) {
    const bool depth = is_draw_depth(ds.fmt);
    if (!depth && (!cb_linear_pitch_ok(ds) || (ds.mem.vram & 255u)))
        return blit_draw_staged(d, ds, dr, ss, tc_px, filter, scaled);
    if (col_layout(ss) && !ss.level && !fc_eliminate(d, ss.mem.vram)) return false;
    if (!ss.level && !hz_decompress(d, ss.mem.vram)) return false;
    P::State* st = meta_state(d);
    if (!st) return no(d, "out of memory");
    const MetaSh fs = depth ? (scaled ? kMetaSampleZ : kMetaFetchZ) : scaled ? kMetaSample : kMetaFetch;
    // sRGB copies of one format move the encoded words (decoding and encoding again need not round-trip)
    const bool raw_srgb = !scaled && ds.fmt == ss.fmt && P::fmt_info(ss.fmt).srgb;
    auto linear = [raw_srgb](P::PipeFmt f) {
        return !raw_srgb ? f : f == P::PipeFmt::kB8G8R8A8Srgb ? P::PipeFmt::kB8G8R8A8Unorm : P::PipeFmt::kR8G8B8A8Unorm;
    };
    st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
    st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, fs));
    if (depth) {
        st->zs = ds;
        st->ds.depth_test = st->ds.depth_write = true;
        st->ds.depth_func = abi::PipeCompare::kAlways;
    } else {
        st->color[0] = ds, st->ncolor = 1u;
        st->color[0].fmt = linear(ds.fmt);
    }
    P::TexBinding& tb = st->tex[1][0];
    tb.tex.mem = ss.mem, tb.tex.fmt = linear(ss.fmt), tb.tex.target = abi::PipeTexTarget::k2D;
    tb.tex.width = ss.width, tb.tex.height = ss.height, tb.tex.pitch = ss.pitch;
    GcnTexLevel tl;
    if (col_tiled_level(d, ss, tl)) { // the level and layer as a 2D view of the tiled chain (BASE_LEVEL, BASE_ARRAY)
        tb.tex = chain_tex(ss);
        tb.tex.fmt = linear(ss.fmt), tb.tex.target = abi::PipeTexTarget::k2D;
        tb.tex.base_level = tb.tex.max_level = ss.level, tb.tex.first_layer = ss.layer, tb.tex.layers = 1u;
    }
    GcnZsLayout sl;
    if (db_layout(ss) && zs_surf_layout(ss, sl)) {
        tb.tex.mem = {ss.mem.vram + sl.z_off, sl.z_bytes};
        tb.tex.driver_zs = true, tb.tex.pitch = sl.pitch_px * sl.z_bpp;
    }
    tb.samp.wrap[0] = tb.samp.wrap[1] = tb.samp.wrap[2] = abi::PipeWrap::kClampToEdge;
    // Unscaled blits sample the nearest texel; scaled ones filter as asked (depth: linear mip reductions)
    tb.samp.min = tb.samp.mag = !scaled ? abi::PipeFilter::kNearest : filter;
    tb.samp.mip = abi::PipeMipFilter::kNone, tb.samp.min_lod = tb.samp.max_lod = 0.0f;
    float tc[4] = {tc_px[0], tc_px[1], tc_px[2], tc_px[3]};
    if (scaled) {
        tc[0] /= static_cast<float>(ss.width), tc[2] /= static_cast<float>(ss.width);
        tc[1] /= static_cast<float>(ss.height), tc[3] /= static_cast<float>(ss.height);
    }
    return rect_draw(d, *st, dr, ds.width, ds.height, 0.0f, tc);
}
bool blit_draw(GcnDev* d, const P::Surface& ds, const P::Rect& dr, const P::Surface& ss, const P::Rect& sr,
               abi::PipeFilter filter, bool mirror_x, bool mirror_y) {
    const float tc[4] = {static_cast<float>(sr.x + (mirror_x ? sr.w : 0u)), static_cast<float>(sr.y + (mirror_y ? sr.h : 0u)),
                         static_cast<float>(sr.x + (mirror_x ? 0u : sr.w)), static_cast<float>(sr.y + (mirror_y ? 0u : sr.h))};
    return blit_draw_tc(d, ds, dr, ss, tc, filter, dr.w != sr.w || dr.h != sr.h);
}

// Nearest-texel view of memory: tiled is the DB layout (tile index 0), else LINEAR_GENERAL
void tex_view(P::TexBinding& tb, uint64_t vram, uint64_t size, P::PipeFmt f, uint32_t w, uint32_t h, uint32_t pitch,
              bool tiled) {
    tb = P::TexBinding{};
    tb.tex.mem = {vram, size}, tb.tex.fmt = f, tb.tex.target = abi::PipeTexTarget::k2D;
    tb.tex.width = w, tb.tex.height = h, tb.tex.pitch = pitch, tb.tex.driver_zs = tiled;
    tb.samp.wrap[0] = tb.samp.wrap[1] = tb.samp.wrap[2] = abi::PipeWrap::kClampToEdge;
    tb.samp.min = tb.samp.mag = abi::PipeFilter::kNearest;
    tb.samp.mip = abi::PipeMipFilter::kNone, tb.samp.min_lod = tb.samp.max_lod = 0.0f;
}

// Depth and stencil views of a Z24S8 or Z32FS8 source: the DB layout's depth plane (8_24 / 32 float) and STENCIL_8
// plane, or linear packed texels: Z24S8 as 8_24 and its words (stencil in bits 24-31), Z32FS8 as the depth word of
// 32_32 and the second word (stencil in bits 0-7); returns the stencil shift
uint32_t zs_views(const P::Surface& ss, P::TexBinding& zv, P::TexBinding& sv) {
    GcnZsLayout l;
    const bool f32 = ss.fmt == P::PipeFmt::kZ32FloatS8X24Uint;
    if (db_layout(ss) && zs_surf_layout(ss, l)) {
        tex_view(zv, ss.mem.vram + l.z_off, l.z_bytes, f32 ? P::PipeFmt::kZ32Float : P::PipeFmt::kZ24UnormS8Uint,
                 ss.width, ss.height, l.pitch_px * 4u, true);
        tex_view(sv, ss.mem.vram + l.s_off, l.s_bytes, P::PipeFmt::kR8Uint, ss.width, ss.height, l.pitch_px, true);
        return 0u;
    }
    tex_view(zv, ss.mem.vram, ss.mem.size, ss.fmt, ss.width, ss.height, ss.pitch, false);
    tex_view(sv, ss.mem.vram, ss.mem.size, f32 ? P::PipeFmt::kR32G32Uint : P::PipeFmt::kR32Uint, ss.width, ss.height,
             ss.pitch, false);
    if (f32) sv.tex.swizzle[0] = abi::kPipeSwzG;
    return f32 ? 0u : 24u;
}

// Depth/stencil into a DB layout target: depth through the depth view with the depth export, then the stencil bits as
// eight REPLACE passes that discard where the bit is clear (util_blitter's stencil copy without stencil export)
bool blit_zs(GcnDev* d, const P::Surface& ds, const P::Rect& dr, const P::Surface& ss, const float tc[4]) {
    if (!ss.level && !hz_decompress(d, ss.mem.vram)) return false;
    P::TexBinding zv, sv;
    const uint32_t shift = zs_views(ss, zv, sv);
    P::State* st = meta_state(d);
    if (!st) return no(d, "out of memory");
    st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
    st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaFetchZ));
    st->zs = ds;
    st->ds.depth_test = st->ds.depth_write = true;
    st->ds.depth_func = abi::PipeCompare::kAlways;
    st->tex[1][0] = zv;
    if (!rect_draw(d, *st, dr, ds.width, ds.height, 0.0f, tc)) return false;
    P::Clear c{};
    if (!clear_zs_draw(d, ds, false, true, 0xFFu, dr, c)) return false;
    for (uint32_t bit = 0u; bit < 8u; ++bit) {
        const uint32_t sel[4] = {shift, 1u << bit, 0u, 0u};
        if (!(st = meta_state(d))) return no(d, "out of memory");
        st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
        st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaStencilBit));
        st->zs = ds;
        st->ds.stencil = true;
        P::Stencil& f = st->ds.front;
        f.func = abi::PipeCompare::kAlways;
        f.fail = f.zfail = abi::PipeStencilOp::kKeep, f.zpass = abi::PipeStencilOp::kReplace;
        f.ref = 0xFFu, f.mask = 0xFFu, f.writemask = static_cast<uint8_t>(1u << bit);
        st->ds.back = f;
        st->tex[1][0] = sv;
        st->cb[1][0].cpu = reinterpret_cast<const uint8_t*>(sel), st->cb[1][0].bytes = 16u;
        if (!rect_draw(d, *st, dr, ds.width, ds.height, 0.0f, tc)) return false;
    }
    return true;
}

// Rectangle sr of a DB layout surface as linear 32-bit words (Z24S8: z | s << 24, Z16 zero-extended, Z32F bits)
// in a NUMBER_UINT target at dst_vram, pitch_px words per row; Z32FS8 takes one plane per draw (stencil: plane 1)
bool zs_detile_draw(GcnDev* d, const P::Surface& ss, const GcnZsLayout& l, const P::Rect& sr, uint64_t dst_vram,
                    uint32_t pitch_px, uint32_t plane = 0u) {
    P::State* st = meta_state(d);
    if (!st) return no(d, "out of memory");
    const bool packed = l.stencil && ss.fmt == P::PipeFmt::kZ24UnormS8Uint;
    st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
    st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, packed ? kMetaDetileZS : kMetaFetch));
    P::Surface& c = st->color[0];
    c.fmt = P::PipeFmt::kR32Uint, c.width = pitch_px, c.height = sr.h, c.pitch = pitch_px * 4u;
    c.mem = {dst_vram, uint64_t{pitch_px} * 4u * sr.h};
    st->ncolor = 1u;
    if (plane)
        tex_view(st->tex[1][0], ss.mem.vram + l.s_off, l.s_bytes, P::PipeFmt::kR8Uint, ss.width, ss.height, l.pitch_px,
                 true);
    else
        tex_view(st->tex[1][0], ss.mem.vram + l.z_off, l.z_bytes,
                 l.z_bpp == 2u ? P::PipeFmt::kR16Uint : P::PipeFmt::kR32Uint, ss.width, ss.height, l.pitch_px * l.z_bpp,
                 true);
    if (packed)
        tex_view(st->tex[1][1], ss.mem.vram + l.s_off, l.s_bytes, P::PipeFmt::kR8Uint, ss.width, ss.height, l.pitch_px,
                 true);
    const float tc[4] = {static_cast<float>(sr.x), static_cast<float>(sr.y), static_cast<float>(sr.x + sr.w),
                         static_cast<float>(sr.y + sr.h)};
    return rect_draw(d, *st, {0u, 0u, sr.w, sr.h}, pitch_px, sr.h, 0.0f, tc);
}

// Reads x, y, w, h of a DB layout surface as packed texels (gpu::pipe layout of its format) into dst rows of dpitch
// bytes, through detile draws
bool zs_read(GcnDev* d, const P::Surface& ss, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* dst,
             size_t dpitch) {
    GcnZsLayout l;
    uint32_t val = FbDev::kPipeNoReasonVal;
    if (const char* why = zs_refusal(nullptr, ss, l, val)) return no(d, why, val);
    if (uint64_t{x} + w > ss.width || uint64_t{y} + h > ss.height) return no(d, "depth read region");
    if (!ss.level && !hz_decompress(d, ss.mem.vram)) return false;
    // Z32FS8: words of both planes, the stencil plane's after the depth plane's
    const uint32_t bpp = P::fmt_info(ss.fmt).bytes, pitch_px = (w + 63u) & ~63u, planes = bpp / 4u ? bpp / 4u : 1u;
    const uint32_t band = zs_band_rows(d, pitch_px * 4u * planes, h);
    if (!band) return no(d, "depth read width", w);
    gcn_pipe_flush_rt(d);
    for (uint32_t r = 0u; r < h; r += band) {
        const uint32_t n = h - r < band ? h - r : band;
        volatile uint32_t* stg = nullptr;
        const uint64_t sv = zs_staging(d, pitch_px * 4u * n * planes, &stg);
        for (uint32_t p = 0u; p < planes; ++p)
            if (!zs_detile_draw(d, ss, l, {x, y + r, w, n}, sv + uint64_t{pitch_px} * 4u * n * p, pitch_px, p))
                return false;
        d->pipe_cb_dirty = true;
        gcn_pipe_flush_rt(d);
        gcn_wait_idle(&d->base);
        gcn_hdp_flush(d);
        for (uint32_t i = 0u; i < n; ++i) {
            uint8_t* row = dst + size_t{r + i} * dpitch;
            for (uint32_t j = 0u; j < w; ++j)
                for (uint32_t p = 0u; p < planes; ++p) {
                    const uint32_t v = abi::le32_to_cpu(stg[(size_t{p} * n + i) * pitch_px + j]);
                    for (uint32_t b = 0u; b < bpp / planes; ++b)
                        row[size_t{j} * bpp + p * 4u + b] = static_cast<uint8_t>(v >> (8u * b));
                }
        }
    }
    return true;
}

// Writes packed texels (gpu::pipe layout, src rows of spitch bytes) to x, y, w, h of a DB layout surface: staged
// linear rows, then draws that place them in the DB layout
bool zs_write(GcnDev* d, const P::Surface& ds, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t* src,
              size_t spitch) {
    GcnZsLayout l;
    uint32_t val = FbDev::kPipeNoReasonVal;
    if (const char* why = zs_refusal(nullptr, ds, l, val)) return no(d, why, val);
    if (uint64_t{x} + w > ds.width || uint64_t{y} + h > ds.height) return no(d, "depth write region");
    const uint32_t bpp = P::fmt_info(ds.fmt).bytes, pitch = lin_pitch_bytes(w * bpp, bpp);
    const uint32_t band = zs_band_rows(d, pitch, h);
    if (!band) return no(d, "depth write width", w);
    gcn_pipe_flush_rt(d);
    for (uint32_t r = 0u; r < h; r += band) {
        const uint32_t n = h - r < band ? h - r : band;
        volatile uint32_t* stg = nullptr;
        P::Surface ls;
        ls.fmt = ds.fmt, ls.width = w, ls.height = n, ls.pitch = pitch;
        ls.mem = {zs_staging(d, pitch * n, &stg), uint64_t{pitch} * n};
        auto* s8 = reinterpret_cast<volatile uint8_t*>(stg);
        for (uint32_t i = 0u; i < n; ++i)
            for (uint32_t b = 0u; b < w * bpp; ++b) s8[size_t{i} * pitch + b] = src[size_t{r + i} * spitch + b];
        gcn_hdp_flush(d);
        const P::Rect dr{x, y + r, w, n};
        const float tc[4] = {0.0f, 0.0f, static_cast<float>(w), static_cast<float>(n)};
        const bool ok = l.stencil ? blit_zs(d, ds, dr, ls, tc)
                                  : blit_draw(d, ds, dr, ls, {0u, 0u, w, n}, abi::PipeFilter::kNearest, false, false);
        if (!ok) return false;
        if (ds.driver_zs) gcn_zs_seen(d, ds.mem.vram, ds.fmt, ds.width, ds.height, ds.pitch);
    }
    return true;
}

// Level and layer of a depth texture as gpu-srv makes its surface: a driver_zs BO or a slice of the driver layout
P::Surface zs_tex_surface(const P::Texture& t, uint32_t level, uint32_t layer = 0u) {
    P::Surface s;
    s.mem = t.mem, s.fmt = t.fmt, s.level = level, s.layer = layer, s.target = t.target;
    s.width = t.width >> level ? t.width >> level : 1u, s.height = t.height >> level ? t.height >> level : 1u;
    if (t.driver_layout) {
        s.tex_width = t.width, s.tex_height = t.height, s.depth = t.depth, s.levels = t.levels;
    } else {
        s.pitch = t.pitch && !level ? t.pitch : s.width * P::fmt_info(t.fmt).bytes, s.driver_zs = t.driver_zs;
    }
    return s;
}
bool zs_tex(const P::Texture& t, uint32_t level, uint32_t layer) {
    return P::fmt_info(t.fmt).kind == P::kDepth && level < t.levels &&
           ((t.driver_zs && !layer) || (t.driver_layout && layer < t.depth));
}


} // namespace fb::gcn::pipe_priv

namespace fb::gcn {

using namespace fb::gcn::pipe_priv;

void gcn_zs_seen(GcnDev* d, uint64_t vram, P::PipeFmt fmt, uint32_t width, uint32_t height, uint32_t pitch) {
    for (GcnZsSeen& z : d->zs_seen)
        if (z.vram == vram) {
            z.fmt = fmt, z.width = width, z.height = height, z.pitch = pitch;
            return;
        }
    d->zs_seen.push({vram, fmt, width, height, pitch});
}

} // namespace fb::gcn

namespace fb::gcn::pipe_priv {

void hw_vram_free_hook(FbDev* self, uint64_t vram_off, uint64_t bytes) {
    GcnDev* d = gcn_dev(self);
    chain_forget(d->chains, vram_off, uint64_t{vram_off} + bytes);
    so_forget(d, vram_off, uint64_t{vram_off} + bytes);
    fc_drop(d, vram_off, uint64_t{vram_off} + bytes);
    hz_drop(d, vram_off, uint64_t{vram_off} + bytes);
    for (size_t i = 0u; i < d->zs_seen.size();) {
        if (d->zs_seen[i].vram >= vram_off && d->zs_seen[i].vram < uint64_t{vram_off} + bytes) {
            d->zs_seen[i] = d->zs_seen.back();
            d->zs_seen.pop();
        } else {
            ++i;
        }
    }
}

// Readback of DB layout depth (gpu-srv reads everything else linearly)
bool hw_read_rect_hook(FbDev* self, uint64_t vram_off, uint32_t level_off, uint32_t pitch, uint32_t x, uint32_t y,
                       uint32_t w, uint32_t h, uint32_t* dst) {
    GcnDev* d = gcn_dev(self);
    (void)pitch;
    if (level_off || !d->ring_ready) return false;
    for (const GcnZsSeen& z : d->zs_seen) {
        if (z.vram != vram_off || P::fmt_info(z.fmt).bytes != 4u) continue;
        GcnZsLayout l;
        if (!gcn_zs_layout(z.fmt, z.width, z.height, z.pitch, l)) return false;
        P::Surface s;
        s.fmt = z.fmt, s.width = z.width, s.height = z.height, s.pitch = z.pitch, s.driver_zs = true;
        s.mem = {z.vram, l.total};
        return zs_read(d, s, x, y, w, h, reinterpret_cast<uint8_t*>(dst), size_t{w} * 4u);
    }
    return false;
}

// Copies a region of a colour chain level and layer from or to rows of whole elements at data; false outside the
// level or without a CPU view of VRAM. Linear chains are rows of the level pitch, compressed ones 1D or 2D tiled.
// Uploads and reads of tiled levels go through the GPU (col_upload, col_download); this CPU copy remains for reads
// of linear levels and as their fallback (no ring, texel sizes without a UINT format, upload_gpu off).
bool col_copy(GcnDev* d, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h, uint8_t* data, bool to_tex) {
    GcnTexLevel l;
    GcnMacroLayout ml;
    const uint32_t lw = t.width >> level ? t.width >> level : 1u, lh = t.height >> level ? t.height >> level : 1u;
    volatile uint8_t* base = gcn_mem_cpu(d, t.mem.vram, t.mem.size);
    if (!base || !t.driver_layout || !col_chain(t) || !col_chain_level(d, t, level, layer, l, &ml) ||
        x > lw || w > lw - x || y > lh || h > lh - y)
        return false;
    const uint32_t bpe = P::fmt_info(t.fmt).bytes, blk = tex_blk(t.fmt);
    if ((x | y) % blk) return false;
    const bool tiled = l.tile_index != kGcnTileLinearAligned;
    const uint32_t ex = x / blk, ey = y / blk, ew = (w + blk - 1u) / blk, eh = (h + blk - 1u) / blk;
    // 2D levels address the slice from the level's first: banks rotate by slice
    volatile uint8_t* lvl = base + l.off - (l.macro ? uint64_t{layer} * l.slice_bytes : 0u);
    for (uint32_t r = 0u; r < eh; ++r)
        for (uint32_t e = 0u; e < ew; ++e) {
            const uint64_t at = l.macro ? gcn_tile2d_off(ml, ex + e, ey + r, layer, l.pitch_px, l.height, bpe)
                                : tiled ? gcn_tile1d_off(ex + e, ey + r, l.pitch_px, bpe)
                                        : (uint64_t{ey + r} * l.pitch_px + ex + e) * bpe;
            uint8_t* p = data + (size_t{r} * ew + e) * bpe;
            for (uint32_t b = 0u; b < bpe; ++b)
                if (to_tex) lvl[at + b] = p[b];
                else p[b] = lvl[at + b];
        }
    return true;
}

bool pipe_tex_write_hook_do(FbDev* self, const P::Texture& tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h, const void* data) {
    gcn_op(gcn_dev(self), 'T');
    GcnDev* d = gcn_dev(self);
    if (tex.driver_layout && P::fmt_info(tex.fmt).kind != P::kDepth) {
        GcnTexLevel l;
        if (!col_chain(tex) || !col_chain_level(d, tex, level, layer, l)) return no(d, "texture region");
        if (!level && !fc_eliminate(d, tex.mem.vram)) return false;
        bool done = false;
        if (!col_upload(d, tex, level, layer, x, y, w, h, static_cast<const uint8_t*>(data), done)) return false;
        if (done) return true;
        if (d->ring_ready) gcn_wait_idle(self); // draws may still sample it
        if (!col_copy(d, tex, level, layer, x, y, w, h, static_cast<uint8_t*>(const_cast<void*>(data)), true))
            return no(d, "texture region");
        gcn_hdp_flush(d);
        d->tc_dirty = true;
        return true;
    }
    if (!zs_tex(tex, level, layer)) return no(d, "driver layout texture");
    if (!d->ring_ready) return no(d, "no command ring");
    return zs_write(d, zs_tex_surface(tex, level, layer), x, y, w, h, static_cast<const uint8_t*>(data),
                    size_t{w} * P::fmt_info(tex.fmt).bytes);
}

bool pipe_tex_read_hook(FbDev* self, const P::Texture& tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                        uint32_t w, uint32_t h, void* data) {
    gcn_op(gcn_dev(self), 'R');
    GcnDev* d = gcn_dev(self);
    if (tex.driver_layout && P::fmt_info(tex.fmt).kind != P::kDepth) {
        GcnTexLevel l;
        if (!col_chain(tex) || !col_chain_level(d, tex, level, layer, l)) return no(d, "texture region");
        if (!level && !fc_eliminate(d, tex.mem.vram)) return false;
        bool done = false;
        if (!col_download(d, tex, level, layer, x, y, w, h, static_cast<uint8_t*>(data), done)) return false;
        if (done) return true;
        gcn_wait_idle(self); // after the draws that rendered to it
        gcn_hdp_flush(d);
        if (!col_copy(d, tex, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false)) return no(d, "texture region");
        return true;
    }
    if (!zs_tex(tex, level, layer)) return no(d, "driver layout texture");
    if (!d->ring_ready) return no(d, "no command ring");
    return zs_read(d, zs_tex_surface(tex, level, layer), x, y, w, h, static_cast<uint8_t*>(data),
                   size_t{w} * P::fmt_info(tex.fmt).bytes);
}

// Blits that involve the DB layout without a draw of the destination's own: Z24S8 targets (depth, then stencil
// bits) and DB layout sources into linear depth (detile, then rows to the linear destination)
bool zs_blit(GcnDev* d, const P::Surface& ds, const P::Rect& dr, const P::Surface& ss, const P::Rect& sr,
             bool mirror_x, bool mirror_y, bool& handled) {
    handled = false;
    if (ds.fmt != ss.fmt) return false;
    if (db_layout(ds) && P::fmt_has_stencil(ds.fmt)) {
        GcnZsLayout l;
        uint32_t val = FbDev::kPipeNoReasonVal;
        if (const char* why = zs_refusal(nullptr, ds, l, val)) return handled = true, no(d, why, val);
        if (!db_layout(ss) && ((ss.mem.vram & 255u) || (ss.pitch & 255u))) return false;
        handled = true;
        const float tc[4] = {static_cast<float>(sr.x + (mirror_x ? sr.w : 0u)),
                             static_cast<float>(sr.y + (mirror_y ? sr.h : 0u)),
                             static_cast<float>(sr.x + (mirror_x ? 0u : sr.w)),
                             static_cast<float>(sr.y + (mirror_y ? 0u : sr.h))};
        gcn_pipe_flush_rt(d);
        return blit_zs(d, ds, dr, ss, tc);
    }
    if (!db_layout(ss) || db_layout(ds) || dr.w != sr.w || dr.h != sr.h) return false;
    // Unscaled DB layout to linear (GL's flipped copies into depth textures): rows mirrored on the way out
    handled = true;
    const uint32_t bpp = P::fmt_info(ds.fmt).bytes;
    const uint32_t dpitch = ds.pitch ? ds.pitch : ds.width * bpp;
    volatile uint8_t* const base = gcn_mem_cpu(d, ds.mem.vram, uint64_t{dpitch} * (dr.y + dr.h));
    if (uint64_t{dr.x} + dr.w > ds.width || uint64_t{dr.y} + dr.h > ds.height || !base)
        return no(d, "blit destination region");
    gpu::Vec<uint8_t> tmp;
    if (!tmp.resize(size_t{sr.w} * sr.h * bpp)) return no(d, "out of memory");
    if (!zs_read(d, ss, sr.x, sr.y, sr.w, sr.h, tmp.data(), size_t{sr.w} * bpp)) return false;
    for (uint32_t i = 0u; i < dr.h; ++i) {
        const uint8_t* srow = tmp.data() + size_t{mirror_y ? dr.h - 1u - i : i} * sr.w * bpp;
        volatile uint8_t* drow = base + size_t{dr.y + i} * dpitch + size_t{dr.x} * bpp;
        for (uint32_t j = 0u; j < dr.w; ++j)
            for (uint32_t b = 0u; b < bpp; ++b) drow[size_t{j} * bpp + b] = srow[size_t{mirror_x ? dr.w - 1u - j : j} * bpp + b];
    }
    gcn_hdp_flush(d);
    d->tc_dirty = true;
    return true;
}


// --- Blits of multisampled surfaces (pipe_blit_region): unscaled; to one sample the average of the colour samples
// (integer formats, depth and stencil take sample 0), from one sample to all samples, between equal counts sample by
// sample through the sample mask ---
P::TexBinding ms_binding(const P::Surface& s, P::PipeFmt f, bool stencil) {
    P::TexBinding tb;
    tb.tex.mem = s.mem, tb.tex.fmt = f, tb.tex.target = abi::PipeTexTarget::k2DMS;
    tb.tex.width = s.tex_width, tb.tex.height = s.tex_height, tb.tex.depth = s.depth, tb.tex.samples = s.samples;
    tb.tex.driver_layout = true, tb.tex.driver_zs = stencil, tb.tex.first_layer = s.layer, tb.tex.layers = 1u;
    tb.samp.wrap[0] = tb.samp.wrap[1] = tb.samp.wrap[2] = abi::PipeWrap::kClampToEdge;
    tb.samp.min = tb.samp.mag = abi::PipeFilter::kNearest;
    tb.samp.mip = abi::PipeMipFilter::kNone, tb.samp.min_lod = tb.samp.max_lod = 0.0f;
    return tb;
}
P::PipeFmt depth_plane_fmt(P::PipeFmt f) { return f == P::PipeFmt::kZ32FloatS8X24Uint ? P::PipeFmt::kZ32Float : f; }

// Depth and stencil of sample `sample` of ss (single-sampled: its texel) into the samples smask (0: all) of ds;
// linear: single-sampled depth filtered at tc (mip reductions as util_gen_mipmap), stencil stays the nearest texel
bool ms_zs_copy(GcnDev* d, const P::Surface& ds, const P::Rect& dr, const P::Surface& ss, const float tc[4],
                uint32_t aspects, uint32_t sample, uint32_t smask, bool linear = false) {
    const bool ms = ss.samples > 1u;
    if (!ms && !ss.level && !hz_decompress(d, ss.mem.vram)) return false;
    P::TexBinding zv, sv;
    uint32_t shift = 0u;
    if (ms) zv = ms_binding(ss, depth_plane_fmt(ss.fmt), false), sv = ms_binding(ss, P::PipeFmt::kR8Uint, true);
    else shift = zs_views(ss, zv, sv);
    const bool filt = linear && !ms;
    if (filt) zv.samp.min = zv.samp.mag = abi::PipeFilter::kLinear;
    const float tcn[4] = {tc[0] / static_cast<float>(ss.width), tc[1] / static_cast<float>(ss.height),
                          tc[2] / static_cast<float>(ss.width), tc[3] / static_cast<float>(ss.height)};
    auto pass = [&](MetaSh fs, const P::TexBinding* tex, uint32_t kind, uint32_t bit) {
        P::State* st = meta_state(d);
        if (!st) return no(d, "out of memory");
        const uint32_t cb[4] = {ms ? sample : shift, ms ? shift : 1u << bit, 1u << bit, 0u};
        st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
        st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, fs));
        st->zs = ds;
        if (smask) st->rs.flags |= abi::kPipeRsMultisample, st->ms.mask = smask;
        if (kind == 0u) {
            st->ds.depth_test = st->ds.depth_write = true;
            st->ds.depth_func = abi::PipeCompare::kAlways;
        } else { // 1: stencil to 0, 2: set the bit where the source has it
            st->ds.stencil = true;
            P::Stencil& f = st->ds.front;
            f.func = abi::PipeCompare::kAlways;
            f.fail = f.zfail = abi::PipeStencilOp::kKeep, f.zpass = abi::PipeStencilOp::kReplace;
            f.ref = kind == 1u ? 0u : 0xFFu, f.mask = 0xFFu, f.writemask = kind == 1u ? 0xFFu : static_cast<uint8_t>(1u << bit);
            st->ds.back = f;
        }
        if (tex) st->tex[1][0] = *tex;
        st->cb[1][0].cpu = reinterpret_cast<const uint8_t*>(cb), st->cb[1][0].bytes = 16u;
        return rect_draw(d, *st, dr, ds.width, ds.height, 0.0f, fs == kMetaSampleZ ? tcn : tc);
    };
    if ((aspects & abi::kPipeBlitDepth) &&
        !pass(ms ? kMetaFetchMsZ : filt ? kMetaSampleZ : kMetaFetchZ, &zv, 0u, 0u))
        return false;
    if (!(aspects & abi::kPipeBlitStencil) || !P::fmt_has_stencil(ds.fmt)) return true;
    if (!pass(kMetaEmpty, nullptr, 1u, 0u)) return false;
    for (uint32_t bit = 0u; bit < 8u; ++bit)
        if (!pass(ms ? kMetaStencilBitMs : kMetaStencilBit, &sv, 2u, bit)) return false;
    return true;
}

// Colour of sample `sample` of ss (resolve: the average with fs kMetaResolve*) into the samples smask (0: all) of ds
bool ms_color_copy(GcnDev* d, const P::Surface& ds, const P::Rect& dr, const P::Surface& ss, const float tc[4],
                   MetaSh fs, uint32_t sample, uint32_t smask) {
    P::State* st = meta_state(d);
    if (!st) return no(d, "out of memory");
    // sRGB copies of one format move the encoded words
    const bool raw = ds.fmt == ss.fmt && P::fmt_info(ss.fmt).srgb && fs == kMetaFetchMs;
    const P::PipeFmt f = !raw ? ss.fmt : ss.fmt == P::PipeFmt::kB8G8R8A8Srgb ? P::PipeFmt::kB8G8R8A8Unorm
                                                                             : P::PipeFmt::kR8G8B8A8Unorm;
    const uint32_t cb[4] = {sample, 0u, 0u, 0u};
    st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
    st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, fs));
    st->color[0] = ds, st->ncolor = 1u;
    if (raw) st->color[0].fmt = f;
    if (smask) st->rs.flags |= abi::kPipeRsMultisample, st->ms.mask = smask;
    st->tex[1][0] = ms_binding(ss, f, false);
    st->cb[1][0].cpu = reinterpret_cast<const uint8_t*>(cb), st->cb[1][0].bytes = 16u;
    return rect_draw(d, *st, dr, ds.width, ds.height, 0.0f, tc);
}

// Single-sampled depth/stencil into the DB layout between depth formats, of one aspect, or scaled (nearest texels,
// depth filtered for linear mip reductions; mirrored): the depth pass and the stencil bit passes; unscaled whole
// copies of one format go to pipe_blit
bool zs_convert_blit(GcnDev* d, const P::Surface& ds, const P::Surface& ss, const P::Blit& b) {
    uint32_t aspects = b.mask & (abi::kPipeBlitDepth | abi::kPipeBlitStencil);
    if (!P::fmt_has_stencil(ds.fmt) || !P::fmt_has_stencil(ss.fmt)) aspects &= ~abi::kPipeBlitStencil;
    const uint32_t all = abi::kPipeBlitDepth | (P::fmt_has_stencil(ds.fmt) ? abi::kPipeBlitStencil : 0u);
    if (!aspects || P::fmt_info(ds.fmt).kind != P::kDepth || P::fmt_info(ss.fmt).kind != P::kDepth ||
        (ds.fmt == ss.fmt && aspects == all && P::unscaled(b)) || !db_layout(ds))
        return false;
    if (!d->ring_ready) return no(d, "no command ring");
    GcnZsLayout l;
    uint32_t val = FbDev::kPipeNoReasonVal;
    if (const char* why = zs_refusal(nullptr, ds, l, val)) return no(d, why, val);
    if (db_layout(ss) ? zs_refusal(nullptr, ss, l, val) != nullptr : ((ss.mem.vram & 255u) || (ss.pitch & 255u)))
        return no(d, "depth blit source layout");
    const P::BlitSpan x = P::blit_span(b, 0u, ds.width, ss.width), y = P::blit_span(b, 1u, ds.height, ss.height);
    if (x.empty() || y.empty()) return true;
    const P::Rect dr{x.p0, y.p0, x.p1 - x.p0, y.p1 - y.p0};
    const float tc[4] = {x.s0, y.s0, x.s1, y.s1};
    gcn_pipe_flush_rt(d);
    d->trace_path = 'Z';
    return ms_zs_copy(d, ds, dr, ss, tc, aspects, 0u, 0u, b.filter == abi::PipeFilter::kLinear && !P::unscaled(b));
}

// Single-sampled colour blits that the clip or the surface edges cut (no rectangles for pipe_blit), unscaled ones only
// past the source's edges (gpu-srv clips the rest exactly): one draw over the clipped pixels with the source
// coordinates at their ends
bool col_span_blit(GcnDev* d, const P::Surface& dsurf, const P::Surface& ssurf, const P::Blit& b) {
    if (!(b.mask & abi::kPipeBlitColor) || P::fmt_info(dsurf.fmt).kind == P::kDepth || P::fmt_info(ssurf.fmt).kind == P::kDepth)
        return false;
    auto lo_hi = [](int32_t a, int32_t z, int64_t& l, int64_t& h) { l = a < z ? a : z, h = a < z ? z : a; };
    int64_t dx0, dx1, dy0, dy1, sx0, sx1, sy0, sy1;
    lo_hi(b.dst[0], b.dst[2], dx0, dx1), lo_hi(b.dst[1], b.dst[3], dy0, dy1);
    lo_hi(b.src[0], b.src[2], sx0, sx1), lo_hi(b.src[1], b.src[3], sy0, sy1);
    const bool src_in = sx0 >= 0 && sy0 >= 0 && sx1 <= ssurf.width && sy1 <= ssurf.height;
    if (src_in && (P::unscaled(b) || (dx0 >= b.clip.x && dy0 >= b.clip.y && dx1 <= int64_t{b.clip.x} + b.clip.w &&
                                      dy1 <= int64_t{b.clip.y} + b.clip.h && dx1 <= dsurf.width && dy1 <= dsurf.height)))
        return false;
    if (!d->ring_ready) return no(d, "no command ring");
    const P::Surface ds = col_linear(d, dsurf), ss = col_linear(d, ssurf);
    GcnTexLevel tl;
    if ((col_layout(ds) && !col_tiled_level(d, ds, tl)) || (col_layout(ss) && !col_tiled_level(d, ss, tl)))
        return no(d, "blit surface layout");
    uint32_t val = FbDev::kPipeNoReasonVal;
    if (const char* why = blit_draw_refusal(ds, ss, val)) return no(d, why, val);
    const P::BlitSpan x = P::blit_span(b, 0u, ds.width, ss.width), y = P::blit_span(b, 1u, ds.height, ss.height);
    if (x.empty() || y.empty()) return true;
    const P::Rect dr{x.p0, y.p0, x.p1 - x.p0, y.p1 - y.p0};
    const float tc[4] = {x.s0, y.s0, x.s1, y.s1};
    gcn_pipe_flush_rt(d);
    d->trace_path = 'S';
    return blit_draw_tc(d, ds, dr, ss, tc, b.filter, true);
}

bool pipe_blit_region_hook_do(FbDev* self, const P::Surface& ds, const P::Surface& ss, const P::Blit& b) {
    gcn_op(gcn_dev(self), 'G');
    GcnDev* d = gcn_dev(self);
    if (ds.samples <= 1u && ss.samples <= 1u) return zs_convert_blit(d, ds, ss, b) || col_span_blit(d, ds, ss, b);
    if (!d->ring_ready) return no(d, "no command ring");
    d->trace_path = 'M';
    if (!P::unscaled(b)) return no(d, "scaled multisampled blit");
    if (ds.samples > 1u && ss.samples > 1u && ds.samples != ss.samples) return no(d, "multisampled blit between sample counts");
    const bool depth = P::fmt_info(ds.fmt).kind == P::kDepth;
    if (depth != (P::fmt_info(ss.fmt).kind == P::kDepth) || (depth && ds.fmt != ss.fmt))
        return no(d, "multisampled blit between formats", pipe_ev(ss.fmt));
    if (!depth && P::fmt_is_integer(ds.fmt) != P::fmt_is_integer(ss.fmt))
        return no(d, "blit between integer and other formats", pipe_ev(ss.fmt));
    GcnMsLayout ml;
    if (ss.samples > 1u && !ms_surf_layout(d, ss, ml)) return no(d, "multisampled blit source layout");
    if (ds.samples > 1u && !ms_surf_layout(d, ds, ml)) return no(d, "multisampled blit destination layout");
    if (ds.samples <= 1u && (depth ? !db_layout(ds) : (ds.mem.vram & 255u) != 0u))
        return no(d, depth ? "multisampled depth resolve into linear depth" : "blit destination alignment");
    const P::BlitSpan x = P::blit_span(b, 0u, ds.width, ss.width), y = P::blit_span(b, 1u, ds.height, ss.height);
    if (x.empty() || y.empty()) return true;
    const P::Rect dr{x.p0, y.p0, x.p1 - x.p0, y.p1 - y.p0};
    const float tc[4] = {x.s0, y.s0, x.s1, y.s1};
    gcn_pipe_flush_rt(d);
    const uint32_t aspects = b.mask & (abi::kPipeBlitDepth | abi::kPipeBlitStencil);
    if (ss.samples <= 1u || ds.samples <= 1u) { // every sample of the destination, or sample 0 / the average of the source
        if (depth) return ms_zs_copy(d, ds, dr, ss, tc, aspects, 0u, 0u);
        if (!(b.mask & abi::kPipeBlitColor)) return true;
        if (ss.samples <= 1u) {
            const P::Rect sr{static_cast<uint32_t>(x.s0 < x.s1 ? x.s0 : x.s1), static_cast<uint32_t>(y.s0 < y.s1 ? y.s0 : y.s1),
                             dr.w, dr.h};
            return blit_draw(d, ds, dr, ss, sr, abi::PipeFilter::kNearest, x.s0 > x.s1, y.s0 > y.s1);
        }
        const MetaSh fs = P::fmt_is_integer(ss.fmt) ? kMetaFetchMs : static_cast<MetaSh>(kMetaResolve2 + __builtin_ctz(ss.samples) - 1);
        return ms_color_copy(d, ds, dr, ss, tc, fs, 0u, 0u);
    }
    for (uint32_t i = 0u; i < ss.samples; ++i) {
        const bool ok = depth ? ms_zs_copy(d, ds, dr, ss, tc, aspects, i, 1u << i)
                              : !(b.mask & abi::kPipeBlitColor) || ms_color_copy(d, ds, dr, ss, tc, kMetaFetchMs, i, 1u << i);
        if (!ok) return false;
    }
    return true;
}

bool pipe_blit_hook_do(FbDev* self, const P::Surface& dsurf, const P::Rect& dr,
                    const P::Surface& ssurf, const P::Rect& sr, abi::PipeFilter filter, bool mirror_x, bool mirror_y) {
    gcn_op(gcn_dev(self), 'B');
    GcnDev* d = gcn_dev(self);
    if (!d->base.pixels) return no(d, "no CPU view of VRAM");
    // Levels and layers of linear colour chains are linear rows; tiled ones only draw
    const P::Surface ds = col_linear(d, dsurf), ss = col_linear(d, ssurf);
    GcnTexLevel tl;
    if ((col_layout(ds) && !col_tiled_level(d, ds, tl)) || (col_layout(ss) && !col_tiled_level(d, ss, tl)))
        return no(d, "blit surface layout");
    const bool tiled = col_layout(ds) || col_layout(ss);

    // DB layout depth/stencil: DMA copies only whole surfaces of one layout
    const P::FmtInfo& zfi = P::fmt_info(ds.fmt);
    const bool db_zs = db_layout(ds) || db_layout(ss);
    GcnZsLayout dl;
    if (d->ring_ready && ds.driver_zs && ss.driver_zs && ds.fmt == ss.fmt && !mirror_x && !mirror_y &&
        ds.width == ss.width && ds.height == ss.height && ds.pitch == ss.pitch &&
        dr.x == 0u && dr.y == 0u && sr.x == 0u && sr.y == 0u && dr.w == ds.width && dr.h == ds.height &&
        sr.w == dr.w && sr.h == dr.h && gcn_zs_layout(ds.fmt, ds.width, ds.height, ds.pitch, dl) &&
        dl.total <= ds.mem.size && dl.total <= ss.mem.size && dl.total <= 0xFFFFFFFFu) {
        // the source's data in memory; the destination's HTILE starts over with its next bind
        if (!hz_decompress(d, ss.mem.vram)) return false;
        hz_drop(d, ds.mem.vram, ds.mem.vram + 1u);
        gcn_pipe_flush_rt(d);
        d->trace_path = 'W';
        if (gcn_emit_dma_copy(d, d->vram_mc_base + ds.mem.vram, d->vram_mc_base + ss.mem.vram,
                              static_cast<uint32_t>(dl.total))) {
            gcn_emit_cache_sync(d, kCoherDbActionEna | kCoherDbDestBaseEna | kCoherTcActionEna | kCoherTcl1ActionEna);
            gcn_ring_commit(d);
            d->tc_dirty = true;
            return true;
        }
    }
    // Fast path: 1:1 same-format linear blit via hardware DMA
    if (d->ring_ready && !db_zs && !tiled && !mirror_x && !mirror_y && ds.fmt == ss.fmt && dr.w == sr.w && dr.h == sr.h) {
        gcn_pipe_flush_rt(d);
        const P::FmtInfo& fi = zfi;
        if (!fi.compressed && fi.bytes > 0u) {
            const uint32_t row_bytes = dr.w * fi.bytes;
            const uint32_t dpitch = (ds.pitch >= ds.width * fi.bytes) ? ds.pitch : (ds.width * fi.bytes);
            const uint32_t spitch = (ss.pitch >= ss.width * fi.bytes) ? ss.pitch : (ss.width * fi.bytes);
            if ((row_bytes & 3u) == 0u && ((dr.x * fi.bytes) & 3u) == 0u && ((sr.x * fi.bytes) & 3u) == 0u &&
                (ds.mem.vram & 3u) == 0u && (ss.mem.vram & 3u) == 0u) {
                d->trace_path = 'D';
                if (dr.x == 0u && sr.x == 0u && row_bytes == dpitch && dpitch == spitch) {
                    const uint64_t dmc = d->vram_mc_base + ds.mem.vram + static_cast<uint64_t>(dr.y) * dpitch;
                    const uint64_t smc = d->vram_mc_base + ss.mem.vram + static_cast<uint64_t>(sr.y) * spitch;
                    if (gcn_emit_dma_copy(d, dmc, smc, row_bytes * dr.h)) {
                        gcn_emit_cache_sync(d, kCoherCbActionEna | kCoherCb0DestBaseEna | kCoherTcActionEna | kCoherTcl1ActionEna);
                        gcn_ring_commit(d);
                        d->tc_dirty = true;
                        return true;
                    }
                } else {
                    bool ok = true;
                    for (uint32_t row = 0u; row < dr.h; ++row) {
                        const uint64_t dmc = d->vram_mc_base + ds.mem.vram +
                                             static_cast<uint64_t>(dr.y + row) * dpitch + dr.x * fi.bytes;
                        const uint64_t smc = d->vram_mc_base + ss.mem.vram +
                                             static_cast<uint64_t>(sr.y + row) * spitch + sr.x * fi.bytes;
                        if (!gcn_emit_dma_copy(d, dmc, smc, row_bytes)) { ok = false; break; }
                        if ((row & 63u) == 63u) gcn_ring_commit(d);
                    }
                    if (ok) {
                        gcn_emit_cache_sync(d, kCoherCbActionEna | kCoherCb0DestBaseEna | kCoherTcActionEna | kCoherTcl1ActionEna);
                        gcn_ring_commit(d);
                        d->tc_dirty = true;
                        return true;
                    }
                }
            }
        }
    }

    if (db_zs && d->ring_ready) {
        bool handled = false;
        const bool ok = zs_blit(d, ds, dr, ss, sr, mirror_x, mirror_y, handled);
        if (handled) {
            d->trace_path = 'z';
            if (ok && ds.driver_zs) gcn_zs_seen(d, ds.mem.vram, ds.fmt, ds.width, ds.height, ds.pitch);
            return ok;
        }
    }
    // Scaled, format-converting, mirrored or unaligned blits draw on the 3D engine; unscaled copies of a format the CB
    // does not write move its bits as the uint format of its element size (radeonsi's resource copies)
    P::Surface rd = ds, rs = ss;
    if (ds.fmt == ss.fmt && dr.w == sr.w && dr.h == sr.h && !db_zs && (!map_cb_fmt(ds.fmt).valid || map_cb_fmt(ds.fmt).internal)) {
        const P::PipeFmt raw = raw_uint_fmt(zfi.bytes);
        if (raw != P::PipeFmt::kNone && !zfi.compressed) rd.fmt = rs.fmt = raw, filter = abi::PipeFilter::kNearest;
    }
    uint32_t val = FbDev::kPipeNoReasonVal;
    const char* why = d->ring_ready ? blit_draw_refusal(rd, rs, val) : "no command ring";
    if (!why) {
        gcn_pipe_flush_rt(d);
        d->trace_path = 'R';
        const bool ok = blit_draw(d, rd, dr, rs, sr, filter, mirror_x, mirror_y);
        if (ok && ds.driver_zs) gcn_zs_seen(d, ds.mem.vram, ds.fmt, ds.width, ds.height, ds.pitch);
        return ok;
    }
    // The CPU addresses linear surfaces only
    if (db_zs || tiled) return no(d, why, val);
    if (mirror_x || mirror_y) return no(d, "mirrored blit");
    pipe_cpu_done(d->base, why, val);
    d->trace_path = 'C';
    if (d->ring_ready) gcn_wait_idle(self);
    auto* base = reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels));
    const bool ok = gpu::sw::sw_pipe_blit(base, d->base.vram_bytes, ds, dr, ss, sr, filter);
    gcn_hdp_flush(d);
    d->tc_dirty = true;
    return ok;
}

bool pipe_tex_write_hook(FbDev* self, const P::Texture& tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h, const void* data) {
    const bool ok = pipe_tex_write_hook_do(self, tex, level, layer, x, y, w, h, data);
    const uint32_t v[11] = {static_cast<uint32_t>(tex.fmt), tex.width, tex.height, tex.levels, tex.driver_layout,
                            level, layer, x, y, w, h};
    gcn_trace_op(gcn_dev(self), "texw", v, 11u, ok);
    return ok;
}

bool pipe_blit_region_hook(FbDev* self, const P::Surface& ds, const P::Surface& ss, const P::Blit& b) {
    gcn_dev(self)->trace_path = '-';
    const bool ok = pipe_blit_region_hook_do(self, ds, ss, b);
    const uint32_t v[27] = {static_cast<uint32_t>(ds.mem.vram >> 10), static_cast<uint32_t>(ds.fmt), ds.width, ds.height,
                            ds.samples, static_cast<uint32_t>(ss.mem.vram >> 10), static_cast<uint32_t>(ss.fmt), ss.width,
                            ss.height, ss.samples, static_cast<uint32_t>(b.dst[0]), static_cast<uint32_t>(b.dst[1]),
                            static_cast<uint32_t>(b.dst[2]), static_cast<uint32_t>(b.dst[3]), static_cast<uint32_t>(b.src[0]),
                            static_cast<uint32_t>(b.src[1]), static_cast<uint32_t>(b.src[2]), static_cast<uint32_t>(b.src[3]),
                            b.clip.x, b.clip.y, b.clip.w << 16 | b.clip.h, b.mask << 4 | static_cast<uint32_t>(b.filter),
                            ds.pitch, ss.pitch, ds.level << 16 | ds.layer, ss.level << 16 | ss.layer,
                            static_cast<uint32_t>(gcn_dev(self)->trace_path)};
    gcn_trace_op(gcn_dev(self), "blitr", v, 27u, ok);
    return ok;
}

bool pipe_blit_hook(FbDev* self, const P::Surface& dsurf, const P::Rect& dr, const P::Surface& ssurf, const P::Rect& sr,
                    abi::PipeFilter filter, bool mirror_x, bool mirror_y) {
    gcn_dev(self)->trace_path = '-';
    const bool ok = pipe_blit_hook_do(self, dsurf, dr, ssurf, sr, filter, mirror_x, mirror_y);
    const uint32_t v[19] = {static_cast<uint32_t>(dsurf.mem.vram >> 10), static_cast<uint32_t>(dsurf.fmt), dr.x, dr.y, dr.w, dr.h,
                            static_cast<uint32_t>(ssurf.mem.vram >> 10), static_cast<uint32_t>(ssurf.fmt), sr.x, sr.y, sr.w, sr.h,
                            static_cast<uint32_t>(filter), (mirror_x ? 1u : 0u) | (mirror_y ? 2u : 0u), dsurf.pitch, ssurf.pitch,
                            dsurf.level << 16 | dsurf.layer, ssurf.level << 16 | ssurf.layer,
                            static_cast<uint32_t>(gcn_dev(self)->trace_path)};
    gcn_trace_op(gcn_dev(self), "blit", v, 19u, ok);
    return ok;
}


} // namespace fb::gcn::pipe_priv
