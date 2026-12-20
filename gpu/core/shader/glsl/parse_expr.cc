// GLSL parser: expression typing, overload resolution and expression grammar
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/glsl/parse_internal.h"

namespace gpu::shader::glsl {

// ---- Expression typing ----

uint32_t Parser::sym_ref(uint32_t sid, const Token& at) {
    Symbol& s = sh.syms[sid];
    s.flags |= kSymUsed;
    if (s.hidden) error(at, "not a member of the redeclared gl_PerVertex");
    if (s.bi == Bi::kGroupSize && !sh.local_size[0]) error(at, "gl_WorkGroupSize used before the declaration of the local size");
    if (const char* x = s.qual == Qual::kVertIn ? view_ext(s) : nullptr) need_ext(at, s, x);
    if (s.bi == Bi::kHelper && !ext[kExtEs31]) need_ext(at, s, "GL_ARB_ES3_1_compatibility");
    coord_used |= s.bi == Bi::kFragCoord;
    depth_used |= s.bi == Bi::kFragDepth;
    if (const bool in = s.qual == Qual::kVertIn; sh.stage != Stage::kFragment && per_vertex_member(s.bi) && !pv_decl[in]) sh.per_vertex_bare[in] = true;
    if (s.qual == Qual::kConst && s.value != kNone) {
        const uint32_t n = node(NK::kConst, s.type, at, s.value);
        return n;
    }
    return node(NK::kVar, s.type, at, sid);
}

// Extension that gl_Layer, gl_ViewportIndex and gl_CullDistance need in this stage and which is not enabled, null when none
const char* Parser::view_ext(const Symbol& s) const {
    if (s.bi == Bi::kCullDistance) return ext[kExtCullDist] ? nullptr : "GL_ARB_cull_distance";
    if (s.bi != Bi::kLayer && s.bi != Bi::kViewport) return nullptr;
    if (sh.stage == Stage::kFragment) return ext[kExtFragLayer] || (sh.es3 >= 320 && s.bi == Bi::kLayer) ? nullptr : "GL_ARB_fragment_layer_viewport";
    if (sh.stage == Stage::kGeometry) return s.bi == Bi::kLayer || ext[kExtViewport] ? nullptr : "GL_ARB_viewport_array";
    if (s.bi == Bi::kLayer) return ext[kExtVsLayer] ? nullptr : "GL_AMD_vertex_shader_layer";
    return ext[kExtVsViewport] ? nullptr : "GL_AMD_vertex_shader_viewport_index";
}

void Parser::need_ext(const Token& at, const Symbol& s, const char* ext_name) {
    Str m;
    m << sh.names.str(s.name) << " requires '#extension " << ext_name << '\'';
    error(at, m.c_str());
}

// The variable an expression selects a part of, null for values
const Symbol* Parser::root(uint32_t n) const {
    while (sh.nodes[n].kind == NK::kIndex || sh.nodes[n].kind == NK::kField || sh.nodes[n].kind == NK::kSwizzle) n = sh.nodes[n].a;
    return sh.nodes[n].kind == NK::kVar ? &sh.syms[sh.nodes[n].a] : nullptr;
}

// Memory qualifiers of the buffer variable or image an expression selects
uint8_t Parser::mem_flags(uint32_t n) const {
    uint8_t f = 0;
    for (;; n = sh.nodes[n].a) {
        const Node& x = sh.nodes[n];
        if (x.kind == NK::kVar) return static_cast<uint8_t>(f | sh.syms[x.a].mem);
        if (x.kind == NK::kField) f |= member(sh, ty(x.a), x.b).mem;
        else if (x.kind != NK::kIndex && x.kind != NK::kSwizzle) return f;
    }
}

// Reports reads of writeonly variables among the nodes from first on
void Parser::check_reads(uint32_t first) {
    Vec<uint8_t> inner;
    if (!inner.resize(sh.nodes.size())) return;
    auto part = [&](NK k) { return k == NK::kIndex || k == NK::kField || k == NK::kSwizzle; };
    for (uint32_t i = first; i < sh.nodes.size(); ++i)
        if (part(sh.nodes[i].kind)) inner[sh.nodes[i].a] = 1;
    for (uint32_t n : unread) inner[n] = 1;
    for (uint32_t i = first; i < sh.nodes.size(); ++i) {
        const NK k = sh.nodes[i].kind;
        if (inner[i] || (k != NK::kVar && !part(k)) || !(mem_flags(i) & kMemWriteOnly)) continue;
        const Symbol* s = root(i);
        if (!s || s->qual != Qual::kBuffer) continue;
        Str m;
        m << "read of writeonly variable '" << sh.names.str(s->name) << "'";
        error_n(i, m.c_str());
    }
}

// Validates an l-value and marks written symbols
bool Parser::lvalue(uint32_t n, bool mark, const char* what) {
    const Node nd = sh.nodes[n];
    if (const Symbol* s = root(n); s && s->qual == Qual::kBuffer && (mem_flags(n) & kMemReadOnly)) {
        Str m;
        m << what << " to readonly variable '" << sh.names.str(s->name) << "'";
        error_n(n, m.c_str());
        return false;
    }
    switch (nd.kind) {
    case NK::kVar: {
        Symbol& s = sh.syms[nd.a];
        const char* why = nullptr;
        if (s.qual == Qual::kConst) why = "constant";
        else if (s.qual == Qual::kUniform) why = "uniform";
        else if (s.qual == Qual::kAttribute) why = "attribute";
        else if (s.qual == Qual::kVertIn || s.qual == Qual::kPatchIn) why = "shader input";
        else if (s.qual == Qual::kVertOut && !own_vertex) why = "all vertices of the control shader output";
        else if (s.qual == Qual::kVarying && sh.stage == Stage::kFragment) why = "fragment shader varying";
        else if (s.flags & kSymReadOnly) why = (s.flags & kSymParam) ? "read-only parameter" : (s.flags & kSymBuiltin) ? "read-only built-in variable" : "constant";
        else if (has_sampler(sh, s.type)) why = opaque_name(s.type);
        if (why) {
            Str m;
            m << what << " to " << why << " '" << sh.names.str(s.name) << "'";
            error_n(n, m.c_str());
            return false;
        }
        if (mark) {
            s.flags |= kSymWritten;
            if ((s.flags & kSymGlobal) && cur_fn != kNone) sh.fns[cur_fn].flags |= kFnWritesGlobals;
        }
        return true;
    }
    case NK::kIndex:
        if (const Node& b = sh.nodes[nd.a]; b.kind == NK::kVar && sh.syms[b.a].qual == Qual::kVertOut) {
            const Node& v = sh.nodes[nd.b];
            own_vertex = v.kind == NK::kVar && sh.syms[v.a].bi == Bi::kInvocationId;
            if (!own_vertex) {
                error_n(n, "control shader outputs are only written at the index gl_InvocationID");
                return false;
            }
            const bool ok = lvalue(nd.a, mark, what);
            own_vertex = false;
            return ok;
        }
        return lvalue(nd.a, mark, what);
    case NK::kField: return lvalue(nd.a, mark, what);
    case NK::kSwizzle: {
        for (uint8_t i = 0; i < nd.op; ++i)
            for (uint8_t j = 0; j < i; ++j)
                if (swz_comp(static_cast<uint8_t>(nd.b), i) == swz_comp(static_cast<uint8_t>(nd.b), j)) {
                    error_n(n, "l-value swizzle contains duplicate components");
                    return false;
                }
        return lvalue(nd.a, mark, what);
    }
    default:
        if (!erroneous(n)) {
            Str m;
            m << what << " requires an l-value";
            error_n(n, m.c_str());
        }
        return false;
    }
}

uint32_t Parser::unary(Uop op, uint32_t a, const Token& at) {
    if (erroneous(a)) return a;
    const Type t = ty(a);
    if (op == kNot) {
        if (t != mk(Base::kBool)) {
            type_error(a, "'!' requires a boolean scalar, found", t);
            return err_node(at);
        }
        return fold(node(NK::kUnary, t, at, a, kNone, kNone, kNone, op));
    }
    if (op == kBitNot) {
        if (!int130()) {
            error(at, "operator '~' requires GLSL 1.30");
            return err_node(at);
        }
        if (!t.integer() || t.arr()) {
            type_error(a, "'~' requires an integer operand, found", t);
            return err_node(at);
        }
        return fold(node(NK::kUnary, t, at, a, kNone, kNone, kNone, op));
    }
    if (!t.numeric() || t.arr()) {
        type_error(a, "arithmetic unary operator on", t);
        return err_node(at);
    }
    if (op == kNeg) return fold(node(NK::kUnary, t, at, a, kNone, kNone, kNone, op));
    if (!lvalue(a, true, op == kPreInc || op == kPostInc ? "increment" : "decrement")) return err_node(at);
    return node(NK::kUnary, t, at, a, kNone, kNone, kNone, op);
}

// Operands of different signedness become unsigned (GL_ARB_gpu_shader5, not GLSL ES 3.20)
bool Parser::to_uint(uint32_t& l, uint32_t& r, Type& a, Type& b) {
    if (!ext[kExtGpuShader5] || sh.es3 || !a.integer() || !b.integer() || a.base == b.base) return false;
    if (a.base == Base::kInt) l = conv(l, a = a.with(Base::kUint));
    else r = conv(r, b = b.with(Base::kUint));
    return true;
}

// Result type of + - * / after implicit conversion; converts l/r in place
Type Parser::arith(Bop op, uint32_t& l, uint32_t& r, const Token& at) {
    if (op >= kMod) return int_arith(op, l, r, at);
    Type a = ty(l), b = ty(r);
    if (!a.numeric() || !b.numeric() || a.arr() || b.arr()) {
        type_error(l, "invalid operands to arithmetic operator:", a, " and ", &b);
        return err_type();
    }
    if (a.base != b.base && !to_uint(l, r, a, b)) {
        if ((b.dbl() || (b.real() && !a.dbl())) && allow_conv()) l = conv(l, a = a.with(b.base));
        else if (a.real() && allow_conv()) r = conv(r, b = b.with(a.base));
        else {
            type_error(l, "operand types do not match:", a, " and ", &b);
            return err_type();
        }
    }
    if (a.scalar()) return b;
    if (b.scalar()) return a;
    if (op == kMul && (a.matrix() || b.matrix())) {
        if (a.matrix() && b.matrix() && a.cols == b.rows) return mk(a.base, a.rows, b.cols);
        if (a.vector() && b.matrix() && a.rows == b.rows) return mk(a.base, b.cols);
        if (a.matrix() && b.vector() && a.cols == b.rows) return mk(a.base, a.rows);
    } else if (a == b) {
        return a;
    }
    type_error(l, "incompatible operand shapes:", a, " and ", &b);
    return err_type();
}

// Result type of % << >> & | ^ (GLSL 1.30 section 5.9): no implicit conversions but the one to unsigned
Type Parser::int_arith(Bop op, uint32_t& l, uint32_t& r, const Token& at) {
    Type a = ty(l), b = ty(r);
    if (!int130()) {
        error(at, "integer operators '%', '<<', '>>', '&', '|' and '^' require GLSL 1.30");
        return err_type();
    }
    if (!a.integer() || !b.integer() || a.arr() || b.arr()) {
        type_error(l, "integer operator requires integer operands, found", a, " and ", &b);
        return err_type();
    }
    const bool shift = op == kShl || op == kShr;
    if (!shift && a.base != b.base && !to_uint(l, r, a, b)) {
        type_error(l, "operands differ in signedness:", a, " and ", &b);
        return err_type();
    }
    if (a.rows == b.rows || b.scalar()) return a;
    if (a.scalar() && !shift) return b;
    type_error(l, "incompatible operand shapes:", a, " and ", &b);
    return err_type();
}

uint32_t Parser::binary(Bop op, uint32_t l, uint32_t r, const Token& at) {
    if (erroneous(l) || erroneous(r)) return err_node(at);
    Type a = ty(l), b = ty(r);
    if (op == kXor) {
        if (a != mk(Base::kBool) || b != mk(Base::kBool)) {
            type_error(l, "'^^' requires boolean scalars, found", a, " and ", &b);
            return err_node(at);
        }
        return fold(node(NK::kBinary, a, at, l, r, kNone, kNone, op));
    }
    if (op == kEq || op == kNe) {
        if (a.basic() && b.basic() && a.base != b.base && !a.arr() && !b.arr()) {
            if (can_conv(a, b)) l = conv(l, a = b);
            else if (can_conv(b, a)) r = conv(r, b = a);
        }
        if (a != b && !(a.base == Base::kStruct && b.base == Base::kStruct && a == b)) {
            type_error(l, "cannot compare", a, " with ", &b);
            return err_node(at);
        }
        if (has_sampler(sh, a) || a.base == Base::kVoid) {
            type_error(l, "cannot compare values of type", a);
            return err_node(at);
        }
        if (a.arr() && (sh.es || sh.version < 120)) {
            error_n(l, "array comparison requires GLSL 1.20");
            return err_node(at);
        }
        return fold(node(NK::kBinary, mk(Base::kBool), at, l, r, kNone, kNone, op));
    }
    if (op == kLt || op == kGt || op == kLe || op == kGe) {
        if (a.scalar() && b.scalar() && a.numeric() && b.numeric() && a.base != b.base) {
            if (can_conv(a, b)) l = conv(l, a = b);
            else if (can_conv(b, a)) r = conv(r, b = a);
        }
        if (!a.scalar() || !a.numeric() || a != b) {
            type_error(l, "relational operator requires matching int or float scalars, found", a, " and ", &b);
            return err_node(at);
        }
        return fold(node(NK::kBinary, mk(Base::kBool), at, l, r, kNone, kNone, op));
    }
    const Type rt = arith(op, l, r, at);
    if (rt.err()) return err_node(at);
    return fold(node(NK::kBinary, rt, at, l, r, kNone, kNone, op));
}

uint32_t Parser::logical(T op, uint32_t l, uint32_t r, const Token& at) {
    if (erroneous(l) || erroneous(r)) return err_node(at);
    if (ty(l) != mk(Base::kBool) || ty(r) != mk(Base::kBool)) {
        type_error(l, "logical operator requires boolean scalars, found", ty(l), " and ", &ty(r));
        return err_node(at);
    }
    if (is_const(l)) {
        const bool v = cval(l) != 0;
        if (op == T::kAndAnd) return v ? r : l;
        return v ? l : r;
    }
    return node(op == T::kAndAnd ? NK::kAnd : NK::kOr, mk(Base::kBool), at, l, r);
}

uint32_t Parser::assign(Bop op, uint32_t l, uint32_t r, const Token& at) {
    // Whole interface blocks copy member by member, which other implementations accept
    if (const Node a = sh.nodes[l], b = sh.nodes[r]; op == kAssignOp && a.kind == NK::kIoBlock && b.kind == NK::kIoBlock) {
        const IoBlock x = sh.io_blocks[a.a], y = sh.io_blocks[b.a];
        bool same = !a.type.arr() && !b.type.arr() && x.name == y.name && x.count == y.count;
        for (uint32_t k = 0; same && k < x.count; ++k) same = sh.syms[x.first + k].name == sh.syms[y.first + k].name;
        uint32_t all = kNone;
        for (uint32_t k = 0; same && k < x.count; ++k) {
            const uint32_t d = block_member(l, x.first + k, at), s = block_member(r, y.first + k, at);
            const uint32_t n = assign(op, d, s, at);
            all = all == kNone ? n : node(NK::kComma, ty(n), at, all, n);
        }
        if (same) return all;
    }
    if (erroneous(l) || erroneous(r)) return err_node(at);
    if (!lvalue(l, true, "assignment")) return err_node(at);
    if (op == kAssignOp) unread.push(l);
    const Type lt = ty(l);
    if (lt.arr() && lt.length() < 0) {
        error_n(l, "implicitly sized array cannot be assigned");
        return err_node(at);
    }
    if (op != kAssignOp) {
        uint32_t l2 = l;
        const Type rt = arith(op, l2, r, at);
        if (rt.err()) return err_node(at);
        if (rt != lt || l2 != l) {
            type_error(l, "compound assignment result type", rt, " does not match ", &lt);
            return err_node(at);
        }
        return node(NK::kAssign, lt, at, l, r, kNone, kNone, op);
    }
    if (lt.arr() && (sh.es || sh.version < 120)) {
        error_n(l, "array assignment requires GLSL 1.20");
        return err_node(at);
    }
    if (can_conv(ty(r), lt)) r = conv(r, lt);
    if (ty(r) != lt) {
        type_error(r, "cannot assign", ty(r), " to ", &lt);
        return err_node(at);
    }
    return node(NK::kAssign, lt, at, l, r, kNone, kNone, kAssignOp);
}

uint32_t Parser::ternary(uint32_t c, uint32_t a, uint32_t b, const Token& at) {
    if (erroneous(c) || erroneous(a) || erroneous(b)) return err_node(at);
    if (ty(c) != mk(Base::kBool)) {
        type_error(c, "condition of '?:' must be a boolean scalar, found", ty(c));
        return err_node(at);
    }
    if (can_conv(ty(a), ty(b))) a = conv(a, ty(b));
    else if (can_conv(ty(b), ty(a))) b = conv(b, ty(a));
    if (ty(a) != ty(b)) {
        type_error(a, "'?:' branches have different types", ty(a), " and ", &ty(b));
        return err_node(at);
    }
    // Void branches (calls for their side effects) are accepted as other implementations do.
    if (has_sampler(sh, ty(a)) || (ty(a).arr() && (sh.es || sh.version < 120))) {
        type_error(a, "invalid '?:' operand type", ty(a));
        return err_node(at);
    }
    if (is_const(c)) return cval(c) ? a : b;
    return node(NK::kCond, ty(a), at, c, a, b);
}

// Tracks constant / dynamic indexing of a variable for array sizing and link-time I/O allocation
// The member of a storage block that node n names, if it is an array without a size
Member* Parser::unsized_member(uint32_t n) {
    const Node& nd = sh.nodes[n];
    if (!ty(n).unsized()) return nullptr;
    if (nd.kind == NK::kField) return &sh.members[sh.structs[ty(nd.a).strct].first + nd.b];
    if (nd.kind != NK::kVar || sh.syms[nd.a].block == kNone || sh.syms[nd.a].memb == kNone) return nullptr;
    return &sh.members[sh.structs[sh.blocks[sh.syms[nd.a].block].strct].first + sh.syms[nd.a].memb];
}

void Parser::note_index(uint32_t base, uint32_t idx) {
    if (Member* m = unsized_member(base)) {
        if (!is_const(idx)) m->dyn_index = true;
        else if (static_cast<int32_t>(cval(idx)) > m->max_index) m->max_index = static_cast<int32_t>(cval(idx));
    }
    uint32_t n = base;
    while (sh.nodes[n].kind == NK::kIndex || sh.nodes[n].kind == NK::kField || sh.nodes[n].kind == NK::kSwizzle)
        n = sh.nodes[n].a;
    if (sh.nodes[n].kind != NK::kVar) return;
    Symbol& s = sh.syms[sh.nodes[n].a];
    // Vertices are selected by the operand itself
    if (n == base && vertex_qual(s.qual)) {
        if (is_const(idx) && static_cast<int32_t>(cval(idx)) > s.max_vertex) s.max_vertex = static_cast<int32_t>(cval(idx));
        return;
    }
    const bool dim = index_depth(sh, base) == sized_dim(sh, s);
    if (!is_const(idx)) s.flags |= kSymDynIndex;
    else if (dim && static_cast<int32_t>(cval(idx)) > s.max_index) s.max_index = static_cast<int32_t>(cval(idx));
}

uint32_t Parser::index(uint32_t base, uint32_t idx, const Token& at) {
    if (erroneous(base) || erroneous(idx)) return err_node(at);
    const Type bt = ty(base);
    if (sh.nodes[base].kind == NK::kIoBlock && !bt.arr()) {
        error(at, "interface block is not an array");
        return err_node(at);
    }
    if (!ty(idx).integer() || !ty(idx).scalar()) {
        type_error(idx, "array index must be an integer scalar, found", ty(idx));
        return err_node(at);
    }
    Type rt;
    uint32_t size;
    if (bt.arr()) rt = bt.elem(), size = bt.length() > 0 ? static_cast<uint32_t>(bt.length()) : 0;
    else if (bt.matrix()) rt = bt.col(), size = bt.cols;
    else if (bt.vector()) rt = mk(bt.base), size = bt.rows;
    else {
        type_error(base, "subscripted value is not an array, matrix or vector:", bt);
        return err_node(at);
    }
    if (is_const(idx)) {
        const int32_t v = static_cast<int32_t>(cval(idx));
        // GLSL 1.10 section 7.6: implicitly sized gl_TexCoord holds at most gl_MaxTextureCoords
        const Node& bn = sh.nodes[base];
        const bool inner = bn.kind == NK::kIndex && sh.nodes[bn.a].kind == NK::kVar && sized_dim(sh, sh.syms[sh.nodes[bn.a].a]) == 1;
        const Node& b = inner ? sh.nodes[bn.a] : bn;
        if (!size && b.kind == NK::kVar && vertex_qual(sh.syms[b.a].qual) && &b == &bn) // until the layout is known
            size = sh.stage == Stage::kGeometry ? 6 : sh.opt.max_patch_vertices;
        if (!size && b.kind == NK::kVar && sh.syms[b.a].bi == Bi::kTexCoord) size = sh.opt.max_texture_coords;
        if (!size && b.kind == NK::kVar && is_distance(sh.syms[b.a].bi)) size = max_elems(sh.syms[b.a].bi);
        if (v < 0 || (size && static_cast<uint32_t>(v) >= size)) {
            Str m;
            m << "index " << v << " out of range";
            error_n(idx, m.c_str());
            return err_node(at);
        }
    } else {
        // Also gl_TexCoord: a variable index needs a sized redeclaration (GLSL 1.10 section 7.6)
        const Symbol* bs = root(base);
        const Node& bb = sh.nodes[base];
        const bool verts = bb.kind == NK::kIoBlock && sh.io_blocks[bb.a].qual == Qual::kVertOut; // another shader may have the layout
        if (bt.length() < 0 && !verts && !(bs && (bs->qual == Qual::kBuffer || bs->qual == Qual::kVertOut))) {
            error_n(idx, "implicitly sized array indexed with a non-constant expression");
            return err_node(at);
        }
        // Desktop GLSL before 1.30 and GLSL ES 1.00 (Appendix A mandates only loop indices) allow any index into sampler arrays
        const bool samp_dyn = (rt.base == Base::kImage && !sh.es3) || rt.base == Base::kAtomic || (ext[kExtGpuShader5] && bt.arr() && has_sampler(sh, rt)) || ((sh.es || sh.version < 130) && bt.arr() && rt.base == Base::kSampler);
        if (const Node& b = sh.nodes[base]; b.kind == NK::kVar && sh.syms[b.a].block != kNone && sh.syms[b.a].memb == kNone && !ext[kExtGpuShader5]) {
            error_n(idx, "block arrays must be indexed with constant expressions");
            return err_node(at);
        }
        if (has_sampler(sh, rt) && !samp_dyn) {
            error_n(idx, rt.base == Base::kImage ? "image arrays must be indexed with constant expressions" : "sampler arrays must be indexed with constant expressions");
            return err_node(at);
        }
        if (sh.es3 && bs && bs->qual == Qual::kFragOut && bt.arr()) {
            error_n(idx, "fragment shader output arrays must be indexed with constant expressions");
            return err_node(at);
        }
    }
    if (sh.nodes[base].kind == NK::kIoBlock)
        return node(NK::kIoBlock, rt, at, sh.nodes[base].a, idx, sh.nodes[base].b != kNone ? base : kNone);
    note_index(base, idx);
    return fold(node(NK::kIndex, rt, at, base, idx));
}

// Member sym of the interface block instance node block, with the instance indices applied outermost first
uint32_t Parser::block_member(uint32_t block, uint32_t sym, const Token& at) {
    Vec<uint32_t> idx;
    for (uint32_t n = block; n != kNone && sh.nodes[n].b != kNone; n = sh.nodes[n].c) idx.push(sh.nodes[n].b);
    uint32_t v = sym_ref(sym, at);
    for (size_t i = idx.size(); i-- > 0;) v = index(v, idx[i], at);
    return v;
}

uint32_t Parser::field(uint32_t base, const Token& nm) {
    if (erroneous(base)) return base;
    const Type bt = ty(base);
    const char* s = sh.names.str(nm.val);
    if (const Node b = sh.nodes[base]; b.kind == NK::kIoBlock) {
        const IoBlock& io = sh.io_blocks[b.a];
        if (bt.arr()) {
            error(nm, "members of an interface block array need an index");
            return err_node(nm);
        }
        for (uint32_t k = io.first; k < io.first + io.count; ++k) {
            if (sh.syms[k].io_name == nm.val) return block_member(base, k, nm);
        }
        Str m;
        m << "no member named '" << s << "' in interface block";
        error(nm, m.c_str());
        return err_node(nm);
    }
    if (bt.base == Base::kStruct && !bt.arr()) {
        const Struct& st = sh.structs[bt.strct];
        for (uint32_t i = 0; i < st.count; ++i)
            if (sh.members[st.first + i].name == nm.val)
                return fold(node(NK::kField, sh.members[st.first + i].type, nm, base, i));
        Str m;
        m << "no member named '" << s << "' in struct";
        error(nm, m.c_str());
        return err_node(nm);
    }
    if (!bt.vector() && !(relaxed() && bt.scalar())) {
        Str m, tn;
        m << "cannot select '" << s << "' from '" << tname(bt, tn) << "'";
        error(nm, m.c_str());
        return err_node(nm);
    }
    constexpr const char* kSets[] = {"xyzw", "rgba", "stpq"};
    int set = -1;
    uint8_t c[4] = {0, 0, 0, 0}, n = 0;
    bool bad = false;
    for (const char* q = s; *q; ++q) {
        int found = -1, fs = -1;
        for (int k = 0; k < 3 && found < 0; ++k)
            for (int j = 0; j < 4; ++j)
                if (kSets[k][j] == *q) found = j, fs = k;
        if (found < 0 || (set >= 0 && fs != set) || n >= 4 || found >= bt.rows) {
            bad = true;
            break;
        }
        set = fs;
        c[n++] = static_cast<uint8_t>(found);
    }
    if (bad || !n) {
        Str m;
        m << "invalid swizzle '" << s << "'";
        error(nm, m.c_str());
        return err_node(nm);
    }
    for (uint8_t k = n; k < 4; ++k) c[k] = c[n - 1];
    return fold(node(NK::kSwizzle, mk(bt.base, n), nm, base, swz(c[0], c[1], c[2], c[3]), kNone, kNone, n));
}

uint32_t Parser::ctor(const Type& t, Vec<uint32_t>& args, const Token& at) {
    for (uint32_t a : args)
        if (erroneous(a)) return err_node(at);
    Str tn;
    if (has_sampler(sh, t) || t.base == Base::kVoid) {
        Str m;
        m << "cannot construct '" << tname(t, tn) << "'";
        error(at, m.c_str());
        return err_node(at);
    }
    if (args.empty()) {
        error(at, "constructor requires arguments");
        return err_node(at);
    }
    Type rt = t;
    if (t.arr()) {
        if (sh.es || sh.version < 120) {
            error(at, "array constructors require GLSL 1.20");
            return err_node(at);
        }
        if (rt.length() < 0) rt = rt.with_length(static_cast<int32_t>(args.size()));
        if (static_cast<uint32_t>(rt.length()) != args.size()) {
            error(at, "wrong number of arguments to array constructor");
            return err_node(at);
        }
        for (uint32_t& a : args) {
            if (can_conv(ty(a), t.elem())) a = conv(a, t.elem());
            if (ty(a) != t.elem()) {
                type_error(a, "array constructor argument type", ty(a), " does not match ", &rt);
                return err_node(at);
            }
        }
    } else if (t.base == Base::kStruct) {
        const Struct& st = sh.structs[t.strct];
        if (args.size() != st.count) {
            error(at, "wrong number of arguments to structure constructor");
            return err_node(at);
        }
        for (uint32_t i = 0; i < st.count; ++i) {
            const Type mt = sh.members[st.first + i].type;
            if (can_conv(ty(args[i]), mt)) args[i] = conv(args[i], mt);
            if (ty(args[i]) != mt) {
                type_error(args[i], "structure constructor argument", ty(args[i]), " does not match member type ", &mt);
                return err_node(at);
            }
        }
    } else {
        const uint32_t need = t.rows * t.cols;
        uint32_t have = 0;
        for (size_t i = 0; i < args.size(); ++i) {
            const Type a = ty(args[i]);
            if (!a.basic() || a.arr()) {
                type_error(args[i], "invalid constructor argument of type", a);
                return err_node(at);
            }
            if (have >= need && !(t.scalar() && i == 0)) {
                error_n(args[i], "too many arguments to constructor");
                return err_node(at);
            }
            if (t.matrix() && a.matrix() && args.size() > 1) {
                error_n(args[i], "matrix constructor argument cannot be a matrix unless it is the only argument");
                return err_node(at);
            }
            have += a.rows * a.cols;
        }
        const Type a0 = ty(args[0]);
        const bool single = args.size() == 1 && (a0.scalar() || (t.matrix() && a0.matrix()));
        if (t.matrix() && a0.matrix() && args.size() == 1 && !sh.es && sh.version < 120) {
            error(at, "constructing a matrix from a matrix requires GLSL 1.20");
            return err_node(at);
        }
        if (!single && !t.scalar() && have < need) {
            error(at, "not enough data provided for constructor");
            return err_node(at);
        }
    }
    const uint32_t n = node(NK::kCtor, rt, at, kNone, list(args), static_cast<uint32_t>(args.size()));
    return fold(n);
}

// Name without what sub_name() puts in front of it
static const char* shown(const char* s) {
    const char* from = s;
    for (; *s; ++s)
        if (*s == ' ') from = s + 1;
    return from;
}

uint32_t Parser::user_call(uint32_t name, Vec<uint32_t>& args, const Token& at) {
    Vec<uint32_t> found;
    for (int pass = 0; pass < (allow_conv() ? 2 : 1) && found.empty(); ++pass) {
        for (uint32_t f = 0; f < sh.fns.size(); ++f) {
            const Function& fn = sh.fns[f];
            if (fn.name != name || fn.nparams != args.size() || !(fn.flags & kFnVisible)) continue;
            bool ok = true;
            for (uint32_t i = 0; i < fn.nparams && ok; ++i) {
                const Symbol& ps = sh.syms[sh.lists[fn.params + i]];
                const Type& a = ty(args[i]);
                if (ps.type == a) continue;
                if (!pass) ok = false;
                else if (ps.qual == Qual::kOut) ok = can_conv(ps.type, a);
                else if (ps.qual == Qual::kInout) ok = false;
                else ok = can_conv(a, ps.type);
            }
            if (ok) found.push(f);
        }
    }
    auto better = [&](uint32_t f, uint32_t g, uint32_t i) { return arg_better(ty(args[i]), f, g, i); };
    const uint32_t best = best_of(found, static_cast<uint32_t>(args.size()), better);
    if (found.empty()) {
        Str m;
        m << "no matching overload for call to '" << shown(sh.names.str(name)) << "'";
        error(at, m.c_str());
        return err_node(at);
    }
    if (best == kNone) {
        Str m;
        m << "ambiguous call to overloaded function '" << sh.names.str(name) << "'";
        error(at, m.c_str());
        return err_node(at);
    }
    const Function fn = sh.fns[best];
    for (uint32_t i = 0; i < fn.nparams; ++i) {
        const Symbol& ps = sh.syms[sh.lists[fn.params + i]];
        if (ps.qual == Qual::kOut || ps.qual == Qual::kInout) {
            if (!lvalue(args[i], true, "out parameter")) return err_node(at);
            if (ps.qual == Qual::kOut) unread.push(args[i]);
        } else {
            // Memory qualifiers of an image cannot be dropped; restrict can from GLSL 4.50 (bug 12664) and in GLSL ES 3.20
            const uint8_t droppable = sh.es3 || sh.version >= 450 ? kMemRestrict : 0;
            if (ps.type.base == Base::kImage && (mem_flags(args[i]) & ~ps.mem & ~droppable)) {
                error_n(args[i], "image argument has memory qualifiers the parameter does not have");
                return err_node(at);
            }
            args[i] = conv(args[i], ps.type);
        }
    }
    if (cur_fn != kNone) sh.edges.push({cur_fn, best});
    return node(NK::kCall, fn.ret, at, best, list(args), static_cast<uint32_t>(args.size()));
}

// A subroutine uniform, whose only use is to be called: the function of its type gets the index before the arguments
uint32_t Parser::sub_call(uint32_t sid, const Token& at) {
    uint32_t n = sym_ref(sid, at);
    while (ty(n).arr() && is(T::kLBracket)) {
        const Token br = cur();
        DepthGuard dg(*this);
        if (!dg.ok) return err_node(at);
        advance();
        const uint32_t i = expr();
        if (!expect(T::kRBracket, "expected ']'")) return err_node(at);
        n = index(n, i, br);
    }
    if (ty(n).arr() && is(T::kDot)) return n; // length()
    if (erroneous(n)) return n;
    if (ty(n).arr() || !is(T::kLParen)) return error(at, "subroutine uniforms can only be called"), err_node(at);
    DepthGuard dg(*this);
    if (!dg.ok) return err_node(at);
    advance();
    Vec<uint32_t> args;
    args.push(n);
    call_args(args);
    if (dead) return err_node(at);
    for (uint32_t a : args)
        if (erroneous(a)) return err_node(at);
    return user_call(sh.fns[sh.syms[sid].sub].name, args, at);
}

// Whether an image may be used by a built-in function
bool Parser::check_image(In in, uint32_t arg) {
    const uint8_t f = mem_flags(arg);
    const Symbol* s = root(arg);
    const char* why = nullptr;
    if (in != In::kImageStore && !is_image_query(in) && (f & kMemWriteOnly)) why = "image is writeonly";
    else if (in != In::kImageLoad && !is_image_query(in) && (f & kMemReadOnly)) why = "image is readonly";
    else if (is_image_atomic(in) && s && s->format && s->format != 0x8235 && s->format != 0x8236 && // GL_R32I, GL_R32UI, GL_R32F
             !(in == In::kImageExchange && s->format == 0x822E))
        why = "atomic operations require an image of format r32i or r32ui";
    if (why) error_n(arg, why);
    return !why;
}

// Offsets and component of a gather: constant expressions, but GL_ARB_gpu_shader5 lifts this for a single offset
bool Parser::check_gather(In in, const Vec<uint32_t>& args) {
    uint32_t k = 2u + samp_shape(ty(args[0]).samp).shadow;
    if (in != In::kTexGather) {
        if (!is_const(args[k]) && (in == In::kTexGatherOffsets || !ext[kExtGpuShader5])) return error_n(args[k], "texel offset must be a constant expression"), false;
        ++k;
    }
    if (k == args.size() || (is_const(args[k]) && cval(args[k]) < 4)) return true;
    return error_n(args[k], "the component of a gather must be a constant expression of 0 to 3"), false;
}

// Arguments of interpolation functions and of those for vertex streams
bool Parser::check_stage_fn(In in, const Vec<uint32_t>& args) {
    if (is_interpolate(in)) {
        uint32_t n = args[0];
        while (sh.nodes[n].kind == NK::kField || (sh.nodes[n].kind == NK::kIndex && !ty(sh.nodes[n].a).vector())) n = sh.nodes[n].a;
        if (sh.nodes[n].kind == NK::kVar && sh.syms[sh.nodes[n].a].qual == Qual::kVarying) return true;
        return error_n(args[0], "interpolation functions require a shader input or an element of one"), false;
    }
    if (in != In::kEmitStreamVertex && in != In::kEndStreamPrimitive) return true;
    if (!is_const(args[0])) return error_n(args[0], "the vertex stream must be a constant expression"), false;
    if (cval(args[0])) sh.flags |= cval(args[0]) < sh.opt.max_vertex_streams ? kShStreams : kShBadStream;
    return true;
}

uint32_t Parser::call(uint32_t name, Vec<uint32_t>& args, const Token& at) {
    for (uint32_t a : args)
        if (erroneous(a)) return err_node(at);
    // GLSL ES 1.00 overloads of a built-in name leave its built-in signatures callable (section 8)
    bool user = false, exact = false;
    for (const Function& f : sh.fns) {
        if (f.name != name || !(f.flags & kFnVisible)) continue;
        user = true;
        bool same = f.nparams == args.size();
        for (uint32_t i = 0; i < f.nparams && same; ++i) same = sh.syms[sh.lists[f.params + i]].type == ty(args[i]);
        exact |= same;
    }
    if (user && (!sh.es || exact)) return user_call(name, args, at);
    const char* nm = sh.names.str(name);
    constexpr size_t kMaxArgs = sizeof(BuiltinMatch::params) / sizeof(Type);
    Type at_[kMaxArgs];
    if (args.size() <= kMaxArgs)
        for (size_t i = 0; i < args.size(); ++i) at_[i] = ty(args[i]);
    BuiltinMatch bm;
    const char* msg = nullptr;
    const int r = args.size() <= kMaxArgs ? resolve_builtin(sh, nm, at_, static_cast<uint32_t>(args.size()), allow_conv(),
                                                     ext.data(), bm, &msg)
                                   : (is_builtin_fn(sh, nm) ? -1 : 0);
    if (user && r != 1) return user_call(name, args, at);
    if (r == 1 && is_interpolate(bm.in) && sh.version >= 440) {
        // Components selected from an interpolant are those of the result (GLSL 4.40, vector subscripts 4.60)
        Node sel = sh.nodes[args[0]];
        if (sel.kind == NK::kSwizzle || (sel.kind == NK::kIndex && ty(sel.a).vector())) {
            args[0] = sel.a;
            sel.a = call(name, args, at);
            if (erroneous(sel.a)) return sel.a;
            sh.nodes.push(sel);
            return static_cast<uint32_t>(sh.nodes.size() - 1);
        }
    }
    if (r == 1) {
        for (uint32_t i = 0; i < bm.n; ++i)
            if (bm.conv_mask & (1u << i)) args[i] = conv(args[i], bm.params[i]);
        for (uint32_t i = out_args(bm.in); i < bm.n; ++i) {
            if (!lvalue(args[i], true, "out parameter")) return err_node(at);
            unread.push(args[i]);
        }
        if ((is_gather(bm.in) && !check_gather(bm.in, args)) || !check_stage_fn(bm.in, args)) return err_node(at);
        if (is_mem_atomic(bm.in)) {
            const Symbol* s = root(args[0]);
            if (!s || (s->qual != Qual::kBuffer && s->qual != Qual::kShared)) {
                error_n(args[0], "atomic operation requires a buffer or shared variable");
                return err_node(at);
            }
            if (!lvalue(args[0], true, "atomic operation")) return err_node(at);
            unread.push(args[0]);
        }
        if (bm.in == In::kBarrier && sh.stage == Stage::kTessCtrl) {
            const bool in_main = cur_fn != kNone && str_eq(sh.names.str(sh.fns[cur_fn].name), "main");
            if (!in_main || loops || switches || ifs || saw_return) {
                error(at, "barrier() of a control shader must be in main(), outside of control flow and before any return");
                return err_node(at);
            }
        }
        if (is_image(bm.in) && !check_image(bm.in, args[0])) return err_node(at);
        if (is_image_query(bm.in)) sh.flags |= kShImageSize;
        if (bm.in == In::kTexSamples) sh.flags |= kShTexSamples;
        if (const uint32_t o = args.empty() ? 0 : tex_offset_arg(bm.in, sh.nodes[args[0]].type.samp); o && !is_const(args[o])) {
            error_n(args[o], "texel offset must be a constant expression");
            return err_node(at);
        } else if (o && bm.in < In::kTexelFetch) {
            sh.flags |= kShTexOffset;
        }
        const uint32_t n = node(NK::kIntrin, bm.ret, at, kNone, list(args), bm.n, kNone, static_cast<uint8_t>(bm.in));
        // Built-in calls are constant expressions from GLSL 1.20 and ES 1.00 on (section 5.10)
        bool all_const = intrin_const_foldable(bm.in) && (sh.es || sh.version >= 120 || builtin);
        for (uint32_t a : args) all_const = all_const && is_const(a);
        if (all_const) return fold(n);
        // pow(x, 0) and pow(1, y) are 1 (pow is undefined where this differs); folding lets constant
        // conditions remove dead calls as other compilers do
        if (bm.in == In::kPow && ((const_all(args[1], 0.0f) && pure_expr(sh, args[0])) ||
                                  (const_all(args[0], 1.0f) && pure_expr(sh, args[1])))) {
            const uint32_t off = static_cast<uint32_t>(sh.consts.size());
            for (uint32_t i = 0; i < bm.ret.rows; ++i) sh.consts.push(f2u(1.0f));
            return node(NK::kConst, bm.ret, at, off);
        }
        return n;
    }
    Str m;
    if (r == 0) m << "undeclared function '" << nm << "'";
    else if (r == -2) m << "ambiguous call to built-in function '" << nm << "'";
    else if (r == -3) m << "built-in function '" << nm << "' " << (msg ? msg : "is not available");
    else m << "no matching overload for call to built-in function '" << nm << "'";
    error(at, m.c_str());
    return err_node(at);
}

// ---- Expressions ----

uint32_t Parser::expr() {
    uint32_t l = assignment();
    while (is(T::kComma) && !dead) {
        const Token at = cur();
        advance();
        const uint32_t r = assignment();
        if (erroneous(l) || erroneous(r)) l = err_node(at);
        // A sequence of constants is constant up to GLSL 4.20 and ES 1.00; GLSL 4.30 and ES 3.00 section 4.3.3 exclude it
        else if (!sh.es3 && sh.version < 430 && is_const(l) && is_const(r)) l = r, ++seq_folds;
        else l = node(NK::kComma, ty(r), at, l, r);
    }
    return l;
}

uint32_t Parser::assignment() {
    const uint32_t l = conditional();
    Bop op;
    switch (cur().kind) {
    case T::kAssign: op = kAssignOp; break;
    case T::kAddAssign: op = kAdd; break;
    case T::kSubAssign: op = kSub; break;
    case T::kMulAssign: op = kMul; break;
    case T::kDivAssign: op = kDiv; break;
    case T::kModAssign: op = kMod; break;
    case T::kShlAssign: op = kShl; break;
    case T::kShrAssign: op = kShr; break;
    case T::kAndAssign: op = kBitAnd; break;
    case T::kOrAssign: op = kBitOr; break;
    case T::kXorAssign: op = kBitXor; break;
    default: return l;
    }
    const Token at = cur();
    advance();
    DepthGuard dg(*this);
    if (!dg.ok) return err_node(at);
    const uint32_t r = assignment();
    return assign(op, l, r, at);
}

uint32_t Parser::conditional() {
    const uint32_t c = binop(1);
    if (!is(T::kQuestion) || dead) return c;
    const Token at = cur();
    advance();
    DepthGuard dg(*this);
    if (!dg.ok) return err_node(at);
    const uint32_t a = expr();
    if (!expect(T::kColon, "expected ':' in conditional expression")) return err_node(at);
    const uint32_t b = assignment();
    return ternary(c, a, b, at);
}

static int bin_prec(T k) {
    switch (k) {
    case T::kOrOr: return 1;
    case T::kXorXor: return 2;
    case T::kAndAnd: return 3;
    case T::kPipe: return 4;
    case T::kCaret: return 5;
    case T::kAmp: return 6;
    case T::kEqEq: case T::kNe: return 7;
    case T::kLt: case T::kGt: case T::kLe: case T::kGe: return 8;
    case T::kShl: case T::kShr: return 9;
    case T::kPlus: case T::kMinus: return 10;
    case T::kStar: case T::kSlash: case T::kPercent: return 11;
    default: return 0;
    }
}

uint32_t Parser::binop(int min) {
    uint32_t l = unary_expr();
    for (;;) {
        const T k = cur().kind;
        const int pr = bin_prec(k);
        if (!pr || pr < min || dead) return l;
        const Token at = cur();
        advance();
        const uint32_t r = binop(pr + 1);
        switch (k) {
        case T::kOrOr: case T::kAndAnd: l = logical(k, l, r, at); break;
        case T::kXorXor: l = binary(kXor, l, r, at); break;
        case T::kEqEq: l = binary(kEq, l, r, at); break;
        case T::kNe: l = binary(kNe, l, r, at); break;
        case T::kLt: l = binary(kLt, l, r, at); break;
        case T::kGt: l = binary(kGt, l, r, at); break;
        case T::kLe: l = binary(kLe, l, r, at); break;
        case T::kGe: l = binary(kGe, l, r, at); break;
        case T::kPlus: l = binary(kAdd, l, r, at); break;
        case T::kMinus: l = binary(kSub, l, r, at); break;
        case T::kStar: l = binary(kMul, l, r, at); break;
        case T::kSlash: l = binary(kDiv, l, r, at); break;
        case T::kPercent: l = binary(kMod, l, r, at); break;
        case T::kShl: l = binary(kShl, l, r, at); break;
        case T::kShr: l = binary(kShr, l, r, at); break;
        case T::kAmp: l = binary(kBitAnd, l, r, at); break;
        case T::kPipe: l = binary(kBitOr, l, r, at); break;
        default: l = binary(kBitXor, l, r, at); break;
        }
    }
}

uint32_t Parser::unary_expr() {
    const Token at = cur();
    switch (at.kind) {
    case T::kInc:
    case T::kDec:
    case T::kMinus:
    case T::kBang:
    case T::kPlus:
    case T::kTilde: {
        DepthGuard dg(*this);
        if (!dg.ok) return err_node(at);
        advance();
        if (at.kind == T::kInc) return unary(kPreInc, unary_expr(), at);
        if (at.kind == T::kDec) return unary(kPreDec, unary_expr(), at);
        if (at.kind == T::kMinus) return unary(kNeg, unary_expr(), at);
        if (at.kind == T::kBang) return unary(kNot, unary_expr(), at);
        if (at.kind == T::kPlus) {
            const uint32_t a = unary_expr();
            if (!erroneous(a) && (!ty(a).numeric() || ty(a).arr())) {
                type_error(a, "unary '+' on", ty(a));
                return err_node(at);
            }
            return a;
        }
        return unary(kBitNot, unary_expr(), at);
    }
    default: return postfix();
    }
}

void Parser::call_args(Vec<uint32_t>& args) {
    if (accept(T::kRParen)) return;
    if (is(T::kVoid) && la(1).kind == T::kRParen) {
        advance(), advance();
        return;
    }
    for (;;) {
        args.push(assignment());
        if (accept(T::kComma)) continue;
        expect(T::kRParen, "expected ')' after arguments");
        return;
    }
}

uint32_t Parser::postfix() {
    uint32_t n = primary();
    for (;;) {
        if (dead) return n;
        const Token at = cur();
        if (accept(T::kLBracket)) {
            DepthGuard dg(*this);
            if (!dg.ok) return err_node(at);
            const uint32_t i = expr();
            if (!expect(T::kRBracket, "expected ']'")) return err_node(at);
            n = index(n, i, at);
        } else if (accept(T::kDot)) {
            const Token nm = cur();
            if (!expect(T::kIdent, "expected field name after '.'")) return err_node(at);
            if (str_eq(sh.names.str(nm.val), "length") && is(T::kLParen) && !erroneous(n) && (ty(n).arr() || (relaxed() && (ty(n).vector() || ty(n).matrix())))) {
                advance();
                expect(T::kRParen, "expected ')' after length(");
                if (!ty(n).arr()) {
                    const uint32_t v = ty(n).matrix() ? ty(n).cols : ty(n).rows;
                    n = cnode(mk(Base::kInt), &v, 1, at);
                    continue;
                }
                if (sh.es || sh.version < 120) error(nm, "array length() requires GLSL 1.20");
                unread.push(n);
                if (ty(n).length() < 0 && ext[kExtSsbo]) { // known at run time, or to the linker
                    Vec<uint32_t> a;
                    a.push(n);
                    sh.flags |= kShBufLength;
                    if (Member* m = unsized_member(n)) m->dyn_index = true;
                    n = node(NK::kIntrin, mk(Base::kInt), at, kNone, list(a), 1, kNone, static_cast<uint8_t>(In::kBufLen));
                    continue;
                }
                if (ty(n).length() < 0) {
                    error(nm, "length() of an implicitly sized array");
                    n = err_node(at);
                    continue;
                }
                const uint32_t v = static_cast<uint32_t>(ty(n).length());
                n = cnode(mk(Base::kInt), &v, 1, at);
                continue;
            }
            n = field(n, nm);
        } else if (accept(T::kInc)) {
            n = unary(kPostInc, n, at);
        } else if (accept(T::kDec)) {
            n = unary(kPostDec, n, at);
        } else {
            return n;
        }
    }
}

uint32_t Parser::primary() {
    const Token t = cur();
    switch (t.kind) {
    case T::kIntLit: advance(); return cnode(mk(Base::kInt), &t.val, 1, t);
    case T::kUintLit: advance(); return cnode(mk(Base::kUint), &t.val, 1, t);
    case T::kFloatLit: advance(); return cnode(mk(Base::kFloat), &t.val, 1, t);
    case T::kDoubleLit: {
        uint32_t w[2];
        put_double(w, parse_double(sh.names.str(t.val)));
        advance();
        return cnode(mk(Base::kDouble), w, 2, t);
    }
    case T::kTrue:
    case T::kFalse: {
        advance();
        const uint32_t v = t.kind == T::kTrue ? 0xffffffffu : 0;
        return cnode(mk(Base::kBool), &v, 1, t);
    }
    case T::kLParen: {
        DepthGuard dg(*this);
        if (!dg.ok) return err_node(t);
        advance();
        const uint32_t e = expr();
        expect(T::kRParen, "expected ')'");
        return e;
    }
    case T::kTypeName:
    case T::kStruct:
    case T::kLowp:
    case T::kMediump:
    case T::kHighp: {
        DepthGuard dg(*this);
        if (!dg.ok) return err_node(t);
        uint8_t prec = 0;
        const Type ct = parse_type(prec);
        if (!expect(T::kLParen, "expected '(' after type name in constructor")) return err_node(t);
        Vec<uint32_t> args;
        call_args(args);
        return ctor(ct, args, t);
    }
    case T::kIdent: {
        const Ent* e = lookup(t.val);
        if (e && e->kind == kEntStruct) {
            DepthGuard dg(*this);
            if (!dg.ok) return err_node(t);
            uint8_t prec = 0;
            const Type ct = parse_type(prec);
            if (!expect(T::kLParen, "expected '(' after structure name in constructor")) return err_node(t);
            Vec<uint32_t> args;
            call_args(args);
            return ctor(ct, args, t);
        }
        advance();
        if (e && e->kind == kEntVar && sh.syms[e->id].sub != kNone) return sub_call(e->id, t);
        if (is(T::kLParen) && (!e || e->kind == kEntFn || fn_namespace())) {
            DepthGuard dg(*this);
            if (!dg.ok) return err_node(t);
            advance();
            Vec<uint32_t> args;
            call_args(args);
            if (dead) return err_node(t);
            return call(t.val, args, t);
        }
        if (e && e->kind == kEntIoBlock) {
            return node(NK::kIoBlock, sh.io_blocks[e->id].arr, t, e->id);
        }
        if (!e || e->kind != kEntVar) {
            Str m;
            m << (e && e->kind == kEntSubType ? "subroutine type '" : e ? "function '" : "undeclared identifier '") << sh.names.str(t.val) << (e ? "' used as a variable" : "'");
            error(t, m.c_str());
            return err_node(t);
        }
        if (sh.syms[e->id].bi == Bi::kInstanceId && !ext[kExtInstanced] && !ext[kExtGpuShader4]) {
            error(t, "gl_InstanceID requires '#extension GL_ARB_draw_instanced' or 'GL_EXT_draw_instanced'");
            return err_node(t);
        }
        if (sh.syms[e->id].bi == Bi::kDrawParam && !ext[kExtDrawParams] && str_ends(sh.names.str(t.val), "ARB")) {
            error(t, "draw parameters require '#extension GL_ARB_shader_draw_parameters'");
            return err_node(t);
        }
        if (const Bi b = sh.syms[e->id].bi; !ext[kExtSampleShading] && ((b >= Bi::kSampleId && b <= Bi::kSampleMask) ||
                                                                         (b == Bi::kState && str_eq(sh.names.str(t.val), "gl_NumSamples")))) {
            Str m;
            m << sh.names.str(t.val) << " requires '#extension GL_ARB_sample_shading'";
            error(t, m.c_str());
            return err_node(t);
        }
        if (const char* x = view_ext(sh.syms[e->id])) {
            need_ext(t, sh.syms[e->id], x);
            return err_node(t);
        }
        return sym_ref(e->id, t);
    }
    default:
        syntax("expected expression");
        return err_node(t);
    }
}

int32_t Parser::const_int(const char* what) {
    const Token at = cur();
    const uint32_t seq = seq_folds;
    const uint32_t n = conditional();
    if (erroneous(n)) return kBadInt;
    // GLSL 1.20 resolves "float a[2, 3]" by making a sequence non-constant for array sizes (as Mesa)
    if (seq != seq_folds && sh.version >= 120) {
        Str m;
        m << what << " cannot use the sequence operator";
        error(at, m.c_str());
        return kBadInt;
    }
    if (!is_const(n) || !ty(n).integer() || !ty(n).scalar()) {
        Str m;
        m << what << " must be a constant integer expression";
        error(at, m.c_str());
        return kBadInt;
    }
    return static_cast<int32_t>(cval(n));
}

} // namespace gpu::shader::glsl
