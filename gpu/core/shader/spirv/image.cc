// SPIR-V frontend: images, samplers and texture instructions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/spirv/front.h"

namespace gpu::shader::spv {
namespace {

// Spatial coordinate count per SPIR-V Dim (1D, 2D, 3D, Cube)
uint8_t dims_of(uint8_t dim) { return dim == 0 ? 1 : dim == 1 ? 2 : 3; }

} // namespace

bool Front::load_res(const Ptr& p, uint32_t rid, uint32_t type) {
    const Type* t = ty(type);
    if (!t || (t->kind != kTImage && t->kind != kTSampler && t->kind != kTSampled)) return fail("bad resource load type");
    const Type* vt = ty(vars_[p.var].type);
    if (!vt || p.elem >= vt->elems) return fail("descriptor index out of range");
    Res r;
    if (t->kind == kTSampler) r.svar = p.var, r.selem = p.elem;
    else r.ivar = p.var, r.ielem = p.elem, r.itype = type;
    if (p.dyn != kNo) r.dyn = p.dyn, r.dyn_c = p.dyn_c, r.dyn_smp = t->kind == kTSampler, r.count = vt->elems - p.elem;
    res_.push(r);
    if (res_.failed()) return fail("out of memory");
    Id& x = ids_[rid];
    x.kind = kIdRes, x.type = type, x.a = static_cast<uint32_t>(res_.size() - 1);
    return true;
}

bool Front::res_unit(const Res& r, bool dref, uint8_t& unit, TexTarget& tgt, const Type*& it) {
    it = ty(r.itype);
    if (!it || r.ivar == kNo) return fail("texture operation without image");
    if (it->ms) return fail("multisampled images unsupported");
    if (it->sampled == 2) return fail("storage images unsupported");
    const bool shadow = dref || it->shadow == 1, arr = it->arrayed;
    switch (it->dim) {
    case 0:
        if (shadow && arr) return fail("shadow 1D array textures unsupported");
        tgt = shadow ? TexTarget::kShadow1D : arr ? TexTarget::k1DArray : TexTarget::k1D;
        break;
    case 1: tgt = shadow ? (arr ? TexTarget::kShadow2DArray : TexTarget::kShadow2D) : arr ? TexTarget::k2DArray : TexTarget::k2D; break;
    case 2:
        if (shadow || arr) return fail("unsupported 3D texture variant");
        tgt = TexTarget::k3D;
        break;
    case 3:
        if (shadow && arr) return fail("shadow cube array textures unsupported");
        tgt = shadow ? TexTarget::kShadowCube : arr ? TexTarget::kCubeArray : TexTarget::kCube;
        break;
    default: return fail("unsupported image dimension", it->dim);
    }
    const TexRet ret = it->scalar == kTFloat ? TexRet::kFloat : it->sign ? TexRet::kInt : TexRet::kUint;
    for (uint32_t i = 0; i < units_.size(); ++i) {
        const UnitKey& u = units_[i];
        if (u.ivar == r.ivar && u.ielem == r.ielem && u.svar == r.svar && u.selem == r.selem) {
            if (unit_info_[i].target != tgt) return fail("texture used with conflicting targets");
            unit = static_cast<uint8_t>(i);
            return true;
        }
    }
    if (units_.size() >= 32) return fail("too many texture units");
    units_.push({r.ivar, r.ielem, r.svar, r.selem, 0});
    TexBinding tb;
    tb.target = tgt, tb.ret = ret;
    unit_info_.push(tb);
    if (units_.failed() || unit_info_.failed()) return fail("out of memory");
    unit = static_cast<uint8_t>(units_.size() - 1);
    return true;
}

Inst* Front::tex_op(const Res& r, const uint8_t* units, const Src* conds, uint32_t n, TexTarget tgt, Op op, const Dst& d,
                    const Src& a, const Src& b, const Src& c) {
    Inst* last = nullptr;
    if (r.dyn != kNo) emit(Op::kMov, d, imm_s(0)); // out-of-range index: zero result
    for (uint32_t k = 0; k < n; ++k) {
        if (r.dyn != kNo) emit(Op::kIf, {}, conds[k]);
        last = &emit(op, d, a, b, c);
        last->unit = units[k], last->target = tgt;
        if (r.dyn != kNo) emit(Op::kEndIf);
    }
    return last;
}

bool Front::image_inst(const In& in) {
    const uint16_t op = in.op;
    if (in.wc < 4) return fail("short instruction", op);
    const uint32_t rtype = in[1], rid = in[2];
    const Id img = id(in[3]);
    if (!ok() || img.kind != kIdRes) return fail("image operand is not a resource", in[3]);
    const Res r = res_[img.a];
    if (op == OpSampledImage) {
        const Id smp = in.wc >= 5 ? id(in[4]) : Id{};
        if (!ok() || smp.kind != kIdRes || r.ivar == kNo || r.svar != kNo || res_[smp.a].svar == kNo) return fail("bad OpSampledImage");
        const Res& sr = res_[smp.a];
        if (r.dyn != kNo && sr.dyn != kNo) return fail("dynamic indices on both image and sampler");
        Res c = r;
        c.svar = sr.svar, c.selem = sr.selem, c.itype = rtype;
        if (sr.dyn != kNo) c.dyn = sr.dyn, c.dyn_c = sr.dyn_c, c.dyn_smp = 1, c.count = sr.count;
        res_.push(c);
        if (res_.failed()) return fail("out of memory");
        Id& x = ids_[rid];
        x.kind = kIdRes, x.type = rtype, x.a = static_cast<uint32_t>(res_.size() - 1);
        return true;
    }
    if (op == OpImage) {
        Res c = r;
        c.itype = rtype;
        if (c.dyn_smp) c.dyn = kNo, c.dyn_smp = 0;
        c.svar = kNo, c.selem = 0;
        res_.push(c);
        if (res_.failed()) return fail("out of memory");
        Id& x = ids_[rid];
        x.kind = kIdRes, x.type = rtype, x.a = static_cast<uint32_t>(res_.size() - 1);
        return true;
    }
    const Type* rt = ty(rtype);
    if (!rt) return false;
    const bool dref = op == OpImageSampleDrefImplicitLod || op == OpImageSampleDrefExplicitLod ||
                      op == OpImageSampleProjDrefImplicitLod || op == OpImageSampleProjDrefExplicitLod;
    // Dynamically indexed descriptor arrays: one unit per element, selected by comparing the index.
    TexTarget tgt;
    const Type* it;
    const uint32_t nu = r.dyn == kNo ? 1 : r.count;
    if (!nu || nu > 32) return fail("descriptor array too large for dynamic indexing");
    uint8_t units[32];
    Src conds[32];
    for (uint32_t k = 0; k < nu; ++k) {
        Res e = r;
        (r.dyn_smp ? e.selem : e.ielem) += k;
        if (!res_unit(e, dref, units[k], tgt, it)) return false;
        if (r.dyn != kNo) conds[k] = op2(Op::kIEq, 1, rsrc(r.dyn, swz_rep(r.dyn_c)), imm_s(k));
    }
    auto tex = [&](Op o, const Dst& d, const Src& a, const Src& b = {}, const Src& c = {}) {
        return tex_op(r, units, conds, nu, tgt, o, d, a, b, c);
    };
    const uint8_t dims = dims_of(it->dim), ncoord = static_cast<uint8_t>(dims + (it->arrayed ? 1 : 0));
    const uint8_t spatial = it->dim == 3 ? 0 : dims; // cube maps take no texel offsets

    if (op == OpImageQuerySizeLod || op == OpImageQuerySize || op == OpImageQueryLevels) {
        const Src lod = op == OpImageQuerySizeLod ? (in.wc >= 5 ? comp(vsrc(in[4]), 0) : Src{}) : imm_s(0);
        if (!ok() || lod.file == File::kNone) return fail("bad image query");
        const uint32_t t = temp();
        tex(Op::kTxs, rdst(t), lod);
        set_src(rid, rtype, op == OpImageQueryLevels ? rsrc(t, swz_rep(3)) : rsrc(t));
        return ok();
    }

    if (in.wc < 5) return fail("short instruction", op);
    const Type* ct = val_type(in[4]);
    if (!ct || ct->slots != 1) return fail("bad texture coordinate");
    const Src coord = vsrc(in[4]);
    uint32_t base = 5;
    Src ref;
    if (dref) {
        if (in.wc < 6) return fail("missing depth reference");
        ref = comp(vsrc(in[5]), 0);
        base = 6;
    }
    const uint32_t mask = in.wc > base ? in[base] : 0;
    if (mask & (ImOffset | ImConstOffsets | ImSample | ImMinLod)) return fail("unsupported image operand", mask);
    uint32_t at = base + 1;
    Src bias, lod, ddx, ddy, offset;
    auto next = [&]() -> Src {
        if (at >= in.wc) {
            fail("missing image operand");
            return {};
        }
        return vsrc(in[at++]);
    };
    if (mask & ImBias) bias = comp(next(), 0);
    if (mask & ImLod) lod = comp(next(), 0);
    if (mask & ImGrad) ddx = next(), ddy = next();
    if (mask & ImConstOffset) offset = next();
    if (!ok()) return false;

    if (op == OpImageFetch) {
        if (ct->scalar != kTInt || ct->comps < ncoord) return fail("bad fetch coordinate");
        const uint32_t c = temp();
        emit(Op::kMov, rdst(c, mask_n(ncoord)), coord);
        if (offset.file != File::kNone && spatial) emit(Op::kIAdd, rdst(c, mask_n(spatial)), rsrc(c), offset);
        const uint32_t t = temp();
        tex(Op::kTxf, rdst(t), rsrc(c), lod.file != File::kNone ? lod : imm_s(0));
        set_src(rid, rtype, rsrc(t));
        return ok();
    }

    const bool proj = op == OpImageSampleProjImplicitLod || op == OpImageSampleProjExplicitLod ||
                      op == OpImageSampleProjDrefImplicitLod || op == OpImageSampleProjDrefExplicitLod;
    const bool expl = op == OpImageSampleExplicitLod || op == OpImageSampleDrefExplicitLod ||
                      op == OpImageSampleProjExplicitLod || op == OpImageSampleProjDrefExplicitLod;
    if (ct->scalar != kTFloat || ct->comps < ncoord + (proj ? 1 : 0)) return fail("bad texture coordinate");
    if (proj && it->arrayed) return fail("projective sampling of array texture");
    if (expl && lod.file == File::kNone && ddx.file == File::kNone) return fail("explicit lod sampling without Lod or Grad");
    if (m_.stage != Stage::kFragment && !expl) lod = imm_f(0.0f); // implicit lod only exists in fragment shaders
    const uint8_t qc = static_cast<uint8_t>(proj ? ncoord : 0);
    const bool txp = proj && lod.file == File::kNone && bias.file == File::kNone && ddx.file == File::kNone && offset.file == File::kNone;
    const uint32_t c = temp();
    emit(Op::kMov, rdst(c, mask_n(ncoord)), coord);
    if (dref) emit(Op::kMov, rdst(c, static_cast<uint8_t>(1u << ncoord)), ref);
    if (txp) {
        emit(Op::kMov, rdst(c, 8), comp(coord, qc));
    } else if (proj) {
        const Src rq = op1(Op::kRcp, 1, comp(coord, qc));
        emit(Op::kMul, rdst(c, mask_n(ncoord + (dref ? 1 : 0))), rsrc(c), comp(rq, 0));
    }
    if (offset.file != File::kNone && spatial) {
        // Texel offsets in units of the sampled level (explicit lod) or the base level.
        const Src l = lod.file != File::kNone ? op1(Op::kF2I, 1, op1(Op::kRound, 1, lod)) : imm_s(0);
        const uint32_t sz = temp();
        tex(Op::kTxs, rdst(sz), comp(l, 0));
        const Src inv = op1(Op::kRcp, 4, op1(Op::kI2F, 4, rsrc(sz)));
        const Src off = op2(Op::kMul, spatial, op1(Op::kI2F, spatial, offset), inv);
        emit(Op::kAdd, rdst(c, mask_n(spatial)), rsrc(c), off);
    }
    const uint32_t t = temp();
    if (ddx.file != File::kNone) tex(Op::kTxd, rdst(t), rsrc(c), ddx, ddy);
    else if (lod.file != File::kNone) tex(Op::kTxl, rdst(t), rsrc(c), lod);
    else if (bias.file != File::kNone) tex(Op::kTxb, rdst(t), rsrc(c), bias);
    else tex(txp ? Op::kTxp : Op::kTex, rdst(t), rsrc(c));
    set_src(rid, rtype, dref ? rsrc(t, swz_rep(0)) : rsrc(t));
    return ok();
}

} // namespace gpu::shader::spv
