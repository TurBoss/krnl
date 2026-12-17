// SPIR-V frontend: images, samplers and texture instructions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/spirv/front.h"

namespace gpu::shader::spv {
namespace {

// Spatial coordinate count per SPIR-V Dim
uint8_t dims_of(uint8_t dim) { return dim == Dim1D || dim == DimBuffer ? 1 : dim == Dim3D || dim == DimCube ? 3 : 2; }

// Texel coordinate count of a Txf target
uint8_t fetch_coords(TexTarget t) {
    return is_1d(t) ? 1 : t == TexTarget::k2D || t == TexTarget::k2DMS || t == TexTarget::k1DArray ? 2 : 3;
}

} // namespace

bool Front::load_res(const Ptr& p, uint32_t rid, uint32_t type) {
    const Type* t = ty(type);
    if (!t || (t->kind != kTImage && t->kind != kTSampler && t->kind != kTSampled)) return fail("bad resource load type");
    const Type* vt = ty(vars_[p.var].type);
    if (!vt || p.elem >= vt->elems) return fail("descriptor index out of range");
    Res r;
    if (t->kind == kTSampler) r.svar = p.var, r.selem = p.elem;
    else r.ivar = p.var, r.ielem = p.elem, r.itype = type;
    r.etype = type;
    if (p.edyn != kNo) r.dyn = p.edyn, r.dyn_c = p.edyn_c, r.dyn_smp = t->kind == kTSampler, r.count = vt->elems - p.elem, r.step = p.estep;
    res_.push(r);
    if (res_.failed()) return fail("out of memory");
    Id& x = ids_[rid];
    x.kind = kIdRes, x.type = type, x.a = static_cast<uint32_t>(res_.size() - 1);
    return true;
}

// The unit of a texture; a query takes the target other instructions gave it
bool Front::res_unit(const Res& r, bool dref, bool query, uint8_t& unit, TexTarget& tgt, const Type*& it) {
    it = ty(r.itype);
    if (!it || r.ivar == kNo) return fail("texture operation without image");
    if (it->ms && it->dim != DimSubpassData && (it->dim != Dim2D || it->sampled == 2)) return fail("multisampled storage images unsupported");
    const bool shadow = dref || (it->shadow && (query || !opt_.opengl)), arr = it->arrayed; // OpenGL ignores Depth
    TexKind kind = TexKind::kSampled;
    if (it->dim == DimSubpassData) {
        if (m_.stage != Stage::kFragment || arr) return fail("input attachment outside a fragment shader");
        kind = TexKind::kInputAttachment;
        tgt = opt_.layered_inputs ? it->ms ? TexTarget::k2DMSArray : TexTarget::k2DArray : it->ms ? TexTarget::k2DMS : TexTarget::k2D;
    } else if (it->dim == DimBuffer) {
        if (arr) return fail("arrayed texel buffer");
        kind = TexKind::kTexelBuffer, tgt = TexTarget::kBuffer;
    } else if (it->sampled == 2) {
        // Storage cube (array) views are read as 2D arrays of faces.
        kind = TexKind::kStorageImage;
        switch (it->dim) {
        case Dim1D: tgt = arr ? TexTarget::k1DArray : TexTarget::k1D; break;
        case Dim2D: tgt = arr ? TexTarget::k2DArray : TexTarget::k2D; break;
        case Dim3D: if (arr) return fail("arrayed 3D image"); tgt = TexTarget::k3D; break;
        case DimCube:
            if (arr && !opt_.cube_arrays) return fail("cube map arrays not supported by the device");
            tgt = TexTarget::k2DArray;
            break;
        default: return fail("unsupported storage image dimension", it->dim);
        }
    }
    if (kind == TexKind::kSampled && it->ms) tgt = arr ? TexTarget::k2DMSArray : TexTarget::k2DMS;
    else if (kind == TexKind::kSampled) switch (it->dim) {
    case 0:
        tgt = shadow ? (arr ? TexTarget::kShadow1DArray : TexTarget::kShadow1D) : arr ? TexTarget::k1DArray : TexTarget::k1D;
        break;
    case 1: tgt = shadow ? (arr ? TexTarget::kShadow2DArray : TexTarget::kShadow2D) : arr ? TexTarget::k2DArray : TexTarget::k2D; break;
    case 2:
        if (shadow || arr) return fail("unsupported 3D texture variant");
        tgt = TexTarget::k3D;
        break;
    case 3:
        if (arr && !opt_.cube_arrays) return fail("cube map arrays not supported by the device");
        tgt = shadow ? (arr ? TexTarget::kShadowCubeArray : TexTarget::kShadowCube) : arr ? TexTarget::kCubeArray : TexTarget::kCube;
        break;
    case DimRect:
        if (arr || !opt_.opengl) return fail("unsupported rectangle texture");
        tgt = shadow ? TexTarget::kShadowRect : TexTarget::kRect;
        break;
    default: return fail("unsupported image dimension", it->dim);
    }
    if (kind != TexKind::kSampled && r.svar != kNo) return fail("image kind used with a sampler");
    const TexRet ret = it->scalar == kTFloat ? TexRet::kFloat : it->sign ? TexRet::kInt : TexRet::kUint;
    for (uint32_t i = 0; i < units_.size(); ++i) {
        UnitKey& u = units_[i];
        if (u.ivar == r.ivar && u.ielem == r.ielem && u.svar == r.svar && u.selem == r.selem) {
            if (u.query && !query) unit_info_[i].target = tgt, u.query = false;
            if (query && opt_.opengl) tgt = unit_info_[i].target;
            if (unit_info_[i].target != tgt) return fail("texture used with conflicting targets");
            unit = static_cast<uint8_t>(i);
            return true;
        }
    }
    if (units_.size() >= 32) return fail("too many texture units");
    units_.push({r.ivar, r.ielem, r.svar, r.selem, query && opt_.opengl});
    TexBinding tb;
    tb.target = tgt, tb.ret = ret, tb.kind = kind;
    if (kind == TexKind::kStorageImage || kind == TexKind::kTexelBuffer) tb.format = it->format;
    if (kind == TexKind::kInputAttachment) {
        const uint32_t ia = deco(vars_[r.ivar].id).input_index;
        if (ia == kNo) return fail("input attachment without InputAttachmentIndex");
        tb.input_index = ia + r.ielem;
    }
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
        if (op != Op::kTxs && op != Op::kLodq)
            for (int j = 0; j < 3; ++j) last->offset[j] = toff_[j];
        if (r.dyn != kNo) emit(Op::kEndIf);
    }
    return last;
}

// ConstOffset within the IR range goes into the instructions when the driver takes texel offsets
bool Front::native_offset(const Src& off, uint8_t spatial, TexTarget tgt) {
    if (!opt_.tex_offsets || off.file != File::kImm || !spatial || spatial > offset_axes(tgt)) return false;
    int8_t o[3] = {0, 0, 0};
    for (uint8_t k = 0; k < spatial; ++k) {
        const int32_t v = static_cast<int32_t>(m_.imm[off.index * 4 + swz_comp(off.swizzle, k)]);
        if (v < kMinTexelOffset || v > kMaxTexelOffset) return false;
        o[k] = static_cast<int8_t>(v);
    }
    for (int k = 0; k < 3; ++k) toff_[k] = o[k];
    return true;
}

// The gathers of OpenGL with offsets: the instructions take those within the limits, others move the coordinates
bool Front::gather_offset(const In& in, const Res& r, const uint8_t* units, const Src* conds, uint32_t nu, TexTarget tgt, uint8_t ncoord, uint32_t cmp, const Src& gref) {
    const uint32_t mask = in[6];
    if ((mask != ImConstOffset && mask != ImOffset && mask != ImConstOffsets) || !offset_axes(tgt)) return fail("unsupported gather operand", mask);
    if (in.wc < 8) return fail("missing image operand");
    const Type *ct = val_type(in[4]), *ot = val_type(in[7]);
    const uint32_t runs = mask == ImConstOffsets ? 4 : 1;
    const bool dref = gref.file != File::kNone, rect = tgt == TexTarget::kRect || tgt == TexTarget::kShadowRect;
    if (!ct || !ot || ct->scalar != kTFloat || ct->comps < ncoord) return fail("bad gather coordinate");
    if (ot->scalar != kTInt || ot->slots != runs || slot_comps(ids_[in[7]].type, 0) != 2) return fail("bad gather offset");
    const uint32_t c = temp(), t = temp(), one = temp();
    emit(Op::kMov, rdst(c, mask_n(ncoord)), vsrc(in[4]));
    if (dref) emit(Op::kMov, rdst(c, static_cast<uint8_t>(1u << ncoord)), gref);
    for (uint32_t k = 0; k < runs && ok(); ++k) {
        const Src off = vsrc(in[7], k);
        int8_t o[2] = {0, 0};
        if (off.file == File::kImm) {
            for (uint8_t d = 0; d < 2; ++d) {
                const int32_t v = static_cast<int32_t>(m_.imm[off.index * 4 + swz_comp(off.swizzle, d)]);
                o[d] = static_cast<int8_t>(v < kMinTexelOffset ? kMinTexelOffset : v > kMaxTexelOffset ? kMaxTexelOffset : v);
            }
        } else if (runs > 1) {
            return fail("gather offsets are not constant");
        } else if (rect) {
            emit(Op::kAdd, rdst(c, 3), rsrc(c), op1(Op::kI2F, 2, off));
        } else { // in texels of the base level
            const uint32_t sz = temp();
            tex_op(r, units, conds, nu, tgt, Op::kTxs, rdst(sz), imm_s(0));
            emit(Op::kAdd, rdst(c, 3), rsrc(c), op2(Op::kDiv, 2, op1(Op::kI2F, 2, off), op1(Op::kI2F, 2, rsrc(sz))));
        }
        toff_[0] = o[0], toff_[1] = o[1];
        tex_op(r, units, conds, nu, tgt, Op::kTg4, rdst(runs > 1 ? one : t), rsrc(c), imm_s(cmp));
        if (runs > 1) emit(Op::kMov, rdst(t, static_cast<uint8_t>(1u << k)), rsrc(one, swz_rep(3))); // texel i0, j0
    }
    toff_[0] = toff_[1] = 0;
    set_src(in[2], in[1], rsrc(t));
    return ok();
}

bool Front::image_inst(const In& in) {
    const uint16_t op = in.op;
    toff_[0] = toff_[1] = toff_[2] = 0;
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
        if (sr.dyn != kNo) c.dyn = sr.dyn, c.dyn_c = sr.dyn_c, c.dyn_smp = 1, c.count = sr.count, c.step = sr.step;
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
                      op == OpImageSampleProjDrefImplicitLod || op == OpImageSampleProjDrefExplicitLod || op == OpImageDrefGather;
    // Dynamically indexed descriptor arrays: one unit per element, selected by comparing the index.
    TexTarget tgt;
    const Type* it;
    const bool query = op == OpImageQuerySizeLod || op == OpImageQuerySize || op == OpImageQueryLevels || op == OpImageQuerySamples;
    uint8_t units[32];
    Src conds[32];
    uint32_t nu = 0;
    for (uint32_t k = 0; k < (r.dyn == kNo ? 1 : r.count); k += r.step) {
        Res e = r;
        (r.dyn_smp ? e.selem : e.ielem) += k;
        if (opt_.opengl && r.dyn != kNo && elem_type(e.ivar, e.ielem) != r.etype) continue;
        if (nu >= 32) return fail("descriptor array too large for dynamic indexing");
        if (!res_unit(e, dref, query, units[nu], tgt, it)) return false;
        if (r.dyn != kNo) conds[nu] = op2(Op::kIEq, 1, rsrc(r.dyn, swz_rep(r.dyn_c)), imm_s(k));
        ++nu;
    }
    if (!nu) return fail("descriptor index out of range");
    auto tex = [&](Op o, const Dst& d, const Src& a, const Src& b = {}, const Src& c = {}) {
        return tex_op(r, units, conds, nu, tgt, o, d, a, b, c);
    };
    const uint8_t dims = dims_of(it->dim), ncoord = static_cast<uint8_t>(dims + (it->arrayed ? 1 : 0));
    const uint8_t spatial = it->dim == 3 ? 0 : dims; // cube maps take no texel offsets
    const TexKind kind = unit_info_[units[0]].kind;
    const bool storage_cube = kind == TexKind::kStorageImage && it->dim == DimCube;

    if (op == OpImageQuerySizeLod || op == OpImageQuerySize || op == OpImageQueryLevels) {
        if (kind == TexKind::kInputAttachment) return fail("size query of an input attachment");
        const Src lod = op == OpImageQuerySizeLod ? (in.wc >= 5 ? comp(vsrc(in[4]), 0) : Src{}) : imm_s(0);
        if (!ok() || lod.file == File::kNone) return fail("bad image query");
        const uint32_t t = temp();
        tex(Op::kTxs, rdst(t), lod);
        // Cube arrays read as 2D arrays of faces: layers / 6 cubes.
        if (storage_cube && it->arrayed) emit(Op::kUDiv, rdst(t, 4), rsrc(t), imm_s(6));
        set_src(rid, rtype, op == OpImageQueryLevels ? rsrc(t, swz_rep(3)) : rsrc(t));
        return ok();
    }

    if (op == OpImageQuerySamples) {
        if (!it->ms) return fail("sample count query of a single-sampled image");
        const uint32_t t = temp();
        emit(Op::kMov, rdst(t), imm_s(0));
        for (uint32_t k = 0; k < nu; ++k) {
            uint32_t& so = unit_info_[units[k]].samples_offset;
            if (so == kNoBinding) so = size_slot(kSizeSamples, units[k]);
            if (r.dyn != kNo) emit(Op::kIf, {}, conds[k]);
            emit(Op::kMov, rdst(t), csrc(kSizesBuf, so / 16));
            if (r.dyn != kNo) emit(Op::kEndIf);
        }
        set_src(rid, rtype, rsrc(t));
        return ok();
    }

    if (op == OpImageRead) {
        if (kind == TexKind::kSampled) return fail("OpImageRead of a sampled image");
        if (in.wc < 5) return fail("short instruction", op);
        const uint32_t rmask = in.wc > 5 ? in[5] : 0;
        if (rmask != (it->ms ? uint32_t{ImSample} : 0u)) return fail("unsupported image operand", rmask);
        if (it->ms && in.wc < 7) return fail("missing image operand");
        const Type* ct = val_type(in[4]);
        const uint8_t nc = kind == TexKind::kInputAttachment ? 2 : fetch_coords(tgt);
        if (!ct || ct->slots != 1 || ct->scalar != kTInt || ct->comps < nc) return fail("bad image read coordinate");
        const uint32_t c = temp();
        if (kind == TexKind::kInputAttachment) {
            // Attachment texel at the fragment position plus the (constant) coordinate offset.
            if (frag_coord_ == kNo) frag_coord_ = m_.input(Sem::kFragCoord, 0);
            if (m_.failed() || frag_coord_ >= m_.inputs.size()) return fail("out of memory");
            m_.inputs[frag_coord_].mask |= 3;
            emit(Op::kF2I, rdst(c, 3), isrc(frag_coord_));
            emit(Op::kIAdd, rdst(c, 3), rsrc(c), vsrc(in[4]));
            if (opt_.layered_inputs) {
                if (layer_in_ == kNo) layer_in_ = m_.input(Sem::kLayer, 0, Interp::kFlat, 1);
                emit(Op::kMov, rdst(c, 4), isrc(layer_in_, swz_rep(0)));
            }
        } else {
            emit(Op::kMov, rdst(c, mask_n(nc)), vsrc(in[4]));
        }
        const uint32_t t = temp();
        tex(Op::kTxf, rdst(t), rsrc(c), it->ms ? comp(vsrc(in[6]), 0) : imm_s(0));
        set_src(rid, rtype, rsrc(t));
        return ok();
    }
    if (kind != TexKind::kSampled && kind != TexKind::kTexelBuffer)
        return fail("sampling a storage image or input attachment");
    if (kind == TexKind::kTexelBuffer && op != OpImageFetch) return fail("texel buffers only support fetch");
    if (it->ms && op != OpImageFetch) return fail("multisampled images only support fetch");

    if (in.wc < 5) return fail("short instruction", op);
    const Type* ct = val_type(in[4]);
    if (!ct || ct->slots != 1) return fail("bad texture coordinate");
    const Src coord = vsrc(in[4]);
    if (op == OpImageQueryLod) {
        if (m_.stage != Stage::kFragment) return fail("OpImageQueryLod outside a fragment shader");
        const uint8_t nq = static_cast<uint8_t>(it->dim == DimCube ? 3 : dims);
        if (ct->scalar != kTFloat || ct->comps < nq) return fail("bad lod query coordinate");
        const uint32_t c = temp(), t = temp();
        emit(Op::kMov, rdst(c), imm_f(0.0f));
        emit(Op::kMov, rdst(c, mask_n(nq)), coord);
        tex(Op::kLodq, rdst(t), rsrc(c));
        set_src(rid, rtype, rsrc(t));
        return ok();
    }
    if (op == OpImageGather || op == OpImageDrefGather) {
        if (it->dim != Dim2D && it->dim != DimCube && it->dim != DimRect) return fail("gather from an image that is not 2D or cube");
        if (in.wc < 6) return fail("short instruction", op);
        uint32_t cmp = 0;
        Src gref;
        if (op == OpImageGather) {
            if (!const_u32(in[5], cmp) || cmp > 3) return fail("gather component is not a constant 0..3");
        } else {
            gref = comp(vsrc(in[5]), 0);
        }
        const uint32_t gmask = in.wc > 6 ? in[6] : 0;
        if (opt_.opengl && gmask) return gather_offset(in, r, units, conds, nu, tgt, ncoord, cmp, gref);
        if (gmask & ~static_cast<uint32_t>(ImConstOffset)) return fail("unsupported gather operand", gmask);
        if (ct->scalar != kTFloat || ct->comps < ncoord) return fail("bad gather coordinate");
        const uint32_t c = temp();
        emit(Op::kMov, rdst(c, mask_n(ncoord)), coord);
        // shadow cube arrays carry the reference in s1.y
        const bool scube = tgt == TexTarget::kShadowCubeArray;
        if (dref && !scube) emit(Op::kMov, rdst(c, static_cast<uint8_t>(1u << ncoord)), gref);
        if ((gmask & ImConstOffset) && spatial) {
            if (in.wc < 8) return fail("missing image operand");
            // Texel offsets in units of the base level
            const uint32_t sz = temp();
            tex(Op::kTxs, rdst(sz), imm_s(0));
            const Src inv = op1(Op::kRcp, 4, op1(Op::kI2F, 4, rsrc(sz)));
            emit(Op::kAdd, rdst(c, mask_n(spatial)), rsrc(c), op2(Op::kMul, spatial, op1(Op::kI2F, spatial, vsrc(in[7])), inv));
        }
        const uint32_t t = temp();
        if (scube) {
            const uint32_t r = temp();
            emit(Op::kMov, rdst(r), imm_f(0.0f));
            emit(Op::kMov, rdst(r, 2), gref);
            tex(Op::kTg4, rdst(t), rsrc(c), rsrc(r));
        } else {
            tex(Op::kTg4, rdst(t), rsrc(c), imm_s(cmp));
        }
        set_src(rid, rtype, rsrc(t));
        return ok();
    }
    uint32_t base = 5;
    Src ref;
    if (dref) {
        if (in.wc < 6) return fail("missing depth reference");
        ref = comp(vsrc(in[5]), 0);
        base = 6;
    }
    const uint32_t mask = in.wc > base ? in[base] : 0;
    if (mask & (ImOffset | ImConstOffsets | ImMinLod)) return fail("unsupported image operand", mask);
    if (!(mask & ImSample) != !it->ms || (it->ms && (mask & ImLod))) return fail("bad image operands for the sample count", mask);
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
    if (mask & ImSample) lod = comp(next(), 0); // the fetch takes the sample in place of the level
    if (!ok()) return false;
    if (offset.file != File::kNone && op != OpImageGather && op != OpImageDrefGather && native_offset(offset, spatial, tgt))
        offset = {};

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
    const bool scube = tgt == TexTarget::kShadowCubeArray;
    if (dref && !scube) emit(Op::kMov, rdst(c, static_cast<uint8_t>(1u << ncoord)), ref);
    if (txp) {
        emit(Op::kMov, rdst(c, 8), comp(coord, qc));
    } else if (proj) {
        const Src rq = op1(Op::kRcp, 1, comp(coord, qc));
        emit(Op::kMul, rdst(c, mask_n(ncoord + (dref ? 1 : 0))), rsrc(c), comp(rq, 0));
    }
    if (offset.file != File::kNone && spatial) {
        if (it->dim == DimRect) {
            emit(Op::kAdd, rdst(c, 3), rsrc(c), op1(Op::kI2F, 2, offset));
            offset = {};
        }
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
    if (scube) {
        // shadow cube arrays: s1 = (lod or bias, reference); implicit LOD is a zero bias
        if (ddx.file != File::kNone) return fail("gradients with a shadow cube array");
        const uint32_t r = temp();
        emit(Op::kMov, rdst(r), imm_f(0.0f));
        if (lod.file != File::kNone) emit(Op::kMov, rdst(r, 1), lod);
        else if (bias.file != File::kNone) emit(Op::kMov, rdst(r, 1), bias);
        emit(Op::kMov, rdst(r, 2), ref);
        tex(lod.file != File::kNone ? Op::kTxl : Op::kTxb, rdst(t), rsrc(c), rsrc(r));
    } else if (ddx.file != File::kNone) tex(Op::kTxd, rdst(t), rsrc(c), ddx, ddy);
    else if (lod.file != File::kNone) tex(Op::kTxl, rdst(t), rsrc(c), lod);
    else if (bias.file != File::kNone) tex(Op::kTxb, rdst(t), rsrc(c), bias);
    else tex(txp ? Op::kTxp : Op::kTex, rdst(t), rsrc(c));
    set_src(rid, rtype, dref ? rsrc(t, swz_rep(0)) : rsrc(t));
    return ok();
}

} // namespace gpu::shader::spv
