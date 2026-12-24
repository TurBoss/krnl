// GLSL parser: declarations, functions, statements, prelude cache and compile entry points
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/glsl/parse_internal.h"
#include "common/lock.h"

namespace gpu::shader::glsl {

void Parser::precision_stmt() {
    const Token at = cur();
    advance();
    const uint8_t prec = prec_qual(cur().kind);
    if (!prec) {
        syntax("expected precision qualifier");
        return;
    }
    advance();
    const Token tt = cur();
    if (!is(T::kTypeName)) {
        syntax("expected type in precision statement");
        return;
    }
    const Type t = kTypeKws[tt.val].type;
    advance();
    if (t == mk(Base::kFloat)) precf.back() = 1;
    else if (t != mk(Base::kInt) && !has_sampler(sh, t)) error(tt, "precision statement requires float, int or a sampler type");
    if (sh.es3 && t.base == Base::kAtomic && prec != kPrecHigh) error(at, "the precision of atomic counters is highp");
    precs.push({t, prec});
    expect(T::kSemi, "expected ';' after precision statement");
}

void Parser::invariant_stmt() {
    advance();
    do {
        const Token nm = cur();
        if (!expect(T::kIdent, "expected identifier after 'invariant'")) return;
        const Ent* e = lookup(nm.val);
        if (!e || e->kind != kEntVar) {
            error(nm, "undeclared identifier in invariant declaration");
            continue;
        }
        Symbol& s = sh.syms[e->id];
        const bool out = s.qual == Qual::kVarying || s.qual == Qual::kFragOut || s.qual == Qual::kVertOut || s.qual == Qual::kPatchOut;
        if (!out && (s.bi == Bi::kNone || s.bi == Bi::kState || s.bi == Bi::kAttrib))
            error(nm, "only varyings and built-in special variables can be declared invariant");
        else if (s.flags & kSymUsed) error(nm, "invariant declaration after a use of the variable"); // GLSL 1.20 section 4.6.1
        else if (sh.es3 && ((s.flags & kSymReadOnly) || (s.qual == Qual::kVarying && sh.stage == Stage::kFragment))) error(nm, "only shader outputs can be declared invariant");
        s.flags |= kSymInvariant;
    } while (accept(T::kComma));
    expect(T::kSemi, "expected ';'");
}

// precise a, b; (GL_ARB_gpu_shader5) names variables of the same scope before their first use
void Parser::precise_stmt() {
    advance();
    sh.flags |= kShPrecise;
    do {
        const Token nm = cur();
        if (!expect(T::kIdent, "expected identifier after 'precise'")) return;
        const Ent* e = lookup_local(nm.val);
        if (!e && global()) e = lookup(nm.val);
        if (!e || e->kind != kEntVar) error(nm, "precise declaration of an identifier that is no variable of this scope");
        else if (sh.syms[e->id].flags & kSymUsed) error(nm, "precise declaration after a use of the variable");
    } while (accept(T::kComma));
    expect(T::kSemi, "expected ';'");
}

// The component a layout places the first one of a variable in (GL_ARB_enhanced_layouts)
uint8_t Parser::check_component(const Quals& q, const Type& t, const Token& nm) {
    if (t.base == Base::kStruct || t.cols > 1) error(nm, "layout(component) does not apply to matrices and structures");
    else if (t.rows > 2 && t.dbl()) error(nm, "layout(component) does not apply to dvec3 and dvec4");
    else if (t.dbl() && q.component % 2) error(nm, "layout(component) of doubles must be 0 or 2");
    else if (q.component + t.words() > 4) error(nm, "layout(component) leaves too few components for the type");
    else return static_cast<uint8_t>(q.component);
    return kNoComp;
}

// Offset a layout gives a variable in a transform feedback buffer
void Parser::check_xfb_offset(const Type& t, uint32_t offset, const Token& nm) {
    if (offset % 8 && has_base(sh, t, Base::kDouble)) error(nm, "layout(xfb_offset) of a variable with doubles must be a multiple of 8");
}

// Elements of a built-in array at most
uint32_t Parser::max_elems(Bi b) const {
    return b == Bi::kTexCoord ? sh.opt.max_texture_coords : b == Bi::kCullDistance ? sh.opt.max_cull_distances : sh.opt.max_clip_planes;
}

// The sizes of gl_ClipDistance and gl_CullDistance have a limit of their own (GL_ARB_cull_distance)
void Parser::sum_distances(const Token& nm) {
    uint32_t n = 0;
    for (uint32_t k = 0; k < sh.prelude_syms; ++k)
        if (const Symbol& s = sh.syms[k]; is_distance(s.bi) && s.qual == out_qual(sh.stage) && s.type.array > 0) n += static_cast<uint32_t>(s.type.array);
    if (sh.opt.max_cull_distances && n > sh.opt.max_cull_distances) error(nm, "clip and cull distances exceed gl_MaxCombinedClipAndCullDistances");
}

// Built-in variables that may be declared again to give them a size, an interpolation qualifier or a place in a
// transform feedback buffer
void Parser::redeclare_builtin(const Quals& q, const Type& t, const Token& nm, uint32_t init) {
    const Ent* e = lookup(nm.val);
    Symbol* s = e && e->kind == kEntVar && global() && init == kNone && q.q == Qual::kVarying ? &sh.syms[e->id] : nullptr;
    const bool xfb = s && q.io && sh.stage != Stage::kFragment && (q.xfb_buffer != kNone || q.xfb_offset != kNone || q.xfb_stride != kNone);
    if (xfb) {
        const uint8_t b = xfb_buffer(q, def_xfb);
        if (q.xfb_offset != kNone) s->xfb_offset = q.xfb_offset, s->xfb_buffer = b;
        if (q.xfb_offset != kNone && t.unsized()) error(nm, "unsized arrays cannot be captured by transform feedback");
    }
    if (s && sh.stage == Stage::kGeometry && q.stream != kNone) s->stream = stream_of(q);
    if (s && sh.stage != Stage::kFragment && per_vertex_member(s->bi)) {
        pv_alone = true;
        if (pv_decl[0]) return error(nm, "member of gl_PerVertex redeclared outside of its redeclaration");
    }
    if (const char* x = s ? view_ext(*s) : nullptr) return need_ext(nm, *s, x);
    if (s && (s->bi == Bi::kTexCoord || (is_distance(s->bi) && q.io && !q.interp)) && t.arr()) {
        const bool tc = s->bi == Bi::kTexCoord;
        if (t.elem() != s->type.elem())
            error(nm, tc ? "gl_TexCoord can only be redeclared as an array of vec4"
                         : "clip and cull distances can only be redeclared as arrays of float");
        else if (t.array > 0 && static_cast<uint32_t>(t.array) > max_elems(s->bi))
            error(nm, tc ? "gl_TexCoord size exceeds gl_MaxTextureCoords" : s->bi == Bi::kClipDistance ? "gl_ClipDistance size exceeds gl_MaxClipDistances"
                                                                                                       : "gl_CullDistance size exceeds gl_MaxCullDistances");
        else if (s->max_index >= t.array && t.array > 0)
            error(nm, "built-in array redeclared smaller than an index already used");
        else s->type.array = t.array, sum_distances(nm);
        return;
    }
    // GL_ARB_fragment_coord_conventions: before any use, and always with the same qualifiers
    if (s && s->bi == Bi::kFragCoord && ext[kExtFragCoord] && t == s->type && !q.interp && !q.aux() && !q.invariant) {
        if (coord_used && !coord_decl) error(nm, "gl_FragCoord redeclared after its first use");
        else if (coord_decl && coord != q.coord) error(nm, "gl_FragCoord redeclared with different layout qualifiers");
        coord_decl = true, coord = q.coord;
        return;
    }
    // GL_ARB_conservative_depth: before any use, and always with the same qualifiers
    Symbol* d = e && e->kind == kEntVar && global() && init == kNone && q.q == Qual::kFragOut && q.io ? &sh.syms[e->id] : nullptr;
    if (d && d->bi == Bi::kFragDepth && (ext[kExtConsDepth] || ext[kExtAmdConsDepth]) && t == d->type && !q.invariant) {
        const uint8_t depth = q.depth ? q.depth : 1;
        if (depth_used && !depth_decl) error(nm, "gl_FragDepth redeclared after its first use");
        else if (depth_decl && depth_decl != depth) error(nm, "gl_FragDepth redeclared with different layout qualifiers");
        depth_decl = depth;
        return;
    }
    const bool color = s && (s->bi == Bi::kFrontColor || s->bi == Bi::kBackColor || s->bi == Bi::kFrontSecondaryColor ||
                             s->bi == Bi::kBackSecondaryColor || s->bi == Bi::kColor || s->bi == Bi::kSecondaryColor);
    if (xfb && t == s->type && !q.interp) return;
    if (color && q.io && t == s->type) {
        s->flags = static_cast<uint16_t>((s->flags & ~kSymInterp) | q.interp | q.aux() |
                                         (q.invariant ? kSymInvariant : 0));
        return;
    }
    error(nm, "identifiers starting with 'gl_' are reserved");
    Symbol n; // declared anyway to avoid follow-on errors
    n.name = nm.val, n.type = t, n.line = nm.line;
    sh.syms.push(n);
    declare(nm.val, kEntVar, static_cast<uint32_t>(sh.syms.size() - 1));
}

// What GLSL ES 3 forbids besides (GLSL ES 3.10 sections 4.3.4 and 4.3.6)
void Parser::es3_type(const Quals& q, const Type& t, const Token& nm) {
    if (q.q == Qual::kAttribute && t.arr()) return error(nm, "vertex shader inputs cannot be arrays");
    if (q.q == Qual::kFragOut && t.dims() > 1) return error(nm, "fragment shader outputs cannot be arrays of arrays");
    if (q.q != Qual::kVarying) return;
    if (t.dims() > 1) return error(nm, "vertex shader outputs and fragment shader inputs cannot be arrays of arrays");
    const bool st = t.base == Base::kStruct;
    if (st && t.arr()) return error(nm, "vertex shader outputs and fragment shader inputs cannot be arrays of structures");
    for (uint32_t i = 0; st && i < sh.structs[t.strct].count; ++i)
        if (const Type& m = sh.members[sh.structs[t.strct].first + i].type; m.arr() || m.base == Base::kStruct)
            return error(nm, "structures of vertex shader outputs and fragment shader inputs cannot contain arrays or structures");
    if (needs_flat(sh, t) && q.interp != kSymFlat && sh.stage == Stage::kVertex) error(nm, "integer vertex shader outputs must be qualified 'flat'");
}

// Types of shader inputs and outputs (GLSL 1.30 sections 4.3.4 and 4.3.6; only floating point before)
void Parser::check_io_type(const Quals& q, const Type& t, const Token& nm) {
    if (sh.es3 && !builtin) es3_type(q, t, nm);
    if (sh.stage == Stage::kCompute && (q.q == Qual::kIn || q.q == Qual::kVarying)) error(nm, "compute shaders have no user-defined inputs and outputs");
    const bool ok_base = io_base_ok(t);
    if (vertex_arrays(sh.stage) && !q.io && !builtin && (q.q == Qual::kAttribute || (q.q == Qual::kVarying && (!sh.compat() || sh.stage == Stage::kTessCtrl))))
        error(nm, "geometry and tessellation shaders declare inputs and outputs with 'in' and 'out'");
    if (vertex_qual(q.q)) {
        if (!ok_base) error(nm, "inputs and outputs with a value per vertex must be arrays of numeric types");
        else if (!t.arr()) error(nm, "inputs and outputs with a value per vertex must be arrays");
    } else if (patch_qual(q.q)) {
        if (!ok_base) error(nm, "variables of the patch must be numeric");
    } else if (q.q == Qual::kAttribute) {
        if (sh.stage != Stage::kVertex) error(nm, "attributes are only allowed in vertex shaders");
        if (!ok_base || (t.arr() && !sh.v150()) || t.base == Base::kStruct) error(nm, "vertex shader inputs must be numeric scalars, vectors or matrices");
        else if (t.dbl() && !ext[kExtVertex64]) error(nm, "vertex shader inputs of doubles require GLSL 4.10 or '#extension GL_ARB_vertex_attrib_64bit'");
    } else if (q.q == Qual::kVarying) {
        if (!ok_base) error(nm, "varyings must be numeric scalars, vectors, matrices or arrays of these");
        // GLSL 1.30 asks for flat on the output; later versions and all implementations on the input instead
        else if (needs_flat(sh, t) && q.interp != kSymFlat && sh.stage == Stage::kFragment && !builtin)
            error(nm, "integer and double fragment shader inputs must be qualified 'flat'");
    } else if (q.q == Qual::kFragOut) {
        if (!ok_base || t.cols > 1 || t.base == Base::kStruct || t.dbl()) error(nm, "fragment shader outputs must be 32-bit numeric scalars, vectors or arrays of these");
    }
}

// Binding, format and offset of an image or atomic counter
void Parser::opaque_uniform(const Quals& q, const Type& t, const Token& nm, Symbol& s) {
    if (t.base == Base::kImage) {
        const ImageFormat* f = q.format ? &kImageFormats[q.format - 1] : nullptr;
        const bool r32 = f && (f->gl == 0x822E || f->gl == 0x8235 || f->gl == 0x8236); // GL_R32F, GL_R32I, GL_R32UI
        if (sh.es3 && !f) error(nm, "images require a format layout qualifier");
        else if (sh.es3 && !r32 && !(q.mem & (kMemReadOnly | kMemWriteOnly))) error(nm, "images of formats other than r32f, r32i and r32ui must be readonly or writeonly");
        else if (!f && !(q.mem & kMemWriteOnly)) error(nm, "images without a format layout qualifier must be writeonly");
        if (f && f->base != t.ret) error(nm, "the format layout qualifier does not match the type of the image");
        if (f) s.format = f->gl;
        if (q.binding != kNone && uint64_t{q.binding} + t.count() > sh.opt.max_image_units) error(nm, "layout(binding) exceeds gl_MaxImageUnits");
        return;
    }
    if (q.binding == kNone) return error(nm, "atomic counters require layout(binding)");
    if (q.binding >= sh.opt.max_counter_bindings) return error(nm, "layout(binding) exceeds gl_MaxAtomicCounterBindings");
    if (counter_end.size() <= q.binding && !counter_end.resize(q.binding + 1)) return;
    if (q.offset != kNone) counter_end[q.binding] = q.offset;
    s.offset = counter_end[q.binding];
    if (s.offset % 4) return error(nm, "atomic counter offsets must be multiples of 4");
    if (uint64_t{s.offset} + uint64_t{t.count()} * 4 > sh.opt.max_counter_buffer_size) return error(nm, "atomic counter lies beyond GL_MAX_ATOMIC_COUNTER_BUFFER_SIZE");
    counter_end[q.binding] += t.count() * 4;
}

uint32_t Parser::declarator(const Quals& q, Type t, const Token& nm, bool local) {
    const uint32_t link_name = q.sub_type != kNone ? sub_name(nm.val) : nm.val;
    const char* name = sh.names.str(nm.val);
    t = array_suffix(t);
    if (t.err()) {
        if (accept(T::kAssign) && !is(T::kLBrace)) assignment();
        return kNone;
    }
    uint32_t init = kNone;
    Token eq = cur();
    if (accept(T::kAssign)) init = relaxed() && is(T::kLBrace) ? init_list(t) : assignment();
    if (!builtin && starts_with(name, "gl_")) {
        redeclare_builtin(q, t, nm, init);
        return kNone;
    }
    if (q.coord) error(nm, "fragment coordinate layout qualifiers only apply to gl_FragCoord");
    if (q.depth) error(nm, "depth layout qualifiers only apply to gl_FragDepth");
    if (const Ent* prev = lookup_local(nm.val)) {
        // An implicitly sized array may be redeclared with a size (GLSL 1.20 section 4.1.9)
        Symbol* ps = prev->kind == kEntVar ? &sh.syms[prev->id] : nullptr;
        Type nt = t;
        if (init != kNone && !erroneous(init) && nt.unsized() && ty(init).arr() && ty(init).length() > 0 && ty(init).elem() == nt.elem())
            nt = ty(init);
        if (ps && ps->type.unsized() && ps->qual == q.q && q.q == Qual::kNone && nt.arr() &&
            nt.elem() == ps->type.elem() && !(ps->flags & kSymDynIndex)) {
            if (nt.unsized()) return kNone; // repeated unsized declaration (as Mesa)
            if (ps->max_index >= nt.length()) {
                error(nm, "array redeclared smaller than an index already used");
                return kNone;
            }
            ps->type = nt;
            if (init != kNone && ty(init) != nt) {
                type_error(init, "cannot initialize variable of type", nt, " with ", &ty(init));
                init = kNone;
            }
            if (local && init != kNone)
                return node(NK::kExpr, mk(Base::kVoid), nm, node(NK::kAssign, nt, nm, node(NK::kVar, nt, nm, prev->id), init));
            if (local) return kNone;
            if (init != kNone) sh.inits.push(node(NK::kDecl, nt, nm, prev->id, init));
            return kNone;
        }
        Str m;
        m << "redefinition of '" << name << "'";
        error(nm, m.c_str());
        return kNone;
    }
    if (t.base == Base::kVoid) {
        error(nm, "variables cannot be declared void");
        return kNone;
    }
    if (init != kNone && erroneous(init)) init = kNone;
    if (init != kNone && t.unsized() && ty(init).arr() && ty(init).length() > 0 && ty(init).elem() == t.elem()) t = ty(init);
    // Desktop GLSL sizes local arrays implicitly from their constant indices; GLSL ES requires a size but for per-vertex I/O (3.20 section 4.3.4)
    if (t.unsized() && ((local && sh.es) || (sh.es3 && !builtin && !vertex_qual(q.q)) || q.q == Qual::kConst || init != kNone)) {
        error(nm, "array must be sized");
        t = t.with_length(1); // keep declaring to avoid follow-on errors
    }
    Qual qq = q.q;
    const bool io = qq == Qual::kAttribute || qq == Qual::kVarying || qq == Qual::kFragOut || vertex_qual(qq) || patch_qual(qq);
    const bool st_io = io || qq == Qual::kUniform || qq == Qual::kShared || qq == Qual::kIn;
    if (local && st_io) {
        error(nm, "storage qualifier not allowed for local variables");
        return kNone;
    }
    check_io_type(q, t, nm);
    if (vertex_qual(qq) && t.arr()) t = t.with_length(vertex_size(qq == Qual::kVertOut, t.length(), nm));
    const uint8_t comp = q.component != kNone ? check_component(q, t, nm) : kNoComp;
    const bool gout = qq == Qual::kVarying && sh.stage != Stage::kFragment;
    const uint8_t xfb = gout ? xfb_buffer(q, def_xfb) : 0, stream = gout ? stream_of(q) : 0;
    if (q.xfb_offset != kNone && t.unsized()) error(nm, "unsized arrays cannot be captured by transform feedback");
    if (gout && q.xfb_offset != kNone) check_xfb_offset(t, q.xfb_offset, nm);
    if (q.binding != kNone) {
        if (!has_sampler(sh, t) || t.base == Base::kStruct) error(nm, "layout(binding) only applies to samplers, images, atomic counters and blocks");
        else if (t.base == Base::kSampler && uint64_t{q.binding} + t.count() > sh.opt.max_combined_texture_units) error(nm, "layout(binding) exceeds gl_MaxCombinedTextureImageUnits");
    }
    if (has_sampler(sh, t) && qq != Qual::kUniform && !builtin) {
        Str m;
        m << opaque_name(t) << "s must be uniforms or function parameters";
        error(nm, m.c_str());
    }
    if (q.format && t.base != Base::kImage) error(nm, "format layout qualifiers only apply to images");
    if (q.mem && t.base != Base::kImage) error(nm, "memory qualifiers only apply to images and shader storage blocks");
    if (qq == Qual::kShared && sh.stage != Stage::kCompute) {
        error(nm, "shared variables require a compute shader");
        return kNone;
    }
    if (qq == Qual::kShared && (init != kNone || t.unsized())) {
        error(nm, init != kNone ? "shared variables cannot be initialized" : "shared arrays must be sized");
        return kNone;
    }
    if (qq == Qual::kConst && init == kNone) {
        error(nm, "const variable requires an initializer");
        return kNone;
    }
    if (init != kNone && io) {
        error(eq, "shader inputs and outputs cannot be initialized");
        init = kNone;
    }
    if (init != kNone && qq == Qual::kUniform && (sh.es || sh.es3 || sh.version < 120)) {
        error(eq, "uniform initializers require GLSL 1.20");
        init = kNone;
    }
    bool constant = false;
    if (init != kNone) {
        if (can_conv(ty(init), t)) init = conv(init, t);
        if (ty(init) != t) {
            type_error(init, "cannot initialize variable of type", t, " with ", &ty(init));
            init = kNone;
        } else if (qq == Qual::kConst && local && relaxed() && !is_const(init)) {
            qq = Qual::kNone, constant = true; // a variable that cannot be written
        } else if ((qq == Qual::kConst || qq == Qual::kUniform) && !is_const(init)) {
            error(eq, "initializer must be a constant expression");
            init = kNone;
        } else if (!local && qq == Qual::kNone && !is_const(init) && !builtin) {
            if (sh.es || sh.es3) error(eq, "global initializers must be constant expressions in GLSL ES");
            else warn(eq, "non-constant global initializer evaluated at the start of main()");
        }
    }
    // Globals of the same stage share one definition across compilation units
    if (!local && !builtin)
        for (uint32_t g : sh.globals) {
            if (g >= unit_syms || sh.syms[g].name != link_name) continue;
            Symbol& ps = sh.syms[g];
            const bool sized = !t.unsized() && !ps.type.unsized();
            if (ps.block != kNone || ps.qual != qq || ps.sub != q.sub_type || t.elem() != ps.type.elem() || t.arr() != ps.type.arr() || (sized && t != ps.type) ||
                (t.arr() && t.length() > 0 && ps.max_index >= t.length())) {
                error(nm, "global variable declared with a different type in another shader of the stage");
                return kNone;
            }
            if (qq == Qual::kVarying && (q.aux() != (ps.flags & kSymAux) ||
                                         q.invariant != ((ps.flags & kSymInvariant) != 0))) {
                error(nm, q.sample || ps.flags & kSymSample ? "varying declared with mismatched sample qualifiers in another shader of the stage"
                              : q.centroid != ((ps.flags & kSymCentroid) != 0)
                              ? "varying declared with mismatched centroid qualifiers in another shader of the stage"
                              : "varying declared with mismatched invariant qualifiers in another shader of the stage");
                return kNone;
            }
            if (qq == Qual::kVarying && q.interp != (ps.flags & kSymInterp)) {
                error(nm, "varying declared with mismatched interpolation qualifiers in another shader of the stage");
                return kNone;
            }
            if (sh.es3 && qq == Qual::kUniform && decl_prec != ps.prec) {
                error(nm, "uniform declared with a different precision in another shader of the stage");
                return kNone;
            }
            if (init != kNone && (ps.value != kNone || ps.flags & kSymInitialized)) {
                // Repeated initializers must be constant expressions of equal value (GLSL 1.20 section 4.3, 4.20 clarification)
                uint32_t prev = ps.value;
                if (prev == kNone)
                    for (uint32_t d : sh.inits)
                        if (sh.nodes[d].a == g && is_const(sh.nodes[d].b)) prev = sh.nodes[sh.nodes[d].b].a;
                bool same = prev != kNone && is_const(init);
                for (uint32_t k = 0, n = same ? comps(sh, ps.type) : 0; k < n && same; ++k) same = sh.consts[prev + k] == cval(init, k);
                if (!same) error(eq, "global variable initialized differently or non-constantly in more than one shader of the stage");
                else declare(nm.val, kEntVar, g);
                return kNone;
            }
            if (q.loc != kNone && ps.loc != kNone && (q.loc != ps.loc || (q.index != kNone ? q.index : 0) != ps.index)) {
                error(nm, "explicit locations differ between shaders of the stage");
                return kNone;
            }
            if (q.binding != kNone && ps.binding != kNone && q.binding != ps.binding) {
                error(nm, "explicit bindings differ between shaders of the stage");
                return kNone;
            }
            if (t.base == Base::kImage || t.base == Base::kAtomic) {
                Symbol now;
                opaque_uniform(q, t, nm, now);
                if (now.format != ps.format || now.offset != ps.offset || q.mem != ps.mem) {
                    error(nm, "image or atomic counter declared with different qualifiers in another shader of the stage");
                    return kNone;
                }
            }
            if (stream != ps.stream) {
                error(nm, "output declared with different vertex streams in another shader of the stage");
                return kNone;
            }
            if (comp != kNoComp && ps.comp != kNoComp && comp != ps.comp) {
                error(nm, "explicit components differ between shaders of the stage");
                return kNone;
            }
            if (q.xfb_offset != kNone && ps.xfb_offset != kNone && (q.xfb_offset != ps.xfb_offset || xfb != ps.xfb_buffer)) {
                error(nm, "places in transform feedback buffers differ between shaders of the stage");
                return kNone;
            }
            if (q.xfb_offset != kNone) ps.xfb_offset = q.xfb_offset, ps.xfb_buffer = xfb;
            if (comp != kNoComp) ps.comp = comp;
            if (q.binding != kNone) ps.binding = q.binding;
            if (q.loc != kNone) ps.loc = q.loc, ps.index = static_cast<uint8_t>(q.index != kNone ? q.index : 0);
            if (ps.type.unsized() && t.arr() && t.length() > 0) ps.type = t;
            if (q.invariant) ps.flags |= kSymInvariant;
            declare(nm.val, kEntVar, g);
            if (init == kNone) return kNone;
            if (qq == Qual::kConst || qq == Qual::kUniform) ps.value = sh.nodes[init].a;
            else sh.inits.push(node(NK::kDecl, ps.type, nm, g, init));
            ps.flags |= kSymInitialized;
            return kNone;
        }
    Symbol s;
    s.name = link_name, s.type = t, s.qual = qq, s.line = nm.line, s.sub = q.sub_type;
    if (init != kNone && !local) s.flags |= kSymInitialized;
    if (q.invariant) s.flags |= kSymInvariant;
    s.flags |= q.interp | q.aux();
    if (constant) s.flags |= kSymReadOnly;
    s.binding = q.binding, s.mem = q.mem, s.prec = decl_prec;
    if (qq == Qual::kUniform && (t.base == Base::kImage || t.base == Base::kAtomic)) opaque_uniform(q, t, nm, s);
    s.comp = comp, s.xfb_offset = q.xfb_offset, s.xfb_buffer = xfb, s.stream = stream;
    if (q.loc != kNone) s.loc = q.loc, s.index = static_cast<uint8_t>(q.index != kNone ? q.index : 0);
    if (!local) s.flags |= kSymGlobal;
    if (init != kNone && (qq == Qual::kConst || qq == Qual::kUniform)) s.value = sh.nodes[init].a;
    sh.syms.push(s);
    const uint32_t sid = static_cast<uint32_t>(sh.syms.size() - 1);
    declare(nm.val, kEntVar, sid);
    if (!local) sh.globals.push(sid);
    if (qq == Qual::kConst || qq == Qual::kUniform) return kNone;
    if (local) return node(NK::kDecl, t, nm, sid, init);
    if (init != kNone) sh.inits.push(node(NK::kDecl, t, nm, sid, init));
    return kNone;
}

uint32_t Parser::declaration(const Quals& q, const Type& t, uint8_t prec, const Token& at) {
    Vec<uint32_t> stmts;
    if (accept(T::kSemi)) {
        if (t.base == Base::kAtomic && q.q == Qual::kUniform && q.offset != kNone) { // where the counters of the binding go on
            Symbol s;
            opaque_uniform(q, mk(Base::kAtomic), at, s);
            if (q.binding < counter_end.size()) counter_end[q.binding] = q.offset;
            return kNone;
        }
        if (t.base != Base::kStruct) warn(at, "empty declaration");
        return kNone;
    }
    decl_prec = check_prec(t, prec ? prec : q.prec, at);
    do {
        const Token nm = cur();
        if (!expect(T::kIdent, "expected identifier in declaration")) return kNone;
        const uint32_t d = declarator(q, t, nm, !global());
        if (d != kNone) stmts.push(d);
    } while (accept(T::kComma));
    expect(T::kSemi, "expected ';' after declaration");
    if (stmts.empty()) return kNone;
    if (stmts.size() == 1) return stmts[0];
    return node(NK::kBlock, mk(Base::kVoid), at, kNone, list(stmts), static_cast<uint32_t>(stmts.size()));
}

// Name for the linker: a stage's subroutine types and uniforms are not seen by other stages or as other names
uint32_t Parser::sub_name(uint32_t name) {
    Str s;
    s << "subroutine " << static_cast<uint32_t>(sh.stage) << ' ' << sh.names.str(name);
    return sh.names.intern(s.v.data(), s.v.size());
}

// subroutine(type, ...), up to the closing parenthesis
bool Parser::subroutine_types(Quals& q) {
    advance(), advance();
    Vec<uint32_t> types;
    for (;; advance()) {
        const Token t = cur();
        if (!is(T::kIdent)) return syntax("expected the name of a subroutine type"), false;
        const Ent* e = lookup(t.val);
        if (!e || e->kind != kEntSubType) {
            Str m;
            m << "'" << sh.names.str(t.val) << "' is not a subroutine type";
            return error(t, m.c_str()), false;
        }
        types.push(e->id);
        advance();
        if (is(T::kRParen)) break;
        if (!is(T::kComma)) return syntax("expected ',' or ')' after a subroutine type"), false;
    }
    q.sub_types = list(types), q.nsub = static_cast<uint32_t>(types.size());
    return true;
}

// Declaration with 'subroutine': of a type, of a function of such types or of a uniform
void Parser::subroutine(Quals& q, const Token& at) {
    const bool uni = q.q == Qual::kUniform && !q.nsub;
    if ((q.q != Qual::kNone && !uni) || q.invariant || q.precise || q.aux() || q.interp || q.prec || q.mem || q.packing != Packing::kNone || q.major ||
        q.binding != kNone || q.offset != kNone || q.align != kNone)
        error(at, "qualifier not allowed with 'subroutine'");
    if (uni) {
        const Ent* e = is(T::kIdent) ? lookup(cur().val) : nullptr;
        if (!e || e->kind != kEntSubType) return syntax("expected the name of a subroutine type");
        q.sub_type = e->id;
        advance();
        declaration(q, mk(Base::kUint), false, at);
        return;
    }
    uint8_t prec = 0;
    const Type t = parse_type(prec);
    if (dead || t.err()) return syntax("expected a function after 'subroutine'");
    const Token name = cur();
    if (!is(T::kIdent) || la(1).kind != T::kLParen) return syntax("expected a function after 'subroutine'");
    if (!q.nsub && q.layout) error(at, "layout qualifiers do not apply to subroutine types");
    advance();
    check_prec(t, prec, at);
    function(t, name, &q, prec);
}

// A function must match its subroutine types exactly
void Parser::check_subroutine(uint32_t fid, const Token& at) {
    const Function& fn = sh.fns[fid];
    for (uint32_t k = 0; k < fn.nsub; ++k) {
        const Function& t = sh.fns[sh.lists[fn.sub + k]];
        bool same = t.ret == fn.ret && t.nparams == fn.nparams + 1;
        for (uint32_t i = 0; i < fn.nparams && same; ++i) {
            const Symbol &a = sh.syms[sh.lists[fn.params + i]], &b = sh.syms[sh.lists[t.params + i + 1]];
            same = a.type == b.type && a.qual == b.qual && (a.flags & kSymReadOnly) == (b.flags & kSymReadOnly);
        }
        if (!same) error(at, "function does not match its subroutine type");
    }
}

// Subroutine indices, and the bodies of subroutine types: a call of the function with the index in the first parameter
void Parser::subroutine_bodies() {
    const uint32_t nf = static_cast<uint32_t>(sh.fns.size());
    Vec<uint8_t> taken;
    for (uint32_t f = 0; f < nf; ++f) {
        const Function& fn = sh.fns[f];
        if (!fn.nsub) continue;
        bool other = false, twice = fn.index != kNone && fn.index < taken.size() && taken[fn.index];
        for (uint32_t g = 0; g < nf; ++g) other |= g != f && sh.fns[g].name == fn.name;
        if (other) error_at(0, fn.line, 1, "functions with subroutine types cannot be overloaded");
        if (twice) error_at(0, fn.line, 1, "layout(index) given to more than one subroutine");
        if (fn.index != kNone && (fn.index < taken.size() || taken.resize(fn.index + 1))) taken[fn.index] = 1;
    }
    uint32_t next = 0;
    for (uint32_t f = 0; f < nf; ++f) {
        if (!sh.fns[f].nsub || sh.fns[f].index != kNone) continue;
        while (next < taken.size() && taken[next]) ++next;
        if (next >= sh.opt.max_subroutines) return error_at(0, sh.fns[f].line, 1, "too many subroutines");
        sh.fns[f].index = next++;
    }
    for (uint32_t t = 0; t < nf && !failed; ++t) {
        if (!(sh.fns[t].flags & kFnSubType)) continue;
        Token at{};
        at.line = sh.fns[t].line;
        const Type ret = sh.fns[t].ret;
        const uint32_t np = sh.fns[t].nparams;
        Vec<uint32_t> fit, stmts;
        for (uint32_t f = 0; f < nf; ++f)
            for (uint32_t k = 0; k < sh.fns[f].nsub; ++k)
                if (sh.lists[sh.fns[f].sub + k] == t) {
                    fit.push(f);
                    break;
                }
        if (fit.empty()) continue;
        auto param = [&](uint32_t i) {
            Symbol& s = sh.syms[sh.lists[sh.fns[t].params + i]];
            s.flags |= s.qual == Qual::kIn ? kSymUsed : kSymUsed | kSymWritten;
            return node(NK::kVar, s.type, at, sh.lists[sh.fns[t].params + i]);
        };
        uint32_t result = kNone;
        if (fit.size() > 1 && ret.base != Base::kVoid) {
            Symbol s;
            s.name = sh.names.intern("subroutine result", 17), s.type = ret, s.line = at.line;
            sh.syms.push(s);
            result = static_cast<uint32_t>(sh.syms.size() - 1);
            stmts.push(node(NK::kDecl, ret, at, result));
        }
        for (uint32_t f : fit) {
            Vec<uint32_t> args;
            for (uint32_t i = 1; i < np; ++i) args.push(param(i));
            uint32_t n = node(NK::kCall, ret, at, f, list(args), np - 1);
            sh.edges.push({t, f});
            if (result != kNone) n = node(NK::kAssign, ret, at, node(NK::kVar, ret, at, result), n);
            if (fit.size() == 1) {
                stmts.push(ret.base == Base::kVoid ? node(NK::kExpr, mk(Base::kVoid), at, n) : node(NK::kReturn, mk(Base::kVoid), at, n));
                break;
            }
            const uint32_t now = node(NK::kBinary, mk(Base::kBool), at, param(0), cnode(mk(Base::kUint), &sh.fns[f].index, 1, at), kNone, kNone, kEq);
            stmts.push(node(NK::kIf, mk(Base::kVoid), at, now, node(NK::kExpr, mk(Base::kVoid), at, n)));
        }
        if (result != kNone) stmts.push(node(NK::kReturn, mk(Base::kVoid), at, node(NK::kVar, ret, at, result)));
        sh.fns[t].body = node(NK::kBlock, mk(Base::kVoid), at, kNone, list(stmts), static_cast<uint32_t>(stmts.size()));
        sh.fns[t].flags |= kFnDefined;
    }
}

// sub: declared with 'subroutine', without types in front of it a subroutine type itself
void Parser::function(const Type& ret, const Token& name, const Quals* sub, uint8_t prec) {
    const bool type = sub && !sub->nsub;
    const uint32_t link_name = type ? sub_name(name.val) : name.val;
    advance(); // '('
    const char* nm = sh.names.str(name.val);
    if (!builtin && starts_with(nm, "gl_")) error(name, "identifiers starting with 'gl_' are reserved");
    if (sh.es3 && is_builtin_fn(sh, nm)) error(name, "built-in functions cannot be redefined or overloaded in GLSL ES 3.00");
    if (const Ent* e = lookup(name.val); e && (type ? e->kind != kEntSubType : e->kind != kEntFn && (e->kind != kEntVar || !fn_namespace()))) {
        Str m;
        m << "'" << nm << "' redeclared as a " << (type ? "subroutine type" : "function");
        error(name, m.c_str());
    }
    if (ret.arr() && (sh.es || sh.version < 120)) error(name, "array return types require GLSL 1.20");
    if (ret.unsized()) error(name, "function return arrays must be sized");
    if (has_sampler(sh, ret)) error(name, "functions cannot return samplers, images or atomic counters");
    bool declared = false;
    for (uint32_t i = marks.size() > 1 ? marks[1] : 0; i < ents.size(); ++i)
        if (ents[i].name == name.val && ents[i].kind == kEntFn) declared = true;
    if (!declared && !type) declare(name.val, kEntFn, kNone);
    push_scope();
    Vec<uint32_t> params;
    if (type) {
        Symbol s;
        s.name = sh.names.intern("subroutine index", 16), s.type = mk(Base::kUint), s.qual = Qual::kIn, s.flags = kSymParam, s.line = name.line;
        sh.syms.push(s), params.push(static_cast<uint32_t>(sh.syms.size() - 1));
    }
    if (is(T::kVoid) && la(1).kind == T::kRParen) advance();
    while (!is(T::kRParen) && !dead) {
        Quals q;
        Token qt = cur();
        if (accept(T::kPrecise)) q.precise = true, sh.flags |= kShPrecise;
        for (;; advance()) {
            const uint8_t prec = any_order() ? prec_qual(cur().kind) : 0;
            if (is(T::kConst)) {
                if (q.konst || (q.q != Qual::kNone && !any_order())) break;
                q.konst = true;
            } else if (is(T::kIn) || is(T::kOut) || is(T::kInout)) {
                if (q.q != Qual::kNone) break;
                qt = cur(), q.q = is(T::kIn) ? Qual::kIn : is(T::kOut) ? Qual::kOut : Qual::kInout;
            } else if (prec && !q.prec) {
                q.prec = prec;
            } else if (relaxed() && is(T::kPrecise) && !q.precise) {
                q.precise = true, sh.flags |= kShPrecise;
            } else if (const uint8_t m = mem_qual(cur().kind)) {
                q.mem |= m;
            } else {
                break;
            }
        }
        if (q.q == Qual::kNone) q.q = Qual::kIn;
        if (q.konst && q.q != Qual::kIn) error(qt, "const parameters must be 'in'");
        uint8_t prec = 0;
        const Token tt = cur();
        Type t = parse_type(prec);
        if (t.err()) break;
        if (t.base == Base::kVoid) error(tt, "parameters cannot be void");
        Token pn = cur();
        uint32_t pname = kNone;
        if (is(T::kIdent)) pname = cur().val, advance();
        t = array_suffix(t);
        if (t.unsized()) error(tt, "array parameters must be sized");
        // GLSL 1.10 section 5.8: arrays are not l-values
        if (t.arr() && q.q != Qual::kIn && !sh.es && sh.version < 120) error(qt, "arrays cannot be out or inout parameters before GLSL 1.20");
        if (has_sampler(sh, t) && q.q != Qual::kIn) error(qt, "sampler, image and atomic counter parameters must be 'in'");
        if (q.mem && t.base != Base::kImage) error(qt, "memory qualifiers only apply to images");
        check_prec(t, prec ? prec : q.prec, tt);
        Symbol s;
        s.name = pname != kNone ? pname : sh.names.intern("", 0);
        s.type = t, s.qual = q.q, s.flags = kSymParam, s.line = pn.line, s.mem = q.mem;
        if (q.konst) s.flags |= kSymReadOnly;
        sh.syms.push(s);
        const uint32_t sid = static_cast<uint32_t>(sh.syms.size() - 1);
        params.push(sid);
        if (pname != kNone) {
            if (lookup_local(pname)) error(pn, "duplicate parameter name");
            declare(pname, kEntVar, sid);
        }
        if (!accept(T::kComma)) break;
    }
    if (!expect(T::kRParen, "expected ')' after parameters")) {
        pop_scope();
        return;
    }
    // GLSL ES 1.00 section 8: user code may overload built-in functions but not redefine them
    if (sh.es && !builtin && params.size() <= sizeof(BuiltinMatch::params) / sizeof(Type)) {
        Type pt[sizeof(BuiltinMatch::params) / sizeof(Type)];
        for (size_t i = 0; i < params.size(); ++i) pt[i] = sh.syms[params[i]].type;
        BuiltinMatch bm;
        const char* msg = nullptr;
        if (resolve_builtin(sh, sh.names.str(name.val), pt, static_cast<uint32_t>(params.size()), false, ext.data(), bm, &msg) == 1)
            error(name, "built-in functions cannot be redefined in GLSL ES");
    }
    // Match an earlier declaration with the same parameter types
    uint32_t fid = kNone;
    for (uint32_t f = 0; f < sh.fns.size(); ++f) {
        const Function& fn = sh.fns[f];
        if (fn.name != link_name) continue;
        bool same = fn.nparams == params.size();
        for (uint32_t i = 0; i < fn.nparams && same; ++i) same = sh.syms[sh.lists[fn.params + i]].type == sh.syms[params[i]].type;
        if (!same && type) error(name, "subroutine type redeclared with different parameters");
        if (!same) continue;
        fid = f;
        if (fn.ret != ret) error(name, "function redeclared with a different return type");
        else if (fn.ret_prec != eff_prec(ret, prec)) error(name, "function redeclared with a different return precision");
        // Parameter qualifiers including const must match the prototype (GLSL 1.10 section 6.1)
        for (uint32_t i = 0; i < fn.nparams; ++i) {
            const Symbol& a = sh.syms[sh.lists[fn.params + i]];
            const Symbol& b = sh.syms[params[i]];
            if (a.qual != b.qual || (a.flags & kSymReadOnly) != (b.flags & kSymReadOnly)) {
                error(name, "function redeclared with different parameter qualifiers");
                break;
            }
        }
        break;
    }
    const bool body = is(T::kLBrace);
    nm = sh.names.str(name.val); // new names may have moved it
    // GLSL ES 1.00 section 4.2.7: one prototype and one definition at most
    if (sh.es && !builtin && !body && fid != kNone && !(sh.fns[fid].flags & kFnDefined)) error(name, "function prototype repeated");
    if (fid == kNone) {
        Function fn;
        fn.name = link_name, fn.ret = ret, fn.ret_prec = eff_prec(ret, prec), fn.line = name.line, fn.flags = type ? kFnSubType : 0;
        fn.params = list(params), fn.nparams = static_cast<uint32_t>(params.size());
        sh.fns.push(fn);
        fid = static_cast<uint32_t>(sh.fns.size() - 1);
    }
    sh.fns[fid].flags |= kFnVisible;
    if (str_eq(nm, "main") && !builtin) {
        if (ret.base != Base::kVoid || ret.arr() || !params.empty()) error(name, "main() must be 'void main()'");
        sh.main = fid;
    }
    if (!body || type || cur_fn != kNone) {
        if (body && !type) error(name, "function definitions are not allowed inside functions");
        if (sub && !type) error(name, "only the definition of a function may name its subroutine types");
        expect(T::kSemi, type ? "expected ';' after a subroutine type" : "expected ';' or function body");
        pop_scope();
        if (type && !lookup(name.val)) declare(name.val, kEntSubType, fid);
        return;
    }
    if (sh.fns[fid].flags & kFnDefined) {
        Str m;
        m << "redefinition of function '" << nm << "'";
        error(name, m.c_str());
    }
    for (uint32_t sid : params)
        if (sh.syms[sid].name == sh.names.intern("", 0)) error(name, "function definition parameters must be named");
    sh.fns[fid].params = list(params);
    sh.fns[fid].flags |= kFnDefined;
    if (sub) sh.fns[fid].sub = sub->sub_types, sh.fns[fid].nsub = sub->nsub, sh.fns[fid].index = sub->index, check_subroutine(fid, name);
    const uint32_t saved = cur_fn;
    cur_fn = fid, saw_return = false;
    const uint32_t b = compound(false);
    cur_fn = saved;
    if (ret.base != Base::kVoid && !saw_return && !builtin) {
        Str m;
        m << "function '" << nm << "' has a non-void return type but no return statement";
        error(name, m.c_str());
    }
    sh.fns[fid].body = b;
    pop_scope();
}

// Global declaration or function
void Parser::external() {
    const Token at = cur();
    if (is(T::kSemi)) {
        advance();
        return;
    }
    if (is(T::kPrecision)) {
        precision_stmt();
        return;
    }
    if (is(T::kInvariant) && la(1).kind == T::kIdent) {
        invariant_stmt();
        return;
    }
    if (is(T::kPrecise) && la(1).kind == T::kIdent && !type_start(1)) return precise_stmt();
    Quals q;
    if (!parse_quals(q)) {
        while (!is(T::kSemi) && !is(T::kEof)) advance();
        advance();
        return;
    }
    if (q.sub) return subroutine(q, at);
    if (q.io && (sh.v150() || builtin) && (!sh.es3 || sh.es3 >= 320) && is(T::kIdent) && la(1).kind == T::kLBrace) {
        if (q.q == Qual::kVarying || vertex_qual(q.q) || patch_qual(q.q)) return io_block(q);
        error(at, q.q == Qual::kAttribute ? "vertex shader inputs cannot be interface blocks" : "fragment shader outputs cannot be interface blocks");
    }
    const bool buf = q.q == Qual::kBuffer;
    if ((q.q == Qual::kUniform && ext[kExtUbo]) || buf) {
        if (is(T::kIdent) && la(1).kind == T::kLBrace) {
            uniform_block(q);
            return;
        }
        if ((q.packing != Packing::kNone || q.major) && is(T::kSemi)) {
            advance();
            if (q.binding != kNone || q.offset != kNone || q.align != kNone || q.mem) error(at, "only packing and matrix layouts can be set for all blocks");
            if (q.packing != Packing::kNone) def_packing[buf] = q.packing;
            if (q.major) def_major[buf] = q.major;
            return;
        }
        if (buf) {
            error(at, "buffer variables must be members of a shader storage block");
            while (!is(T::kSemi) && !is(T::kEof)) advance();
            advance();
            return;
        }
    }
    if (q.layout && is(T::kSemi)) {
        advance();
        if (q.q == Qual::kUniform && ext[kExtCounters] && (q.binding != kNone || q.offset != kNone)) return; // names no type to apply to
        return stage_layout(q);
    }
    if (q.packing != Packing::kNone || q.major) error(at, "block layout qualifiers require a uniform block");
    uint8_t prec = 0;
    const Type t = parse_type(prec);
    if ((q.offset != kNone && t.base != Base::kAtomic) || q.align != kNone) error(at, "layout(offset) and layout(align) require a block");
    if (dead || t.err()) {
        if (!dead) {
            while (!is(T::kSemi) && !is(T::kEof)) advance();
            advance();
        }
        return;
    }
    if (is(T::kIdent) && la(1).kind == T::kLParen) {
        if (q.q != Qual::kNone || q.invariant || q.precise || q.aux() || q.interp) error(at, "qualifiers are not allowed on functions");
        const Token name = cur();
        advance();
        check_prec(t, prec, at);
        function(t, name, nullptr, prec);
        return;
    }
    declaration(q, t, prec, at);
}

bool Parser::stmt_is_decl() const {
    switch (cur().kind) {
    case T::kConst: case T::kAttribute: case T::kUniform: case T::kVarying: case T::kInvariant: case T::kCentroid:
    case T::kStruct: case T::kLowp: case T::kMediump: case T::kHighp:
    case T::kFlat: case T::kSmooth: case T::kNoPerspective: case T::kIn: case T::kOut: case T::kInout:
    case T::kBuffer: case T::kShared: case T::kCoherent: case T::kVolatile: case T::kRestrict: case T::kReadOnly: case T::kWriteOnly: case T::kPatch:
    case T::kSample: case T::kPrecise:
        return true;
    case T::kTypeName:
    case T::kIdent: {
        if (!type_start()) return false;
        size_t k = 1;
        while (la(k).kind == T::kLBracket) { // one group per dimension
            int depth = 0;
            for (;; ++k) {
                const T kk = la(k).kind;
                if (kk == T::kEof) return false;
                if (kk == T::kLBracket) ++depth;
                if (kk == T::kRBracket && --depth == 0) break;
            }
            ++k;
        }
        return la(k).kind == T::kIdent;
    }
    default: return false;
    }
}

uint32_t Parser::simple_or_decl() {
    const Token at = cur();
    if (is(T::kPrecise) && la(1).kind == T::kIdent && !type_start(1)) return precise_stmt(), kNone;
    if (stmt_is_decl()) {
        Quals q;
        if (!parse_quals(q)) {
            while (!is(T::kSemi) && !is(T::kRBrace) && !is(T::kEof)) advance();
            return kNone;
        }
        if (q.q != Qual::kNone && q.q != Qual::kConst) {
            error(at, "storage qualifier not allowed for local variables");
            q.q = Qual::kNone;
        }
        uint8_t prec = 0;
        const Type t = parse_type(prec);
        if (t.err()) return kNone;
        // GLSL 1.10 accepts function prototypes in function bodies; GLSL 1.20 section 6.1 moves them to global scope
        if (is(T::kIdent) && la(1).kind == T::kLParen) {
            if (sh.es || sh.version >= 120) error(at, "function prototypes are only allowed at global scope");
            const Token name = cur();
            advance();
            function(t, name, nullptr, prec);
            return kNone;
        }
        return declaration(q, t, prec, at);
    }
    const uint32_t e = expr();
    expect(T::kSemi, "expected ';' after expression");
    return node(NK::kExpr, mk(Base::kVoid), at, e);
}

// Loop / if condition: expression or "type name = initializer"
uint32_t Parser::condition() {
    const Token at = cur();
    if (type_start() && !(la(1).kind == T::kLParen) && !(la(1).kind == T::kLBracket)) {
        uint8_t prec = 0;
        const Type t = parse_type(prec, false);
        const Token nm = cur();
        if (!expect(T::kIdent, "expected identifier in condition declaration")) return err_node(at);
        if (!is(T::kAssign)) {
            syntax("expected '=' in condition declaration");
            return err_node(at);
        }
        Quals q;
        const uint32_t d = declarator(q, t, nm, true);
        if (d == kNone) return err_node(at);
        if (t != mk(Base::kBool)) error(nm, "condition must be a boolean scalar");
        return d;
    }
    const uint32_t e = expr();
    if (!erroneous(e) && ty(e) != mk(Base::kBool)) type_error(e, "condition must be a boolean scalar, found", ty(e));
    return e;
}

uint32_t Parser::compound(bool new_scope) {
    const Token at = cur();
    if (!expect(T::kLBrace, "expected '{'")) return kNone;
    if (new_scope) push_scope();
    Vec<uint32_t> stmts;
    while (!is(T::kRBrace) && !is(T::kEof) && !dead) {
        const uint32_t s = statement();
        if (s != kNone) stmts.push(s);
    }
    expect(T::kRBrace, "expected '}'");
    if (new_scope) pop_scope();
    return node(NK::kBlock, mk(Base::kVoid), at, kNone, list(stmts), static_cast<uint32_t>(stmts.size()));
}

// switch (init) { labels and statements } (GLSL 1.30 section 6.2); labels nested in other statements are errors
uint32_t Parser::switch_stmt() {
    const Token at = cur();
    advance();
    if (!expect(T::kLParen, "expected '(' after 'switch'")) return kNone;
    uint32_t sel = expr();
    if (!erroneous(sel) && (!ty(sel).integer() || !ty(sel).scalar()))
        type_error(sel, "switch expression must be an integer scalar, found", ty(sel));
    expect(T::kRParen, "expected ')'");
    if (!expect(T::kLBrace, "expected '{' after the switch expression")) return kNone;
    push_scope();
    ++switches;
    Vec<uint32_t> items, labels;
    bool dflt = false, label_last = false;
    while (!is(T::kRBrace) && !is(T::kEof) && !dead) {
        const Token lt = cur();
        if (accept(T::kCase)) {
            uint32_t v = conditional();
            expect(T::kColon, "expected ':' after case label");
            if (dead) break;
            label_last = true;
            if (erroneous(v) || erroneous(sel)) continue;
            if (can_conv(ty(v), ty(sel))) v = conv(v, ty(sel));
            else if (ty(v).integer() && can_conv(ty(sel), ty(v))) sel = conv(sel, ty(v));
            if (!is_const(v) || ty(v) != ty(sel)) {
                error(lt, "case label must be a constant expression of the type of the switch expression");
                continue;
            }
            for (uint32_t l : labels)
                if (cval(l) == cval(v)) error(lt, "duplicate case label");
            labels.push(v);
            items.push(node(NK::kCase, mk(Base::kVoid), lt, v));
        } else if (accept(T::kDefault)) {
            expect(T::kColon, "expected ':' after 'default'");
            if (dflt) error(lt, "more than one default label");
            dflt = label_last = true;
            items.push(node(NK::kCase, mk(Base::kVoid), lt));
        } else {
            if (items.empty() && !label_last) error(lt, "statement before the first label of a switch");
            const uint32_t s = statement();
            label_last = false;
            if (s != kNone) items.push(s);
        }
    }
    if (label_last) error(cur(), "label without a statement at the end of a switch");
    expect(T::kRBrace, "expected '}'");
    --switches;
    pop_scope();
    return node(NK::kSwitch, mk(Base::kVoid), at, sel, list(items), static_cast<uint32_t>(items.size()));
}

uint32_t Parser::statement(bool new_scope) {
    DepthGuard dg(*this);
    if (!dg.ok) return kNone;
    const Token at = cur();
    switch (at.kind) {
    case T::kLBrace: return compound(new_scope);
    case T::kSemi: advance(); return kNone;
    case T::kPragma:
        error(at, "#pragma debug and optimize can only be used outside function definitions");
        advance();
        return kNone;
    case T::kPrecision: precision_stmt(); return kNone;
    case T::kIf: {
        advance();
        if (!expect(T::kLParen, "expected '(' after 'if'")) return kNone;
        const uint32_t c = expr();
        if (!erroneous(c) && ty(c) != mk(Base::kBool)) type_error(c, "if condition must be a boolean scalar, found", ty(c));
        expect(T::kRParen, "expected ')'");
        ++ifs;
        push_scope();
        const uint32_t th = statement(false);
        pop_scope();
        uint32_t el = kNone;
        if (accept(T::kElse)) {
            push_scope();
            el = statement(false);
            pop_scope();
        }
        --ifs;
        return node(NK::kIf, mk(Base::kVoid), at, c, th, el);
    }
    case T::kWhile: {
        advance();
        if (!expect(T::kLParen, "expected '(' after 'while'")) return kNone;
        push_scope();
        const uint32_t c = condition();
        expect(T::kRParen, "expected ')'");
        ++loops;
        const uint32_t body = statement(false);
        --loops;
        pop_scope();
        return node(NK::kFor, mk(Base::kVoid), at, kNone, c, kNone, body);
    }
    case T::kDo: {
        advance();
        ++loops;
        push_scope();
        const uint32_t body = statement(false);
        pop_scope();
        --loops;
        if (!expect(T::kWhile, "expected 'while' after do body") || !expect(T::kLParen, "expected '('")) return kNone;
        const uint32_t c = expr();
        if (!erroneous(c) && ty(c) != mk(Base::kBool)) type_error(c, "loop condition must be a boolean scalar, found", ty(c));
        expect(T::kRParen, "expected ')'");
        expect(T::kSemi, "expected ';' after do-while");
        return node(NK::kDo, mk(Base::kVoid), at, body, c);
    }
    case T::kFor: {
        advance();
        if (!expect(T::kLParen, "expected '(' after 'for'")) return kNone;
        push_scope();
        uint32_t init = kNone, c = kNone, step = kNone;
        if (!accept(T::kSemi)) init = simple_or_decl();
        if (!is(T::kSemi)) c = condition();
        expect(T::kSemi, "expected ';' in for statement");
        if (!is(T::kRParen)) step = expr();
        expect(T::kRParen, "expected ')' after for statement header");
        ++loops;
        const uint32_t body = is(T::kLBrace) ? compound(false) : statement(false);
        --loops;
        pop_scope();
        return node(NK::kFor, mk(Base::kVoid), at, init, c, step, body);
    }
    case T::kBreak:
    case T::kContinue:
        advance();
        if (!loops && (at.kind == T::kContinue || !switches))
            error(at, at.kind == T::kBreak ? "'break' outside of a loop or switch" : "'continue' outside of a loop");
        expect(T::kSemi, "expected ';'");
        return node(at.kind == T::kBreak ? NK::kBreak : NK::kCont, mk(Base::kVoid), at);
    case T::kDiscard:
        advance();
        if (sh.stage != Stage::kFragment) error(at, "'discard' is only allowed in fragment shaders");
        sh.flags |= kShDiscard;
        expect(T::kSemi, "expected ';'");
        return node(NK::kDiscard, mk(Base::kVoid), at);
    case T::kReturn: {
        advance();
        uint32_t v = kNone;
        const Type rt = cur_fn != kNone ? sh.fns[cur_fn].ret : mk(Base::kVoid);
        if (!is(T::kSemi)) {
            v = expr();
            if (!erroneous(v)) {
                if (rt.base == Base::kVoid) error(at, "void function cannot return a value");
                else {
                    // Implicit conversions apply to return values from GLSL 4.20 on
                    if (relaxed() && can_conv(ty(v), rt)) v = conv(v, rt);
                    if (ty(v) != rt) type_error(v, "return type", ty(v), " does not match function return type ", &rt);
                }
            }
        } else if (rt.base != Base::kVoid) {
            error(at, "non-void function must return a value");
        }
        expect(T::kSemi, "expected ';' after return");
        saw_return = true;
        return node(NK::kReturn, mk(Base::kVoid), at, v);
    }
    case T::kSwitch: return switch_stmt();
    case T::kCase:
    case T::kDefault: syntax("label outside of the statement list of a switch"); return kNone;
    case T::kReserved:
        syntax("reserved keyword");
        return kNone;
    default: break;
    }
    return simple_or_decl();
}

void Parser::run(bool prelude) {
    builtin = prelude;
    p = start;
    dead = false;
    const uint32_t first = static_cast<uint32_t>(sh.nodes.size());
    while (!is(T::kEof) && !dead) {
        if (accept(T::kPragma)) continue;
        if (is(T::kReserved)) {
            syntax("reserved keyword");
            break;
        }
        external();
    }
    if (!prelude && ext[kExtSsbo]) check_reads(first);
}

// Calls to a prototype no unit defines bind to the one definition reachable by implicit conversions
// of its parameters (GLSL 1.20 section 6.1, link-time resolution across compilation units)
void Parser::resolve_prototypes() {
    const uint32_t nf = static_cast<uint32_t>(sh.fns.size());
    Vec<uint32_t> to;
    to.resize(nf);
    bool any = false;
    for (uint32_t f = 0; f < nf; ++f) {
        to[f] = kNone;
        const Function& a = sh.fns[f];
        if (a.body != kNone || !allow_conv()) continue;
        Vec<uint32_t> found;
        for (uint32_t g = 0; g < nf; ++g) {
            const Function& b = sh.fns[g];
            if (b.body == kNone || b.name != a.name || b.nparams != a.nparams || b.ret != a.ret) continue;
            bool ok = true;
            for (uint32_t i = 0; i < a.nparams && ok; ++i) {
                const Symbol& pa = sh.syms[sh.lists[a.params + i]];
                const Symbol& pb = sh.syms[sh.lists[b.params + i]];
                ok = pa.qual == pb.qual && (pa.type == pb.type || (pa.qual == Qual::kIn && can_conv(pa.type, pb.type)) ||
                                            (pa.qual == Qual::kOut && can_conv(pb.type, pa.type)));
            }
            if (ok) found.push(g);
        }
        auto better = [&](uint32_t g, uint32_t h, uint32_t i) { return arg_better(sh.syms[sh.lists[a.params + i]].type, g, h, i); };
        if (const uint32_t g = best_of(found, a.nparams, better); g != kNone) to[f] = g, any = true;
    }
    if (!any) return;
    for (uint32_t i = 0, nn = static_cast<uint32_t>(sh.nodes.size()); i < nn; ++i) {
        if (sh.nodes[i].kind != NK::kCall || to[sh.nodes[i].a] == kNone) continue;
        const uint32_t g = to[sh.nodes[i].a];
        sh.nodes[i].a = g;
        for (uint32_t k = 0; k < sh.nodes[i].c; ++k) {
            const Symbol& pb = sh.syms[sh.lists[sh.fns[g].params + k]];
            const uint32_t li = sh.nodes[i].b + k;
            // out parameters convert on write-back in lowering
            if (pb.qual == Qual::kIn) {
                const uint32_t c = conv(sh.lists[li], pb.type);
                sh.lists[li] = c;
            }
        }
    }
    for (Edge& e : sh.edges)
        if (to[e.to] != kNone) e.to = to[e.to];
}

// Recursion detection and transitive global-write flags
void Parser::finish() {
    subroutine_bodies();
    resolve_prototypes();
    const uint32_t nf = static_cast<uint32_t>(sh.fns.size());
    Vec<uint8_t> state;
    state.resize(nf);
    Vec<uint32_t> stack, iter;
    for (uint32_t root = 0; root < nf; ++root) {
        if (state[root]) continue;
        stack.push(root), iter.push(0), state[root] = 1;
        while (!stack.empty()) {
            const uint32_t f = stack.back();
            uint32_t& it = iter.back();
            bool pushed = false;
            while (it < sh.edges.size()) {
                const Edge e = sh.edges[it++];
                if (e.from != f) continue;
                if (state[e.to] == 1) {
                    Str m;
                    m << "recursive call to function '" << sh.names.str(sh.fns[e.to].name) << "'";
                    error_at(0, sh.fns[e.to].line, 1, m.c_str());
                    continue;
                }
                if (!state[e.to]) {
                    state[e.to] = 1;
                    stack.push(e.to), iter.push(0);
                    pushed = true;
                    break;
                }
            }
            if (pushed) continue;
            state[f] = 2;
            stack.pop(), iter.pop();
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (const Edge& e : sh.edges)
            if ((sh.fns[e.to].flags & kFnWritesGlobals) && !(sh.fns[e.from].flags & kFnWritesGlobals))
                sh.fns[e.from].flags |= kFnWritesGlobals, changed = true;
    }
}

// Preprocesses the n units into out: tokens of each unit from starts[u], the extensions all of them enable; false after an
// error, which is in the log
static bool preprocess_all(Stage stage, const char* const* src, const size_t* len, uint32_t n, const Options& opt, Shader& out,
                           Vec<Token>& toks, Vec<size_t>& starts, Vec<uint32_t>& ext) {
    out.stage = stage, out.opt = opt, out.es = opt.es;
    // Each unit is preprocessed on its own; the token streams follow each other, every one ending in EOF
    Vec<uint32_t> uext;
    uint16_t version = 0;
    bool ok = true;
    bool compat = false;
    uint32_t es = 0; // version of GLSL ES, 0 for desktop GLSL
    for (uint32_t u = 0; u < n && ok; ++u) {
        out.version = opt.es ? 100 : 110, out.es = opt.es, out.es3 = 0;
        out.opt.compat = opt.compat;
        Vec<Token> ut;
        ok = preprocess(out, src[u], len[u], ut, uext, toks) && starts.push(toks.size()) && toks.append(ut.data(), ut.size());
        if (!ok) break;
        const uint32_t lang = out.es ? 100 : out.es3;
        if (u && lang != es) {
            log_str(out.log, "error: shaders of GLSL ES are only linked with shaders of the same version\n");
            return false;
        }
        es = lang;
        if (ext.empty()) ext.copy_from(uext);
        for (size_t i = 0; i < ext.size() && i < uext.size(); ++i) ext[i] = uext[i] > ext[i] ? uext[i] : ext[i];
        version = out.version > version ? out.version : version;
        compat |= out.opt.compat;
    }
    out.opt.compat = compat;
    if (!ok || !n) {
        log_str(out.log, "");
        return false;
    }
    out.version = version;
    // GLSL ES has geometry and tessellation shaders from 3.20 on
    if ((stage == Stage::kGeometry || stage == Stage::kTessCtrl || stage == Stage::kTessEval) && (out.es || (out.es3 && out.es3 < 320))) {
        log_str(out.log, "error: geometry and tessellation shaders require GLSL ES 3.20\n");
        return false;
    }
    // GL_ARB_tessellation_shader enables the stages in any version (its GLSL 1.50 requirement is on implementations)
    if ((stage == Stage::kTessCtrl || stage == Stage::kTessEval) && !ext[kExtTess]) {
        log_str(out.log, "error: tessellation shaders require GLSL 4.00 or '#extension GL_ARB_tessellation_shader'\n");
        return false;
    }
    return true;
}

namespace {

// ---- Built-in declarations, parsed once per key and copied into each compile ----
// The key is what prelude_text() and the parser of the declarations read: stage, version, profile, Options and the enabled
// extensions. The user's source reaches neither: it is preprocessed again into the copy, so its names follow the built-in ones.

// The state the declarations leave: the vectors (dst, src) pairwise, then the plain fields
constexpr uint32_t kStateVecs = 17;
template <class D, class S, class F> void state_vecs(D& d, Vec<Ent>& de, Vec<uint32_t>& dm, const S& s, const Vec<Ent>& se, const Vec<uint32_t>& sm, F&& f) {
    f(d.names.pool, s.names.pool), f(d.names.off, s.names.off), f(d.names.hash, s.names.hash);
    f(d.structs, s.structs), f(d.members, s.members), f(d.syms, s.syms), f(d.nodes, s.nodes), f(d.fns, s.fns), f(d.edges, s.edges);
    f(d.blocks, s.blocks), f(d.io_blocks, s.io_blocks), f(d.lists, s.lists), f(d.consts, s.consts), f(d.globals, s.globals), f(d.inits, s.inits);
    f(de, se), f(dm, sm);
}
void state_fields(const Shader& s, Shader& d) {
    d.flags = s.flags, d.main = s.main, d.gs_has_in = s.gs_has_in, d.gs_has_out = s.gs_has_out, d.gs_in = s.gs_in, d.gs_out = s.gs_out;
    d.gs_max_vertices = s.gs_max_vertices, d.gs_invocations = s.gs_invocations, d.blend_support = s.blend_support;
    d.patch_vertices = s.patch_vertices, d.tess_set = s.tess_set, d.domain = s.domain, d.spacing = s.spacing, d.ccw = s.ccw, d.point_mode = s.point_mode;
    for (uint32_t i = 0; i < 3; ++i) d.local_size[i] = s.local_size[i];
    for (uint32_t i = 0; i < kMaxCaptureBuffers; ++i) d.xfb_stride[i] = s.xfb_stride[i];
    for (uint32_t i = 0; i < 2; ++i) d.per_vertex[i] = s.per_vertex[i], d.per_vertex_bare[i] = s.per_vertex_bare[i];
    d.prelude_syms = s.prelude_syms;
}
// Fields of an aggregate, array elements one by one: a field added to Shader has to be placed above or among the key fields
struct AnyField {
    template <class T> operator T() const;
};
template <class T, class... A> consteval uint32_t field_count(A... a) {
    if constexpr (requires { T{a..., AnyField{}}; }) return field_count<T>(a..., AnyField{});
    else return sizeof...(A);
}
// ir, uni_vec4s, sbuf_size, image_size, tex_samples and xfb are set only by compile_spirv(), so the copy keeps their defaults
static_assert(field_count<Shader>() == 54, "Shader changed: copy the new field in state_vecs() or state_fields(), or key on it");

struct Prelude {
    Stage stage = Stage::kVertex;
    bool es = false;
    uint16_t version = 0, es3 = 0;
    Options opt;
    Vec<uint32_t> ext;
    Shader sh;
    Vec<Ent> ents;
    Vec<uint32_t> marks;
    uint32_t used = 0; // stamp of the last copy
    size_t bytes = 0;
};

// More keys than this only come from contexts with many different Options; the one copied longest ago goes
constexpr uint32_t kMaxPreludes = 32;
constinit Forever<Vec<Prelude*>> prelude_cache;
constinit Vec<Prelude*>& preludes = prelude_cache.v;
constinit usr::Lock prelude_lock;
constinit uint32_t prelude_clock = 0, prelude_hits = 0, prelude_misses = 0;

Prelude* prelude_find(const Shader& k, const Vec<uint32_t>& ext) {
    for (Prelude* p : preludes) {
        bool same = p->stage == k.stage && p->es == k.es && p->version == k.version && p->es3 == k.es3 && p->opt == k.opt && p->ext.size() == ext.size();
        for (size_t i = 0; same && i < ext.size(); ++i) same = p->ext[i] == ext[i];
        if (same) return p;
    }
    return nullptr;
}

void prelude_free(Prelude* p) {
    p->~Prelude();
    usr::free(p);
}

// Copies the state of k's key into d, ents and marks; false without one. d is reserved first in the session, then filled
// under the lock without allocating.
bool prelude_get(const Shader& k, const Vec<uint32_t>& ext, Shader& d, Vec<Ent>& ents, Vec<uint32_t>& marks) {
    size_t sizes[kStateVecs];
    bool found = false;
    usr::Session::outside([&] {
        usr::Guard g(prelude_lock);
        const Prelude* p = prelude_find(k, ext);
        if (!p) return void(++prelude_misses);
        uint32_t i = 0;
        state_vecs(d, ents, marks, p->sh, p->ents, p->marks, [&](auto&, const auto& s) { sizes[i++] = s.size(); });
        found = true;
    });
    if (!found) return false;
    uint32_t i = 0;
    state_vecs(d, ents, marks, d, ents, marks, [&](auto& x, const auto&) { x.reserve(sizes[i++]); });
    bool copied = false;
    usr::Session::outside([&] {
        usr::Guard g(prelude_lock);
        Prelude* p = prelude_find(k, ext);
        if (!p) return;
        uint32_t j = 0;
        bool fits = true;
        state_vecs(d, ents, marks, p->sh, p->ents, p->marks, [&](auto&, const auto& s) { fits &= s.size() == sizes[j++]; });
        if (!fits) return;
        state_vecs(d, ents, marks, p->sh, p->ents, p->marks, [](auto& x, const auto& s) { x.copy_from(s); });
        state_fields(p->sh, d);
        p->used = ++prelude_clock, ++prelude_hits, copied = true;
    });
    return copied;
}

// Publishes the state s, e, m of k's key; without memory for all of it the compile gives up
void prelude_put(const Shader& k, const Vec<uint32_t>& ext, const Shader& s, const Vec<Ent>& e, const Vec<uint32_t>& m) {
    bool oom = false;
    usr::Session::outside([&] {
        Prelude* p = static_cast<Prelude*>(usr::malloc(sizeof(Prelude)));
        if (!p) return void(oom = true);
        new (p) Prelude;
        p->stage = k.stage, p->es = k.es, p->version = k.version, p->es3 = k.es3, p->opt = k.opt;
        bool ok = p->ext.copy_from(ext);
        state_vecs(p->sh, p->ents, p->marks, s, e, m, [&](auto& x, const auto& y) {
            ok &= x.copy_from(y);
            p->bytes += y.size() * sizeof(y[0]);
        });
        state_fields(s, p->sh);
        usr::Guard g(prelude_lock);
        if (!ok || prelude_find(k, ext) || (preludes.size() < kMaxPreludes && !preludes.reserve(preludes.size() + 1))) {
            oom = !ok || !prelude_find(k, ext);
            return prelude_free(p);
        }
        if (preludes.size() >= kMaxPreludes) {
            uint32_t old = 0;
            for (uint32_t i = 1; i < preludes.size(); ++i)
                if (preludes[i]->used < preludes[old]->used) old = i;
            prelude_free(preludes[old]);
            preludes[old] = preludes.back(), preludes.pop();
        }
        p->used = ++prelude_clock;
        preludes.push(p);
    });
    if (oom) usr::Session::give_up();
}

} // namespace

PreludeStats prelude_stats() {
    PreludeStats st;
    usr::Session::outside([&] {
        usr::Guard g(prelude_lock);
        st.count = static_cast<uint32_t>(preludes.size()), st.hits = prelude_hits, st.misses = prelude_misses;
        for (const Prelude* p : preludes) st.bytes += p->bytes;
    });
    pp_stats(st.pp_count, st.pp_bytes);
    return st;
}

static bool compile_all(Stage stage, const char* const* src, const size_t* len, uint32_t n, const Options& opt, Shader& out) {
    Vec<Token> toks;
    Vec<size_t> starts;
    Vec<uint32_t> ext;
    Vec<Ent> ents;
    Vec<uint32_t> marks;
    Vec<char> pre_log; // of declarations parsed here that warned: after the user's preprocessor messages, not cached
    {
        Shader k; // the key: what preprocessing finds
        if (!preprocess_all(stage, src, len, n, opt, k, toks, starts, ext)) return out = static_cast<Shader&&>(k), false;
        if (!prelude_get(k, ext, out, ents, marks)) {
            Shader pre;
            pre.stage = stage, pre.opt = k.opt, pre.es = k.es, pre.version = k.version, pre.es3 = k.es3;
            Str text;
            prelude_text(pre, ext.size() > kExtGpuShader4 && ext[kExtGpuShader4], text);
            Vec<Token> ptoks;
            if (!tokenize_plain(pre, text.v.data(), text.v.size(), ptoks)) {
                out = static_cast<Shader&&>(k);
                if (!pre.log.empty()) log_str(out.log, pre.log.data());
                log_str(out.log, "internal error: built-in declarations failed to tokenize\n");
                return false;
            }
            Parser bp(pre, ptoks, ext);
            bp.push_scope();
            bp.precf.back() = 1;
            bp.run(true);
            if (bp.failed) {
                out = static_cast<Shader&&>(k);
                if (!pre.log.empty()) log_str(out.log, pre.log.data());
                log_str(out.log, "internal error: built-in declarations failed to parse\n");
                return false;
            }
            pre.prelude_syms = static_cast<uint32_t>(pre.syms.size());
            for (uint32_t i = 0; i < pre.prelude_syms; ++i) {
                Symbol& s = pre.syms[i];
                bool ro = false;
                uint32_t loc = kNone;
                s.bi = builtin_var(pre, pre.names.str(s.name), loc, ro);
                s.loc = loc;
                s.flags |= kSymBuiltin;
                if (ro && s.qual != Qual::kVertOut && s.qual != Qual::kPatchOut) s.flags |= kSymReadOnly;
            }
            state_vecs(out, ents, marks, pre, bp.ents, bp.marks, [](auto& x, const auto& y) { x.copy_from(y); });
            state_fields(pre, out);
            if (pre.log.empty()) prelude_put(k, ext, pre, bp.ents, bp.marks);
            else pre_log.copy_from(pre.log);
        }
        // What preprocessing set, and its tokens with the names of out: those of the declarations come first
        out.stage = k.stage, out.es = k.es, out.version = k.version, out.es3 = k.es3, out.opt = k.opt, out.flags |= k.flags;
        out.log.copy_from(k.log);
        Vec<uint32_t> to;
        to.resize(k.names.count());
        for (uint32_t& x : to) x = kNone;
        auto name = [&](uint32_t& id) {
            if (to[id] == kNone) {
                const char* s = k.names.str(id);
                size_t l = 0;
                while (s[l]) ++l;
                to[id] = out.names.intern(s, l);
            }
            id = to[id];
        };
        for (Token& tk : toks) {
            if (tk.text != kNone) name(tk.text);
            if (val_is_name(tk)) name(tk.val);
        }
    }
    if (!pre_log.empty()) log_str(out.log, pre_log.data());
    bool failed = false, coord_use = false, coord_decl = false, coord_ok = true, depth_ok = true;
    uint8_t coord = 0, depth = 0;
    bool depth_use = false;
    for (uint32_t u = 0; u < n; ++u) {
        for (Function& f : out.fns) f.flags &= static_cast<uint8_t>(~kFnVisible);
        Parser up(out, toks, ext);
        up.start = starts[u];
        up.unit_syms = static_cast<uint32_t>(out.syms.size()), up.unit_structs = static_cast<uint32_t>(out.structs.size());
        up.unit_blocks = static_cast<uint32_t>(out.blocks.size()), up.unit_io = static_cast<uint32_t>(out.io_blocks.size());
        up.ents.copy_from(ents);
        up.marks.copy_from(marks);
        up.precf.push(0);
        up.push_scope();
        up.precf.back() = !(out.es && stage == Stage::kFragment);
        if (out.es || out.es3) up.default_precisions();
        up.run(false);
        if (u + 1 == n) up.finish();
        failed |= up.failed;
        if (up.coord_decl) {
            coord_ok &= !coord_decl || coord == up.coord;
            coord_decl = true, coord = up.coord;
        } else {
            coord_use |= up.coord_used;
        }
        depth_ok &= !up.depth_decl || !depth || depth == up.depth_decl;
        if (up.depth_decl) depth = up.depth_decl;
        else depth_use |= up.depth_used;
    }
    if (!depth_ok || (depth && depth_use)) {
        log_str(out.log, "error: gl_FragDepth must be redeclared alike in all fragment shaders using it\n");
        failed = true;
    }
    if (!coord_ok || (coord_decl && coord_use)) {
        log_str(out.log, "error: gl_FragCoord must be redeclared alike in all fragment shaders using it\n");
        failed = true;
    }
    // Implicitly sized varyings and arrays in interface blocks get their size from the highest index before the
    // stages are matched
    for (Symbol& s : out.syms) {
        const uint32_t sd = sized_dim(out, s);
        if (s.bi != Bi::kNone || !(s.flags & kSymGlobal) || s.type.dims() <= sd || s.type.dim(sd) >= 0) continue;
        if (s.io_block == kNone && s.qual != Qual::kVarying && !patch_qual(s.qual)) continue;
        s.type = s.type.with_dim(sd, s.max_index >= 0 ? s.max_index + 1 : 1);
    }
    // The same holds for arrays of uniform and storage blocks, other than the last member of the latter
    for (const Block& b : out.blocks) {
        const Struct& st = out.structs[b.strct];
        for (uint32_t i = 0; i + b.storage < st.count; ++i) {
            Member& m = out.members[st.first + i];
            if (!m.type.unsized()) continue;
            if (m.dyn_index || (m.max_index < 0 && b.storage)) out.flags |= kShNoSize;
            else m.type = m.type.with_length(m.max_index < 0 ? 1 : m.max_index + 1); // 1 without an access
            if (!b.instance) out.syms[b.sym + i].type = m.type;
        }
    }
    for (int k = 0; k < 2; ++k)
        if (out.per_vertex[k] && out.per_vertex_bare[k]) {
            log_str(out.log, "error: gl_PerVertex redeclared by only some shaders of the stage using it\n");
            failed = true;
        }
    // GLSL ES 3.00 section 4.3.8.2: a single output may leave its location out
    uint32_t outs = 0, bare = 0;
    for (uint32_t i = out.prelude_syms; i < out.syms.size() && out.es3; ++i)
        if (out.syms[i].qual == Qual::kFragOut) ++outs, bare += out.syms[i].loc == kNone;
    if (outs > 1 && bare) {
        log_str(out.log, "error: several fragment shader outputs need a layout(location) each\n");
        failed = true;
    }
    out.flags |= (coord & 1 ? kShUpperLeft : 0u) | (coord & 2 ? kShPixelInteger : 0u);
    bool ok = !failed && !out.nodes.failed() && !out.syms.failed() && !out.consts.failed() && !out.lists.failed() &&
         !out.fns.failed() && !out.names.pool.failed();
    if (!ok && !failed) log_str(out.log, "error: out of memory\n");
    for (uint32_t g : out.globals) {
        const Symbol& s = out.syms[g];
        if (s.bi == Bi::kFragColor && (s.flags & kSymWritten)) out.flags |= kShFragColor;
        if (s.bi == Bi::kFragData && (s.flags & kSymWritten)) out.flags |= kShFragData;
        if (s.bi == Bi::kFragDepth && (s.flags & kSymWritten)) out.flags |= kShFragDepth;
        if (s.qual == Qual::kFragOut && (s.flags & kSymWritten)) out.flags |= kShFragOut;
    }
    for (uint32_t i = 0; i < out.prelude_syms; ++i) {
        const Symbol& s = out.syms[i];
        if (s.bi == Bi::kFragColor && (s.flags & kSymWritten)) out.flags |= kShFragColor;
        if (s.bi == Bi::kFragData && (s.flags & kSymWritten)) out.flags |= kShFragData;
        if (s.bi == Bi::kFragDepth && (s.flags & kSymWritten)) out.flags |= kShFragDepth;
    }
    if (ok && (out.flags & kShFragColor) && (out.flags & kShFragData)) {
        log_str(out.log, "error: gl_FragColor and gl_FragData cannot both be written\n");
        ok = false;
    }
    if (ok && (out.flags & kShFragOut) && (out.flags & (kShFragColor | kShFragData))) {
        log_str(out.log, "error: gl_FragColor and gl_FragData cannot be written next to user-defined outputs\n");
        ok = false;
    }
    log_str(out.log, "");
    return ok;
}

bool compile(Stage stage, const char* src, size_t len, const Options& opt, Shader& out) {
    return compile_units(stage, &src, &len, 1, opt, out);
}

bool compile_units(Stage stage, const char* const* src, const size_t* len, uint32_t n, const Options& opt, Shader& out) {
    return fill(out, [&](Shader& made) { return compile_all(stage, src, len, n, opt, made); });
}

} // namespace gpu::shader::glsl
