// SPIR-V shaders of OpenGL: the interface of an entry point as the symbols the GLSL linker works with
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/glsl/internal.h"
#include "core/shader/spirv/front.h"

namespace gpu::shader::glsl {
namespace {

struct BuiltIn {
    uint16_t id;
    Bi in, out; // kNone: not in that direction
    const char *in_name, *out_name;
};
constexpr BuiltIn kBuiltIns[] = {
    {spv::BiPosition, Bi::kPosition, Bi::kPosition, "gl_Position", "gl_Position"},
    {spv::BiPointSize, Bi::kPointSize, Bi::kPointSize, "gl_PointSize", "gl_PointSize"},
    {spv::BiClipDistance, Bi::kClipDistance, Bi::kClipDistance, "gl_ClipDistance", "gl_ClipDistance"},
    {spv::BiCullDistance, Bi::kCullDistance, Bi::kCullDistance, "gl_CullDistance", "gl_CullDistance"},
    {spv::BiVertexId, Bi::kVertexId, Bi::kNone, "gl_VertexID", nullptr},
    {spv::BiInstanceId, Bi::kInstanceId, Bi::kNone, "gl_InstanceID", nullptr},
    {spv::BiPrimitiveId, Bi::kPrimitiveIdIn, Bi::kPrimitiveId, "gl_PrimitiveID", "gl_PrimitiveID"},
    {spv::BiInvocationId, Bi::kInvocationId, Bi::kNone, "gl_InvocationID", nullptr},
    {spv::BiLayer, Bi::kLayer, Bi::kLayer, "gl_Layer", "gl_Layer"},
    {spv::BiViewportIndex, Bi::kViewport, Bi::kViewport, "gl_ViewportIndex", "gl_ViewportIndex"},
    {spv::BiTessLevelOuter, Bi::kTessOuter, Bi::kTessOuter, "gl_TessLevelOuter", "gl_TessLevelOuter"},
    {spv::BiTessLevelInner, Bi::kTessInner, Bi::kTessInner, "gl_TessLevelInner", "gl_TessLevelInner"},
    {spv::BiTessCoord, Bi::kTessCoord, Bi::kNone, "gl_TessCoord", nullptr},
    {spv::BiPatchVertices, Bi::kPatchVertices, Bi::kNone, "gl_PatchVerticesIn", nullptr},
    {spv::BiFragCoord, Bi::kFragCoord, Bi::kNone, "gl_FragCoord", nullptr},
    {spv::BiPointCoord, Bi::kPointCoord, Bi::kNone, "gl_PointCoord", nullptr},
    {spv::BiFrontFacing, Bi::kFrontFacing, Bi::kNone, "gl_FrontFacing", nullptr},
    {spv::BiSampleId, Bi::kSampleId, Bi::kNone, "gl_SampleID", nullptr},
    {spv::BiSamplePosition, Bi::kSamplePos, Bi::kNone, "gl_SamplePosition", nullptr},
    {spv::BiSampleMask, Bi::kSampleMaskIn, Bi::kSampleMask, "gl_SampleMaskIn", "gl_SampleMask"},
    {spv::BiFragDepth, Bi::kNone, Bi::kFragDepth, nullptr, "gl_FragDepth"},
    {spv::BiHelperInvocation, Bi::kHelper, Bi::kNone, "gl_HelperInvocation", nullptr},
    {spv::BiNumWorkgroups, Bi::kNumGroups, Bi::kNone, "gl_NumWorkGroups", nullptr},
    {spv::BiWorkgroupId, Bi::kGroupId, Bi::kNone, "gl_WorkGroupID", nullptr},
    {spv::BiLocalInvocationId, Bi::kLocalId, Bi::kNone, "gl_LocalInvocationID", nullptr},
    {spv::BiGlobalInvocationId, Bi::kGlobalId, Bi::kNone, "gl_GlobalInvocationID", nullptr},
    {spv::BiLocalInvocationIndex, Bi::kLocalIndex, Bi::kNone, "gl_LocalInvocationIndex", nullptr},
};
constexpr const char* kDrawParams[3] = {"gl_BaseVertexARB", "gl_BaseInstanceARB", "gl_DrawIDARB"};

bool shadow_target(TexTarget t) { return t >= TexTarget::kShadow1D && t <= TexTarget::kShadowCubeArray; }

struct Import {
    Shader& sh;
    spv::Front& f;
    Vec<uint32_t> structs; // Shader::structs of every type id that has one
    Vec<uint64_t> sizes;   // bytes of every structure in a block, kUnsized until known
    Vec<uint8_t> reads;    // components of every IR input the code uses
    bool ok = true;
    static constexpr uint64_t kUnsized = ~uint64_t{0};

    bool fail(const char* what, uint32_t n = kNone) {
        if (!ok) return false;
        Str s;
        s << "error: SPIR-V: " << what;
        if (n != kNone) s << ' ' << n;
        s << '\n';
        log_str(sh.log, s.c_str());
        return ok = false;
    }
    uint32_t name(const char* s) {
        size_t n = 0;
        while (s[n]) ++n;
        return sh.names.intern(s, n);
    }
    // Variables of two stages are one with the same name
    uint32_t name(const char* what, uint32_t a, uint32_t b = kNone) {
        Str s;
        s << what << ' ' << a;
        if (b != kNone) s << '.' << b;
        return name(s.c_str());
    }

    static Base base_of(const spv::Type& t) {
        return t.scalar == spv::kTBool ? Base::kBool : t.scalar == spv::kTInt ? t.sign ? Base::kInt : Base::kUint : t.wide ? Base::kDouble : Base::kFloat;
    }
    Type opaque(const spv::Type& t, bool shadow) {
        constexpr Samp kPlain[6][2] = {{Samp::k1D, Samp::k1DArray}, {Samp::k2D, Samp::k2DArray}, {Samp::k3D, Samp::k3D},
                                       {Samp::kCube, Samp::kCubeArray}, {Samp::k2DRect, Samp::k2DRect}, {Samp::kBuffer, Samp::kBuffer}};
        constexpr Samp kShadow[6][2] = {{Samp::k1DShadow, Samp::k1DArrayShadow}, {Samp::k2DShadow, Samp::k2DArrayShadow}, {Samp::k3D, Samp::k3D},
                                        {Samp::kCubeShadow, Samp::kCubeArrayShadow}, {Samp::k2DRectShadow, Samp::k2DRectShadow}, {Samp::kBuffer, Samp::kBuffer}};
        if (t.dim > spv::DimBuffer) return fail("image dimension of Vulkan"), err_type();
        const Samp s = t.ms ? t.arrayed ? Samp::k2DMSArray : Samp::k2DMS : (shadow ? kShadow : kPlain)[t.dim][t.arrayed != 0];
        Type r = mk_samp(s, base_of(t));
        return t.kind == spv::kTImage ? r.with(Base::kImage) : r;
    }
    Type type_of(uint32_t tid, bool shadow = false) {
        const spv::Type* p = f.ty(tid);
        if (!p) return fail("bad type"), err_type();
        const spv::Type t = *p;
        switch (t.kind) {
        case spv::kTBool: case spv::kTInt: case spv::kTFloat: return mk(base_of(t));
        case spv::kTVec: return mk(base_of(t), t.comps);
        case spv::kTMat: return mk(base_of(t), t.comps, static_cast<uint8_t>(t.count));
        case spv::kTArr: case spv::kTRtArr:
            if (t.count > 0x7fffffffu) return fail("array too large"), err_type();
            return type_of(t.elem, shadow).array_of(t.kind == spv::kTRtArr ? -1 : static_cast<int32_t>(t.count));
        case spv::kTStruct: return mk_struct(struct_of(tid));
        case spv::kTImage: case spv::kTSampled: return opaque(t, shadow);
        default: return fail("bad type of an interface"), err_type();
        }
    }
    uint32_t struct_of(uint32_t tid) {
        if (structs[tid] != kNone) return structs[tid];
        const spv::Type t = *f.ty(tid);
        Vec<Member> mem;
        for (uint32_t i = 0; i < t.count && ok; ++i) {
            const spv::Member sm = f.members_[t.first + i];
            Member m{};
            m.name = name(""), m.type = type_of(sm.type), m.row_major = (sm.d.flags & spv::kDRowMajor) != 0;
            m.offset = sm.d.offset, m.mstride = sm.d.matrix_stride, m.strides = static_cast<uint32_t>(sh.lists.size());
            const spv::Type* a = f.ty(sm.type);
            for (; a && (a->kind == spv::kTArr || a->kind == spv::kTRtArr); a = f.ty(a->elem)) sh.lists.push(a->stride);
            mem.push(m);
        }
        const Struct s{name(""), static_cast<uint32_t>(sh.members.size()), static_cast<uint32_t>(mem.size())};
        for (const Member& m : mem) sh.members.push(m);
        sh.structs.push(s);
        return structs[tid] = static_cast<uint32_t>(sh.structs.size() - 1);
    }

    // Bytes of t in a block from the member's strides of dimension d on, an array without a size with one element. Elements
    // and columns may not overlap, so that a block has no more members than words.
    uint64_t block_size(const Type& t, const Member& m, uint32_t d) {
        constexpr uint64_t kMax = uint64_t{1} << 32;
        if (t.arr()) {
            const uint32_t stride = sh.lists[m.strides + d];
            const uint64_t e = block_size(t.elem(), m, d + 1), n = t.length() > 0 ? static_cast<uint32_t>(t.length()) : 1u;
            if (ok && (!stride || e > stride)) fail("ArrayStride smaller than an element:", stride);
            return !ok ? 0 : stride * (n - 1) + e > kMax ? kMax : stride * (n - 1) + e;
        }
        if (t.base == Base::kStruct) {
            if (sizes.size() < sh.structs.size()) {
                const size_t had = sizes.size();
                (void)sizes.resize(sh.structs.size());
                for (size_t i = had; i < sizes.size(); ++i) sizes[i] = kUnsized;
            }
            if (sizes[t.strct] != kUnsized) return sizes[t.strct];
            uint64_t end = 0;
            const Struct s = sh.structs[t.strct];
            if (!s.count) return fail("structure without members in a block"), 0;
            for (uint32_t i = 0; i < s.count && ok; ++i) {
                const Member& x = sh.members[s.first + i];
                if (x.offset == kNone) return fail("block member without Offset"), 0;
                const uint64_t e = x.offset + block_size(x.type, x, 0);
                end = e > end ? e : end;
            }
            return sizes[t.strct] = end;
        }
        const uint32_t word = t.dbl() ? 8 : 4;
        if (t.cols == 1) return t.rows * word;
        const uint32_t line = (m.row_major ? t.cols : t.rows) * word, n = m.row_major ? t.rows : t.cols;
        if (m.mstride < line) return fail("MatrixStride smaller than a column:", m.mstride), 0;
        return uint64_t{m.mstride} * (n - 1) + line;
    }

    void uniforms() {
        const Options& o = sh.opt;
        for (uint32_t k = 0; k < f.uniforms_.size() && ok; ++k) {
            const spv::UniLeaf u = f.uniforms_[k];
            const spv::Var v = f.vars_[u.var];
            const spv::Deco d = f.deco(v.id);
            const spv::Type t = *f.ty(u.type);
            if (!t.elems && v.base == spv::kNo) continue; // only the samplers of the structure are read
            bool shadow = false, plain = false;
            for (uint32_t i = 0; i < f.units_.size(); ++i)
                if (const spv::UnitKey& q = f.units_[i]; q.ivar == u.var && q.ielem >= u.elem && q.ielem - u.elem < t.elems)
                    (shadow_target(f.unit_info_[i].target) ? shadow : plain) = true;
            if (shadow && plain) return void(fail("elements of an array of samplers used with and without a comparison"));
            Symbol s;
            s.name = u.loc != spv::kNo ? name("uniform", u.loc) : name("uniform without location", static_cast<uint32_t>(sh.stage), k);
            s.type = type_of(u.type, shadow);
            s.qual = Qual::kUniform, s.flags = kSymGlobal | kSymUsed, s.loc = u.loc;
            s.place = t.elems ? u.unit : v.base + u.slot;
            if (t.elems && d.flags & spv::kDBinding) {
                const bool image = s.type.base == Base::kImage;
                s.binding = d.binding + u.elem;
                if (uint64_t{d.binding} + u.elem + t.elems > (image ? o.max_image_units : o.max_combined_texture_units))
                    fail(image ? "Binding exceeds GL_MAX_IMAGE_UNITS:" : "Binding exceeds GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS:", d.binding);
            }
            if (!t.elems && v.init != spv::kNo) {
                Vec<SlotDesc> sl;
                slot_list(sh, s.type, sl);
                s.value = static_cast<uint32_t>(sh.consts.size());
                for (uint32_t i = 0; i < sl.size(); ++i) {
                    const uint32_t* c = f.cslot(v.init, u.slot + i);
                    if (!c) return void(fail("bad uniform initializer"));
                    for (uint8_t n = 0; n < sl[i].n; ++n) sh.consts.push(sl[i].base == Base::kBool ? c[n] != 0 : c[n]);
                }
            }
            sh.syms.push(s);
        }
        for (uint32_t i = 0; i < f.vars_.size() && ok; ++i) {
            const spv::Var v = f.vars_[i];
            if (v.backing != spv::kBCounter || !v.used) continue;
            const spv::Deco d = f.deco(v.id);
            Symbol s;
            s.type = type_of(v.type).with(Base::kAtomic), s.qual = Qual::kUniform, s.flags = kSymGlobal | kSymUsed;
            s.binding = d.binding, s.offset = d.offset == spv::kNo ? 0 : d.offset, s.name = name("atomic counter", s.binding, s.offset);
            if (s.binding >= o.max_counter_bindings) fail("Binding exceeds GL_MAX_ATOMIC_COUNTER_BUFFER_BINDINGS:", s.binding);
            else if (uint64_t{s.offset} + uint64_t{4} * s.type.count() > o.max_counter_buffer_size) fail("Offset exceeds GL_MAX_ATOMIC_COUNTER_BUFFER_SIZE:", s.offset);
            sh.syms.push(s);
        }
    }

    // The blocks in use, in the order of their numbers
    void blocks() {
        for (uint32_t i = 0; i < f.vars_.size() && ok; ++i) {
            const bool buf = f.sbuf_at_[i] != spv::kNo;
            if (!buf && f.cbuf_at_[i] == spv::kNo) continue;
            const spv::Deco d = f.deco(f.vars_[i].id);
            const Type t = type_of(f.vars_[i].type);
            Block b{};
            b.name = name("binding", d.binding), b.strct = t.strct, b.arr = mk(Base::kVoid).wrap(t), b.instance = true;
            b.storage = buf, b.packing = Packing::kExplicit, b.binding = d.binding;
            if (!ok) return;
            uint64_t size = block_size(t.base_elem(), Member{}, 0);
            size = (size + 15) & ~uint64_t{15}; // up to a vec4 as in std140; the layout rule of a storage block is unknown
            b.size = static_cast<uint32_t>(size), b.oversize = size > kMaxBlockBytes;
            if (uint64_t{d.binding} + t.count() > (buf ? sh.opt.max_storage_bindings : sh.opt.max_uniform_bindings))
                fail(buf ? "Binding exceeds GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS:" : "Binding exceeds GL_MAX_UNIFORM_BUFFER_BINDINGS:", d.binding);
            sh.blocks.push(b);
        }
    }

    // Components of IR slot index the shader uses: those it reads of an input, all it declares of an output
    uint8_t touched(bool out, Sem sem, uint32_t index, bool any) const {
        uint8_t m = 0;
        const Vec<Io>& io = out ? sh.ir.outputs : sh.ir.inputs;
        for (uint32_t i = 0; i < io.size(); ++i)
            if (io[i].sem == sem && (any || io[i].index == index)) m |= out ? io[i].mask : reads[i];
        return m;
    }

    struct Where { // an interface variable, or a member of a block
        bool out = false, block = false;
        uint32_t vertices = 0, tid = 0, loc = kNone;
        spv::Deco d;
        uint32_t xfb_buffer = spv::kNo;
    };

    void capture(uint32_t sym, uint32_t tid, uint32_t slot, uint32_t comp, uint32_t buffer, uint32_t offset) {
        const Type t = type_of(tid);
        if (offset % (has_base(sh, t, Base::kDouble) ? 8 : 4)) return void(fail("misaligned Offset of a captured output:", offset));
        if (buffer >= sh.opt.max_xfb_buffers || buffer >= kMaxCaptureBuffers) return void(fail("XfbBuffer exceeds GL_MAX_TRANSFORM_FEEDBACK_BUFFERS:", buffer));
        if (offset >= sh.opt.max_xfb_components * 4) return void(fail("Offset exceeds GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS:", offset));
        sh.xfb.push({sym, t, slot, comp, buffer, offset});
    }

    void add(const Where& w, bool builtins) {
        if ((w.d.builtin != spv::kNo) != builtins) return;
        const bool patch = !w.vertices && (w.out ? sh.stage == Stage::kTessCtrl : sh.stage == Stage::kTessEval);
        Type t = type_of(w.tid);
        if (!ok) return;
        Symbol s;
        s.qual = w.vertices ? w.out ? Qual::kVertOut : Qual::kVertIn : patch ? w.out ? Qual::kPatchOut : Qual::kPatchIn : w.out ? out_qual(sh.stage) : in_qual(sh.stage);
        s.flags = static_cast<uint16_t>(kSymGlobal | (w.out ? 0 : kSymReadOnly));
        uint8_t used = 0;
        if (builtins) {
            const BuiltIn* b = nullptr;
            for (const BuiltIn& x : kBuiltIns)
                if (x.id == w.d.builtin) b = &x;
            if (!b || (w.out ? b->out : b->in) == Bi::kNone) return; // not used, as the front end has refused it else
            s.bi = w.out ? b->out : b->in, s.flags |= kSymBuiltin;
            const char* nm = w.out ? b->out_name : b->in_name;
            if (s.bi == Bi::kPrimitiveIdIn && sh.stage == Stage::kGeometry) nm = "gl_PrimitiveIDIn";
            if (s.bi == Bi::kPrimitiveIdIn && sh.stage == Stage::kFragment) s.bi = Bi::kPrimitiveId;
            s.name = name(nm);
            const bool level = s.bi == Bi::kTessOuter || s.bi == Bi::kTessInner;
            if (!w.vertices && !level && !is_distance(s.bi)) s.qual = Qual::kNone;
            uint8_t index = 0;
            used = touched(w.out, s.bi == Bi::kClipDistance ? Sem::kClipDist : s.bi == Bi::kCullDistance ? Sem::kCullDist : out_sem(s.bi, index), 0, true);
        } else {
            const Type e = t.base_elem();
            if (has_base(sh, t, Base::kBool) || has_sampler(sh, t) || t.unsized()) return void(fail("bad type of an input or output"));
            if (w.loc == kNone) return void(fail("input or output without Location"));
            if (!w.vertices && !w.out && !patch && vertex_arrays(sh.stage)) return void(fail("input that is no array of vertices"));
            if ((sh.stage == Stage::kFragment && w.out && (t.dims() > 1 || e.base == Base::kStruct || e.cols > 1)) || (sh.stage == Stage::kVertex && !w.out && e.base == Base::kStruct))
                return void(fail("bad type of an attribute or a fragment shader output"));
            s.name = name(patch ? "patch location" : "location", w.loc), s.loc = w.loc;
            if (w.d.flags & spv::kDComponent) s.comp = static_cast<uint8_t>(w.d.component & 3);
            s.index = static_cast<uint8_t>(w.d.index);
            const Sem sem = patch ? Sem::kPatch : sh.stage != Stage::kFragment || !w.out ? Sem::kGeneric : s.index ? Sem::kColor1 : Sem::kColor;
            const bool attrib = sh.stage == Stage::kVertex && !w.out;
            const uint32_t n = attrib ? e.cols * t.count() : slots(sh, t), first = s.comp == kNoComp ? 0 : s.comp;
            for (uint32_t k = 0; k < n; ++k) {
                const uint8_t mask = e.base == Base::kStruct ? uint8_t{15} : static_cast<uint8_t>(mask_n(e.lanes(attrib ? 0 : k % e.regs())) << first);
                used |= touched(w.out, sem, w.loc + k, false) & mask;
                if (attrib && e.regs() > 1) used |= touched(false, sem, (w.loc + k) | spv::kAttribHalf, false);
            }
            if (w.d.flags & spv::kDFlat) s.flags |= kSymFlat;
            if (w.d.flags & spv::kDNoPersp) s.flags |= kSymNoPersp;
            if (w.d.flags & spv::kDCentroid) s.flags |= kSymCentroid;
            if (w.d.flags & spv::kDSample) s.flags |= kSymSample;
        }
        if (sh.stage == Stage::kVertex && !w.out) used = 15; // OpEntryPoint lists the attribute interface, read or not
        if (used) s.flags |= static_cast<uint16_t>(kSymUsed | (w.out ? kSymWritten : 0));
        if (w.d.flags & spv::kDInvariant) s.flags |= kSymInvariant;
        s.stream = static_cast<uint8_t>(w.d.stream);
        if (w.d.stream >= sh.opt.max_vertex_streams && w.d.stream) return void(fail("Stream exceeds GL_MAX_VERTEX_STREAMS:", w.d.stream));
        s.type = w.vertices ? t.array_of(static_cast<int32_t>(w.vertices)) : t;
        if (w.vertices && w.block) s.io_block = vertex_block(w.vertices);
        const uint32_t sym = static_cast<uint32_t>(sh.syms.size());
        sh.syms.push(s);
        if (!f.xfb_ || !w.out || w.vertices || sh.stage == Stage::kFragment) return;
        if (w.xfb_buffer != spv::kNo && w.d.offset != spv::kNo) return capture(sym, w.tid, 0, 0, w.xfb_buffer, w.d.offset);
        const spv::Type st = *f.ty(w.tid);
        if (f.leaf_type(w.tid)->kind != spv::kTStruct) return;
        const spv::Type lt = *f.leaf_type(w.tid);
        for (uint32_t i = 0, comp = 0; i < lt.count && ok; ++i) { // members of a structure may have the offsets
            const spv::Member m = f.members_[lt.first + i];
            const uint32_t buffer = m.d.xfb_buffer != spv::kNo ? m.d.xfb_buffer : w.xfb_buffer;
            if (buffer != spv::kNo && m.d.offset != spv::kNo) {
                if (st.kind != spv::kTStruct) return void(fail("captured members in an array of structures"));
                capture(sym, m.type, m.slot, comp, buffer, m.d.offset);
            }
            comp += comps(sh, type_of(m.type));
        }
    }

    // Stands for the blocks whose arrays have an element per vertex
    uint32_t vertex_block(uint32_t n) {
        for (uint32_t i = 0; i < sh.io_blocks.size(); ++i)
            if (sh.io_blocks[i].arr.array == static_cast<int32_t>(n)) return i;
        IoBlock b{};
        b.name = name(""), b.arr = mk(Base::kVoid).array_of(static_cast<int32_t>(n)), b.instance = true;
        sh.io_blocks.push(b);
        return static_cast<uint32_t>(sh.io_blocks.size() - 1);
    }

    void stride(uint32_t buffer, uint32_t bytes) {
        if (buffer == spv::kNo || bytes == spv::kNo || !ok) return;
        if (buffer >= kMaxCaptureBuffers || bytes % 4 || bytes > sh.opt.max_xfb_components * 4) return void(fail("bad XfbStride", bytes));
        uint32_t& s = sh.xfb_stride[buffer];
        if (s != kNoSlot && s != bytes) fail("different values of XfbStride for buffer", buffer);
        s = bytes;
    }

    // Arrays of blocks are one variable per member of every element, as the front end numbers the locations
    void interface(const spv::Var& v, bool builtins) {
        Where w;
        w.out = v.sc == spv::ScOutput, w.d = f.deco(v.id), w.tid = v.type;
        if (v.vslots) w.vertices = f.ty(v.type)->count, w.tid = f.ty(v.type)->elem;
        w.loc = w.d.location, w.xfb_buffer = w.d.xfb_buffer;
        const bool xfb = f.xfb_ && w.out && !builtins;
        const spv::Type lt = *f.leaf_type(w.tid), t = *f.ty(w.tid);
        if (!t.slots || t.slots == spv::kNo) return void(fail("bad type of an input or output"));
        if (lt.kind != spv::kTStruct || !lt.block) {
            if (xfb) stride(w.xfb_buffer, w.d.xfb_stride);
            return add(w, builtins);
        }
        w.block = true;
        const spv::Deco d = w.d;
        for (uint32_t e = 0; e < t.slots / lt.slots && ok; ++e)
            for (uint32_t i = 0; i < lt.count && ok; ++i) {
                const spv::Member m = f.members_[lt.first + i];
                if (m.d.location != spv::kNo) w.loc = m.d.location;
                w.tid = m.type;
                const uint32_t at = w.loc, buffer = m.d.xfb_buffer != spv::kNo ? m.d.xfb_buffer : d.xfb_buffer;
                w.d = m.d, w.d.flags |= d.flags & ~spv::kDComponent;
                if (!w.d.stream) w.d.stream = d.stream;
                w.xfb_buffer = buffer == spv::kNo ? spv::kNo : buffer + e;
                if (xfb) stride(w.xfb_buffer, d.xfb_stride != spv::kNo ? d.xfb_stride : m.d.xfb_stride);
                add(w, builtins);
                if (at == kNone) continue;
                const Type mt = type_of(m.type);
                w.loc = at + (sh.stage == Stage::kVertex && !w.out && mt.base != Base::kStruct ? mt.cols * mt.count() : f.ty(m.type)->slots);
            }
    }

    bool run() {
        if (!structs.resize(f.ids_.size()) || !reads.resize(sh.ir.inputs.size())) return false;
        for (uint32_t& s : structs) s = kNone;
        for (const Inst& i : sh.ir.code)
            for (const Src& s : i.src)
                if (s.file == File::kInput) reads[s.index] |= read_mask(i, s);
        for (uint32_t k = 0; k < 3; ++k) {
            if (f.draw_at_[k] == spv::kNo) continue;
            Symbol s;
            s.name = name(kDrawParams[k]), s.type = mk(Base::kInt), s.qual = Qual::kUniform, s.bi = Bi::kDrawParam;
            s.flags = kSymGlobal | kSymBuiltin | kSymReadOnly | kSymUsed, s.place = f.draw_at_[k];
            sh.syms.push(s);
        }
        for (uint32_t pass = 0; pass < 2; ++pass) { // the built-in ones come first
            for (uint32_t i = 0; i < f.vars_.size() && ok; ++i)
                if (const spv::Var v = f.vars_[i]; v.sc == spv::ScInput || v.sc == spv::ScOutput) interface(v, !pass);
            if (!pass) sh.prelude_syms = static_cast<uint32_t>(sh.syms.size());
        }
        uniforms();
        blocks();
        modes();
        return ok;
    }

    void modes() {
        const Module& m = sh.ir;
        sh.uni_vec4s = f.uni_vec4s_, sh.sbuf_size = f.sbuf_size_, sh.image_size = f.image_size_, sh.tex_samples = f.tex_samples_;
        sh.flags |= (f.xfb_ ? kShXfb : 0u) | (f.discard_ ? kShDiscard : 0u) | (f.early_ ? kShEarlyTests : 0u) | (f.streams_ ? kShStreams : 0u) |
                    (f.bad_stream_ ? kShBadStream : 0u);
        if (sh.stage == Stage::kFragment) {
            if (f.upper_left_) sh.flags |= kShUpperLeft;
            for (const Io& o : m.outputs)
                if (o.sem == Sem::kDepth) sh.flags |= kShFragDepth;
        }
        sh.gs_has_in = sh.gs_has_out = true, sh.gs_in = m.gs_in, sh.gs_out = m.gs_out;
        sh.gs_max_vertices = m.gs_max_vertices, sh.gs_invocations = m.gs_invocations;
        if (sh.stage == Stage::kGeometry && sh.gs_max_vertices > sh.opt.max_geometry_vertices) fail("OutputVertices exceeds GL_MAX_GEOMETRY_OUTPUT_VERTICES:", sh.gs_max_vertices);
        if (sh.stage == Stage::kGeometry && sh.gs_invocations > sh.opt.max_geometry_invocations) fail("Invocations exceeds GL_MAX_GEOMETRY_SHADER_INVOCATIONS:", sh.gs_invocations);
        if (sh.stage == Stage::kTessCtrl) sh.patch_vertices = m.patch_vertices;
        if (sh.patch_vertices != kNoSlot && sh.patch_vertices > sh.opt.max_patch_vertices) fail("OutputVertices exceeds GL_MAX_PATCH_VERTICES:", sh.patch_vertices);
        sh.tess_set = kTessDomain, sh.domain = m.domain, sh.spacing = m.spacing, sh.ccw = m.ccw, sh.point_mode = m.point_mode;
        if (sh.stage != Stage::kCompute) return;
        uint64_t all = 1;
        for (uint32_t k = 0; k < 3; ++k) {
            sh.local_size[k] = m.local_size[k], all *= m.local_size[k];
            if (m.local_size[k] > sh.opt.max_group_size[k]) return void(fail("local size exceeds GL_MAX_COMPUTE_WORK_GROUP_SIZE:", m.local_size[k]));
        }
        if (all > sh.opt.max_group_invocations) fail("local size exceeds GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS");
    }
};

} // namespace

void spirv_options(Stage stage, const Options& o, SpirvOptions& s) {
    s.stage = stage, s.opengl = true;
    s.cube_arrays = o.cube_array, s.tex_offsets = o.tex_offsets, s.dual_source = o.max_dual_source_draw_buffers != 0;
    s.sample_shading = o.sample_shading, s.multi_viewport = o.max_viewports != 0, s.cull_distance = o.max_cull_distances != 0;
    s.float64 = o.fp64, s.double_fma = o.double_fma, s.draw_parameters = o.draw_parameters, s.group_vote = o.group_vote;
    s.gfx_storage_buffers = s.gfx_images = 32, s.gfx_stores = true; // the linker has the limits of every stage
}

bool compile_spirv(Stage stage, const uint32_t* words, size_t count, const SpirvSpec& spec, const Options& opt, Shader& out) {
    return fill(out, [&](Shader& sh) {
        sh.stage = stage, sh.opt = opt, sh.version = 460, sh.flags = kShSpirv;
        SpirvOptions so;
        spirv_options(stage, opt, so);
        Vec<SpecEntry> entries;
        for (uint32_t i = 0; i < spec.count; ++i) entries.push({spec.ids[i], i * 4, 4});
        so.entry = spec.entry, so.spec = entries.data(), so.spec_count = spec.count, so.spec_data = spec.values, so.spec_size = size_t{spec.count} * 4;
        Vec<uint32_t> swapped;
        if (spirv_header(words, count) && words[0] != spv::kMagic) {
            (void)swapped.resize(count);
            for (size_t i = 0; i < count; ++i) swapped[i] = __builtin_bswap32(words[i]);
            words = swapped.data();
        }
        Module ir;
        spv::Front f(words, count, so, ir, nullptr);
        bool ok = f.run();
        if (!ok) {
            Str s;
            s << "error: SPIR-V: " << (f.err.msg ? f.err.msg : "bad module") << " (word " << f.err.word << ", " << f.err.opcode << ")\n";
            log_str(sh.log, s.c_str());
        } else {
            sh.ir = static_cast<Module&&>(ir);
            Import i{sh, f, {}, {}, {}};
            ok = i.run() && f.ok();
            if (i.ok && !ok) log_str(sh.log, "error: SPIR-V: bad interface\n");
        }
        log_str(sh.log, "");
        return ok;
    });
}

} // namespace gpu::shader::glsl
