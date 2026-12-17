// SPIR-V frontend: the execution environment of OpenGL (OpenGL 4.6 appendix C)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/spirv/front.h"

namespace gpu::shader::spv {

// Table C.2; pass_a() checks those that depend on the device
bool Front::gl_capability(uint32_t cap) {
    switch (cap) {
    case CapMatrix: case CapShader: case CapGeometry: case CapTessellation: case CapFloat64: case CapAtomicStorage:
    case CapTessellationPointSize: case CapGeometryPointSize: case CapImageGatherExtended: case CapStorageImageMultisample:
    case CapUniformBufferArrayDynamicIndexing: case CapSampledImageArrayDynamicIndexing: case CapStorageBufferArrayDynamicIndexing:
    case CapStorageImageArrayDynamicIndexing: case CapClipDistance: case CapCullDistance: case CapImageCubeArray:
    case CapSampleRateShading: case CapImageRect: case CapSampledRect: case CapSampled1D: case CapImage1D: case CapSampledCubeArray:
    case CapSampledBuffer: case CapImageBuffer: case CapImageMSArray: case CapStorageImageExtendedFormats: case CapImageQuery:
    case CapDerivativeControl: case CapInterpolationFunction: case CapTransformFeedback: case CapGeometryStreams:
    case CapStorageImageWriteWithoutFormat: case CapMultiViewport: case CapSubgroupVoteKHR: case CapAtomicStorageOps:
        return true;
    case CapDrawParameters: return opt_.draw_parameters;
    default: return false;
    }
}

// Checks a variable at module scope against section C.4 and gives uniforms their backing
bool Front::gl_var(Var& v, const Type& t) {
    const Deco d = deco(v.id);
    const uint32_t leaf = leaf_id(v.type);
    const Type* lt = ty(leaf);
    if (!lt) return false;
    switch (v.sc) {
    case ScPushConstant: return fail("storage class of Vulkan", v.sc);
    case ScUniform: case ScStorageBuffer:
        if (lt->kind != kTStruct || !lt->block) return fail("buffer variable without Block", v.sc);
        if (deco(leaf).flags & kDShared) return fail("shared or packed block layout");
        return true;
    case ScUniformConstant:
        if (t.slots == kNo || t.elems == kNo || (!t.slots && !t.elems)) return fail("bad type of a uniform");
        if (lt->kind == kTSampler || (lt->kind == kTImage && lt->sampled != 2)) return fail("separate images and samplers unsupported");
        v.backing = kBUni;
        return true;
    case ScAtomicCounter:
        if (lt->kind != kTInt || lt->sign || t.slots == kNo) return fail("bad type of an atomic counter");
        if (d.offset != kNo && (d.offset & 3 || d.offset > (1u << 28))) return fail("bad Offset of an atomic counter", d.offset);
        v.backing = kBCounter;
        return true;
    default: return true;
    }
}

bool Front::gl_interface() {
    if (m_.stage == Stage::kFragment && !origin_) return fail("fragment shader without origin");
    if (m_.stage != Stage::kCompute || sized_) return true;
    for (uint32_t x = 1; x < ids_.size(); ++x)
        if (ids_[x].kind == kIdConst && deco(x).builtin == BiWorkgroupSize) return true;
    return fail("compute shader without workgroup size");
}

uint32_t Front::gl_slots(uint32_t n) {
    constexpr uint32_t kMax = kMaxStorageBufferBytes / 16;
    if (n > kMax - uni_vec4s_) return fail("too many uniforms"), 0;
    const uint32_t at = uni_vec4s_;
    uni_vec4s_ += n;
    return at;
}

Src Front::gl_draw_param(uint32_t builtin) {
    uint32_t& at = draw_at_[builtin - BiBaseVertex];
    if (at == kNo) at = gl_slots(1);
    return csrc(0, at, swz_rep(0));
}

// The type of descriptor element elem of a variable
uint32_t Front::elem_type(uint32_t var, uint32_t elem) {
    uint32_t tid = vars_[var].type;
    for (uint32_t guard = 0; guard <= kMaxTypeDepth; ++guard) {
        const Type* t = ty(tid);
        if (!t) return kNo;
        if (t->kind == kTArr) {
            const Type* e = ty(t->elem);
            if (!e || !e->elems) return kNo;
            elem %= e->elems, tid = t->elem;
        } else if (t->kind == kTStruct && !t->block) {
            const Member* at = nullptr;
            for (uint32_t i = 0; i < t->count && !at; ++i) {
                const Member& mb = members_[t->first + i];
                const Type* mt = ty(mb.type);
                if (mt && elem >= mb.elem && elem - mb.elem < mt->elems) at = &mb;
            }
            if (!at) return kNo;
            elem -= at->elem, tid = at->type;
        } else {
            return tid;
        }
    }
    return kNo;
}

// Every uniform of a variable gets the next location, and samplers and images their units
bool Front::gl_leaves(uint32_t var, uint32_t tid, uint32_t slot, uint32_t elem, uint32_t& loc, uint32_t depth) {
    const Type* t = ty(tid);
    const uint32_t leaf = leaf_id(tid);
    const Type* lt = ty(leaf);
    if (!t || !lt || depth > 2 * kMaxTypeDepth) return fail("bad type of a uniform");
    if (!t->slots && !t->elems) return true;
    if (lt->kind == kTStruct && t->kind == kTArr) {
        const Type* e = ty(t->elem);
        for (uint32_t i = 0; e && i < t->count && ok(); ++i)
            if (!gl_leaves(var, t->elem, slot + i * e->slots, elem + i * e->elems, loc, depth + 1)) return false;
        return ok();
    }
    if (t->kind == kTStruct) {
        for (uint32_t i = 0; i < t->count && ok(); ++i) {
            const Member mb = members_[t->first + i];
            if (!gl_leaves(var, mb.type, slot + mb.slot, elem + mb.elem, loc, depth + 1)) return false;
        }
        return ok();
    }
    UniLeaf u{var, tid, slot, elem, loc, kNo};
    if (t->elems) {
        const bool image = lt->kind == kTImage;
        if (!image && lt->kind != kTSampled) return fail("separate images and samplers unsupported");
        uint32_t& n = image ? nimages_ : nsamplers_;
        if (t->elems > 32 - n) return fail(image ? "too many storage images" : "too many texture units");
        u.unit = n, n += t->elems;
    }
    if (loc != kNo) {
        const uint32_t n = t->elems ? t->elems : t->slots / lt->slots;
        if (n > 0x10000u || loc > 0x10000u) return fail("uniform location too large", loc);
        loc += n;
    }
    return uniforms_.push(u) || fail("out of memory");
}

uint32_t Front::gl_unit(uint32_t var, uint32_t elem) {
    for (const UniLeaf& u : uniforms_)
        if (u.var == var && u.unit != kNo && elem >= u.elem && elem - u.elem < ty(u.type)->elems) return u.unit + elem - u.elem;
    return kNo;
}

uint32_t Front::counter_key(uint32_t var, bool writes) {
    const uint32_t binding = deco(vars_[var].id).binding;
    vars_[var].used = 1;
    for (uint32_t i = 0; i < sbufs_.size(); ++i)
        if (sbufs_[i].counter && deco(vars_[sbufs_[i].var].id).binding == binding) return sbufs_[i].writes |= writes, i;
    if (sbufs_.size() >= 32) return fail("too many storage and atomic counter buffers"), kNo;
    if (!sbufs_.push({var, 0, kNo, writes, true})) return fail("out of memory"), kNo;
    return static_cast<uint32_t>(sbufs_.size() - 1);
}

// The IR numbers: arrays of blocks, samplers and images have those of all their elements, in the order of the variables,
// and the buffers of atomic counters follow the storage blocks by binding
bool Front::gl_number() {
    if (!cbuf_at_.resize(vars_.size()) || !sbuf_at_.resize(vars_.size()) || !sbuf_unit_.resize(sbufs_.size())) return fail("out of memory");
    uint32_t cbufs = 1;
    for (uint32_t i = 0; i < vars_.size(); ++i) {
        cbuf_at_[i] = sbuf_at_[i] = kNo;
        const Var& v = vars_[i];
        const Type* t = ty(v.type);
        if (!t) return false;
        if (v.backing == kBUni && v.used) {
            uint32_t loc = deco(v.id).location;
            if (!gl_leaves(i, v.type, 0, 0, loc, 0)) return false;
        } else if (v.backing == kBUbo) {
            bool used = false;
            for (const CbufKey& k : cbufs_) used |= k.var == i;
            if (!used) continue;
            if (t->elems > 16 - cbufs) return fail("too many uniform blocks");
            cbuf_at_[i] = cbufs, cbufs += t->elems;
        } else if (v.backing == kBSsbo) {
            bool used = false;
            for (const SbufKey& k : sbufs_) used |= !k.counter && k.var == i;
            if (!used) continue;
            if (t->elems > 32 - nsbufs_) return fail("too many storage blocks");
            sbuf_at_[i] = nsbufs_, nsbufs_ += t->elems;
        }
    }
    for (uint32_t i = 0; i < sbufs_.size(); ++i)
        if (!sbufs_[i].counter) sbuf_unit_[i] = sbuf_at_[sbufs_[i].var] + sbufs_[i].elem;
    for (int64_t last = -1;;) {
        uint32_t next = kNo;
        auto binding = [&](uint32_t i) { return deco(vars_[sbufs_[i].var].id).binding; };
        for (uint32_t i = 0; i < sbufs_.size(); ++i)
            if (sbufs_[i].counter && int64_t{binding(i)} > last && (next == kNo || binding(i) < binding(next))) next = i;
        if (next == kNo) break;
        if (nsbufs_ >= 32) return fail("too many storage and atomic counter buffers");
        last = binding(next), sbuf_unit_[next] = nsbufs_++;
    }
    return ok();
}

// What the shader asks of sizes follows the uniforms, as behind those of GLSL: a word per storage buffer, a vec4 per
// image and a word per sampler
bool Front::gl_sizes() {
    bool has[3] = {false, false, false};
    for (const SizeItem& s : size_items_) has[s.kind] = true;
    if (has[kSizeSbuf]) sbuf_size_ = gl_slots((nsbufs_ + 3) / 4);
    if (has[kSizeImage]) image_size_ = gl_slots(nimages_);
    if (has[kSizeSamples]) tex_samples_ = gl_slots((nsamplers_ + 3) / 4);
    if (!ok()) return false;
    for (Inst& in : m_.code)
        for (Src& s : in.src) {
            if (s.file != File::kConst || s.buf != kSizesBuf) continue;
            if (s.index >= size_items_.size()) return fail("internal: bad size");
            const SizeItem& z = size_items_[s.index];
            s.buf = 0;
            if (z.kind == kSizeImage) {
                s.index = image_size_ + gl_unit(imgs_[z.key].var, imgs_[z.key].elem);
                continue;
            }
            const uint32_t w = z.kind == kSizeSbuf ? sbuf_unit_[z.key] : unit_at_[z.key];
            s.index = (z.kind == kSizeSbuf ? sbuf_size_ : tex_samples_) + w / 4, s.swizzle = swz_rep(static_cast<uint8_t>(w & 3));
        }
    return true;
}

// Byte offset in the sizes buffer of a word, or of a vec4 for images and samples; OpenGL has a vec4 per item until gl_sizes()
uint32_t Front::size_slot(SizeKind kind, uint32_t key) {
    if (kind != kSizeSbuf || opt_.opengl) nsizes_ = (nsizes_ + 3) & ~3u;
    const uint32_t at = nsizes_ * 4;
    nsizes_ += kind != kSizeSbuf || opt_.opengl ? 4 : 1;
    if (opt_.opengl && !size_items_.push({key, kind})) fail("out of memory");
    return at;
}

// SPV_KHR_subgroup_vote; the invocations of a subgroup are those Op::kVoteAny asks
bool Front::vote(const In& in) {
    const Type *t = ty(in[1]), *pt = in.wc >= 4 ? val_type(in[3]) : nullptr;
    if (!t || !pt || t->kind != kTBool || pt->kind != kTBool) return fail("bad subgroup vote", in.op);
    const Src x = comp(vsrc(in[3]), 0);
    if (!opt_.group_vote) return set_src(in[2], in[1], in.op == OpSubgroupAllEqualKHR ? imm_s(~0u) : x), ok();
    auto any = [&](const Src& v) { return op1(Op::kVoteAny, 1, v); };
    auto all = [&] { return op1(Op::kNot, 1, any(op1(Op::kNot, 1, x))); };
    Src r;
    if (in.op == OpSubgroupAnyKHR) r = any(x);
    else if (in.op == OpSubgroupAllKHR) r = all();
    else r = bool_or(all(), op1(Op::kNot, 1, any(x)));
    set_src(in[2], in[1], swizzled(r, swz_rep(0)));
    return ok();
}

// Loads of uniforms outside of blocks, whose booleans are any value but 0
bool Front::uni_load(const Ptr& p, uint32_t rid, uint32_t type) {
    Var& v = vars_[p.var];
    const Type *t = ty(type), *vt = ty(v.type);
    if (!t || !vt) return false;
    v.used = 1;
    if (t->elems) return load_res(p, rid, type);
    if (!t->slots || t->slots == kNo) return fail("bad uniform load type");
    if (v.base == kNo) v.base = gl_slots(vt->slots);
    auto at = [&](uint32_t s, uint32_t of, uint32_t slot) {
        Src x = dyn_rel(p, csrc(0, v.base + p.off + s));
        uint32_t reg = slot;
        const Type* lt = slot_type(of, reg);
        if (lt && lt->scalar == kTBool) return op2(Op::kINe, 4, x, imm_s(0));
        return x.rel != kNoRel ? op1(Op::kMov, 4, x) : x;
    };
    if (p.comp != 0xff || p.dcomp != kNo) {
        const bool second = p.dcomp != kNo && t->wide && p.vcomps > 2;
        const Src w[2] = {at(0, type, 0), second ? at(1, type, 0) : Src{}};
        return set_comp(rid, type, p, w), ok();
    }
    const uint32_t n = t->slots, b = srcs_alloc(n);
    for (uint32_t s = 0; s < n && ok(); ++s) {
        const Src x = at(s, type, s);
        if (ok()) srcs_[b + s] = x;
    }
    if (ok()) set_val(rid, type, b);
    return ok();
}

} // namespace gpu::shader::spv

namespace gpu::shader {

SpirvEntry spirv_find_entry(const uint32_t* words, size_t count, const char* entry, Stage stage, const uint32_t* ids, uint32_t nids) {
    using namespace spv;
    if (!spirv_header(words, count)) return SpirvEntry::kNone;
    const bool swapped = words[0] != kMagic;
    auto word = [&](size_t i) { return swapped ? __builtin_bswap32(words[i]) : words[i]; };
    constexpr uint32_t kModels[] = {0, 4, 5, 3, 1, 2}; // in the order of Stage
    auto decorated = [&](uint32_t id) {
        for (size_t at = 5; at < count;) {
            const uint32_t wc = word(at) >> 16, op = word(at) & 0xffff;
            if (!wc || wc > count - at || op == OpFunction) break;
            if (op == OpDecorate && wc >= 4 && word(at + 2) == DecSpecId && word(at + 3) == id) return true;
            at += wc;
        }
        return false;
    };
    bool name = false, model = false;
    for (size_t at = 5; at < count;) {
        const uint32_t wc = word(at) >> 16, op = word(at) & 0xffff;
        if (!wc || wc > count - at || op == OpFunction) break;
        if (op == OpEntryPoint && wc >= 4) {
            bool same = true;
            for (uint32_t i = 0; same; ++i) {
                same = i / 4 < wc - 3 && (word(at + 3 + i / 4) >> (8 * (i % 4)) & 0xff) == static_cast<uint8_t>(entry[i]);
                if (!entry[i]) break;
            }
            name |= same, model |= same && word(at + 1) == kModels[static_cast<uint8_t>(stage)];
        }
        at += wc;
    }
    if (!name) return SpirvEntry::kNone;
    if (!model) return SpirvEntry::kStage;
    for (uint32_t i = 0; i < nids; ++i)
        if (!decorated(ids[i])) return SpirvEntry::kConstant;
    return SpirvEntry::kFound;
}

bool spirv_header(const uint32_t* words, size_t count) {
    return words && count >= 5 && (words[0] == spv::kMagic || words[0] == __builtin_bswap32(spv::kMagic));
}

} // namespace gpu::shader
