// AMD Radeon GCN (GFX6 SI / GFX7 CIK / GFX8 VI) gpu::pipe draw validation, descriptors, and submission
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-gcn/gcn_pipe_internal.h"

namespace fb::gcn::pipe_priv {

bool tex_stage_ok(GcnDev* d, const P::State& st, uint32_t stg, const GcnPipeShader* sh) {
    const uint32_t mask = sh->tex_mask;
    // graphics storage buffers: dword loads need dword aligned ranges
    for (uint32_t b = 0u; stg != 2u && b < kGcnGfxSbufs; ++b)
        if ((sh->sbuf_mask >> b & 1u) && st.gfx_sbuf[stg][b].size && (st.gfx_sbuf[stg][b].vram & 3u))
            return no(d, "storage buffer alignment", b);
    for (uint32_t i = 0u; stg != 2u && i < sh->img_count; ++i) {
        GcnImgEntry e;
        uint32_t val = FbDev::kPipeNoReasonVal;
        if (sh->img_units[i] >= P::kMaxGfxImages) return no(d, "image unit", sh->img_units[i]);
        if (const char* why = img_entry(d, st.gfx_img[stg][sh->img_units[i]], e, val))
            return no(d, why, val != FbDev::kPipeNoReasonVal ? val : sh->img_units[i]);
    }
    for (uint32_t u = 0u; u < P::kMaxUnits; ++u) {
        if (!((mask >> u) & 1u)) continue;
        if (u >= kPipeMaxUnits) return no(d, "texture unit", u);
        const P::TexBinding& tb = st.tex[stg][u];
        if (!tb.bound()) continue;
        if (tb.tex.target == abi::PipeTexTarget::kBuffer) {
            const VtxFmtDesc bf = map_img_fmt(tb.tex.fmt);
            const P::FmtInfo& fi = P::fmt_info(tb.tex.fmt);
            if (!bf.valid) return no(d, "texel buffer format", pipe_ev(tb.tex.fmt));
            // typed loads address whole components
            if (tb.tex.mem.vram % (bf.data_fmt == 9u || bf.data_fmt == 6u ? 4u : fi.bytes / fi.comps))
                return no(d, "texel buffer alignment", u);
            if (tb.tex.width > kGcnMaxTexelBuffer) return no(d, "texel buffer size", tb.tex.width);
            continue;
        }
        if (!img_type(tb.tex)) return no(d, "texture target", pipe_ev(tb.tex.target));
        if (tb.tex.stencil && !P::fmt_has_stencil(tb.tex.fmt)) return no(d, "stencil view without stencil", pipe_ev(tb.tex.fmt));
        const ImgFmtDesc tf = map_tex_fmt(tb.tex.stencil ? P::PipeFmt::kR8Uint : tb.tex.fmt);
        if (!tf.valid || tf.internal) return no(d, "texture format", pipe_ev(tb.tex.fmt));
        MsView mv;
        if (tb.tex.samples > 1u) {
            if (!ms_tex_view(d, tb.tex, mv)) return no(d, "multisampled texture layout", u);
            continue;
        }
        GcnTexLevel cl;
        if (tb.tex.driver_layout && P::fmt_info(tb.tex.fmt).kind != P::kDepth &&
            (!col_chain(tb.tex) || !col_chain_level0(d, tb.tex, cl)))
            return no(d, "texture layout", u);
        if (!tb.tex.driver_layout && P::fmt_info(tb.tex.fmt).compressed) return no(d, "linear compressed texture", u);
        // The linear layout gives the T# level 0 only: other base levels and mip filtering stay unsampled
        const uint32_t top = tb.tex.levels ? tb.tex.levels - 1u : 0u;
        const uint32_t last = tb.tex.max_level < top ? tb.tex.max_level : top;
        if (!tb.tex.driver_layout && (tb.tex.base_level ||
                                      (tb.samp.mip != abi::PipeMipFilter::kNone && last > tb.tex.base_level)))
            return no(d, "mipmapped linear texture", u);
    }
    return true;
}

// The depth bounds test applies to targets with depth; without, samples pass (kPipeDsDepthBounds)
bool zs_bounds(const P::State& st) {
    return st.ds.bounds && st.zs.valid() && st.zs.fmt != P::PipeFmt::kS8Uint;
}

// Multisampled targets: CIK / VI with one sample count for all targets; alpha to one is not done, alpha to coverage
// takes the colour export (the DB would read a depth export's alpha instead)
const char* samples_refusal(const GcnDev* d, const P::State& st) {
    const uint32_t n = P::target_samples(st);
    for (uint32_t i = 0u; i < st.ncolor && i < P::kMaxTargets; ++i)
        if (st.color[i].valid() && st.color[i].samples != n) return "targets of different sample counts";
    if (st.zs.valid() && st.zs.samples != n) return "targets of different sample counts";
    if (n <= 1u) return nullptr;
    if (d->gen == GcnGen::kSi) return "multisampling on SI";
    if ((st.rs.flags & abi::kPipeRsMultisample) && st.ms.alpha_to_one) return "alpha to one";
    return nullptr;
}

// Raster state the draw would not follow; multisampling replaces smoothing (GL 4.6 section 14.4.3, 14.5.4)
bool ms_raster(const P::State& st) { return (st.rs.flags & abi::kPipeRsMultisample) && P::target_samples(st) > 1u; }
const char* raster_refusal(const P::State& st, abi::PipePrim p, const GcnPipeShader* fs) {
    const uint32_t f = st.rs.flags;
    (void)fs;
    if (f & abi::kPipeRsDiscard) return nullptr;
    if ((f & abi::kPipeRsPointSmooth) && point_raster(st, p) && !ms_raster(st)) return "smooth points";
    if ((f & abi::kPipeRsLineSmooth) && line_raster(st, p) && !ms_raster(st)) return "smooth lines";
    return nullptr;
}

// Antialiased lines as quads (core/util/prim_aa.h): the rasterizer's smooth lines do not cover pixels as GL
// 4.6 compatibility section 14.5.2.2 says. Line lists, strips and loops go through a geometry shader that makes
// the quads and a fragment shader variant that weights alpha by coverage and stipple.
bool aa_lines(const P::State& st, const P::Draw& dr) {
    using PP = abi::PipePrim;
    return (st.rs.flags & abi::kPipeRsLineSmooth) && !(st.rs.flags & abi::kPipeRsDiscard) && !ms_raster(st) &&
           (dr.prim == PP::kLines || dr.prim == PP::kLineStrip || dr.prim == PP::kLineLoop);
}

// The outputs of a vertex shader or the inputs of a fragment shader, read once from its module
const gpu::Vec<S::Io>* shader_io(GcnPsVariants& v, bool inputs) {
    if (!v.io_read) {
        S::Module m;
        if (!S::deserialize(v.wire.data(), v.wire.size(), m)) return nullptr;
        for (const S::Io& o : inputs ? m.inputs : m.outputs)
            if (!v.io.push(o)) return nullptr;
        v.io_read = true;
    }
    return &v.io;
}

// The line geometry shader of the vertex shader for the flat inputs of the fragment shader and the provoking vertex
GcnPipeShader* line_gs(GcnDev* d, const P::State& st) {
    GcnPsVariants& vv = *gcn_sh(st.vs)->variants;
    const gpu::Vec<S::Io>* outs = shader_io(vv, false);
    const gpu::Vec<S::Io>* ins = shader_io(*gcn_sh(st.fs)->variants, true);
    if (!outs || !ins) return no(d, "line geometry shader"), nullptr;
    if (outs->size() > 63u) return no(d, "line geometry shader outputs", outs->size()), nullptr;
    const uint64_t flat = gpu::core::util::line_aa_flat(*outs, *ins, st.rs.flags);
    const bool first = st.rs.flags & abi::kPipeRsFlatFirst;
    const uint64_t key = flat | uint64_t{first} << 63;
    for (const GcnLineGs& g : vv.line_gs)
        if (g.key == key) return g.gs;
    S::Module m;
    if (!gpu::core::util::line_aa_gs(*outs, flat, first, m)) return no(d, "line geometry shader"), nullptr;
    GcnPipeShader* g = gs_create(d, m);
    if (!g) return nullptr;
    if (!vv.line_gs.push({key, g})) {
        pipe_shader_destroy_hook(&d->base, reinterpret_cast<P::Shader*>(g));
        return no(d, "out of memory"), nullptr;
    }
    return g;
}

// The fragment shader's coverage variant, a shader of its own with variants for the targets
GcnPipeShader* line_fs(GcnDev* d, const P::State& st) {
    GcnPsVariants& fv = *gcn_sh(st.fs)->variants;
    if (fv.line_fs) return fv.line_fs;
    S::Module m, lm;
    uint16_t b = 0u;
    if (!S::deserialize(fv.wire.data(), fv.wire.size(), m) || !gpu::core::util::line_aa_fs(m, lm, &b))
        return no(d, "line coverage fragment shader"), nullptr;
    if (b >= kPipeMaxCbufs) return no(d, "line coverage constant buffer", b), nullptr;
    fv.line_fs = shader_upload(d, lm, GcnCgOpts{});
    fv.line_cb = b;
    return fv.line_fs;
}

// The state of a draw of antialiased line quads; nullptr with the reason noted. Stippled strips and loops carry
// the stipple across their segments, which the quads do not. The quads are neither culled, offset nor two-sided.
P::State* aa_line_state(GcnDev* d, const P::State& st, const P::Draw& dr) {
    using PP = abi::PipePrim;
    const uint32_t f = st.rs.flags;
    if (st.gs || st.tes) return no(d, "smooth lines after a geometry or tessellation shader"), nullptr;
    if (st.so.nbuf) return no(d, "smooth lines with stream output"), nullptr;
    if ((f & abi::kPipeRsLineStipple) && dr.prim != PP::kLines) return no(d, "stippled smooth line strips"), nullptr;
    if (st.views > 1u) return no(d, "smooth lines in several viewports", st.views), nullptr;
    if (!gcn_sh(st.vs)->variants || !gcn_sh(st.fs)->variants) return no(d, "smooth line shaders"), nullptr;
    if (!gpu::core::util::line_aa_draw(st, dr)) return no(d, "smooth lines on integer targets"), nullptr; // the rest above
    GcnPipeShader* gs = line_gs(d, st);
    GcnPipeShader* fs = gs ? line_fs(d, st) : nullptr;
    if (!fs) return nullptr;
    if (!d->aa_st && !(d->aa_st = gpu::make<P::State>())) return no(d, "out of memory"), nullptr;
    static_assert(sizeof(d->aa_cb) == 16u * gpu::core::util::kLineAaVec4s);
    gpu::core::util::line_aa_params(st.vp.w, st.vp.h, st.rs.line_width, f & abi::kPipeRsLineStipple, st.rs.line_factor,
                                    st.rs.line_pattern, d->aa_cb);
    P::State& as = *d->aa_st;
    as = st;
    as.gs = reinterpret_cast<P::Shader*>(gs), as.gs_ir = nullptr, as.fs = reinterpret_cast<P::Shader*>(fs);
    gpu::core::util::line_aa_raster(as.rs);
    P::CBuf cb;
    cb.cpu = reinterpret_cast<const uint8_t*>(d->aa_cb), cb.bytes = sizeof(d->aa_cb);
    as.cb[P::kStageGs][0] = cb, as.cb[1][gcn_sh(st.fs)->variants->line_cb] = cb;
    return &as;
}

// Smooth points: the rasterizer's squares with a fragment shader variant weighting alpha by the circle
// (point_aa_fs), for points and polygons drawn as points on both sides
bool aa_points(const P::State& st, const P::Draw& dr) {
    const bool poly = tri_prim(dr.prim) && st.rs.poly_front == abi::PipePolyMode::kPoint && st.rs.poly_back == abi::PipePolyMode::kPoint;
    return (st.rs.flags & abi::kPipeRsPointSmooth) && !ms_raster(st) && (dr.prim == abi::PipePrim::kPoints || poly);
}
P::State* aa_point_state(GcnDev* d, const P::State& st) {
    if (st.gs || st.tes) return no(d, "smooth points after a geometry or tessellation shader"), nullptr;
    GcnPsVariants* fv = gcn_sh(st.fs)->variants;
    if (!fv) return no(d, "smooth point fragment shader"), nullptr;
    if (!fv->point_fs) {
        S::Module m, pm;
        if (!S::deserialize(fv->wire.data(), fv->wire.size(), m) || !gpu::core::util::point_aa_fs(m, pm))
            return no(d, "smooth point fragment shader"), nullptr;
        if (!(fv->point_fs = shader_upload(d, pm, GcnCgOpts{}))) return nullptr;
    }
    if (!d->aa_st && !(d->aa_st = gpu::make<P::State>())) return no(d, "out of memory"), nullptr;
    P::State& as = *d->aa_st;
    as = st;
    // sprites give the coverage variant its PointCoord, also without kPipeRsPointSprite (GL 2.1 smooth points)
    as.fs = reinterpret_cast<P::Shader*>(fv->point_fs), as.rs.flags = (as.rs.flags & ~abi::kPipeRsPointSmooth) | abi::kPipeRsPointSprite;
    return &as;
}

bool pipe_draw_supported_hook(FbDev* self, const P::State& st, const P::Draw& dr) {
    GcnDev* d = gcn_dev(self);
    if (!d->ring_ready) return no(d, "no command ring");
    if (!st.vs || !st.fs) return no(d, "program pair");
    if (aa_lines(st, dr)) {
        const P::State* as = aa_line_state(d, st, dr);
        return as && pipe_draw_supported_hook(self, *as, dr);
    }
    if (aa_points(st, dr)) {
        const P::State* as = aa_point_state(d, st);
        return as && pipe_draw_supported_hook(self, *as, dr);
    }
    if (dr.instances == 0u) return no(d, "no instances");
    bool prim_ok = false;
    (void)map_prim(dr.prim, &prim_ok);
    if (!prim_ok) return no(d, "primitive", pipe_ev(dr.prim));
    if (dr.indexed && st.ib.index_bytes != 1u && st.ib.index_bytes != 2u && st.ib.index_bytes != 4u)
        return no(d, "index size", st.ib.index_bytes);
    if (dr.indexed && st.ib.index_bytes == 1u && d->gen < GcnGen::kVi && dr.count * 2u > d->vb_pool_bytes / 4u)
        return no(d, "8-bit indices to widen", dr.count);
    if (st.ncolor > kPipeMaxTargets) return no(d, "colour targets", st.ncolor);

    for (uint32_t i = 0u; i < st.ncolor; ++i)
        if (st.color[i].valid() && !col_layered_ok(d, st.color[i]))
            return no(d, st.color[i].samples > 1u ? "multisampled colour target layout" : "layered colour target layout", i);
    if (st.zs.valid() && (st.zs.layers > 1u || st.zs.samples > 1u) && !zs_layered_ok(d, st.zs))
        return no(d, "layered depth target layout");
    if (const char* why = samples_refusal(d, st)) return no(d, why);
    bool logic_mixed = false;
    (void)logic_rop3(st, &logic_mixed);
    if (logic_mixed) return no(d, "logic op with targets it does not apply to");
    if (st.so.nbuf) { // VGT writes points, lines and triangles; strips decompose, the others are not captured
        if (!st.gs && !st.tes && (dr.prim == abi::PipePrim::kLineLoop || dr.prim >= abi::PipePrim::kQuads))
            return no(d, "stream output primitive", pipe_ev(dr.prim));
        for (uint32_t b = 0u; b < st.so.nbuf; ++b) {
            const P::StreamBuffer& sb = st.so.buf[b];
            if ((sb.mem.vram & 3u) || (sb.stride & 3u) || sb.mem.size >= 0x80000000u) return no(d, "stream output buffer", b);
            if (st.so.append && !so_appendable(d, sb.mem.vram)) return no(d, "stream output appended to nothing");
            for (uint32_t k = 0u; k < b; ++k) // one position slot each
                if (st.so.buf[k].mem.vram < sb.mem.vram + sb.mem.size && sb.mem.vram < st.so.buf[k].mem.vram + st.so.buf[k].mem.size)
                    return no(d, "stream output buffers overlapping", b);
        }
    }
    DrawShaders dsh;
    if (!draw_shaders(d, st, dr.prim, dsh)) return false;
    const GcnPipeShader* vs = dsh.vs;
    const abi::PipePrim rprim = dsh.tes ? tes_prim(*dsh.tes->tio) : dr.prim; // what the VS stage passes on
    for (uint32_t i = 0u; i < st.ncolor; ++i) {
        const P::Surface cs = col_linear(d, st.color[i]);
        if (cs.valid() && (!map_cb_fmt(cs.fmt).valid || map_cb_fmt(cs.fmt).internal))
            return no(d, "colour target format", pipe_ev(cs.fmt));
    }
    const GcnPipeShader* fs = fs_for_targets(d, gcn_sh(st.fs), st, rprim);
    if (!fs) return false;
    if (const char* why = raster_refusal(st, rprim, fs)) return no(d, why);
    if (dual_src(st)) { // the second colour takes MRT1, target 1's slot
        // a shader without colours draws nothing (CB_TARGET_MASK 0)
        if (fs->dual_src ? !(fs->mrt_mask & 2u) : (fs->mrt_mask & 1u) || fs->writes_color1)
            return no(d, "dual-source blending export");
        for (uint32_t i = 1u; i < st.ncolor; ++i)
            if (st.color[i].valid()) return no(d, "dual-source blending with several targets");
    }
    for (uint32_t i = 1u; i < st.ncolor; ++i)
        if (st.color[i].valid() && cb_blend(st.blend[i]).dual_source()) return no(d, "dual-source blending on target", i);
    // SPI_TMPRING_SIZE WAVESIZE: 13 bits of 1 KiB per wave
    auto too_big = [](const GcnPipeShader* sh) {
        return sh->uses_scratch && uint64_t{sh->scratch_lane_bytes} * 64u > 0x1FFFu * 1024u - 1024u;
    };
    const GcnPipeShader* const stages[6] = {dsh.vx, dsh.gs, vs, fs, dsh.ls, dsh.hs};
    for (const GcnPipeShader* sh : stages)
        if (sh && too_big(sh)) return no(d, "scratch space", sh->scratch_lane_bytes);
    TessLayout tl;
    if (dsh.hs && (!tess_layout(d, dsh.hs, st.patch_vertices, dsh.hs->uses_tess_primid || dsh.tes->uses_tess_primid, tl)))
        return no(d, "tessellation layout", st.patch_vertices);
    if ((st.rs.clip_mask & ~uint32_t(vs->clip_dist_mask)) != 0u) return no(d, "clip planes", st.rs.clip_mask);
    for (uint32_t i = 0u; i < st.ncolor; ++i) {
        const P::Surface cs = col_linear(d, st.color[i]);
        GcnTexLevel tl;
        if (!cs.valid()) continue;
        if (col_layout(cs) && !col_tiled_level(d, cs, tl)) return no(d, "colour target layout", i);
        if ((cs.mem.vram & 255u) != 0u) return no(d, "colour target alignment");
    }

    if (st.zs.valid() && (st.ds.depth_test || st.ds.depth_write || st.ds.stencil || zs_bounds(st))) {
        GcnZsLayout l;
        uint32_t val = FbDev::kPipeNoReasonVal;
        if (const char* why = zs_refusal(d, st.zs, l, val)) return no(d, why, val);
        if (st.ds.stencil && !l.stencil) return no(d, "stencil without a stencil plane", pipe_ev(st.zs.fmt));
    }

    for (uint32_t i = 0u; i < st.nattrib; ++i) {
        if (st.attrib[i].location >= 16u) return no(d, "vertex attribute location", st.attrib[i].location);
        if (!map_vtx_fmt(st.attrib[i].fmt).valid) return no(d, "vertex attribute format", pipe_ev(st.attrib[i].fmt));
        const uint32_t slot = st.attrib[i].slot;
        if (slot >= P::kMaxVertexBuffers) return no(d, "vertex buffer slot", slot);
    }

    return tex_stage_ok(d, st, 0u, dsh.vx) && tex_stage_ok(d, st, 1u, fs) && (!dsh.gs || tex_stage_ok(d, st, P::kStageGs, dsh.gs));
}

// Constant buffer V# table of a stage (kPipeMaxCbufs x 4 dwords)
uint64_t build_cbuf_table(GcnDev* d, const P::State& st, uint32_t stg, uint32_t mask) {
    if (mask == 0u) return 0u;
    volatile uint32_t* ctab = nullptr;
    const uint64_t ctab_mc = gcn_alloc_vb(d, kPipeMaxCbufs * 4u * 4u, &ctab);
    for (uint32_t i = 0u; i < kPipeMaxCbufs * 4u; ++i) ctab[i] = 0u;
    const uint8_t swz[4] = {4u, 5u, 6u, 7u};
    for (uint32_t b = 0u; b < kPipeMaxCbufs; ++b) {
        if (!((mask >> b) & 1u)) continue;
        const P::CBuf& cb = st.cb[stg][b];
        if (cb.bytes == 0u) continue;
        uint64_t mc = 0u;
        if (cb.cpu) {
            const uint32_t sz = (cb.bytes + 15u) & ~15u;
            volatile uint32_t* dst = nullptr;
            mc = gcn_alloc_vb(d, sz, &dst);
            auto* dst8 = reinterpret_cast<volatile uint8_t*>(dst);
            for (uint32_t i = 0u; i < cb.bytes; ++i) dst8[i] = cb.cpu[i];
            for (uint32_t i = cb.bytes; i < sz; ++i) dst8[i] = 0u;
        } else if (cb.mem.size > 0u) {
            mc = d->vram_mc_base + cb.mem.vram;
        }
        if (mc != 0u) {
            write_vsharp(ctab + b * 4u, mc, 0u, cb.bytes, kGcnBufFmt32_32_32_32, kGcnBufNumFloat, swz);
        }
    }
    return ctab_mc;
}

// Rows of the draw's target: the first colour target, else the depth target
uint32_t target_rows(const P::State& st) {
    for (uint32_t i = 0u; i < st.ncolor && i < kPipeMaxTargets; ++i)
        if (st.color[i].valid()) return st.color[i].height;
    return st.zs.valid() ? st.zs.height : 0u;
}

// Texture T# + sampler S# table of a stage (8 x 12 dwords)
// The scratch V# follows the units (swizzled, 4-byte elements, INDEX_STRIDE 64, ADD_TID as radeonsi/ACO;
// DATA_FORMAT is part of the stride with ADD_TID on GFX8 and stays 0)
// The FS stipple V# and rows follow: row r for target rows y % 32 == r, bit i for x % 32 == i
// Border colours (radeonsi si_translate_border_color): S# word 3 with TRANS_BLACK, OPAQUE_BLACK or OPAQUE_WHITE,
// else REGISTER with the colour's entry in the table, which grows by doubling up to the hardware's 4096 entries
bool wrap_border(abi::PipeWrap w, bool linear) {
    return w == abi::PipeWrap::kClampToBorder || (linear && w == abi::PipeWrap::kClamp);
}
uint32_t border_word(GcnDev* d, const P::Sampler& s, bool integer) {
    const bool lin = s.min == abi::PipeFilter::kLinear || s.mag == abi::PipeFilter::kLinear;
    if (!wrap_border(s.wrap[0], lin) && !wrap_border(s.wrap[1], lin) && !wrap_border(s.wrap[2], lin)) return 0u;
    constexpr uint32_t kOne = 0x3f800000u;
    GcnBorder b; // compared as bits, integers may look like any float
    static_assert(sizeof b.c == sizeof s.border);
    __builtin_memcpy(b.c, s.border, sizeof b.c);
    // integer formats and stencil: a preset's 1 would read as 1.0 or as integer 1, so only all zero is one
    if (!(b.c[0] | b.c[1] | b.c[2]) && (!b.c[3] || (b.c[3] == kOne && !integer))) return b.c[3] ? 1u << 30 : 0u;
    if (!integer && b.c[0] == kOne && b.c[1] == kOne && b.c[2] == kOne && b.c[3] == kOne) return 2u << 30;
    uint32_t i = 0u;
    while (i < d->bc.size() && __builtin_memcmp(d->bc[i].c, b.c, sizeof b.c)) ++i;
    if (i == d->bc.size()) {
        if (i >= kGcnMaxBorders || !d->base.vram_take) return 0u;
        if (i >= d->bc_cap) {
            const uint32_t cap = d->bc_cap ? d->bc_cap * 2u : 64u;
            uint64_t off = 0;
            if (!d->base.vram_take(&d->base, uint64_t{cap} * sizeof(GcnBorder), 256u, off)) return 0u;
            volatile uint32_t* t = reinterpret_cast<volatile uint32_t*>(d->base.pixels) + off / 4u;
            for (uint32_t e = 0u; e < i; ++e)
                for (uint32_t k = 0u; k < 4u; ++k) t[e * 4u + k] = abi::cpu_to_le32(d->bc[e].c[k]);
            if (d->bc_cap) { // draws in flight read the old table
                if (d->ring_ready) gcn_wait_idle(&d->base);
                if (d->base.vram_give) d->base.vram_give(&d->base, d->bc_off, uint64_t{d->bc_cap} * sizeof(GcnBorder));
            }
            d->bc_off = off, d->bc_cap = cap;
        }
        if (!d->bc.push(b)) return 0u;
        volatile uint32_t* t = reinterpret_cast<volatile uint32_t*>(d->base.pixels) + d->bc_off / 4u + i * 4u;
        for (uint32_t k = 0u; k < 4u; ++k) t[k] = abi::cpu_to_le32(b.c[k]);
    }
    return 3u << 30 | i;
}
// TA_BC_BASE_ADDR of draws, TA_CS_BC_BASE_ADDR of dispatches once a table exists

uint64_t build_tex_table(GcnDev* d, const P::State& st, uint32_t stg, uint32_t mask, bool scratch, bool stipple,
                         uint32_t sbuf_mask, uint64_t img_mc) {
    if (mask == 0u && !scratch && !stipple && sbuf_mask == 0u && img_mc == 0u) return 0u;
    volatile uint32_t* ttab = nullptr;
    const uint64_t ttab_mc = gcn_alloc_vb(d, kGcnTexTableDw * 4u, &ttab);
    for (uint32_t i = 0u; i < kGcnTexTableDw; ++i) ttab[i] = 0u;
    if (stipple) { // ABI rows count from the bottom with kPipeRsFragCoordLowerLeft, bit 31 first
        const bool ll = st.rs.flags & abi::kPipeRsFragCoordLowerLeft;
        const uint32_t h = target_rows(st);
        for (uint32_t r = 0u; r < 32u; ++r) {
            const uint32_t w = st.rs.poly_stipple[(ll ? h - 1u - r : r) & 31u];
            uint32_t rev = 0u;
            for (uint32_t b = 0u; b < 32u; ++b) rev |= (w >> (31u - b) & 1u) << b;
            ttab[kGcnStippleRowsDw + r] = abi::cpu_to_le32(rev);
        }
        const uint8_t swz[4] = {4u, 0u, 0u, 0u};
        write_vsharp(ttab + kGcnStippleDescDw, ttab_mc + kGcnStippleRowsDw * 4u, 0u, 32u * 4u, kGcnBufFmt32,
                     kGcnBufNumUint, swz);
    }
    // Storage buffers of a graphics stage: a table of raw dword V#s clamped to the bound ranges, up to the highest used
    if (sbuf_mask) {
        const uint32_t nb = 32u - static_cast<uint32_t>(__builtin_clz(sbuf_mask));
        volatile uint32_t* sv = nullptr;
        const uint64_t sv_mc = gcn_alloc_vb(d, nb * 16u, &sv);
        for (uint32_t b = 0u; b < nb; ++b) {
            const P::Mem& m = st.gfx_sbuf[stg][b];
            for (uint32_t k = 0u; k < 4u; ++k) sv[b * 4u + k] = 0u;
            if (!((sbuf_mask >> b) & 1u) || m.size == 0u) continue;
            const uint8_t swz[4] = {4u, 5u, 6u, 7u};
            const uint32_t n = static_cast<uint32_t>(m.size > 0xFFFFFFFCu ? 0xFFFFFFFCu : m.size & ~uint64_t{3});
            write_vsharp(sv + b * 4u, d->vram_mc_base + m.vram, 0u, n, kGcnBufFmt32, kGcnBufNumFloat, swz);
        }
        ttab[kGcnGfxSbufPtrDw] = abi::cpu_to_le32(static_cast<uint32_t>(sv_mc));
        ttab[kGcnGfxSbufPtrDw + 1u] = abi::cpu_to_le32(static_cast<uint32_t>(sv_mc >> 32));
    }
    ttab[kGcnGfxImgPtrDw] = abi::cpu_to_le32(static_cast<uint32_t>(img_mc));
    ttab[kGcnGfxImgPtrDw + 1u] = abi::cpu_to_le32(static_cast<uint32_t>(img_mc >> 32));
    if (scratch) {
        const uint64_t va = d->vram_mc_base + d->scratch_off;
        volatile uint32_t* v = ttab + kGcnScratchDescDw;
        v[0] = abi::cpu_to_le32(static_cast<uint32_t>(va));
        v[1] = abi::cpu_to_le32(static_cast<uint32_t>(va >> 32) | 1u << 31); // SWIZZLE_ENABLE
        v[2] = abi::cpu_to_le32(0xFFFFFFFFu);
        const uint32_t fmt = d->gen == GcnGen::kVi ? 0u : (kGcnBufNumFloat << 12) | (kGcnBufFmt32 << 15);
        v[3] = abi::cpu_to_le32(fmt | 1u << 19 | 3u << 21 | 1u << 23); // ELEMENT_SIZE 4, INDEX_STRIDE 64, ADD_TID
    }
    for (uint32_t u = 0u; u < kPipeMaxUnits; ++u) {
        if (!((mask >> u) & 1u)) continue;
        const P::TexBinding& tb = st.tex[stg][u];
        if (!tb.bound() || tb.tex.width == 0u || tb.tex.height == 0u) continue;
        if (tb.tex.target == abi::PipeTexTarget::kBuffer) { // V# of typed loads by element index
            const VtxFmtDesc bf = map_img_fmt(tb.tex.fmt);
            uint8_t swz[4];
            for (uint32_t k = 0u; k < 4u; ++k) swz[k] = compose_swz(bf.swz, tb.tex.swizzle[k]);
            write_vsharp(ttab + gcn_tex_dw(u), d->vram_mc_base + tb.tex.mem.vram, P::fmt_info(tb.tex.fmt).bytes,
                         tb.tex.width, bf.data_fmt, bf.num_fmt, swz);
            continue;
        }
        // stencil views sample the STENCIL_8 plane as 8-bit uint, at the depth's pitch and tile mode as the DB keeps it
        const bool zs_plane = (tb.tex.driver_zs || tb.tex.driver_layout) && P::fmt_has_stencil(tb.tex.fmt);
        const ImgFmtDesc tf = map_tex_fmt(tb.tex.stencil ? P::PipeFmt::kR8Uint
                                          : zs_plane && tb.tex.fmt == P::PipeFmt::kZ32FloatS8X24Uint ? P::PipeFmt::kZ32Float
                                                                                                    : tb.tex.fmt);
        if (!tf.valid) continue;

        const uint32_t depth = tb.tex.depth > 0u ? tb.tex.depth : 1u; // 3D slices or stored layers
        // Linear rows of elements (texels, or 4x4 blocks), the T# PITCH in texels
        const uint32_t blk = tex_blk(tb.tex.fmt), ew = (tb.tex.width + blk - 1u) / blk;
        const uint32_t eh = (tb.tex.height + blk - 1u) / blk;
        const uint32_t src_stride = tb.tex.pitch ? tb.tex.pitch : ew * tf.bpp;
        uint32_t pitch_px = src_stride / tf.bpp;
        uint64_t tex_mc = d->vram_mc_base + tb.tex.mem.vram;
        // DB layout: tile index 0, pitch in 8x8 tiles (Mesa ac_tile_mode_index). Depth textures the shaders
        // sample (pitch 0) take level 0 of their layout and the mip chain the texture unit pow2-pads
        MsView mv;
        const bool ms = tb.tex.samples > 1u && ms_tex_view(d, tb.tex, mv); // checked by tex_stage_ok
        const bool zs_chain = !ms && tb.tex.driver_layout && P::fmt_info(tb.tex.fmt).kind == P::kDepth;
        const bool db_tiled = tb.tex.driver_zs || zs_chain;
        // Colour chains: level 0 and its pitch, the texture unit finds the other levels (POW2_PAD)
        GcnTexLevel cl;
        const bool col_drv = !ms && tb.tex.driver_layout && !zs_chain && col_chain_level0(d, tb.tex, cl);
        const bool chain = zs_chain || col_drv;
        uint32_t base_lvl = 0u, last_lvl = 0u;
        if (col_drv) pitch_px = cl.base_pitch_px, tex_mc += cl.off;
        if (chain) {
            last_lvl = tb.tex.max_level < tb.tex.levels - 1u ? tb.tex.max_level : tb.tex.levels - 1u;
            base_lvl = tb.tex.base_level < last_lvl ? tb.tex.base_level : last_lvl;
        }
        GcnZsLayout zl;
        if (db_tiled && !tb.tex.pitch &&
            (zs_chain ? gcn_zs_level(tb.tex.fmt, tb.tex.width, tb.tex.height, tb.tex.levels, 0u, zl, depth)
                      : gcn_zs_layout(tb.tex.fmt, tb.tex.width, tb.tex.height, 0u, zl))) {
            pitch_px = zl.pitch_px;
            if (tb.tex.stencil) tex_mc += zl.s_off;
        }
        if (db_tiled) pitch_px = (pitch_px + 7u) & ~7u;
        // LINEAR_GENERAL needs its row pitch and a 256-byte base alignment
        const uint32_t align_px = lin_pitch_align(tf.bpp);
        if (ms) tex_mc = mv.mc, pitch_px = mv.pitch, last_lvl = static_cast<uint32_t>(__builtin_ctz(tb.tex.samples));
        if (!ms && !db_tiled && !col_drv && ((pitch_px & (align_px - 1u)) != 0u || (tb.tex.mem.vram & 255u) != 0u)) {
            const uint32_t apitch = (ew + align_px - 1u) & ~(align_px - 1u);
            const uint32_t total_rows = eh * depth;
            const uint32_t need = apitch * total_rows * tf.bpp;
            const uint32_t row_bytes = ew * tf.bpp;
            const volatile uint8_t* src8 =
                total_rows ? gcn_mem_cpu(d, tb.tex.mem.vram, uint64_t{src_stride} * (total_rows - 1u) + row_bytes) : nullptr;
            if (need <= (d->vb_pool_bytes >> 2) && src8) {
                d->vb_write_off = (d->vb_write_off + 255u) & ~255u;
                volatile uint32_t* scratch = nullptr;
                tex_mc = gcn_alloc_vb(d, need, &scratch);
                const uint32_t dst_stride = apitch * tf.bpp;
                // Copied in ring order after the draws and blits that may still write the texels: CP DMA rows, or
                // the CPU once the GPU is idle
                gcn_pipe_flush_rt(d);
                const uint64_t src_mc = d->vram_mc_base + tb.tex.mem.vram;
                bool dma = !((row_bytes | src_stride | src_mc) & 3u);
                for (uint32_t y = 0u; dma && y < total_rows; ++y)
                    dma = gcn_emit_dma_copy(d, tex_mc + uint64_t{y} * dst_stride, src_mc + uint64_t{y} * src_stride, row_bytes);
                if (!dma) {
                    gcn_wait_idle(&d->base);
                    auto* dst8 = reinterpret_cast<volatile uint8_t*>(scratch);
                    for (uint32_t y = 0u; y < total_rows; ++y)
                        for (uint32_t x = 0u; x < row_bytes; ++x) dst8[size_t{y} * dst_stride + x] = src8[size_t{y} * src_stride + x];
                }
                pitch_px = apitch;
            }
        }

        const uint8_t s0 = compose_swz(tf.swz, tb.tex.swizzle[0]);
        const uint8_t s1 = compose_swz(tf.swz, tb.tex.swizzle[1]);
        const uint8_t s2 = compose_swz(tf.swz, tb.tex.swizzle[2]);
        const uint8_t s3 = compose_swz(tf.swz, tb.tex.swizzle[3]);
        const uint32_t hw_type = img_type(tb.tex);
        // Arrays: DEPTH counts the stored layers (cubes for TYPE CUBE), BASE_ARRAY..LAST_ARRAY the view's
        // (si_make_texture_descriptor; cube views keep LAST_ARRAY = BASE_ARRAY)
        const bool is3d = hw_type == kGcnImgType3D, cube = hw_type == kGcnImgTypeCube;
        const uint32_t first = is3d ? 0u : tb.tex.first_layer;
        const uint32_t last = is3d || tb.tex.target == abi::PipeTexTarget::kCube ? first
                              : first + P::view_layers(tb.tex) - 1u;
        const uint32_t t_depth = cube ? (depth / 6u ? depth / 6u : 1u) : depth;

        volatile uint32_t* t = ttab + gcn_tex_dw(u);
        const uint64_t base256 = tex_mc >> 8;
        // debug (set tex_nobc 1): compressed textures sample their blocks as 32-bit channels
        const bool nobc = d->dbg_nobc && P::fmt_info(tb.tex.fmt).compressed;
        const uint32_t t_fmt = !nobc ? tf.data_fmt : P::fmt_info(tb.tex.fmt).bytes == 8u ? kGcnImgFmt32_32
                                                                                          : kGcnImgFmt32_32_32_32;
        const uint32_t t_w = nobc ? (tb.tex.width + 3u) / 4u : tb.tex.width;
        const uint32_t t_h = nobc ? (tb.tex.height + 3u) / 4u : tb.tex.height;
        t[0] = abi::cpu_to_le32(static_cast<uint32_t>(base256 & 0xFFFFFFFFu));
        t[1] = abi::cpu_to_le32(static_cast<uint32_t>((base256 >> 32) & 0xFFu) |
                                ((t_fmt & 0x3Fu) << 20) |
                                ((nobc ? kGcnImgNumUint : tf.num_fmt & 0xFu) << 26));
        t[2] = abi::cpu_to_le32(((t_w - 1u) & 0x3FFFu) | (((t_h - 1u) & 0x3FFFu) << 14) |
                                4u << 28); // PERF_MOD 4, radeonsi's value
        t[3] = abi::cpu_to_le32(static_cast<uint32_t>(s0) |
                                (static_cast<uint32_t>(s1) << 3) |
                                (static_cast<uint32_t>(s2) << 6) |
                                (static_cast<uint32_t>(s3) << 9) | (base_lvl << 12) | (last_lvl << 16) |
                                // TILING_INDEX: 2D for multisampled, 1D depth for DB layouts, level 0's of colour chains
                                // (compressed 2D or 1D thin, else LINEAR_ALIGNED), else LINEAR_GENERAL; LAST_LEVEL
                                // log2 samples for multisampled
                                ((ms ? mv.tile : db_tiled ? kGcnDbTileModeIndex : col_drv ? cl.tile_index
                                  : kGcnTileLinearGeneral) << 20) |
                                ((chain && tb.tex.levels > 1u ? 1u : 0u) << 25) | // POW2_PAD: stored mip chains
                                (hw_type << 28));  // TYPE: SQ_RSRC_IMG_*
        t[4] = abi::cpu_to_le32(((t_depth - 1u) & 0x1FFFu) | (((pitch_px * (nobc ? 1u : blk) - 1u) & 0x3FFFu) << 13));
        t[5] = abi::cpu_to_le32((first & 0x1FFFu) | ((last & 0x1FFFu) << 13)); // BASE_ARRAY, LAST_ARRAY
        t[6] = 0u;
        t[7] = 0u;

        // Sampler S# (4 dwords)
        volatile uint32_t* sm = t + 8u;
        const uint32_t cl_x = map_wrap(tb.samp.wrap[0]);
        const uint32_t cl_y = map_wrap(tb.samp.wrap[1]);
        const uint32_t cl_z = map_wrap(tb.samp.wrap[2]);
        // anisotropy as radeonsi: ratio log2 (1x..16x), ANISO_POINT / ANISO_BILINEAR filters, PERF_MIP ratio + 6
        const uint32_t an = tb.samp.max_aniso;
        const uint32_t ratio = an < 2u ? 0u : an < 4u ? 1u : an < 8u ? 2u : an < 16u ? 3u : 4u;
        const uint32_t aniso_f = an > 1u ? 2u : 0u;
        const uint32_t mag_f = ((tb.samp.mag == abi::PipeFilter::kLinear) ? 1u : 0u) | aniso_f;
        const uint32_t min_f = ((tb.samp.min == abi::PipeFilter::kLinear) ? 1u : 0u) | aniso_f;
        const uint32_t cmp_f = (tb.samp.compare != abi::kPipeNone)
                                   ? map_cmp(static_cast<abi::PipeCompare>(tb.samp.compare)) : 0u;
        sm[0] = abi::cpu_to_le32(cl_x | (cl_y << 3) | (cl_z << 6) | (cmp_f << 12) | // DEPTH_COMPARE_FUNC
                                 (tb.samp.unnormalized ? (1u << 15) : 0u) |        // FORCE_UNNORMALIZED
                                 (tb.samp.cube_faces ? (1u << 28) : 0u) |          // DISABLE_CUBE_WRAP
                                 ratio << 9 | (ratio >> 1) << 16 | ratio << 21);   // MAX_ANISO_RATIO, THRESHOLD, BIAS
        // LOD clamp (u4.8) and MIP_FILTER (NONE / POINT / LINEAR) for mip chains; others sample level 0
        auto lod8 = [](float v) { return v > 0.0f ? (v < 15.0f ? static_cast<uint32_t>(v * 256.0f) : 15u << 8) : 0u; };
        const uint32_t mip_f = !last_lvl || tb.samp.mip == abi::PipeMipFilter::kNone ? 0u
                               : tb.samp.mip == abi::PipeMipFilter::kNearest       ? 1u : 2u;
        sm[1] = abi::cpu_to_le32((last_lvl ? lod8(tb.samp.min_lod) | (lod8(tb.samp.max_lod) << 12) : 0u) |
                                 (ratio ? (ratio + 6u) << 24 : 0u)); // PERF_MIP
        // LOD_BIAS s5.8 within [-16, 16] (as radeonsi on GFX6-8)
        const float lb = tb.samp.lod_bias;
        const float bias = !(lb > -16.0f) ? (lb == lb ? -16.0f : 0.0f) : lb > 16.0f ? 16.0f : lb;
        const uint32_t bias8 = static_cast<uint32_t>(static_cast<int32_t>(bias * 256.0f)) & 0x3FFFu;
        // GFX8 ANISO_OVERRIDE: single-level textures filter without anisotropy (radeonsi's default)
        sm[2] = abi::cpu_to_le32(bias8 | (mag_f << 20) | (min_f << 22) | (mip_f << 26) |
                                 (d->gen == GcnGen::kVi ? 1u << 31 : 0u));
        sm[3] = abi::cpu_to_le32(border_word(d, tb.samp, P::fmt_is_integer(tb.tex.fmt) || tb.tex.stencil));
    }
    if (stg == 1u) for (uint32_t i = 0u; i < 24u; ++i) d->dbg_tex[i] = ttab[i]; // T# and S# of units 0, 1 for ctl
    return ttab_mc;
}

// Stream output around a draw (radeonsi si_emit_streamout_begin / _end for GFX6-8): the VGT's offsets start at
// each range or, appending, after the last vertex written there, and are stored after the draw
constexpr uint32_t kSoDwords = 2u * 12u + 2u * 4u + abi::kPipeMaxStreamBuffers * 19u; // 2 flushes, configs, buffers
constexpr uint32_t kGsDwords = 160u; // ring sizes, ES and GS programs, VGT geometry state and its reset
constexpr uint32_t kTessDwords = 96u; // ring registers, LS and HS programs, VGT tessellation state
template <typename Emit>
void so_flush(GcnDev* d, Emit&& emit) {
    if (d->gen == GcnGen::kSi) pm4_set_config_reg(emit, kCfgCpStrmoutCntlSi, 0u);
    else pm4_set_uconfig_reg(emit, kUcCpStrmoutCntl, 0u);
    emit(pm4_type3(kPm4EventWrite, 1u));
    emit(kEventSoVgtStreamoutFlush);
    pm4_wait_reg_mem(emit, 3u /*EQUAL, register*/, (d->gen == GcnGen::kSi ? kCfgCpStrmoutCntlSi : kUcCpStrmoutCntl) >> 2,
                     0u, 1u, 1u, 4u); // OFFSET_UPDATE_DONE
}
template <typename Emit>
void so_begin(GcnDev* d, const P::State& st, const uint64_t* pos, Emit&& emit) {
    so_flush(d, emit);
    uint32_t cfg[2] = {0xFu, 0u}; // STREAMOUT_0..3_EN, RAST_STREAM 0; STREAM_n_BUFFER_EN of the buffers' streams
    for (uint32_t b = 0u; b < st.so.nbuf; ++b) cfg[1] |= 1u << (st.so.buf[b].stream * 4u + b);
    pm4_set_context_reg_seq(emit, kCtxVgtStrmoutConfig, cfg, 2u);
    for (uint32_t b = 0u; b < st.so.nbuf; ++b) {
        const P::StreamBuffer& sb = st.so.buf[b];
        const uint32_t sz[2] = {static_cast<uint32_t>(sb.mem.size >> 2), sb.stride >> 2}; // dwords
        pm4_set_context_reg_seq(emit, kCtxVgtStrmoutBufferSize0 + b * 16u, sz, 2u);
        const uint64_t mc = d->vram_mc_base + pos[b];
        emit(pm4_type3(kPm4StrmoutBufferUpdate, 5u));
        if (st.so.append) {
            emit(b << 8 | 1u << 7 | 2u << 1); // SELECT_BUFFER, DATA_TYPE bytes, OFFSET_FROM_MEM
            emit(0u), emit(0u);
            emit(static_cast<uint32_t>(mc)), emit(static_cast<uint32_t>(mc >> 32));
        } else {
            emit(b << 8 | 1u << 7); // OFFSET_FROM_PACKET: the start
            emit(0u), emit(0u), emit(0u), emit(0u);
        }
    }
}
template <typename Emit>
void so_end(GcnDev* d, const P::State& st, const uint64_t* pos, Emit&& emit) {
    so_flush(d, emit);
    for (uint32_t b = 0u; b < st.so.nbuf; ++b) {
        const uint64_t mc = d->vram_mc_base + pos[b];
        emit(pm4_type3(kPm4StrmoutBufferUpdate, 5u));
        emit(b << 8 | 1u << 7 | 3u << 1 | 1u); // OFFSET_NONE, STORE_BUFFER_FILLED_SIZE
        emit(static_cast<uint32_t>(mc)), emit(static_cast<uint32_t>(mc >> 32));
        emit(0u), emit(0u);
        pm4_set_context_reg(emit, kCtxVgtStrmoutBufferSize0 + b * 16u, 0u);
    }
    const uint32_t cfg[2] = {0u, 0u};
    pm4_set_context_reg_seq(emit, kCtxVgtStrmoutConfig, cfg, 2u);
}

// Some colour or depth target has layers for the geometry shader to select
bool layered_targets(const P::State& st) {
    for (uint32_t i = 0u; i < st.ncolor; ++i)
        if (st.color[i].valid() && st.color[i].layers > 1u) return true;
    return st.zs.valid() && st.zs.layers > 1u;
}

// SPI_SHADER_PGM_* of a stage at lo: address, RSRC1 (VGPR and SGPR granules, FLOAT_MODE, DX10_CLAMP, extra
// bits), RSRC2
template <typename Emit>
void stage_program(GcnDev* d, uint32_t lo, const GcnPipeShader* sh, uint32_t rsrc1, uint32_t rsrc2, Emit&& emit) {
    const uint64_t mc = (d->vram_mc_base + sh->code_off) >> 8;
    const uint32_t vg = sh->num_vgprs ? (sh->num_vgprs - 1u) >> 2 : 0u, sg = sh->num_sgprs ? (sh->num_sgprs - 1u) >> 3 : 0u;
    const uint32_t pgm[4] = {static_cast<uint32_t>(mc), static_cast<uint32_t>(mc >> 32),
                             (vg & 0x3Fu) | (sg & 0xFu) << 6 | 0xC0u << 12 | 1u << 21 | rsrc1, rsrc2};
    pm4_set_sh_reg_seq(emit, lo, pgm, 4u);
}

// The legacy geometry pipeline (radeonsi GFX6-8): ES into the ESGS ring, GS from it into the GSVS ring, the copy
// shader in the VS stage; ring sizes change only after VS_PARTIAL_FLUSH and VGT_FLUSH
template <typename Emit>
void gs_program(GcnDev* d, const GcnPipeShader* es, const GcnPipeShader* gs, const uint32_t* es_ud, uint64_t gstab_mc,
                uint64_t gs_cb_mc, uint64_t gs_tex_mc, Emit&& emit, bool tess = false) {
    if (d->gs_rings_dirty) {
        emit(pm4_type3(kPm4EventWrite, 1u));
        emit(kEventVsPartialFlush | 4u << 8);
        emit(pm4_type3(kPm4EventWrite, 1u));
        emit(kEventVgtFlush);
        for (uint32_t i = 0u; i < 2u; ++i) { // ESGS, GSVS in 256-byte units
            const uint32_t sz = (i ? d->gsvs_bytes : d->esgs_bytes) >> 8;
            if (d->gen == GcnGen::kSi) pm4_set_config_reg(emit, kCfgVgtEsgsRingSizeSi + i * 4u, sz);
            else pm4_set_uconfig_reg(emit, kUcVgtEsgsRingSize + i * 4u, sz);
        }
        d->gs_rings_dirty = false;
    }
    // ES: VGPR_COMP_CNT 3 for INSTANCE_ID, USER_SGPR as the VS; the TES: u, v, rel patch (and the patch id),
    // OC_LDS_EN; GS: the GS table, its constants and textures
    const uint32_t eu = tess ? kGcnTesUserSgprs : kGcnVsUserSgprs;
    stage_program(d, kShSpiPgmLoEs, es, tess ? (es->tes_primid ? 3u : 2u) << 24 : es->uses_instance_id ? 3u << 24 : 0u,
                  eu << 1 | (es->uses_scratch ? 1u : 0u) | (tess ? 1u << 7 : 0u), emit);
    pm4_set_sh_reg_seq(emit, kShSpiUserDataEs0, es_ud, eu);
    stage_program(d, kShSpiPgmLoGs, gs, 0u, kGcnGsUserSgprs << 1 | (gs->uses_scratch ? 1u : 0u), emit);
    const uint32_t gs_ud[kGcnGsUserSgprs] = {
        static_cast<uint32_t>(gstab_mc), static_cast<uint32_t>(gstab_mc >> 32),
        static_cast<uint32_t>(gs_cb_mc), static_cast<uint32_t>(gs_cb_mc >> 32),
        static_cast<uint32_t>(gs_tex_mc), static_cast<uint32_t>(gs_tex_mc >> 32), 0u,
    };
    pm4_set_sh_reg_seq(emit, kShSpiUserDataGs0, gs_ud, kGcnGsUserSgprs);
    if (d->gen != GcnGen::kSi) { // CU_EN, WAVE_LIMIT as VS and PS
        pm4_set_sh_reg(emit, kShSpiPgmRsrc3Es, 0x003FFFFFu);
        pm4_set_sh_reg(emit, kShSpiPgmRsrc3Gs, 0x003FFFFFu);
    }

    const GcnGsInfo& gi = *gs->gsi;
    const uint32_t mv = gs->gs_max_vert, item = uint32_t{gs->gsvs_comps} * mv; // dwords per GS lane and stream
    // ES_EN REAL (tessellation: DS, after LS_EN, HS_EN and DYNAMIC_HS), GS_EN, VS_EN COPY_SHADER
    pm4_set_context_reg(emit, kCtxVgtShaderStagesEn,
                        (tess ? 1u | 1u << 2 | 1u << 3 | 1u << 8 : 2u << 3) | 1u << 5 | 2u << 6);
    // SCENARIO_G, CUT_MODE by the vertex count, ES_WRITE_OPTIMIZE and GS_WRITE_OPTIMIZE
    const uint32_t cut = mv <= 128u ? 3u : mv <= 256u ? 2u : mv <= 512u ? 1u : 0u;
    pm4_set_context_reg(emit, kCtxVgtGsMode, 3u | cut << 4 | 1u << 19 | 1u << 20);
    const uint32_t per[3] = {128u, 64u, 2u}; // GS_PER_ES, ES_PER_GS, GS_PER_VS
    pm4_set_context_reg_seq(emit, kCtxVgtGsPerEs, per, 3u);
    // the streams' regions of a GS lane, each with all outputs (radeonsi si_shader_gs)
    const uint32_t ns = gs->gs_streams;
    const uint32_t offs[3] = {item, item * (ns < 2u ? ns : 2u), item * (ns < 3u ? ns : 3u)};
    pm4_set_context_reg_seq(emit, kCtxVgtGsvsRingOffset1, offs, 3u);
    pm4_set_context_reg(emit, kCtxVgtGsOutPrimType,
                        gi.out_prim == S::GsPrim::kPoints ? 0u : gi.out_prim == S::GsPrim::kLines ? 1u : 2u);
    pm4_set_context_reg(emit, kCtxVgtEsgsRingItemsize, uint32_t{gs->esgs_slots} * 4u);
    pm4_set_context_reg(emit, kCtxVgtGsvsRingItemsize, item * ns);
    pm4_set_context_reg(emit, kCtxVgtGsMaxVertOut, mv);
    const uint32_t vitem[4] = {gs->gsvs_comps, ns >= 2u ? gs->gsvs_comps : 0u, ns >= 3u ? gs->gsvs_comps : 0u,
                               ns >= 4u ? gs->gsvs_comps : 0u};
    pm4_set_context_reg_seq(emit, kCtxVgtGsVertItemsize, vitem, 4u);
    const uint32_t inv = gi.invocations ? gi.invocations : 1u;
    pm4_set_context_reg(emit, kCtxVgtGsInstanceCnt, 1u | (inv < 127u ? inv : 127u) << 2);
}
// Tessellation (radeonsi GFX6-8): the rings, the LS with its LDS allocation and the HS, VGT_LS_HS_CONFIG and
// VGT_TF_PARAM of the TES; the stage enables follow the VS stage (or gs_program)
template <typename Emit>
void tess_program(GcnDev* d, const GcnPipeShader* ls, const GcnPipeShader* hs, const GcnTessIo& tes, const TessLayout& tl,
                  const uint32_t* ls_ud, const uint32_t* hs_ud, Emit&& emit) {
    if (d->tess_rings_dirty) {
        emit(pm4_type3(kPm4EventWrite, 1u));
        emit(kEventVsPartialFlush | 4u << 8);
        emit(pm4_type3(kPm4EventWrite, 1u));
        emit(kEventVgtFlush);
        // OFFCHIP_BUFFERING: workgroups (GFX8: minus 1), OFFCHIP_GRANULARITY 8K dwords (Hawaii 4K); TF ring dwords
        const uint32_t param = (d->hs_offchip_wg - (d->gen == GcnGen::kVi ? 1u : 0u)) | (gcn_hawaii(d) ? 1u << 9 : 0u);
        const uint64_t tf = d->vram_mc_base + d->tess_off + d->tess_bytes;
        if (d->gen == GcnGen::kSi) {
            pm4_set_config_reg(emit, kCfgVgtTfRingSizeSi, d->tf_bytes / 4u);
            pm4_set_config_reg(emit, kCfgVgtTfMemoryBaseSi, static_cast<uint32_t>(tf >> 8));
            pm4_set_config_reg(emit, kCfgVgtHsOffchipParamSi, param);
        } else {
            pm4_set_uconfig_reg(emit, kUcVgtTfRingSize, d->tf_bytes / 4u);
            pm4_set_uconfig_reg(emit, kUcVgtTfRingSize + 4u, param);
            pm4_set_uconfig_reg(emit, kUcVgtTfRingSize + 8u, static_cast<uint32_t>(tf >> 8));
        }
        d->tess_rings_dirty = false;
    }
    // LS: VGPR_COMP_CNT 1 for RelAutoIndex, 2 with INSTANCE_ID; LDS_SIZE in 256 (GFX6) or 512 byte granules. CIK
    // but Hawaii takes RSRC2_LS only when written twice with another LS register between (radeonsi)
    const uint32_t gran = d->gen == GcnGen::kSi ? 256u : 512u;
    const uint32_t rsrc2_ls = kGcnVsUserSgprs << 1 | (ls->uses_scratch ? 1u : 0u) | ((tl.lds + gran - 1u) / gran) << 7;
    if (d->gen == GcnGen::kCik && !gcn_hawaii(d)) pm4_set_sh_reg(emit, kShSpiPgmRsrc2Ls, rsrc2_ls);
    stage_program(d, kShSpiPgmLoLs, ls, (ls->uses_instance_id ? 2u : 1u) << 24, rsrc2_ls, emit);
    pm4_set_sh_reg_seq(emit, kShSpiUserDataLs0, ls_ud, kGcnVsUserSgprs);
    // HS: OC_LDS_EN, the layout user SGPRs
    stage_program(d, kShSpiPgmLoHs, hs, 0u, kGcnHsUserSgprs << 1 | (hs->uses_scratch ? 1u : 0u) | 1u << 7, emit);
    pm4_set_sh_reg_seq(emit, kShSpiUserDataHs0, hs_ud, kGcnHsUserSgprs);
    if (d->gen != GcnGen::kSi) { // CU_EN, WAVE_LIMIT as the other stages
        pm4_set_sh_reg(emit, kShSpiPgmRsrc3Ls, 0x003FFFFFu);
        pm4_set_sh_reg(emit, kShSpiPgmRsrc3Hs, 0x3Fu);
    }
    // NUM_PATCHES, HS_NUM_INPUT_CP, HS_NUM_OUTPUT_CP; SET_CONTEXT_REG index 2 from CIK on (radeonsi)
    const uint32_t cfg = tl.patches | tl.hs[5] << 8 | uint32_t{hs->hs_out_cp} << 14;
    emit(pm4_type3(kPm4SetContextReg, 2u));
    emit(((kCtxVgtLsHsConfig - kPm4ContextRegBase) >> 2) | (d->gen != GcnGen::kSi ? 2u << 28 : 0u));
    emit(cfg);
    // TYPE, PARTITIONING, TOPOLOGY (GL's counter-clockwise triangles are the VGT's clockwise ones, as v points down
    // there), DISTRIBUTION_MODE on GFX8 parts of several SEs: DONUTS on Tonga, TRAPEZOIDS on Fiji and Polaris
    const uint32_t type = tes.domain == S::Domain::kIsolines ? 0u : tes.domain == S::Domain::kTriangles ? 1u : 2u;
    const uint32_t part = tes.spacing == S::Spacing::kFractionalOdd ? 2u : tes.spacing == S::Spacing::kFractionalEven ? 3u : 0u;
    const uint32_t topo = tes.points ? 0u : tes.domain == S::Domain::kIsolines ? 1u : tes.ccw ? 2u : 3u;
    uint32_t dist = 0u;
    if (distributed_tess(d)) dist = dev_in(d, 0x6920u, 0x693Fu) ? 2u : 3u;
    pm4_set_context_reg(emit, kCtxVgtTfParam, type | part << 2 | topo << 5 | dist << 17);
    const uint32_t lv[2] = {0x42800000u, 0u}; // 64.0, 0.0
    pm4_set_context_reg_seq(emit, kCtxVgtHosMaxTessLevel, lv, 2u);
}

template <typename Emit>
void gs_reset(Emit&& emit) {
    pm4_set_context_reg(emit, kCtxVgtShaderStagesEn, 0u);
    pm4_set_context_reg(emit, kCtxVgtGsMode, 0u);
    pm4_set_context_reg(emit, kCtxVgtGsInstanceCnt, 0u);
}

// The draw's bottom-of-pipe fence, and its VRAM ranges for CPU writes without ring_write: what it reads, and its
// targets (written). Draws that store, stream out or count stay untracked; clean: no untracked work before it.
// Bytes of vertex buffer slot b that draw dr reads, from the start of its mem (bound offset): vertices or instances
// the draw uses times the stride, plus the attributes' extent; the whole bound size where the range is unknown
void vb_read_range(const P::State& st, const P::Draw& dr, uint32_t b, uint64_t& lo, uint64_t& hi) {
    const P::VertexBuffer& vb = st.vb[b];
    uint64_t ext = 0u;
    for (uint32_t i = 0u; i < st.nattrib; ++i)
        if (st.attrib[i].slot == b) {
            const uint64_t e = uint64_t{st.attrib[i].offset} + P::fmt_info(st.attrib[i].fmt).bytes;
            ext = e > ext ? e : ext;
        }
    lo = 0u, hi = vb.mem.size;
    int64_t first = 0, last = -1; // element indices read
    if (vb.divisor) {
        first = dr.base_instance, last = first + (dr.instances + vb.divisor - 1u) / vb.divisor - 1;
    } else if (!dr.indexed) {
        first = dr.first, last = first + int64_t{dr.count} - 1;
    } else if (dr.max_index != 0xffffffffu && dr.min_index <= dr.max_index) {
        first = int64_t{dr.base_vertex} + dr.min_index, last = int64_t{dr.base_vertex} + dr.max_index;
    } else {
        return;
    }
    if (first < 0 || last < first || !ext) return;
    lo = uint64_t(first) * vb.stride, hi = uint64_t(last) * vb.stride + ext;
    if (hi > vb.mem.size) hi = vb.mem.size;
    if (lo > hi) lo = hi;
}

void track_draw(GcnDev* d, const P::State& st, const P::Draw& dr, bool clean) {
    bool ok = gcn_track_fence(d) && clean && !st.so.nbuf && !st.gfx_stores && !st.count_samples && !st.count_prims;
    for (const auto& stage : st.gfx_sbuf)
        for (const P::Mem& m : stage) ok = ok && !m.size;
    for (const auto& stage : st.gfx_img)
        for (const P::Image& im : stage) ok = ok && !im.bound();
    auto add = [&](const P::Mem& m, bool write) {
        if (ok && m.size) ok = gcn_track_add(d, m.vram, m.vram + m.size, write);
    };
    for (uint32_t b = 0u; b < P::kMaxVertexBuffers; ++b) {
        if (!st.vb[b].mem.size) continue;
        uint64_t lo, hi;
        vb_read_range(st, dr, b, lo, hi);
        if (hi > lo) add({st.vb[b].mem.vram + lo, hi - lo}, false);
    }
    if (dr.indexed && st.ib.index_bytes) {
        const uint64_t lo = uint64_t{dr.first} * st.ib.index_bytes, n = uint64_t{dr.count} * st.ib.index_bytes;
        if (lo < st.ib.mem.size) add({st.ib.mem.vram + lo, n < st.ib.mem.size - lo ? n : st.ib.mem.size - lo}, false);
    }
    add(st.edge.mem, false);
    for (const auto& stage : st.cb)
        for (const P::CBuf& cb : stage) add(cb.mem, false);
    for (const auto& stage : st.tex)
        for (const P::TexBinding& tb : stage)
            if (tb.tex.fmt != P::PipeFmt::kNone) add(tb.tex.mem, false);
    for (uint32_t i = 0u; i < st.ncolor; ++i)
        if (st.color[i].valid()) add(st.color[i].mem, true);
    if (st.zs.valid()) add(st.zs.mem, true);
    gcn_track_done(d, ok);
}

// Before a CPU write of [lo, hi): the tracked operations that read the range have passed their fences; idle after
// untracked work or for a range the GPU writes (its data may still sit in the CB, DB and L2 caches)
void cpu_write_wait(GcnDev* d, uint64_t lo, uint64_t hi) {
    if (!d->ring_ready) return;
    if (d->untracked) return ++d->cpu_waits[0], gcn_wait_idle(&d->base);
    if (d->ring_work != d->tracked_work) {
        char first = '_';
        for (uint32_t i = 2u; i <= sizeof(d->ops) && i <= d->nops; ++i) {
            const char c = d->ops[(d->nops - i) % sizeof(d->ops)];
            if (c == 'D' || c == 'b') break;
            if (c != 'W') first = c;
        }
        ++d->cpu_wait_op[static_cast<uint8_t>(first) & 63u];
        return gcn_wait_idle(&d->base);
    }
    uint32_t need = 0u;
    bool used = false;
    for (size_t i = 0u; i < d->busy.size(); ++i) {
        const GcnBusy& b = d->busy[i];
        if (b.lo >= hi || lo >= b.hi) continue;
        if (b.write) return ++d->cpu_waits[1], gcn_wait_idle(&d->base);
        if (!used || static_cast<int32_t>(b.seq - need) > 0) need = b.seq;
        used = true;
    }
    ++d->cpu_waits[used ? 2 : 3];
    if (!used) return;
    const auto* wb = reinterpret_cast<const volatile uint32_t*>(d->wb_va);
    if (d->ring_wptr != d->ring_committed_wptr) gcn_ring_commit(d);
    if (gcn_poll(d, 5000000u, 31u, [&](uint32_t) { return static_cast<int32_t>(abi::le32_to_cpu(wb[kWbDrawIdx]) - need) >= 0; }))
        return;
    gcn_wait_idle(&d->base); // the idle path takes down a hung ring
}

// Multisampling as radeonsi's si_emit_msaa_config and si_emit_sample_locations: the rasterizer takes the targets'
// samples with kPipeRsMultisample, else every sample follows the pixel centre. The standard locations (gpu::pipe)
// in 1/16 pixel from the centre for all four pixels of the quad, centroid priority by distance from the centre.
// Registers change only with their values (gcn_emit_static_init resets the copy in GcnDev).
void emit_msaa(GcnDev* d, const P::State& st, const P::Blend& b0, bool int0, bool iter, bool dst_linear) {
    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };
    const uint32_t n = P::target_samples(st), ln = static_cast<uint32_t>(__builtin_ctz(n));
    const bool on = n > 1u && (st.rs.flags & abi::kPipeRsMultisample);
    static constexpr uint32_t kMaxDist[4] = {0u, 4u, 6u, 7u};
    GcnMsaaRegs r;
    if (n > 1u) {
        r.eqaa |= ln | ln << 8 | ln << 12; // anchors, mask export, alpha to mask
        r.locs_n = n;
    }
    // DECOMPRESS_Z_ON_FLUSH: "Should be set to 0 for 1xAA and 2xAA and 1 for 4xAA and 8xAA" (CIK register reference)
    if (n >= 4u) r.ro2 = 1u << 8;
    if (on) {
        r.aa_config = ln | kMaxDist[ln] << 13 | ln << 20; // MSAA_NUM_SAMPLES, MAX_SAMPLE_DIST, MSAA_EXPOSED_SAMPLES
        r.line_cntl = 1u << 9;                            // EXPAND_LINE_WIDTH
        const uint32_t m = st.ms.mask & ((1u << n) - 1u);
        uint32_t q = 0u;
        for (uint32_t k = 0u; k < 16u; k += n) q |= m << k;
        r.aa_mask = q | q << 16;
        if (iter) r.eqaa |= ln << 4, r.iter = true; // PS_ITER_SAMPLES: every sample
    }
    // alpha to coverage also with one sample (Vulkan); DB_ALPHA_TO_MASK as radeonsi, dithered offsets
    if ((on || n == 1u) && st.ms.alpha_to_coverage && !int0 && b0.color_mask)
        r.a2m = 1u | 3u << 8 | 1u << 10 | 2u << 14 | 1u << 16;
    GcnMsaaRegs& c = d->msaa;
    if (r.locs_n != c.locs_n) {
        uint32_t locs[16] = {}, dist[16] = {};
        if (n > 1u) {
            const float (*pos)[2] = P::sample_positions(n);
            for (uint32_t i = 0u; i < n; ++i) {
                const int32_t x = static_cast<int32_t>(pos[i][0] * 16.0f) - 8, y = static_cast<int32_t>(pos[i][1] * 16.0f) - 8;
                locs[i / 4u] |= (static_cast<uint32_t>(x) & 0xFu) << (i % 4u * 8u) | (static_cast<uint32_t>(y) & 0xFu) << (i % 4u * 8u + 4u);
                dist[i] = static_cast<uint32_t>(x * x + y * y);
            }
        }
        uint32_t regs[16];
        for (uint32_t px = 0u; px < 4u; ++px)
            for (uint32_t k = 0u; k < 4u; ++k) regs[px * 4u + k] = locs[k];
        uint64_t prio = 0u;
        uint32_t used = 0u;
        for (uint32_t k = 0u; k < n && n > 1u; ++k) { // nearest first
            uint32_t best = 0u;
            while (used >> best & 1u) ++best;
            for (uint32_t i = best + 1u; i < n; ++i)
                if (!(used >> i & 1u) && dist[i] < dist[best]) best = i;
            used |= 1u << best;
            for (uint32_t e = k; e < 16u; e += n) prio |= uint64_t{best} << (e * 4u);
        }
        const uint32_t cp[2] = {static_cast<uint32_t>(prio), static_cast<uint32_t>(prio >> 32)};
        pm4_set_context_reg_seq(emit, 0x28BD4u, cp, 2u); // PA_SC_CENTROID_PRIORITY_0/1
        pm4_set_context_reg_seq(emit, 0x28BF8u, regs, 16u); // PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_0 ..
    }
    if (r.line_cntl != c.line_cntl || r.aa_config != c.aa_config) {
        const uint32_t v[2] = {r.line_cntl, r.aa_config};
        pm4_set_context_reg_seq(emit, 0x28BDCu, v, 2u); // PA_SC_LINE_CNTL, PA_SC_AA_CONFIG
    }
    if (r.eqaa != c.eqaa) pm4_set_context_reg(emit, kCtxDbEqaa, r.eqaa);
    if (r.aa_mask != c.aa_mask) {
        const uint32_t v[2] = {r.aa_mask, r.aa_mask};
        pm4_set_context_reg_seq(emit, kCtxPaScAaMaskX0Y0X1Y0, v, 2u);
    }
    if (r.a2m != c.a2m) pm4_set_context_reg(emit, 0x28B70u, r.a2m); // DB_ALPHA_TO_MASK
    if (r.ro2 != c.ro2) pm4_set_context_reg(emit, 0x28010u, r.ro2); // DB_RENDER_OVERRIDE2
    r.mode1 = gcn_sc_mode_cntl1(gcn_tile_pipes(d), dst_linear, r.iter);
    if (r.mode1 != c.mode1) pm4_set_context_reg(emit, kCtxPaScModeCntl1, r.mode1);
    if (r.iter != c.iter) pm4_set_context_reg(emit, kCtxSpiBarycCntl, r.iter ? 2u << 16 : 0u);
    c = r;
}

// The draw for /dev/fb0/ctl (lost=): primitive, count, indexed; colour 0 and depth format:size; VS and FS VGPRs,
// SGPRs, scratch; fragment textures unit:format:size:target:levels:layout
void describe_draw(GcnDev* d, const P::State& st, const P::Draw& dr, const GcnPipeShader* vs, const GcnPipeShader* fs) {
    GcnDrawNote& n = d->dbg_last;
    n.set = true;
    n.prim = static_cast<uint32_t>(dr.prim), n.count = dr.count, n.indexed = dr.indexed, n.instances = dr.instances;
    n.color = st.ncolor && st.color[0].valid();
    if (n.color) n.cfmt = static_cast<uint32_t>(st.color[0].fmt), n.cw = st.color[0].width, n.ch = st.color[0].height;
    n.zs = st.zs.valid();
    if (n.zs) n.zfmt = static_cast<uint32_t>(st.zs.fmt), n.zw = st.zs.width, n.zh = st.zs.height, n.zdrv = st.zs.driver_zs;
    n.vs[0] = vs->num_vgprs, n.vs[1] = vs->num_sgprs, n.vs[2] = vs->uses_scratch, n.vs[3] = vs->num_params;
    n.fs[0] = fs->num_vgprs, n.fs[1] = fs->num_sgprs, n.fs[2] = fs->uses_scratch, n.fs[3] = fs->num_params;
    n.ntex = 0;
    for (uint32_t m = fs->tex_mask; m; m &= m - 1u) {
        const uint32_t u = static_cast<uint32_t>(__builtin_ctz(m));
        const P::TexBinding& tb = st.tex[1][u];
        if (!tb.bound()) continue;
        n.tex[n.ntex++] = {u, static_cast<uint32_t>(tb.tex.fmt), tb.tex.width, tb.tex.height, static_cast<uint32_t>(tb.tex.target),
                           tb.tex.levels, tb.tex.driver_layout, tb.tex.pitch, static_cast<uint32_t>(tb.tex.mem.vram >> 10),
                           static_cast<uint32_t>(tb.tex.mem.size)};
    }
    d->dbg_fs.clear();
    if (d->dbg_sync && fs->code)
        for (uint32_t i = 0u; i < fs->code_bytes / 4u; ++i) (void)d->dbg_fs.push(fs->code[i]);
}


} // namespace fb::gcn::pipe_priv

namespace fb::gcn {

size_t gcn_draw_note_text(const GcnDrawNote& n, char* b, size_t size) {
    if (!size) return 0;
    const size_t cap = size > 24u ? size - 24u : 0u;
    size_t p = 0;
    auto num = [&](const char* k, uint32_t v) {
        if (p < cap) p = usr::append_str(b, p, k), p = usr::append_uint(b, p, v);
    };
    if (n.set) {
        num("p", n.prim), num(",n", n.count), num(",x", n.indexed), num(",i", n.instances);
        if (n.color) num(",c", n.cfmt), num(":", n.cw), num("x", n.ch);
        if (n.zs) num(",z", n.zfmt), num(":", n.zw), num("x", n.zh), num(":", n.zdrv);
        num(",v", n.vs[0]), num("/", n.vs[1]), num("/", n.vs[2]), num("/", n.vs[3]);
        num(",f", n.fs[0]), num("/", n.fs[1]), num("/", n.fs[2]), num("/", n.fs[3]);
        for (uint32_t i = 0; i < n.ntex; ++i) {
            const GcnDrawNote::Tex& t = n.tex[i];
            num(",t", t.unit), num(":", t.fmt), num(":", t.width), num("x", t.height), num(":", t.target), num(":", t.levels);
            num(":", t.layout), num(":", t.pitch), num("@", t.kib), num("k+", t.size);
        }
    }
    b[p] = 0;
    return p;
}

} // namespace fb::gcn

namespace fb::gcn::pipe_priv {

bool pipe_draw_hook(FbDev* self, P::State& st, const P::Draw& dr) {
    gcn_op(gcn_dev(self), 'D');
    GcnDev* d = gcn_dev(self);
    if (!d->ring_ready) return no(d, "no command ring");
    if (!st.vs || !st.fs) return no(d, "program pair");
    if (dr.count == 0u) return true;
    if (aa_lines(st, dr)) {
        P::State* as = aa_line_state(d, st, dr);
        return as && pipe_draw_hook(self, *as, dr);
    }
    if (aa_points(st, dr)) {
        P::State* as = aa_point_state(d, st);
        return as && pipe_draw_hook(self, *as, dr);
    }
    if (!fc_resolve_state(d, st) || !hz_resolve_state(d, st)) return false;
    const bool clean = gcn_track_clean(d); // resolves are untracked work
    const uint32_t idles = d->idles;
    const bool has_zs = st.zs.valid() && (st.ds.depth_test || st.ds.depth_write || st.ds.stencil || zs_bounds(st) || d->db_decompress);
    if (has_zs) hz_of(d, st.zs, true);
    if (d->vb_write_off + 65536u > d->vb_pool_bytes) gcn_wait_idle(self);
    const VbHold hold(d);
    if (!d->pipeline_inited) gcn_emit_static_init(d);
    // Indices: VGT reads 8-bit ones from GFX8 on; before, they are widened to 16 bits in the vertex pool (radeonsi)
    uint32_t idx_size = st.ib.index_bytes;
    uint64_t ib_mc = d->vram_mc_base + st.ib.mem.vram, ib_bytes = st.ib.mem.size;
    if (dr.indexed && idx_size == 1u && d->gen < GcnGen::kVi) {
        const uint64_t end = uint64_t{dr.first} + dr.count;
        const volatile uint8_t* src = end <= st.ib.mem.size ? gcn_mem_cpu(d, st.ib.mem.vram + dr.first, dr.count) : nullptr;
        if (!src) return no(d, "8-bit index range", dr.count);
        gcn_wait_idle(self); // the indices as earlier GPU work left them
        gcn_reserve_vb(d, dr.count * 2u + 65536u);
        volatile uint32_t* cpu = nullptr;
        ib_mc = gcn_alloc_vb(d, dr.count * 2u, &cpu);
        auto* dst = reinterpret_cast<volatile uint16_t*>(cpu);
        for (uint32_t i = 0u; i < dr.count; ++i) {
            const uint8_t v = src[i];
            dst[i] = abi::cpu_to_le16(st.ib.restart && v == st.ib.restart_index ? 0xFFFFu : v);
        }
        idx_size = 2u, ib_bytes = uint64_t{dr.count} * 2u, ib_mc -= dr.first * 2u; // dr.first indexes the copy at 0
    }

    DrawShaders dsh;
    if (!draw_shaders(d, st, dr.prim, dsh)) return false;
    GcnPipeShader *vx = dsh.vx, *gs = dsh.gs, *vs = dsh.vs, *ls = dsh.ls, *hs = dsh.hs;
    const abi::PipePrim rprim = dsh.tes ? tes_prim(*dsh.tes->tio) : dr.prim;
    const ColorViews views(d, st);
    GcnPipeShader* fs = fs_for_targets(d, gcn_sh(st.fs), st, rprim);
    if (!fs) return false;
    ++d->draw_serial;
    describe_draw(d, st, dr, vs, fs);
    if (d->dbg_trace) { // the draw's first vertex buffer and a word sum of its vertices as the CPU sees them
        const P::VertexBuffer& vb = st.vb[0];
        uint32_t maxi = dr.first + dr.count;
        if (dr.indexed && st.ib.index_bytes == 2u)
            if (const volatile uint8_t* e = gcn_mem_cpu(d, st.ib.mem.vram + uint64_t{dr.first} * 2u, uint64_t{dr.count} * 2u)) {
                maxi = 0u;
                for (uint32_t i = 0; i < dr.count; ++i) maxi = (e[i * 2] | e[i * 2 + 1] << 8) + 1u > maxi ? (e[i * 2] | e[i * 2 + 1] << 8) + 1u : maxi;
            }
        const uint64_t bytes = uint64_t{vb.stride} * maxi;
        const volatile uint8_t* m = bytes && bytes <= vb.mem.size ? gcn_mem_cpu(d, vb.mem.vram, bytes) : nullptr;
        if (m) (void)d->trace_vb.push(vb.mem.vram), (void)d->trace_vb.push(bytes);
        uint32_t sum = 0u;
        for (uint64_t i = 0; m && i + 4u <= bytes; i += 4u) sum += static_cast<uint32_t>(m[i]) | m[i + 1] << 8 | m[i + 2] << 16 | uint32_t{m[i + 3]} << 24;
        uint32_t isum = 0u, i0 = ~0u, ilast = ~0u;
        const uint64_t ib = uint64_t{st.ib.index_bytes} * dr.count;
        const volatile uint8_t* im = dr.indexed && ib ? gcn_mem_cpu(d, st.ib.mem.vram + uint64_t{st.ib.index_bytes} * dr.first, ib) : nullptr;
        for (uint32_t i = 0; im && i < dr.count; ++i) {
            const volatile uint8_t* e = im + uint64_t{i} * st.ib.index_bytes;
            const uint32_t x = st.ib.index_bytes == 1u ? e[0] : st.ib.index_bytes == 2u ? (e[0] | e[1] << 8)
                                                                   : (e[0] | e[1] << 8 | e[2] << 16 | uint32_t{e[3]} << 24);
            isum += x, ilast = x, i0 = i ? i0 : x;
        }
        const uint32_t v[14] = {d->draw_serial, static_cast<uint32_t>(dr.prim), dr.first, dr.count, static_cast<uint32_t>(vb.mem.vram),
                                static_cast<uint32_t>(vb.mem.size), vb.stride, st.nattrib, sum, static_cast<uint32_t>(st.ib.mem.vram),
                                st.ib.index_bytes, isum, i0, ilast};
        gcn_trace_op(d, "draw", v, 14u, true);
    }
    GcnPipeShader* const set[6] = {vx, gs, vs == vx ? nullptr : vs, fs, ls, hs};
    uint32_t lane = 0u;
    for (const GcnPipeShader* sh : set)
        if (sh && sh->uses_scratch && sh->scratch_lane_bytes > lane) lane = sh->scratch_lane_bytes;
    if (lane && !scratch_ring(d, lane)) return no(d, "scratch space", lane);
    uint32_t esgs_bytes = 0u, gsvs_bytes = 0u;
    if (gs) {
        gs_ring_bytes(d, gs, esgs_bytes, gsvs_bytes);
        if (!gs_rings(d, esgs_bytes, gsvs_bytes)) return no(d, "geometry rings", esgs_bytes + gsvs_bytes);
    }
    TessLayout tl;
    if (hs) {
        if (!tess_layout(d, hs, st.patch_vertices, hs->uses_tess_primid || dsh.tes->uses_tess_primid, tl))
            return no(d, "tessellation layout", st.patch_vertices);
        if (!tess_rings(d)) return no(d, "tessellation rings");
    }
    // the shader reading the attributes and the stage 0 tables: the LS with tessellation
    GcnPipeShader* const vfirst = ls ? ls : vx;
    if (!code_resident(d, set, 6u)) return no(d, "shader pool full");

    // Flush CB+DB only when switching render targets or sampling a previously rendered target (RTT)
    uint64_t cur_cb[kPipeMaxTargets], cur_cb_bytes[kPipeMaxTargets];
    for (uint32_t i = 0u; i < kPipeMaxTargets; ++i) {
        const bool on = i < st.ncolor && st.color[i].valid();
        cur_cb[i] = on ? st.color[i].mem.vram : ~0ULL, cur_cb_bytes[i] = on ? st.color[i].mem.size : 0u;
    }
    const uint64_t cur_zs = st.zs.valid() ? st.zs.mem.vram : ~0ULL, cur_zs_bytes = st.zs.valid() ? st.zs.mem.size : 0u;
    bool need_rt_flush = false;
    if (d->pipe_cb_dirty) {
        if (__builtin_memcmp(cur_cb, d->last_pipe_cb_vram, sizeof(cur_cb)) || cur_zs != d->last_pipe_zs_vram) {
            need_rt_flush = true;
        } else {
            auto check_rtt = [&](uint32_t stg, uint32_t mask) {
                for (uint32_t u = 0u; u < kPipeMaxUnits; ++u) {
                    if (!((mask >> u) & 1u)) continue;
                    const P::TexBinding& tb = st.tex[stg][u];
                    // the target may be a level or layer inside the texture, the texture a view inside the target
                    const uint64_t b = tb.tex.mem.vram, e = b + (tb.tex.mem.size ? tb.tex.mem.size : 1u);
                    auto in = [&](uint64_t v, uint64_t n) { return v != ~0ULL && v < e && b < v + (n ? n : 1u); };
                    bool own = in(d->last_pipe_zs_vram, d->last_pipe_zs_bytes);
                    for (uint32_t i = 0u; i < kPipeMaxTargets; ++i) own = own || in(d->last_pipe_cb_vram[i], d->last_pipe_cb_bytes[i]);
                    if (tb.bound() && own) {
                        need_rt_flush = true;
                        return;
                    }
                }
            };
            check_rtt(0u, vfirst->tex_mask);
            if (!need_rt_flush && hs) check_rtt(P::kStageTcs, hs->tex_mask);
            if (!need_rt_flush && hs) check_rtt(P::kStageTes, vx->tex_mask);
            if (!need_rt_flush) check_rtt(1u, fs->tex_mask);
            if (!need_rt_flush && gs) check_rtt(P::kStageGs, gs->tex_mask);
        }
    }
    if (need_rt_flush) gcn_pipe_flush_rt(d);

    // 1. Build VS Vertex Buffer V# descriptor table (16 x 4 dwords)
    volatile uint32_t* vtab = nullptr;
    const uint64_t vtab_mc = gcn_alloc_vb(d, kGcnVtxTabBytes, &vtab);
    for (uint32_t i = 0u; i < kGcnVtxTabBytes / 4u; ++i) vtab[i] = 0u;

    bool loc_bound[16]{};
    for (uint32_t i = 0u; i < st.nattrib; ++i) {
        const P::Attrib& a = st.attrib[i];
        if (a.location >= 16u || !((vfirst->attrib_mask >> a.location) & 1u)) continue;
        const P::VertexBuffer& vb = st.vb[a.slot];
        const VtxFmtDesc vf = map_vtx_fmt(a.fmt);
        if (!vf.valid || vb.mem.size <= a.offset) continue;
        const uint64_t mc = d->vram_mc_base + vb.mem.vram + a.offset;
        // NUM_RECORDS: bytes on GFX8, whole vertices of STRIDE on GFX6-7
        uint64_t avail = vb.mem.size - a.offset;
        if (d->gen != GcnGen::kVi && vb.stride) {
            const uint32_t fb = P::fmt_info(a.fmt).bytes;
            avail = avail < fb ? 0u : (avail - fb) / vb.stride + 1u;
        }
        const uint32_t num_rec = static_cast<uint32_t>(avail > 0xFFFFFFFFu ? 0xFFFFFFFFu : avail);
        write_vsharp(vtab + a.location * 4u, mc, vb.stride, num_rec, vf.data_fmt, vf.num_fmt, vf.swz);
        if (vb.divisor) {
            uint32_t dv[4];
            gcn_vtx_divisor(vb.divisor, dv);
            for (uint32_t k = 0u; k < 4u; ++k) vtab[(kGcnVtxDivOff / 4u) + a.location * 4u + k] = abi::cpu_to_le32(dv[k]);
        }
        loc_bound[a.location] = true;
    }
    for (uint32_t loc = 0u; loc < 16u; ++loc) {
        if (!((vfirst->attrib_mask >> loc) & 1u) || loc_bound[loc]) continue;
        volatile uint32_t* cmem = nullptr;
        const uint64_t cmc = gcn_alloc_vb(d, 16u, &cmem);
        for (uint32_t k = 0u; k < 4u; ++k) cmem[k] = abi::cpu_to_le32(st.attrib_value[loc][k]);
        const uint8_t swz[4] = {4u, 5u, 6u, 7u};
        write_vsharp(vtab + loc * 4u, cmc, 0u, 16u, kGcnBufFmt32_32_32_32, kGcnBufNumFloat, swz);
    }
    // Geometry: the ES stores to the ESGS ring through its table, the copy shader has a table of its own with the
    // GSVS ring and the stream buffers; the GS table holds the ESGS ring it reads and the GSVS ring it writes
    // Tessellation: the TES (ES or VS) has a table of its own with the offchip ring, the HS one with the offchip
    // and TF rings
    volatile uint32_t* etab = vtab;
    uint64_t etab_mc = vtab_mc, ttab_mc = 0u;
    if (hs) {
        etab_mc = gcn_alloc_vb(d, kGcnVtxTabBytes, &etab);
        for (uint32_t i = 0u; i < kGcnVtxTabBytes / 4u; ++i) etab[i] = 0u;
        const uint64_t tmc = d->vram_mc_base + d->tess_off;
        write_ring_vsharp(etab + kGcnVtxTessOff / 4u, tmc, 0u, d->tess_bytes, false, 0u, d->gen);
        volatile uint32_t* ttab = nullptr;
        ttab_mc = gcn_alloc_vb(d, kGcnTessTabBytes, &ttab);
        write_ring_vsharp(ttab, tmc, 0u, d->tess_bytes, false, 0u, d->gen);
        write_ring_vsharp(ttab + 4u, tmc + d->tess_bytes, 0u, d->tf_bytes, false, 0u, d->gen);
    }
    volatile uint32_t* cvtab = etab;
    uint64_t cvtab_mc = etab_mc, gstab_mc = 0u;
    if (gs) {
        const uint64_t esgs_mc = d->vram_mc_base + d->esgs_off, gsvs_mc = d->vram_mc_base + d->gsvs_off;
        write_ring_vsharp(etab + kGcnVtxRingOff / 4u, esgs_mc, 0u, d->esgs_bytes, true, 3u, d->gen);
        cvtab_mc = gcn_alloc_vb(d, kGcnVtxTabBytes, &cvtab);
        for (uint32_t i = 0u; i < kGcnVtxTabBytes / 4u; ++i) cvtab[i] = 0u;
        write_ring_vsharp(cvtab + kGcnVtxRingOff / 4u, gsvs_mc, 0u, d->gsvs_bytes, false, 0u, d->gen);
        volatile uint32_t* gstab = nullptr;
        gstab_mc = gcn_alloc_vb(d, kGcnGsTabBytes, &gstab);
        write_ring_vsharp(gstab, esgs_mc, 0u, d->esgs_bytes, false, 0u, d->gen);
        const uint32_t stride = 4u * gs->gsvs_comps * gs->gs_max_vert; // a GS lane's vertices of one stream
        for (uint32_t s = 0u; s < gs->gs_streams; ++s) // the streams' regions of a wave one after another
            write_ring_vsharp(gstab + 4u + s * 4u, gsvs_mc + uint64_t{s} * stride * 64u, stride, 64u, true, 1u, d->gen);
    }
    if (vs->edge_flag) { // a byte per vertex as R8 UINT; vertices past the buffer read 0 (no edge)
        const uint8_t swz[4] = {4u, 0u, 0u, 0u};
        const uint32_t stride = st.edge.stride ? st.edge.stride : 1u;
        const uint64_t n = st.edge.mem.size / stride;
        write_vsharp(vtab + kGcnVtxEdgeOff / 4u, d->vram_mc_base + st.edge.mem.vram, stride,
                     static_cast<uint32_t>(n > 0xFFFFFFFFu ? 0xFFFFFFFFu : n), kGcnBufFmt8, kGcnBufNumUint, swz);
    }
    for (uint32_t b = 0u; b < st.so.nbuf; ++b) { // raw V#s of the stream buffers, stores bounded by their size
        const uint8_t swz[4] = {4u, 5u, 6u, 7u};
        const P::StreamBuffer& sb = st.so.buf[b];
        write_vsharp(cvtab + kGcnVtxSoOff / 4u + b * 4u, d->vram_mc_base + sb.mem.vram, 0u,
                     static_cast<uint32_t>(sb.mem.size), kGcnBufFmt32, kGcnBufNumFloat, swz);
    }

    // 2. and 3. Constant buffer and texture tables of the stages
    const uint64_t vs_cb_mc = build_cbuf_table(d, st, 0u, vfirst->cbuf_mask);
    const uint64_t fs_cb_mc = build_cbuf_table(d, st, 1u, fs->cbuf_mask);
    uint64_t img_mc[5] = {};
    if (!build_img_table(d, st.gfx_img[0], vfirst, img_mc[0]) || !build_img_table(d, st.gfx_img[1], fs, img_mc[1]) ||
        !build_img_table(d, st.gfx_img[P::kStageGs], gs, img_mc[2]) ||
        !build_img_table(d, st.gfx_img[P::kStageTcs], hs, img_mc[3]) ||
        !build_img_table(d, st.gfx_img[P::kStageTes], hs ? vx : nullptr, img_mc[4]))
        return false;
    const uint64_t vs_tex_mc =
        build_tex_table(d, st, 0u, vfirst->tex_mask, vfirst->uses_scratch, false, vfirst->sbuf_mask, img_mc[0]);
    // the stage tables of the HS and the TES
    uint64_t tcb[2] = {}, ttex[2] = {};
    for (uint32_t k = 0u; hs && k < 2u; ++k) {
        const GcnPipeShader* sh = k ? vx : hs;
        const uint32_t stage = k ? P::kStageTes : P::kStageTcs;
        tcb[k] = build_cbuf_table(d, st, stage, sh->cbuf_mask);
        ttex[k] = build_tex_table(d, st, stage, sh->tex_mask, sh->uses_scratch, false, sh->sbuf_mask, img_mc[3u + k]);
    }
    const uint64_t gs_cb_mc = gs ? build_cbuf_table(d, st, P::kStageGs, gs->cbuf_mask) : 0u;
    const uint64_t gs_tex_mc =
        gs ? build_tex_table(d, st, P::kStageGs, gs->tex_mask, gs->uses_scratch, false, gs->sbuf_mask, img_mc[2]) : 0u;
    const uint64_t fs_tex_mc = build_tex_table(d, st, 1u, fs->tex_mask, fs->uses_scratch, fs->raster & kGcnFsStipple,
                                               fs->sbuf_mask, img_mc[1]);

    uint64_t so_pos[abi::kPipeMaxStreamBuffers] = {};
    for (uint32_t b = 0u; b < st.so.nbuf; ++b)
        if (!so_position(d, st.so.buf[b].mem.vram, st.so.buf[b].mem.vram + st.so.buf[b].mem.size, st.so.append, so_pos[b]))
            return false;
    if (!gcn_ring_wait_space(d, 477u + (st.so.nbuf || st.count_prims ? kSoDwords : 0u) + (gs ? kGsDwords : 0u) +
                                    (hs ? kTessDwords : 0u)))
        return false;
    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };

    gcn_hdp_flush(d);
    uint32_t coher = kCoherTcActionEna | kCoherTcl1ActionEna | kCoherShKcActionEna;
    if (d->sh_ic_dirty) {
        coher |= kCoherShIcActionEna;
        d->sh_ic_dirty = false;
    }
    d->tc_dirty = false;
    gcn_emit_cache_sync(d, coher);
    emit_border_base(d, false, emit);

    // 4. Color Targets (CB_COLOR0..n) + Blend State
    uint32_t fb_w = 0u, fb_h = 0u;
    uint32_t target_mask = 0u;
    bool dst_linear = false;
    uint32_t shader_mask = 0u;
    const bool dual = dual_src(st) && fs->dual_src;
    const uint32_t rop3 = logic_rop3(st);
    for (uint32_t i = 0u; i < kPipeMaxTargets; ++i) {
        const uint32_t cb_reg = kCtxCbColor0Base + i * kCtxCbColorStride;
        if (i < st.ncolor && st.color[i].valid()) {
            const P::Surface& s = st.color[i];
            const CbFmtDesc cf = map_cb_fmt(s.fmt);
            const uint32_t pitch_px = (s.pitch >= cf.bpp) ? (s.pitch / cf.bpp) : s.width;
            const uint32_t p8 = (pitch_px >= 8u) ? ((pitch_px >> 3) - 1u) : 0u;
            const uint32_t h_tiles = (s.height + 7u) >> 3;
            // layered: SLICE_TILE_MAX from the slice stride, CB_COLOR_VIEW SLICE_MAX the last layer
            const uint64_t tiles = s.layers > 1u ? s.layer_stride / cf.bpp / 64u : uint64_t{pitch_px >> 3} * h_tiles;
            const uint32_t slice_max = tiles ? static_cast<uint32_t>(tiles - 1u) : 0u;
            const uint32_t view = s.layers > 1u ? (s.layers - 1u) << 13 : 0u;
            const uint64_t dst_mc = d->vram_mc_base + s.mem.vram;
            // CB_COLORi_INFO: FORMAT[6:2], NUMBER_TYPE[10:8], COMP_SWAP[12:11], BLEND_CLAMP[15] (normalized),
            // BLEND_BYPASS[16] (integer), ROUND_MODE[18] (truncate all but normalized)
            const bool cb_int = cf.num_type == kCbNumUint || cf.num_type == kCbNumSint;
            const bool cb_norm = cf.num_type == kCbNumUnorm || cf.num_type == kCbNumSnorm || cf.num_type == kCbNumSrgb;
            const uint32_t cb_info = (cf.data_fmt << 2) | (cf.num_type << 8) | (cf.comp_swap << 11) |
                                     (cb_norm ? (1u << 15) : 0u) | (cb_int ? (1u << 16) : 0u) | (cb_norm ? 0u : (1u << 18));
            uint32_t cb_vals[6] = {
                static_cast<uint32_t>(dst_mc >> 8),
                p8,
                slice_max,
                view,
                cb_info,
                8u, // TILE_MODE_INDEX = 8 (ARRAY_LINEAR_ALIGNED)
            };
            GcnMsLayout ml;
            if (ms_surf_layout(d, s, ml)) {
                // 2D macro tiles without FMASK and compression: FMASK and CMASK registers as radeonsi without FMASK
                const uint32_t ns = static_cast<uint32_t>(__builtin_ctz(s.samples));
                const uint32_t pt = ml.c.pitch / 8u - 1u, sl = ml.c.pitch / 8u * (ml.c.height / 8u) - 1u;
                // the first slice and SLICE_START: 2D tiles rotate their banks by the slice index
                const uint64_t mbase = ms_base(d, s.mem.vram, ml);
                const uint32_t n = s.layers > 1u ? s.layers : 1u;
                cb_vals[0] = static_cast<uint32_t>(mbase >> 8);
                cb_vals[1] = pt | pt << 20; // TILE_MAX, FMASK_TILE_MAX
                cb_vals[2] = sl;
                cb_vals[3] = s.layer | (s.layer + n - 1u) << 13;
                cb_vals[5] = ml.c.tile_index | ml.c.tile_index << 5 | ns << 12 | ns << 15; // NUM_SAMPLES, NUM_FRAGMENTS
                const uint32_t cm[4] = {cb_vals[0], 0u, cb_vals[0], sl}; // CMASK, CMASK_SLICE, FMASK, FMASK_SLICE
                pm4_set_context_reg_seq(emit, cb_reg + 0x1Cu, cm, 4u);
            }
            GcnTexLevel tl;
            const bool tiled_lvl = col_tiled_level(d, s, tl);
            dst_linear |= cb_vals[5] == 8u && !tiled_lvl; // ARRAY_LINEAR_ALIGNED
            if (tiled_lvl) { // a level of a tiled chain: its start, the layers as slices from SLICE_START
                const uint32_t pt = tl.pitch_px / 8u - 1u, sl = tl.pitch_px / 8u * (tl.height / 8u) - 1u;
                const uint32_t n = s.layers > 1u ? s.layers : 1u;
                cb_vals[0] = static_cast<uint32_t>((dst_mc + tl.off) >> 8);
                cb_vals[1] = pt | pt << 20;
                cb_vals[2] = sl;
                cb_vals[3] = s.layer | (s.layer + n - 1u) << 13;
                cb_vals[5] = tl.tile_index | tl.tile_index << 5;
                // CMASK of a fast-cleared level 0: FAST_CLEAR and the clear words; else neither CMASK nor FMASK
                uint32_t cm[6] = {cb_vals[0], 0u, cb_vals[0], sl, 0u, 0u};
                const GcnFastClear* fc = s.level ? nullptr : fc_find(d, s.mem.vram);
                GcnCmask cmk;
                if (fc && col_cmask(d, chain_tex(s), cmk)) {
                    cb_vals[4] |= 1u << 13;
                    cm[0] = static_cast<uint32_t>((dst_mc + cmk.off) >> 8), cm[1] = cmk.slice_tile_max;
                    cm[4] = fc->words[0], cm[5] = fc->words[1];
                }
                pm4_set_context_reg_seq(emit, cb_reg + 0x1Cu, cm, 6u);
            }
            pm4_set_context_reg_seq(emit, cb_reg, cb_vals, 6u);
            // targets without an export are not written
            const uint32_t exp_mask = spi_comp_mask(fs->col_fmt >> (i * 4u) & 0xFu);
            if (exp_mask) target_mask |= (static_cast<uint32_t>(st.blend[i].color_mask & 0xFu) << (i * 4u));
            shader_mask |= exp_mask << (i * 4u);

            const P::Blend bl = cb_blend(st.blend[i]);
            uint32_t bctl = 0u;
            if (bl.enable && !cb_int && rop3 == 0xCCu) {
                bctl = map_blend_factor(bl.src_rgb) |
                       (map_blend_eq(bl.eq_rgb) << 5) |
                       (map_blend_factor(bl.dst_rgb) << 8) |
                       (map_blend_factor(bl.src_a) << 16) |
                       (map_blend_eq(bl.eq_a) << 21) |
                       (map_blend_factor(bl.dst_a) << 24) |
                       (1u << 29) | // SEPARATE_ALPHA_BLEND
                       (1u << 30);  // ENABLE
            }
            pm4_set_context_reg(emit, kCtxCbBlend0Control + i * 4u, bctl);
            if (fb_w == 0u) { fb_w = s.width; fb_h = s.height; }
        } else {
            pm4_set_context_reg(emit, cb_reg + 0x10u /*INFO*/, 0u);
            // dual-source blending: MRT1 carries the second colour of target 0
            const bool src1 = i == 1u && dual;
            if (src1) shader_mask |= spi_comp_mask(fs->col_fmt >> 4 & 0xFu) << 4;
            pm4_set_context_reg(emit, kCtxCbBlend0Control + i * 4u, src1 ? 1u << 30 : 0u);
        }
    }
    // no colour export at all hangs with dual-source blending (radeonsi)
    if (dual && !(fs->mrt_mask & 3u)) target_mask = 0u;
    const uint32_t bcol[4] = {
        f32_bits(st.blend_color[0]), f32_bits(st.blend_color[1]),
        f32_bits(st.blend_color[2]), f32_bits(st.blend_color[3]),
    };
    pm4_set_context_reg_seq(emit, kCtxCbBlendRed, bcol, 4u);
    pm4_set_context_reg(emit, kCtxCbTargetMask, target_mask);
    pm4_set_context_reg(emit, kCtxCbShaderMask, shader_mask);
    // GFX6-8 ignore the EXEC mask without export memory, so KILL would not apply: 32_R for MRT0 when nothing else is
    // exported, not in CB_SHADER_MASK (radeonsi si_shader_variant_info)
    const uint32_t col_fmt = fs->mrt_mask ? fs->col_fmt : 0u;
    pm4_set_context_reg(emit, kCtxSpiShaderColFormat,
                        col_fmt || fs->writes_depth || fs->writes_mask ? col_fmt : kGcnSpi32R);
    // Stoney's RB+ takes dual-source blending without its optimizations (DISABLE_DUAL_QUAD, SX_MRTn_BLEND_OPT 0)
    const bool rbplus = d->device_id == 0x98E4u;
    // MODE: CB_NORMAL, or CB_ELIMINATE_FAST_CLEAR for the eliminate pass
    pm4_set_context_reg(emit, kCtxCbColorControl,
                        (d->cb_eliminate ? 2u : 1u) << 4 | (rop3 << 16) | (rbplus && dual ? 1u : 0u));
    if (rbplus && dual) pm4_set_context_reg(emit, kCtxSxMrt0BlendOpt, 0u), pm4_set_context_reg(emit, kCtxSxMrt0BlendOpt + 4u, 0u);

    // 5. Depth & Stencil Buffer (DB_Z_INFO + DB_STENCIL_INFO + DB_DEPTH_CONTROL)
    pm4_set_context_reg(emit, kCtxDbRenderControl, d->db_decompress ? 3u << 5 : 0u); // STENCIL_, DEPTH_COMPRESS_DISABLE
    if (has_zs) {
        GcnZsLayout l;
        GcnMsLayout ml;
        const bool ms_zs = ms_surf_layout(d, st.zs, ml);
        if (ms_zs) {
            // 2D macro tiles: the tile modes' splits, the bank fields of the depth's macro tile mode for both planes
            l.stencil = ml.stencil, l.db_fmt = ml.db_fmt;
            l.pitch_px = ml.c.pitch, l.height_px = ml.c.height;
            const uint64_t first = ms_base(d, st.zs.mem.vram, ml) - d->vram_mc_base - st.zs.mem.vram;
            l.z_off = first, l.s_off = first + ml.s_off; // the first slices, DB_DEPTH_VIEW SLICE_START the layer
        } else {
            zs_surf_layout(st.zs, l); // checked by pipe_draw_supported
        }
        if (st.zs.driver_zs) gcn_zs_seen(d, st.zs.mem.vram, st.zs.fmt, st.zs.width, st.zs.height, st.zs.pitch);
        // HTILE as radeonsi on GFX6-8 (ac_init_gfx6_ds_surface): ALLOW_EXPCLEAR, TILE_SURFACE_ENABLE, ZRANGE_PRECISION
        // by the clear value, VI's DECOMPRESS_ON_N_ZPLANES 15; TILE_STENCIL_DISABLE without stencil; ADDR5_SWIZZLE_MASK
        GcnHiz* hz = ms_zs ? nullptr : hz_of(d, st.zs);
        const uint32_t hz_z = !hz ? 0u
                                  : 1u << 27 | 1u << 29 | (hz->zclear != 0.0f ? 1u << 31 : 0u) |
                                        (d->gen == GcnGen::kVi ? 15u << 23 : 0u);
        const bool is_z24s8 = l.stencil;
        const uint32_t pitch_tile = l.pitch_px >> 3, height_tile = l.height_px >> 3;
        const uint32_t zp8 = (pitch_tile > 0u) ? (pitch_tile - 1u) : 0u;
        const uint32_t zh8 = (height_tile > 0u) ? (height_tile - 1u) : 0u;
        const uint32_t zslice = (pitch_tile * height_tile > 0u) ? (pitch_tile * height_tile - 1u) : 0u;
        const uint64_t db_mc = d->vram_mc_base + st.zs.mem.vram;
        const uint32_t zbase = static_cast<uint32_t>((db_mc + l.z_off) >> 8);
        const uint32_t ns = static_cast<uint32_t>(__builtin_ctz(st.zs.samples));
        auto split = [d](uint32_t index) { return (gcn_tile_mode(d, index) >> 11 & 7u) << 13; }; // TILE_SPLIT
        pm4_set_context_reg(emit, 0x2803Cu, ms_zs ? gcn_db_depth_info_2d(d, ml.c) : gcn_db_depth_info(d) | (hz ? 1u : 0u)); // DB_DEPTH_INFO
        pm4_set_context_reg(emit, kCtxDbZInfo, ms_zs ? l.db_fmt | ns << 2 | split(ml.c.tile_index) // NUM_SAMPLES
                                                     : l.db_fmt | (kGcnDbTileModeIndex << 20) | hz_z);
        if (is_z24s8) {
            const uint32_t sbase = static_cast<uint32_t>((db_mc + l.s_off) >> 8);
            pm4_set_context_reg(emit, kCtxDbStencilInfo, ms_zs ? 1u | split(ml.s.tile_index)
                                                               : 1u | (kGcnDbTileModeIndex << 20) | (hz ? 1u << 27 : 0u)); // STENCIL_8
            pm4_set_context_reg(emit, kCtxDbStencilReadBase, sbase);
            pm4_set_context_reg(emit, kCtxDbStencilWriteBase, sbase);
        } else {
            pm4_set_context_reg(emit, kCtxDbStencilInfo, hz ? 1u << 29 : 0u);
        }
        if (hz) {
            pm4_set_context_reg(emit, 0x28014u, static_cast<uint32_t>((db_mc + hz->off + st.zs.layer * hz->slice) >> 8)); // DB_HTILE_DATA_BASE
            const uint32_t clr[2] = {hz->sclear, f32_bits(hz->zclear)};
            pm4_set_context_reg_seq(emit, 0x28028u, clr, 2u); // DB_STENCIL_CLEAR, DB_DEPTH_CLEAR
            if (!d->db_decompress) hz->dirty = true;
        }
        pm4_set_context_reg(emit, 0x28ABCu, hz ? 2u : 0u); // DB_HTILE_SURFACE FULL_CACHE
        // shader depth on float targets is clamped as well (GL 4.6 section 15.2.3; Vulkan leaves values outside the
        // range undefined): no DISABLE_VIEWPORT_CLAMP
        pm4_set_context_reg(emit, kCtxDbRenderOverride, hz ? 0u : (2u << 0) | (2u << 2) | (2u << 4)); // FORCE_HIZ/HIS_DISABLE
        pm4_set_context_reg(emit, kCtxDbZReadBase, zbase);
        pm4_set_context_reg(emit, kCtxDbZWriteBase, zbase);
        pm4_set_context_reg(emit, kCtxDbDepthSize, (zp8 & 0x7FFu) | ((zh8 & 0x7FFu) << 11));
        pm4_set_context_reg(emit, kCtxDbDepthSlice, zslice & 0x3FFFFFu);
        const uint32_t zfirst = ms_zs ? st.zs.layer : 0u, zn = st.zs.layers > 1u ? st.zs.layers : 1u;
        pm4_set_context_reg(emit, kCtxDbDepthView, zfirst | (zfirst + zn - 1u) << 13); // SLICE_START, SLICE_MAX
        if (fb_w == 0u) { fb_w = st.zs.width; fb_h = st.zs.height; }

        uint32_t db_ctl = 0u;
        if (st.ds.stencil && is_z24s8) {
            db_ctl |= (1u << 0) |                                   // STENCIL_ENABLE
                      (1u << 7) |                                   // BACKFACE_ENABLE
                      ((map_cmp(st.ds.front.func) & 7u) << 8) |     // STENCILFUNC
                      ((map_cmp(st.ds.back.func) & 7u) << 20);      // STENCILFUNC_BF
        }
        if (st.ds.depth_test)  db_ctl |= (1u << 1) | ((map_cmp(st.ds.depth_func) & 7u) << 4);
        if (st.ds.depth_write) db_ctl |= (1u << 2);
        if (zs_bounds(st)) { // DEPTH_BOUNDS_ENABLE: the stored depth within DB_DEPTH_BOUNDS_MIN / MAX
            db_ctl |= 1u << 3;
            const uint32_t zb[2] = {f32_bits(st.ds.zmin), f32_bits(st.ds.zmax)};
            pm4_set_context_reg_seq(emit, 0x28020u, zb, 2u);
        }
        pm4_set_context_reg(emit, kCtxDbDepthControl, db_ctl);

        const uint32_t st_ops = (map_stencil_op(st.ds.front.fail) << 0) |
                                (map_stencil_op(st.ds.front.zpass) << 4) |
                                (map_stencil_op(st.ds.front.zfail) << 8) |
                                (map_stencil_op(st.ds.back.fail) << 12) |
                                (map_stencil_op(st.ds.back.zpass) << 16) |
                                (map_stencil_op(st.ds.back.zfail) << 20);
        pm4_set_context_reg(emit, kCtxDbStencilControl, st_ops);
        // STENCILOPVAL 1: the step of ADD/SUB (incr/decr) ops; REPLACE takes the test value (Mesa si_emit_stencil_ref)
        const uint32_t st_ref_f = static_cast<uint32_t>(st.ds.front.ref) |
                                  (static_cast<uint32_t>(st.ds.front.mask) << 8) |
                                  (static_cast<uint32_t>(st.ds.front.writemask) << 16) | (1u << 24);
        const uint32_t st_ref_b = static_cast<uint32_t>(st.ds.back.ref) |
                                  (static_cast<uint32_t>(st.ds.back.mask) << 8) |
                                  (static_cast<uint32_t>(st.ds.back.writemask) << 16) | (1u << 24);
        pm4_set_context_reg(emit, kCtxDbStencilRefMask, st_ref_f);
        pm4_set_context_reg(emit, kCtxDbStencilRefMaskBf, st_ref_b);
    } else {
        pm4_set_context_reg(emit, kCtxDbZInfo, 0u);
        pm4_set_context_reg(emit, kCtxDbStencilInfo, 0u);
        pm4_set_context_reg(emit, kCtxDbDepthControl, 0u);
    }
    // Z_ORDER as radeonsi's si_shader_ps (never RE_Z: the Kabini locked up with it in alpha-tested draws): early tests
    // DEPTH_BEFORE_SHADER and EARLY_Z_THEN_LATE_Z, EXEC_ON_NOOP for memory writes; memory writes without them LATE_Z
    // with EXEC_ON_HIER_FAIL; else EARLY_Z_THEN_LATE_Z. Z_EXPORT, KILL and MASK_EXPORT_ENABLE; MRTZ 32_R, 32_ABGR,
    // UINT16_ABGR
    const uint32_t z_order = fs->early_depth  ? 1u << 12 | 1u << 4 | (fs->writes_mem ? 1u << 10 : 0u)
                             : fs->writes_mem ? 0u << 4 | 1u << 9
                                              : 1u << 4;
    pm4_set_context_reg(emit, kCtxDbShaderControl, z_order | (fs->writes_depth ? (1u << 0) : 0u) |
                                                       (fs->uses_kill ? (1u << 6) : 0u) | (fs->writes_mask ? 1u << 8 : 0u));
    pm4_set_context_reg(emit, kCtxSpiShaderZFormat,
                        fs->writes_mask ? (fs->writes_depth ? kGcnSpi32Abgr : kGcnSpiUint16Abgr) : fs->writes_depth ? kGcnSpi32R : 0u);
    // DB_COUNT_CONTROL: exact sample counts (PERFECT_ZPASS_COUNTS) only for draws of an open samples query
    uint32_t count_ctl = d->gen == GcnGen::kSi ? 1u : 0u; // ZPASS_INCREMENT_DISABLE; ZPASS_ENABLE = 0 from CIK
    if (st.count_samples)
        count_ctl = d->gen == GcnGen::kSi ? 2u : 2u | 1u << 8 | 1u << 24 | 1u << 28; // + ZPASS, SLICE_EVEN / ODD
    if (st.count_samples) count_ctl |= static_cast<uint32_t>(__builtin_ctz(P::target_samples(st))) << 4; // SAMPLE_RATE
    pm4_set_context_reg(emit, kCtxDbCountControl, count_ctl);

    // 6. Viewport, Clip Space, Scissor, Rasterizer/Culling
    const bool half_z = (st.rs.flags & abi::kPipeRsClipHalfZ) != 0u;
    const bool depth_clamp = (st.rs.flags & abi::kPipeRsDepthClamp) != 0u;
    // the viewport indices the shader selects from (USE_VTX_VIEWPORT_INDX), each with its transform and depth range;
    // the DB clamps depth to the depth range only when clamping, otherwise to [0, 1] (radv RADV_DEPTH_CLAMP_MODE_ZERO_TO_ONE)
    const uint32_t vp_n = vs->writes_viewport ? (st.views ? (st.views < abi::kPipeMaxViewports ? st.views : abi::kPipeMaxViewports) : 1u) : 1u;
    for (uint32_t v = 0u; v < vp_n; ++v) {
        const P::Viewport& vp = P::view(st, v).vp;
        const float zs = half_z ? (vp.zfar - vp.znear) : ((vp.zfar - vp.znear) * 0.5f);
        const float zo = half_z ? vp.znear : ((vp.zfar + vp.znear) * 0.5f);
        const uint32_t vport[6] = {
            f32_bits(vp.w * 0.5f), f32_bits(vp.x + vp.w * 0.5f), f32_bits(vp.h * 0.5f), f32_bits(vp.y + vp.h * 0.5f),
            f32_bits(zs), f32_bits(zo),
        };
        pm4_set_context_reg_seq(emit, kCtxPaClVportXscale0 + v * 0x18u, vport, 6u);
        const uint32_t zr[2] = {f32_bits(!depth_clamp ? 0.0f : vp.znear < vp.zfar ? vp.znear : vp.zfar),
                                f32_bits(!depth_clamp ? 1.0f : vp.znear > vp.zfar ? vp.znear : vp.zfar)};
        pm4_set_context_reg_seq(emit, kCtxPaScVportZmin0 + v * 8u, zr, 2u);
    }
    pm4_set_context_reg(emit, kCtxPaClVteCntl, 0x0000043Fu); // enable X/Y/Z viewport scale+offset, divide by W, VTX_W0_FMT=1 (1/W)
    uint32_t clip_cntl = (half_z ? (1u << 19) : 0u) |
                         (depth_clamp ? ((1u << 26) | (1u << 27)) : 0u) |
                         ((st.rs.flags & abi::kPipeRsDiscard) ? (1u << 22) : 0u); // DX_RASTERIZATION_KILL
    pm4_set_context_reg(emit, kCtxPaClClipCntl, clip_cntl);

    uint32_t su_sc = 0u;
    if (st.rs.cull == abi::PipeCull::kFront || st.rs.cull == abi::PipeCull::kFrontAndBack) su_sc |= (1u << 0);
    if (st.rs.cull == abi::PipeCull::kBack  || st.rs.cull == abi::PipeCull::kFrontAndBack) su_sc |= (1u << 1);
    if ((st.rs.flags & abi::kPipeRsFrontCcw) == 0u) su_sc |= (1u << 2); // FACE=1 => CW is front
    if (st.rs.poly_front != abi::PipePolyMode::kFill || st.rs.poly_back != abi::PipePolyMode::kFill) {
        su_sc |= (1u << 3) | // POLY_MODE = DUAL_MODE
                 (map_poly_mode(st.rs.poly_front) << 5) |
                 (map_poly_mode(st.rs.poly_back) << 8);
    }
    // offset per face by the mode it is drawn in, never for lines and points themselves (POLY_OFFSET_PARA_ENABLE off)
    auto face_off = [&](abi::PipePolyMode m) {
        const uint32_t f = m == abi::PipePolyMode::kFill   ? abi::kPipeRsOffsetFill
                           : m == abi::PipePolyMode::kLine ? abi::kPipeRsOffsetLine
                                                           : abi::kPipeRsOffsetPoint;
        return (st.rs.flags & f) != 0u;
    };
    const bool off_front = face_off(st.rs.poly_front), off_back = face_off(st.rs.poly_back);
    if (off_front || off_back) {
        su_sc |= (off_front ? 1u << 11 : 0u) | (off_back ? 1u << 12 : 0u); // POLY_OFFSET_FRONT_ENABLE, BACK_ENABLE
        // POLY_OFFSET_NEG_NUM_DB_BITS -16 / -24 / -23 (float) with units x4 / x2 / x1 (Mesa si_create_rs_state)
        const P::PipeFmt zf = st.zs.valid() ? st.zs.fmt : P::PipeFmt::kZ24UnormS8Uint;
        const bool z16 = zf == P::PipeFmt::kZ16Unorm;
        const bool zfloat = zf == P::PipeFmt::kZ32Float || zf == P::PipeFmt::kZ32FloatS8X24Uint;
        const uint32_t db_fmt_cntl = z16 ? (0x100u - 16u) : zfloat ? ((0x100u - 23u) | (1u << 8)) : (0x100u - 24u);
        const float units = st.rs.offset_units * (z16 ? 4.0f : zfloat ? 1.0f : 2.0f);
        pm4_set_context_reg(emit, kCtxPaSuPolyOffsetDbFmtCntl, db_fmt_cntl);
        pm4_set_context_reg(emit, kCtxPaSuPolyOffsetClamp, f32_bits(st.rs.offset_clamp));
        const uint32_t off_vals[4] = {
            f32_bits(st.rs.offset_factor * 16.0f), f32_bits(units),
            f32_bits(st.rs.offset_factor * 16.0f), f32_bits(units),
        };
        pm4_set_context_reg_seq(emit, kCtxPaSuPolyOffsetFrontScale, off_vals, 4u);
    }
    // polygons take their colour from the first vertex (GL)
    if (!(st.rs.flags & abi::kPipeRsFlatFirst) && dr.prim != abi::PipePrim::kPolygon) su_sc |= (1u << 19); // PROVOKING_VTX_LAST
    pm4_set_context_reg(emit, kCtxPaSuScModeCntl, su_sc);

    // Point and line sizes: half sizes in 12.4 fixed point; without per-vertex sizes the range forces the state's
    // (si_create_rs_state). Line stipple restarts per line of a list, per packet of strips and loops.
    const bool vtx_psize = vs->writes_point_size && (st.rs.flags & abi::kPipeRsProgPointSize);
    const uint32_t psize = half_12p4(st.rs.point_size);
    pm4_set_context_reg(emit, kCtxPaSuPointSize, psize | psize << 16);
    pm4_set_context_reg(emit, kCtxPaSuPointMinmax, vtx_psize ? half_12p4(1.0f) | half_12p4(kGcnMaxPointSize) << 16
                                                             : psize | psize << 16);
    pm4_set_context_reg(emit, kCtxPaSuLineCntl, half_12p4(st.rs.line_width));
    const bool stipple = (st.rs.flags & abi::kPipeRsLineStipple) && line_raster(st, rprim);
    if (stipple) {
        const bool per_line = rprim == abi::PipePrim::kLines || rprim == abi::PipePrim::kLinesAdj;
        pm4_set_context_reg(emit, kCtxPaScLineStipple, st.rs.line_pattern | ((st.rs.line_factor - 1u) & 0xFFu) << 16 |
                                                           (per_line ? 1u : 2u) << 29); // AUTO_RESET_CNTL
    }
    const bool msaa = P::target_samples(st) > 1u && (st.rs.flags & abi::kPipeRsMultisample);
    // LINE_STIPPLE, VPORT_SCISSOR_ENABLE (the per-viewport scissors above), MSAA_ENABLE
    pm4_set_context_reg(emit, kCtxPaScModeCntl0, (stipple ? 1u << 2 : 0u) | 1u << 1 | (msaa ? 1u : 0u));
    emit_msaa(d, st, st.blend[0], st.ncolor && st.color[0].valid() && P::fmt_is_integer(st.color[0].fmt),
              fs->raster & kGcnFsPerSample, dst_linear);
    // the stipple needs SWITCH_ON_EOP (and WD_SWITCH_ON_EOP from CIK)
    // PARTIAL_VS_WAVE_ON with a GS on GFX8, which radeonsi needs on Tonga, Fiji and Polaris against a hang
    uint32_t ia_multi = (hs ? tl.patches - 1u : 0x7Fu) | (stipple ? (1u << 17) | (d->gen != GcnGen::kSi ? 1u << 20 : 0u) : 0u) |
                        (gs && d->gen == GcnGen::kVi ? 1u << 16 : 0u);
    // tessellation (radeonsi si_get_init_multi_vgt_param): a primitive group per HS workgroup; SWITCH_ON_EOI with
    // PARTIAL_ES_WAVE_ON for patch ids, PARTIAL_VS_WAVE_ON against the Tahiti, Pitcairn and Bonaire GS hang, for
    // distributed patches, and with SWITCH_ON_EOI on Hawaii, GFX8 with a GS and instanced Bonaire draws
    if (hs) {
        const bool eoi = hs->uses_tess_primid || dsh.tes->uses_tess_primid;
        const bool old2se = dev_in(d, 0x6780u, 0x679Fu) || dev_in(d, 0x6800u, 0x681Fu) || dev_in(d, 0x6640u, 0x665Fu);
        if (eoi) ia_multi |= 1u << 19 | 1u << 18;
        if (gs && old2se) ia_multi |= 1u << 16;
        if (distributed_tess(d)) ia_multi |= gs ? 1u << 18 : 1u << 16;
        if (eoi && (gcn_hawaii(d) || (d->gen == GcnGen::kVi && gs))) ia_multi |= 1u << 16;
        if (eoi && dev_in(d, 0x6640u, 0x665Fu) && dr.instances > 1u) ia_multi |= 1u << 16;
    }
    // a context register up to GFX8 (amdgpu gfx_7/gfx_8 mmIA_MULTI_VGT_PARAM 0xa2aa), SET_CONTEXT_REG INDEX 1 from
    // GFX7 on (radeonsi radeon_opt_set_context_reg_idx)
    emit(pm4_type3(kPm4SetContextReg, 2u));
    emit(((kCtxIaMultiVgtParam - kPm4ContextRegBase) >> 2) | (d->gen != GcnGen::kSi ? 1u << 28 : 0u));
    emit(ia_multi);
    // FLAT_SHADE inputs take the provoking vertex; point sprites replace PT_SPRITE_TEX inputs by (s, t, 0, 1)
    pm4_set_context_reg(emit, kCtxSpiInterpControl0,
                        1u | ((st.rs.flags & abi::kPipeRsPointSprite) ? 1u << 1 : 0u) | 2u << 2 | 3u << 5 | 0u << 8 |
                            1u << 11 | ((st.rs.flags & abi::kPipeRsPointSpriteLowerLeft) ? 1u << 14 : 0u));

    if (fb_w == 0u) fb_w = fb_h = kGcnMaxRtDim; // no target: the viewport and the scissor alone limit the draw
    // the scissor of viewport index v within the targets; with several indices only the viewport scissors cut
    auto scissor = [&](uint32_t v, uint32_t& tl, uint32_t& br) {
        const P::View vw = P::view(st, v);
        uint32_t x0 = 0u, y0 = 0u, x1 = fb_w, y1 = fb_h;
        if (vw.scissor_en) {
            x0 = vw.scissor.x < fb_w ? vw.scissor.x : fb_w, y0 = vw.scissor.y < fb_h ? vw.scissor.y : fb_h;
            const uint64_t ex = uint64_t{vw.scissor.x} + vw.scissor.w, ey = uint64_t{vw.scissor.y} + vw.scissor.h;
            x1 = ex < fb_w ? static_cast<uint32_t>(ex) : fb_w, y1 = ey < fb_h ? static_cast<uint32_t>(ey) : fb_h;
        }
        tl = (x0 & 0x7FFFu) | ((y0 & 0x7FFFu) << 16), br = (x1 & 0x7FFFu) | ((y1 & 0x7FFFu) << 16);
    };
    uint32_t sc_tl = 0u, sc_br = 0u;
    if (vp_n > 1u) sc_br = (fb_w & 0x7FFFu) | ((fb_h & 0x7FFFu) << 16);
    else scissor(0u, sc_tl, sc_br);
    pm4_set_context_reg(emit, kCtxPaScScreenScissorTl, sc_tl);
    pm4_set_context_reg(emit, kCtxPaScScreenScissorBr, sc_br);
    pm4_set_context_reg(emit, kCtxPaScWindowScissorTl, sc_tl | (1u << 31));
    pm4_set_context_reg(emit, kCtxPaScWindowScissorBr, sc_br);
    pm4_set_context_reg(emit, kCtxPaScGenericScissorTl, sc_tl | (1u << 31));
    pm4_set_context_reg(emit, kCtxPaScGenericScissorBr, sc_br);
    for (uint32_t v = 0u; v < vp_n; ++v) {
        uint32_t tl = 0u, br = 0u;
        scissor(v, tl, br);
        pm4_set_context_reg(emit, kCtxPaScVportScissor0Tl + v * 8u, tl | (1u << 31));
        pm4_set_context_reg(emit, kCtxPaScVportScissor0Br + v * 8u, br);
    }

    // 7. SPI Varying Routing (VS exports -> FS inputs)
    const uint32_t vs_ec = (vs->num_params > 0u) ? (vs->num_params - 1u) : 0u;
    pm4_set_context_reg(emit, kCtxSpiVsOutConfig, vs_ec << 1);
    // position exports come packed: 4COMP for each of them
    uint32_t pos_fmt = 0u;
    for (uint32_t i = 0u; i < vs->pos_exports && i < 4u; ++i) pos_fmt |= 4u << (i * 4u);
    pm4_set_context_reg(emit, kCtxSpiShaderPosFormat, pos_fmt);
    // USE_VTX_POINT_SIZE, USE_VTX_RENDER_TARGET_INDX on layered targets, VS_OUT_MISC_VEC_ENA and _SIDE_BUS_ENA,
    // VS_OUT_CCDIST0/1_VEC_ENA, CLIP_DIST_ENA of the enabled clip distances and CULL_DIST_ENA of the written cull
    // distances (radeonsi si_get_vs_out_cntl)
    const bool misc = vs->writes_point_size || vs->writes_layer || vs->writes_viewport || vs->edge_flag;
    const uint32_t dists = vs->clip_dist_mask | vs->cull_dist_mask;
    const uint32_t vs_out_cntl = (st.rs.clip_mask & 0xFFu) | uint32_t{vs->cull_dist_mask} << 8 | (vtx_psize ? 1u << 16 : 0u) |
                                 (vs->edge_flag ? 1u << 17 : 0u) | // USE_VTX_EDGE_FLAG
                                 (vs->writes_layer && layered_targets(st) ? 1u << 18 : 0u) |
                                 (vs->writes_viewport ? 1u << 19 : 0u) | // USE_VTX_VIEWPORT_INDX
                                 (misc ? 1u << 21 | 1u << 24 : 0u) | ((dists & 0x0Fu) ? 1u << 22 : 0u) |
                                 ((dists & 0xF0u) ? 1u << 23 : 0u);
    pm4_set_context_reg(emit, kCtxPaClVsOutCntl, vs_out_cntl);
    // BC_OPTIMIZE_DISABLE: centroid barycentrics also in fully covered quads (the shader does not pick the center)
    pm4_set_context_reg(emit, kCtxSpiPsInControl, (fs->num_params & 0x3Fu) | ((fs->ps_input_ena & 0x44u) ? 1u << 14 : 0u));
    pm4_set_context_reg(emit, kCtxSpiPsInputEna, fs->ps_input_ena);
    pm4_set_context_reg(emit, kCtxSpiPsInputAddr, fs->ps_input_ena);
    for (uint32_t k = 0u; k < fs->num_params; ++k) {
        const auto& fi = fs->varyings[k];
        // unmatched: DEFAULT_VAL 1 (0,0,0,1); integer system values nobody writes read 0 (DEFAULT_VAL 0)
        const bool sysval = fi.sem == S::Sem::kLayer || fi.sem == S::Sem::kViewport || fi.sem == S::Sem::kPrimitiveId;
        uint32_t cntl = (sysval ? 0u : 1u << 8) | (1u << 5);
        // unqualified colour inputs follow the flat shading state
        const bool col = fi.sem == S::Sem::kColor || fi.sem == S::Sem::kBackColor;
        const bool flat = fi.interp == S::Interp::kFlat || (col && (st.rs.flags & abi::kPipeRsFlatShade));
        // back colours the VS does not write take the front ones
        for (uint32_t pass = 0u; pass < 2u && (cntl & (1u << 5)); ++pass) {
            const S::Sem want = pass && fi.sem == S::Sem::kBackColor ? S::Sem::kColor : fi.sem;
            for (uint32_t m = 0u; m < vs->num_params; ++m) {
                if (vs->varyings[m].sem == want && vs->varyings[m].index == fi.index) {
                    cntl = (m & 0x1Fu) | (flat ? (1u << 10) : 0u);
                    break;
                }
            }
        }
        if (fi.sem == S::Sem::kPointCoord) cntl = 1u << 17; // PT_SPRITE_TEX
        pm4_set_context_reg(emit, kCtxSpiPsInputCntl0 + k * 4u, cntl);
    }

    // 8. Bind VS & PS Shaders + User Data SGPRs
    const bool tes_vs = hs && !gs, vs_vgt_primid = vs->vs_primid && vs->stage == S::Stage::kVertex;
    if (lane) pm4_set_context_reg(emit, kCtxSpiTmpringSize, d->scratch_waves | (d->scratch_wave_bytes >> 10) << 12);
    const uint64_t vs_mc = (d->vram_mc_base + vs->code_off) >> 8;
    // si_shader_encode_vgprs / _sgprs: allocated registers in granules of 4 VGPRs and 8 SGPRs, minus one
    const uint32_t vs_vgpr_blk = (vs->num_vgprs > 0u) ? ((vs->num_vgprs - 1u) >> 2) : 0u;
    const uint32_t vs_sgpr_blk = (vs->num_sgprs > 0u) ? ((vs->num_sgprs - 1u) >> 3) : 0u;
    const uint32_t vs_pgm[4] = {
        static_cast<uint32_t>(vs_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(vs_mc >> 32),
        (vs_vgpr_blk & 0x3Fu) | ((vs_sgpr_blk & 0xFu) << 6) | (0xC0u << 12) | (1u << 21) /*DX10_CLAMP*/ |
            // VGPR_COMP_CNT: INSTANCE_ID in v3, VSPrimID v2; the TES: u, v, rel patch, the patch id in v3
            (tes_vs ? (vs->tes_primid ? 3u : 2u) << 24 : vs->uses_instance_id ? 3u << 24 : vs_vgt_primid ? 2u << 24 : 0u),
        // USER_SGPR (vtab, vs_cb, vs_tex, base_instance; the TES layout), SCRATCH_EN, SO_BASEn_EN and SO_EN: streamout
        // config, write index and buffer offsets follow the user SGPRs, the TES's offchip offset (OC_LDS_EN), then
        // the scratch wave offset
        ((tes_vs ? kGcnTesUserSgprs : kGcnVsUserSgprs) << 1) | (vs->uses_scratch ? 1u : 0u) | (tes_vs ? 1u << 7 : 0u) |
            (vs->so_nbuf ? ((1u << vs->so_nbuf) - 1u) << 8 | 1u << 12 : 0u),
    };
    pm4_set_sh_reg_seq(emit, kShSpiPgmLoVs, vs_pgm, 4u);
    const uint32_t vx_ud[7] = {
        static_cast<uint32_t>(vtab_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(vtab_mc >> 32),
        static_cast<uint32_t>(vs_cb_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(vs_cb_mc >> 32),
        static_cast<uint32_t>(vs_tex_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(vs_tex_mc >> 32),
        dr.base_instance,
    };
    // the TES: its table, constants and textures, then the attribute stride, patch base, patch stride, output vertices;
    // the HS: the tess table, constants, textures and its layout
    auto lo = [](uint64_t a) { return static_cast<uint32_t>(a); };
    auto hi = [](uint64_t a) { return static_cast<uint32_t>(a >> 32); };
    const uint32_t tes_ud[kGcnTesUserSgprs] = {lo(etab_mc), hi(etab_mc), lo(tcb[1]), hi(tcb[1]), lo(ttex[1]), hi(ttex[1]),
                                               tl.tes[0], tl.tes[1], tl.tes[2], tl.tes[3]};
    const uint32_t hs_ud[kGcnHsUserSgprs] = {lo(ttab_mc), hi(ttab_mc), lo(tcb[0]), hi(tcb[0]), lo(ttex[0]), hi(ttex[0]),
                                             tl.hs[0], tl.hs[1], tl.hs[2], tl.hs[3], tl.hs[4], tl.hs[5]};
    if (hs) tess_program(d, ls, hs, *dsh.tes->tio, tl, vx_ud, hs_ud, emit);
    if (gs) { // the copy shader takes its table only
        const uint32_t cp_ud[7] = {static_cast<uint32_t>(cvtab_mc), static_cast<uint32_t>(cvtab_mc >> 32), 0u, 0u, 0u, 0u, 0u};
        pm4_set_sh_reg_seq(emit, kShSpiUserDataVs0, cp_ud, 7u);
        gs_program(d, vx, gs, hs ? tes_ud : vx_ud, gstab_mc, gs_cb_mc, gs_tex_mc, emit, hs != nullptr);
    } else if (hs) { // LS_EN, HS_EN, VS_EN DS, DYNAMIC_HS
        pm4_set_sh_reg_seq(emit, kShSpiUserDataVs0, tes_ud, kGcnTesUserSgprs);
        pm4_set_context_reg(emit, kCtxVgtShaderStagesEn, 1u | 1u << 2 | 1u << 6 | 1u << 8);
        pm4_set_context_reg(emit, kCtxVgtGsMode, 0u);
    } else {
        pm4_set_sh_reg_seq(emit, kShSpiUserDataVs0, vx_ud, 7u);
        pm4_set_context_reg(emit, kCtxVgtGsMode, vs_vgt_primid ? 1u : 0u); // VSPrimID needs GS SCENARIO_A
    }
    pm4_set_context_reg(emit, kCtxVgtPrimitiveIdEn, vs_vgt_primid ? 1u : 0u);

    const uint64_t ps_mc = (d->vram_mc_base + fs->code_off) >> 8;
    const uint32_t ps_vgpr_blk = (fs->num_vgprs > 0u) ? ((fs->num_vgprs - 1u) >> 2) : 0u;
    const uint32_t ps_sgpr_blk = (fs->num_sgprs > 0u) ? ((fs->num_sgprs - 1u) >> 3) : 0u;
    const uint32_t ps_pgm[4] = {
        static_cast<uint32_t>(ps_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(ps_mc >> 32),
        (ps_vgpr_blk & 0x3Fu) | ((ps_sgpr_blk & 0xFu) << 6) | (0xC0u << 12) | (1u << 21) /*DX10_CLAMP*/,
        (6u << 1) | (fs->uses_scratch ? 1u : 0u), // USER_SGPR = 6 (s[0:1]=ttab, s[2:3]=fs_cb), s6=prim_mask,
                                                   // SCRATCH_EN: wave offset in s7
    };
    pm4_set_sh_reg_seq(emit, kShSpiPgmLoPs, ps_pgm, 4u);
    // s4, s5: FragCoord.y offset and scale
    const P::CoordRows fc = P::coord_rows(st.rs.flags, st.rs.coord_row, fb_h);
    const uint32_t ps_ud[6] = {
        static_cast<uint32_t>(fs_tex_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(fs_tex_mc >> 32),
        static_cast<uint32_t>(fs_cb_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(fs_cb_mc >> 32),
        f32_bits(fc.offset),
        f32_bits(fc.scale),
    };
    pm4_set_sh_reg_seq(emit, kShSpiUserDataPs0, ps_ud, 6u);

    if (st.so.nbuf) so_begin(d, st, so_pos, emit);
    else if (st.count_prims) pm4_set_context_reg(emit, kCtxVgtStrmoutConfig, 0xFu); // primitives generated of each stream

    // 9. Issue Draw (Indexed or Non-Indexed)
    bool prim_ok = false;
    const uint32_t prim_type = map_prim(dr.prim, &prim_ok);
    gcn_emit_prim_type(d, prim_type);
    emit(pm4_type3(kPm4NumInstances, 1u));
    emit(dr.instances);

    if (dr.indexed) {
        const uint32_t idx_shift = idx_size == 4u ? 2u : idx_size == 2u ? 1u : 0u;
        const uint64_t first_mc = ib_mc + (static_cast<uint64_t>(dr.first) << idx_shift);
        const uint32_t max_idx = static_cast<uint32_t>(ib_bytes >> idx_shift);
        pm4_set_context_reg(emit, kCtxVgtIndxOffset, static_cast<uint32_t>(dr.base_vertex));
        pm4_set_context_reg(emit, kCtxVgtMultiPrimIbResetEn, st.ib.restart_fits() ? 1u : 0u);
        if (st.ib.restart_fits()) {
            const uint32_t ri = idx_size == st.ib.index_bytes ? st.ib.restart_index : 0xFFFFu; // widened: 0xFFFF
            pm4_set_context_reg(emit, kCtxVgtMultiPrimIbResetIndx, ri);
        }
        emit(pm4_type3(kPm4IndexType, 1u));
        emit(idx_size == 4u ? 1u : idx_size == 2u ? 0u : 2u); // VGT_INDEX_16, _32, _8 (GFX8)
        emit(pm4_type3(kPm4DrawIndex2, 5u));
        emit(max_idx);
        emit(static_cast<uint32_t>(first_mc & 0xFFFFFFFFu));
        emit(static_cast<uint32_t>(first_mc >> 32));
        emit(dr.count);
        emit(0x0u); // DI_SRC_SEL_DMA
    } else {
        pm4_set_context_reg(emit, kCtxVgtMultiPrimIbResetEn, 0u);
        pm4_set_context_reg(emit, kCtxVgtIndxOffset, dr.first);
        emit(pm4_type3(kPm4DrawIndexAuto, 2u));
        emit(dr.count);
        emit(0x2u); // DI_SRC_SEL_AUTO_INDEX
    }

    if (st.so.nbuf) so_end(d, st, so_pos, emit);
    if (gs || hs) gs_reset(emit); // later draws, blits and the 2D path run VS and PS only
    else if (st.count_prims) pm4_set_context_reg(emit, kCtxVgtStrmoutConfig, 0u);
    if (st.gfx_stores) { // later commands see the stores: the shaders done, L1 (and L2 write-back) as after dispatches
        emit(pm4_type3(kPm4EventWrite, 1u)), emit((4u << 8) | 0x0Fu); // VS_PARTIAL_FLUSH
        emit(pm4_type3(kPm4EventWrite, 1u)), emit((4u << 8) | 0x10u); // PS_PARTIAL_FLUSH
        gcn_emit_cache_sync(d, coher_l2(d));
    }
    track_draw(d, st, dr, clean || d->idles != idles); // an idle during the draw passed the work before it

    // Defer CB+DB flush across back-to-back draws to the same render target, but kick the CP
    // ring every ~2048 dwords so the GPU overlaps execution with CPU command generation.
    if (((d->ring_wptr - d->ring_committed_wptr) & kRingMaskDw) >= 2048u) gcn_ring_commit(d);
    d->pipe_active = true;
    d->pipe_cb_dirty = true;
    __builtin_memcpy(d->last_pipe_cb_vram, cur_cb, sizeof(cur_cb));
    __builtin_memcpy(d->last_pipe_cb_bytes, cur_cb_bytes, sizeof(cur_cb_bytes));
    d->last_pipe_zs_vram = cur_zs, d->last_pipe_zs_bytes = cur_zs_bytes;
    gcn_invalidate_cache(d);
    if (d->dbg_sync) gcn_wait_idle(self);
    return true;
}


} // namespace fb::gcn::pipe_priv
