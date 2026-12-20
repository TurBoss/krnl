// GLSL parser: qualifiers, layouts, interface blocks, structs and type parsing
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/glsl/parse_internal.h"

namespace gpu::shader::glsl {

// ---- Types and declarations ----

bool Parser::type_start(size_t k) const {
    const Token& t = la(k);
    if (t.kind == T::kTypeName || t.kind == T::kVoid || t.kind == T::kStruct || t.kind == T::kLowp ||
        t.kind == T::kMediump || t.kind == T::kHighp)
        return true;
    if (t.kind != T::kIdent) return false;
    const Ent* e = lookup(t.val);
    return e && e->kind == kEntStruct;
}

bool Parser::qual_start() const {
    switch (cur().kind) {
    case T::kConst: case T::kAttribute: case T::kUniform: case T::kVarying: case T::kCentroid: case T::kInvariant:
    case T::kFlat: case T::kSmooth: case T::kNoPerspective: case T::kIn: case T::kOut: case T::kInout: case T::kLayout:
    case T::kBuffer: case T::kShared: case T::kPatch: case T::kSample: case T::kPrecise:
        return true;
    default: return mem_qual(cur().kind) != 0;
    }
}

// The formats of GLSL ES 3.10 section 4.4.7: rgba32f, rgba16f, r32f, rgba8, rgba8_snorm and the integer ones of the same sizes
static bool es3_format(uint16_t gl) {
    constexpr uint16_t kGl[] = {0x8814, 0x881A, 0x822E, 0x8058, 0x8F97, 0x8D82, 0x8D88, 0x8D8E, 0x8235, 0x8D70, 0x8D76, 0x8D7C, 0x8236};
    for (uint16_t f : kGl)
        if (f == gl) return true;
    return false;
}

// Layout qualifier names are not case sensitive, but in GLSL ES
static bool layout_name(const char* s, const char* name) {
    for (; *s && *name; ++s, ++name)
        if ((*s >= 'A' && *s <= 'Z' ? *s + 32 : *s) != *name) return false;
    return *s == *name;
}

// Primitive names of geometry shader layouts; bit 0 of use: in, bit 1: out
struct GsLayout {
    const char* name;
    GsPrim prim;
    uint8_t use;
};
// GLSL ES 3.20 section 4.4.2.3, in the order of the KHR_blend_equation_advanced equations
static constexpr const char* kBlendSupport[] = {"blend_support_multiply", "blend_support_screen", "blend_support_overlay", "blend_support_darken",
                                                "blend_support_lighten", "blend_support_colordodge", "blend_support_colorburn", "blend_support_hardlight",
                                                "blend_support_softlight", "blend_support_difference", "blend_support_exclusion", "blend_support_hsl_hue",
                                                "blend_support_hsl_saturation", "blend_support_hsl_color", "blend_support_hsl_luminosity"};
static constexpr GsLayout kGsLayouts[] = {
    {"points", GsPrim::kPoints, 3}, {"lines", GsPrim::kLines, 1}, {"lines_adjacency", GsPrim::kLinesAdj, 1},
    {"triangles", GsPrim::kTriangles, 1}, {"triangles_adjacency", GsPrim::kTrianglesAdj, 1},
    {"line_strip", GsPrim::kLines, 2}, {"triangle_strip", GsPrim::kTriangles, 2},
};

// Layouts of evaluation shader inputs; group: those of which one applies
struct TessLayout {
    const char* name;
    uint8_t group, value;
};
static constexpr TessLayout kTessLayouts[] = {
    {"triangles", kTessDomain, static_cast<uint8_t>(Domain::kTriangles)}, {"quads", kTessDomain, static_cast<uint8_t>(Domain::kQuads)},
    {"isolines", kTessDomain, static_cast<uint8_t>(Domain::kIsolines)}, {"equal_spacing", kTessSpacing, static_cast<uint8_t>(Spacing::kEqual)},
    {"fractional_odd_spacing", kTessSpacing, static_cast<uint8_t>(Spacing::kFractionalOdd)},
    {"fractional_even_spacing", kTessSpacing, static_cast<uint8_t>(Spacing::kFractionalEven)},
    {"cw", kTessWinding, 0}, {"ccw", kTessWinding, 1}, {"point_mode", 0, 0},
};

enum : uint8_t { kInUniform = 1, kInIo = 2 }; // layout qualifiers of a uniform or interface block member

// Layout qualifiers with a value, and the extensions that bring them
struct LayoutValue {
    const char* name;
    uint32_t Quals::*at;
    uint32_t ext[4];
    uint8_t member; // also for members of a block: kInUniform, kInIo
};
static constexpr LayoutValue kLayoutValues[] = {
    {"location", &Quals::loc, {kExtExplicitAttribLoc, kExtUniformLoc, kExtSeparate, kExtSeparate}, kInIo},
    {"index", &Quals::index, {kExtExplicitAttribLoc, kExtUniformLoc, kExtUniformLoc, kExtUniformLoc}, 0},
    {"binding", &Quals::binding, {kExt420Pack, kExtSsbo, kExtCounters, kExtImages}, 0},
    {"component", &Quals::component, {kExtEnhanced, kExtEnhanced, kExtEnhanced, kExtEnhanced}, kInIo},
    {"offset", &Quals::offset, {kExtEnhanced, kExtEnhanced, kExtEnhanced, kExtEnhanced}, kInUniform},
    {"offset", &Quals::offset, {kExtCounters, kExtCounters, kExtCounters, kExtCounters}, 0},
    {"align", &Quals::align, {kExtEnhanced, kExtEnhanced, kExtEnhanced, kExtEnhanced}, kInUniform},
    {"xfb_buffer", &Quals::xfb_buffer, {kExtEnhanced, kExtEnhanced, kExtEnhanced, kExtEnhanced}, kInIo},
    {"xfb_offset", &Quals::xfb_offset, {kExtEnhanced, kExtEnhanced, kExtEnhanced, kExtEnhanced}, kInIo},
    {"xfb_stride", &Quals::xfb_stride, {kExtEnhanced, kExtEnhanced, kExtEnhanced, kExtEnhanced}, kInIo},
    {"local_size_x", &Quals::size_x, {kExtCompute, kExtCompute, kExtCompute, kExtCompute}, 0},
    {"local_size_y", &Quals::size_y, {kExtCompute, kExtCompute, kExtCompute, kExtCompute}, 0},
    {"local_size_z", &Quals::size_z, {kExtCompute, kExtCompute, kExtCompute, kExtCompute}, 0},
};

// layout(...): records the qualifiers, check_layout() tells whether they fit the declaration. member: kInUniform or kInIo
bool Parser::parse_layout(Quals& q, uint8_t member) {
    if (!q.layout) q.at = cur();
    q.layout = true;
    advance();
    if (!expect(T::kLParen, "expected '(' after 'layout'")) return false;
    uint32_t seen = 0; // values given in this pair of parentheses
    do {
        const Token id = cur();
        if (!is(T::kReserved) && !is(T::kIdent) && !is(T::kShared)) return expect(T::kIdent, "expected layout qualifier name");
        advance();
        const char* nm = sh.names.str(id.val);
        auto named = [&](const char* name) { return sh.es3 ? str_eq(nm, name) : layout_name(nm, name); };
        if ((ext[kExtUbo] || ext[kExtSsbo]) && member != kInIo) {
            constexpr const char* kPack[] = {"shared", "packed", "std140", "std430"};
            constexpr const char* kMajor[] = {"column_major", "row_major"};
            bool known = false;
            for (uint8_t k = 0; k < (ext[kExtSsbo] ? 4 : 3); ++k)
                if (named(kPack[k])) {
                    q.packing = static_cast<Packing>(k + 1), known = true;
                    if (member) error(id, "block packing qualifiers are not allowed on block members");
                }
            for (uint8_t k = 0; k < 2; ++k)
                if (named(kMajor[k])) q.major = static_cast<uint8_t>(k + 1), known = true;
            if (known) continue;
        }
        if (ext[kExtFragCoord] && !member) {
            const uint8_t c = named("origin_upper_left") ? 1 : named("pixel_center_integer") ? 2 : 0;
            q.coord |= c;
            if (c) continue;
        }
        if ((ext[kExtConsDepth] || ext[kExtAmdConsDepth]) && sh.stage == Stage::kFragment && !member) {
            constexpr const char* kDepth[] = {"depth_any", "depth_greater", "depth_less", "depth_unchanged"};
            bool known = false;
            for (uint8_t k = 0; k < 4; ++k)
                if (named(kDepth[k])) q.depth = static_cast<uint8_t>(k + 1), known = true;
            if (known) continue;
        }
        if (ext[kExtImages] && !member) {
            uint8_t f = 0;
            for (uint8_t k = 0; k < sizeof(kImageFormats) / sizeof(kImageFormats[0]); ++k)
                if (named(kImageFormats[k].name) && (!sh.es3 || es3_format(kImageFormats[k].gl))) f = static_cast<uint8_t>(k + 1);
            const bool early = sh.stage == Stage::kFragment && named("early_fragment_tests");
            q.early |= early;
            if (f) q.format = f;
            if (f || early) continue;
        }
        if (sh.es3 >= 320 && sh.stage == Stage::kFragment && !member) {
            uint16_t bit = 0;
            for (uint32_t k = 0; k < sizeof(kBlendSupport) / sizeof(kBlendSupport[0]); ++k)
                if (named(kBlendSupport[k])) bit = static_cast<uint16_t>(1u << k);
            if (named("blend_support_all_equations")) bit = (1u << sizeof(kBlendSupport) / sizeof(kBlendSupport[0])) - 1;
            q.blend |= bit;
            if (bit) continue;
        }
        const bool gs = sh.stage == Stage::kGeometry && sh.v150() && !member;
        if (gs) {
            uint8_t bit = 0;
            for (uint32_t k = 0; k < sizeof(kGsLayouts) / sizeof(kGsLayouts[0]); ++k)
                if (named(kGsLayouts[k].name)) bit = static_cast<uint8_t>(1u << k);
            if (bit && q.prims) {
                error(id, "more than one primitive type in a layout qualifier");
                return false;
            }
            q.prims |= bit;
            if (bit) continue;
        }
        if (sh.stage == Stage::kTessEval && !member) {
            uint16_t bit = 0;
            for (uint32_t k = 0; k < sizeof(kTessLayouts) / sizeof(kTessLayouts[0]); ++k)
                if (named(kTessLayouts[k].name)) bit = static_cast<uint16_t>(1u << k);
            q.tess |= bit;
            if (bit) continue;
        }
        uint32_t Quals::*at = gs && named("max_vertices") ? &Quals::max_vertices : nullptr;
        if (sh.stage == Stage::kTessCtrl && !member && named("vertices")) at = &Quals::vertices;
        uint32_t bit = at ? 1u << 31 : 0;
        if (sh.stage == Stage::kGeometry && ext[kExtGpuShader5] && member != kInUniform) {
            if (named("stream") && !sh.es3) at = &Quals::stream, bit = 1u << 30; // GLSL ES 3.20 has one vertex stream
            if (!member && named("invocations")) at = &Quals::invocations, bit = 1u << 29;
        }
        for (uint32_t k = 0; k < sizeof(kLayoutValues) / sizeof(kLayoutValues[0]); ++k) {
            const LayoutValue& v = kLayoutValues[k];
            if (str_eq(nm, v.name) && (!sh.es3 || v.at != &Quals::index) && (!member || (v.member & member)) && (ext[v.ext[0]] || ext[v.ext[1]] || ext[v.ext[2]] || ext[v.ext[3]])) at = v.at, bit = 1u << k;
        }
        if (!at) {
            Str m;
            m << "unknown layout qualifier '" << nm << "'";
            error(id, m.c_str());
            return false;
        }
        if ((seen & bit) && !ext[kExtEnhanced] && at != &Quals::binding && at != &Quals::offset) { // the last of these counts
            error(id, "layout qualifier given twice");
            return false;
        }
        seen |= bit;
        if (!expect(T::kAssign, "expected '=' after layout qualifier") || !layout_value(q.*at)) return false;
    } while (accept(T::kComma));
    return expect(T::kRParen, "expected ')' after layout qualifiers");
}

// An integer literal, or any constant expression with GL_ARB_enhanced_layouts
bool Parser::layout_value(uint32_t& out) {
    const Token v = cur();
    if (ext[kExtEnhanced]) {
        const int32_t n = const_int("layout qualifier value");
        if (n < 0 && n != kBadInt) error(v, "layout qualifier value must not be negative");
        out = n < 0 ? 0 : static_cast<uint32_t>(n);
        return n >= 0;
    }
    if ((v.kind != T::kIntLit && v.kind != T::kUintLit) || v.val > 0x7fffffffu || (la(1).kind != T::kComma && la(1).kind != T::kRParen)) {
        error(v, "layout qualifier value must be a non-negative integer literal");
        return false;
    }
    advance();
    out = v.val;
    return true;
}

// Whether the layout qualifiers of a global declaration fit its other qualifiers
bool Parser::check_layout(const Quals& q) {
    if (!q.layout) return true;
    const Token& at = q.at;
    auto bad = [&](const char* m) {
        error(at, m);
        return false;
    };
    const bool blk = q.packing != Packing::kNone || q.major, fs = sh.stage == Stage::kFragment, buf = q.q == Qual::kBuffer;
    const bool uni = q.q == Qual::kUniform || buf, size = q.size_x != kNone || q.size_y != kNone || q.size_z != kNone;
    if (size && (q.q != Qual::kIn || sh.stage != Stage::kCompute || !is(T::kSemi))) return bad("the local size only applies to 'in' alone in compute shaders");
    if (q.early && (q.q != Qual::kVarying || !q.io || !is(T::kSemi))) return bad("layout(early_fragment_tests) only applies to 'in' alone");
    if (q.blend && (q.q != Qual::kFragOut || !is(T::kSemi))) return bad("layout(blend_support_*) only applies to 'out' alone");
    if (q.format && (!uni || buf)) return bad("format layout qualifiers only apply to image uniforms");
    if (q.packing == Packing::kStd430 && !buf) return bad("layout(std430) only applies to shader storage blocks");
    if (buf && q.loc != kNone) return bad("layout(location) does not apply to shader storage blocks");
    const bool xfb = q.xfb_buffer != kNone || q.xfb_offset != kNone || q.xfb_stride != kNone;
    const bool out = q.io && (q.q == Qual::kFragOut || (q.q == Qual::kVarying && !fs));
    if (q.tess && (q.q != Qual::kVertIn || blk || q.loc != kNone || !is(T::kSemi))) return bad("tessellation layout qualifiers only apply to 'in' alone");
    if (q.vertices != kNone && (q.q != Qual::kVertOut || blk || q.loc != kNone || !is(T::kSemi)))
        return bad("layout(vertices) only applies to 'out' alone");
    if (q.stream != kNone && !(out && sh.stage == Stage::kGeometry)) return bad("layout(stream) only applies to geometry shader outputs");
    if (q.stream != kNone && q.stream >= sh.opt.max_vertex_streams) return bad("layout(stream) exceeds GL_MAX_VERTEX_STREAMS");
    if ((q.prims || q.max_vertices != kNone || q.invocations != kNone) && (blk || q.loc != kNone || q.index != kNone || !q.io || !is(T::kSemi)))
        return bad("geometry shader layout qualifiers only apply to 'in' or 'out' alone");
    if (q.coord && (!(q.q == Qual::kVarying && fs) || blk || q.loc != kNone || q.index != kNone))
        return bad("fragment coordinate layout qualifiers only apply to 'in vec4 gl_FragCoord'");
    if (q.depth && !(q.io && q.q == Qual::kFragOut)) return bad("depth layout qualifiers only apply to 'out float gl_FragDepth'");
    if (blk && (!uni || q.loc != kNone || q.index != kNone)) return bad("uniform block layout qualifiers must be followed by 'uniform'");
    if (q.binding != kNone && !uni) return bad("layout(binding) only applies to samplers, images, atomic counters and blocks");
    if ((q.offset != kNone || q.align != kNone) && !uni) return bad("layout(offset) and layout(align) only apply to uniform blocks and their members");
    if (q.align != kNone && (!q.align || q.align & (q.align - 1))) return bad("layout(align) must be a power of two");
    if (q.xfb_offset != kNone && q.xfb_offset % 4) return bad("layout(xfb_offset) must be a multiple of 4");
    if (xfb && (!out || fs)) return bad("transform feedback layout qualifiers only apply to outputs of vertex processing stages");
    if (q.sub && !uni) {
        if (q.loc != kNone || q.component != kNone) return bad("layout(location) does not apply to subroutines");
        if (q.index != kNone && !ext[kExtUniformLoc]) return bad("the layout(index) of subroutines requires '#extension GL_ARB_explicit_uniform_location'");
        return q.index == kNone || q.index < sh.opt.max_subroutines || bad("layout(index) exceeds GL_MAX_SUBROUTINES");
    }
    if (q.component != kNone && q.loc == kNone) return bad("layout(component) requires a location");
    if (q.component != kNone && q.component > 3) return bad("layout(component) must be 0 to 3");
    if (q.index != kNone && q.loc == kNone) return bad("layout(index) requires a location");
    if (q.index != kNone && q.index > 1) return bad("layout(index) must be 0 or 1");
    if (q.loc == kNone) return true;
    if (uni) {
        if (!ext[kExtUniformLoc]) return bad("layout qualifiers must be followed by 'in' or 'out'");
        if (q.index != kNone) return bad("layout(index) only applies to fragment shader outputs");
        if (q.sub) return q.loc < sh.opt.max_subroutine_locations || bad("location exceeds GL_MAX_SUBROUTINE_UNIFORM_LOCATIONS");
        return q.loc < sh.opt.max_uniform_locations || bad("uniform location exceeds GL_MAX_UNIFORM_LOCATIONS");
    }
    if (!q.io) return bad("layout qualifiers must be followed by 'in' or 'out'");
    if (q.q != Qual::kAttribute && q.q != Qual::kFragOut && !ext[kExtSeparate])
        return bad("layout(location) only applies to vertex shader inputs and fragment shader outputs");
    if (q.q != Qual::kFragOut && q.index != kNone) return bad("layout(index) only applies to fragment shader outputs");
    return true;
}

// Qualifiers of a declaration; before GLSL 4.20 they come as layout, precise, invariant, interpolation and centroid, storage
bool Parser::parse_quals(Quals& q) {
    const bool fs = sh.stage == Stage::kFragment;
    Token st = cur(); // the storage qualifier
    for (uint32_t last = 0;; advance()) {
        const Token t = cur();
        if (const uint8_t m = mem_qual(t.kind)) { // in any order
            q.mem |= m;
            continue;
        }
        if (is(T::kSubroutine)) {
            if (q.sub) return error(t, "duplicate 'subroutine' qualifier"), false;
            q.sub = true;
            if (la(1).kind == T::kLParen && !subroutine_types(q)) return false;
            continue;
        }
        const uint16_t interp = is(T::kFlat) ? kSymFlat : is(T::kSmooth) ? kSymSmooth : is(T::kNoPerspective) ? kSymNoPersp : 0;
        // GL_EXT_gpu_shader4 also takes a global 'out' for fragment shader outputs (Mesa ast_to_hir.cpp)
        const bool io = (v130() && (is(T::kIn) || is(T::kOut) || is(T::kInout))) || ((is(T::kIn) || is(T::kOut)) && ((t.flags & kTokIo) || sh.stage == Stage::kTessCtrl || sh.stage == Stage::kTessEval) && global()) ||
                        (fs && ext[kExtGpuShader4] && is(T::kOut) && global());
        const bool storage = io || is(T::kConst) || is(T::kAttribute) || is(T::kUniform) || is(T::kVarying) || is(T::kBuffer) || is(T::kShared);
        const uint8_t prec = any_order() ? prec_qual(t.kind) : 0;
        const bool aux = is(T::kCentroid) || is(T::kSample);
        const uint32_t rank = is(T::kLayout) ? 0 : is(T::kPrecise) ? 1 : is(T::kInvariant) ? 2 : interp || aux || is(T::kPatch) ? 3 : 4;
        // GL_EXT_gpu_shader4 declares fragment shader outputs 'varying out'
        if (fs && ext[kExtGpuShader4] && is(T::kOut) && q.q == Qual::kVarying && st.kind == T::kVarying && last == 4) {
            q.q = Qual::kFragOut, st = t;
            continue;
        }
        if ((rank == 4 && !storage && !prec) || (!rank && !global())) break;
        if (!any_order() && (rank < last || (rank == last && rank && rank != 3) || (!rank && q.layout))) break;
        last = rank;
        if (!rank) {
            if (!parse_layout(q)) return false;
            --p; // the loop advances
            continue;
        }
        const bool twice = interp ? q.interp != 0 : aux ? q.aux() != 0 : is(T::kPrecise) ? q.precise : is(T::kPatch) ? q.patch : is(T::kInvariant) ? q.invariant : prec ? q.prec != 0 : q.q != Qual::kNone;
        if (twice) {
            error(t, interp ? "more than one interpolation qualifier" : aux ? "more than one of 'centroid' and 'sample'" : is(T::kPrecise) ? "duplicate 'precise' qualifier" : is(T::kPatch) ? "duplicate 'patch' qualifier"
                     : is(T::kInvariant) ? "duplicate 'invariant' qualifier" : prec ? "more than one precision qualifier"
                                         : "more than one storage qualifier");
            return false;
        }
        if (interp) q.interp = interp;
        else if (is(T::kCentroid)) q.centroid = true;
        else if (is(T::kSample)) q.sample = true;
        else if (is(T::kPrecise)) q.precise = true, sh.flags |= kShPrecise;
        else if (is(T::kPatch)) q.patch = true;
        else if (is(T::kInvariant)) q.invariant = true;
        else if (prec) q.prec = prec;
        else if (is(T::kInout)) {
            error(t, "'inout' is only allowed for function parameters");
            return false;
        } else {
            st = t;
            q.q = is(T::kConst) ? Qual::kConst : is(T::kAttribute) ? Qual::kAttribute : is(T::kUniform) ? Qual::kUniform : is(T::kVarying) ? Qual::kVarying
                  : is(T::kBuffer) ? Qual::kBuffer : is(T::kShared) ? Qual::kShared : is(T::kIn) && sh.stage == Stage::kCompute ? Qual::kIn
                  : is(T::kIn) ? in_qual(sh.stage) : out_qual(sh.stage);
            q.io = io;
        }
    }
    if (q.patch) {
        const bool out = q.io && q.q == Qual::kVertOut, in = q.io && q.q == Qual::kVertIn && sh.stage == Stage::kTessEval;
        if (!out && !in) {
            error(st, "'patch' requires a control shader output or an evaluation shader input");
            return false;
        }
        if (q.interp || q.aux()) {
            error(st, "variables of the patch have no interpolation qualifiers");
            return false;
        }
        q.q = out ? Qual::kPatchOut : Qual::kPatchIn;
    }
    if (sh.es3 && q.invariant && fs && q.q == Qual::kVarying) {
        error(st, "shader inputs cannot be invariant");
        return false;
    }
    const bool between = q.q == Qual::kVarying || vertex_qual(q.q) || patch_qual(q.q); // two shader stages
    // GL_EXT_gpu_shader4 allows them on 'varying' too
    if (q.interp && !((q.io || ext[kExtGpuShader4]) && between)) {
        error(st, "interpolation qualifiers require a vertex shader output or fragment shader input");
        return false;
    }
    if (q.invariant && !q.aux() && q.q == Qual::kFragOut) return check_layout(q);
    if ((q.invariant || q.aux()) && !between) {
        error(st, q.sample ? "'sample' requires a varying" : q.centroid ? "'centroid' requires a varying" : "'invariant' requires a varying or an output");
        return false;
    }
    return check_layout(q);
}

// { a, b, { c, d } } of GL_ARB_shading_language_420pack: one initializer for each element of t, columns for matrices
uint32_t Parser::init_list(Type t) {
    const Token at = cur();
    DepthGuard dg(*this);
    if (!dg.ok) return err_node(at);
    advance();
    const bool st = t.base == Base::kStruct && !t.arr();
    Str tn;
    tname(t, tn);
    if (t.err()) return err_node(at);
    if (!st && !t.arr() && !t.matrix() && !t.vector()) {
        Str m;
        m << "initializer list for '" << tn.c_str() << "'";
        error(at, m.c_str());
        dead = true;
        return err_node(at);
    }
    const uint32_t want = t.arr() ? (t.length() > 0 ? static_cast<uint32_t>(t.length()) : kNone) : st ? sh.structs[t.strct].count : t.matrix() ? t.cols : t.rows;
    Vec<uint32_t> args;
    bool ok = true;
    while (!is(T::kRBrace) && !dead) {
        const uint32_t i = static_cast<uint32_t>(args.size());
        const Type e = i >= want ? err_type() : t.arr() ? t.elem() : st ? sh.members[sh.structs[t.strct].first + i].type : t.matrix() ? t.col() : mk(t.base);
        uint32_t a = is(T::kLBrace) ? init_list(e) : assignment();
        if (!e.err() && !erroneous(a)) {
            if (can_conv(ty(a), e)) a = conv(a, e);
            if (ty(a) != e) type_error(a, "initializer of type", ty(a), " for an element of type ", &e);
        }
        ok = ok && ty(a) == e && !erroneous(a);
        args.push(a);
        if (!accept(T::kComma)) break;
    }
    if (!expect(T::kRBrace, "expected '}' after the initializer list")) return err_node(at);
    if (args.empty() || (want != kNone && args.size() != want)) {
        Str m;
        m << (args.size() < want ? "too few" : "too many") << " initializers for '" << tn.c_str() << "'";
        error(at, m.c_str());
        return err_node(at);
    }
    if (!ok) return err_node(at);
    if (t.arr() && want == kNone) t = t.with_length(static_cast<int32_t>(args.size()));
    return fold(node(NK::kCtor, t, at, kNone, list(args), static_cast<uint32_t>(args.size())));
}

// Dimensions after a name or type, outermost first, around those of t (GL_ARB_arrays_of_arrays: float[3] a[2] is
// float[2][3]); only the outermost may be unsized
Type Parser::array_suffix(Type t) {
    if (!is(T::kLBracket)) return t;
    const Token at = cur();
    Vec<int32_t> dims;
    bool bad = false;
    while (is(T::kLBracket)) {
        const Token lb = cur();
        advance();
        if ((t.arr() || !dims.empty()) && !ext[kExtAoA] && !bad) {
            error(lb, "arrays of arrays require GL_ARB_arrays_of_arrays");
            bad = true;
        }
        int32_t n = -1;
        if (!accept(T::kRBracket)) {
            n = const_int("array size");
            expect(T::kRBracket, "expected ']'");
            if (n <= 0 && !bad) {
                if (n != kBadInt) error(lb, "array size must be greater than zero");
                bad = true;
            }
        } else if (!dims.empty() && !bad) {
            error(lb, "only the outermost array dimension may be unsized");
            bad = true;
        }
        if (!dims.push(n)) bad = true;
    }
    if (!bad && t.arr() && t.length() < 0) {
        error(at, "only the outermost array dimension may be unsized");
        bad = true;
    }
    if (bad) return err_type();
    for (size_t i = dims.size(); i-- > 0;) t = t.array_of(dims[i]);
    return t;
}

// Members between the braces of a uniform or storage block
bool Parser::block_members(const Quals& q, Vec<Member>& mem, bool& oversize) {
    const bool buf = q.q == Qual::kBuffer;
    const uint8_t major = q.major ? q.major : def_major[buf];
    const Packing pack = q.packing != Packing::kNone ? q.packing : def_packing[buf];
    const bool tight = pack == Packing::kStd430, fixed = pack == Packing::kStd140 || tight;
    bool placed = q.align != kNone; // with layout(offset) or layout(align)
    uint32_t end = 0;
    if (q.offset != kNone) error(q.at, "layout(offset) only applies to members of blocks");
    if (q.align != kNone && !fixed) error(q.at, "layout(align) requires a std140 or std430 block");
    while (!is(T::kRBrace) && !dead && !is(T::kEof)) {
        Quals mq;
        mq.q = q.q;
        for (bool uni = false;;) { // the only storage qualifier members may repeat
            if (is(T::kLayout) && (any_order() || (!uni && !mq.layout))) {
                if (!parse_layout(mq, kInUniform)) return false;
            } else if (const uint8_t m = buf ? mem_qual(cur().kind) : 0) {
                mq.mem |= m;
                advance();
            } else if (uni || !(uni = accept(buf ? T::kBuffer : T::kUniform))) {
                break;
            }
        }
        if (qual_start()) {
            error(cur(), "qualifier not allowed on block members");
            return false;
        }
        if (mq.align != kNone && !check_layout(mq)) return false;
        if ((mq.offset != kNone || mq.align != kNone) && !fixed) error(mq.at, "layout(offset) and layout(align) require a std140 or std430 block");
        placed |= mq.offset != kNone || mq.align != kNone;
        size_t k = 0;
        while (la(k).kind == T::kLowp || la(k).kind == T::kMediump || la(k).kind == T::kHighp) ++k;
        if (la(k).kind == T::kStruct) warn(la(k), "GLSL does not allow structure definitions in a block");
        const Token mt = cur();
        uint8_t prec = 0;
        const Type base = parse_type(prec, true);
        if (dead || base.err()) return false;
        if (base.base == Base::kVoid) error(mt, "block member cannot be void");
        if (has_sampler(sh, base)) error(mt, "samplers, images and atomic counters cannot be members of a block");
        do {
            const Token nm = cur();
            if (!expect(T::kIdent, "expected member name")) return false;
            const Type t = array_suffix(base);
            if (t.err()) return false;
            if (t.unsized() && !buf && sh.es3) error(nm, "uniform block member arrays must be sized");
            if (is(T::kAssign)) {
                error(cur(), "block members cannot be initialized");
                return false;
            }
            for (const Member& m : mem)
                if (m.name == nm.val) error(nm, "duplicate block member name");
            Member m{nm.val, t, (mq.major ? mq.major : major) == 2};
            m.prec = check_prec(t, prec, mt);
            const Std140 l = std140(sh, t, m.row_major, tight);
            m.mem = mq.mem | q.mem;
            m.align = mq.align != kNone ? mq.align : q.align != kNone ? q.align : 0;
            if (mq.offset != kNone && mq.offset % l.align) error(nm, "layout(offset) is not a multiple of the base alignment of the member");
            if (mq.offset != kNone && mq.offset < end) error(nm, "layout(offset) lies before the end of the previous member");
            if (mq.offset != kNone) end = mq.offset;
            const uint32_t to = m.align > l.align ? m.align : l.align;
            m.offset = (end + to - 1) & ~(to - 1);
            const uint64_t e = uint64_t{m.offset} + l.size;
            oversize |= e > kMaxBlockBytes;
            end = oversize ? kMaxBlockBytes : static_cast<uint32_t>(e);
            mem.push(m);
        } while (accept(T::kComma));
        expect(T::kSemi, "expected ';' after block member");
    }
    for (size_t i = 0; i + 1 < mem.size(); ++i)
        if (sh.es3 && mem[i].type.unsized()) error(cur(), "only the last member of a shader storage block may be an unsized array");
        else if (placed && mem[i].type.unsized()) error(cur(), "arrays before members with layout(offset) or layout(align) must be sized");
    for (size_t i = 0; !placed && i < mem.size(); ++i) mem[i].offset = kNone;
    return expect(T::kRBrace, "expected '}'");
}

// uniform Name { members } [instance [ '[' size ']' ]];  the same with buffer
void Parser::uniform_block(const Quals& q) {
    const bool buf = q.q == Qual::kBuffer;
    const Token nm = cur();
    advance(), advance();
    Vec<Member> mem;
    bool oversize = false;
    if (!block_members(q, mem, oversize)) {
        while (!is(T::kSemi) && !is(T::kEof)) advance();
        advance();
        return;
    }
    if (mem.empty()) error(nm, "block must have at least one member");
    if (q.mem && !buf) error(nm, "memory qualifiers do not apply to uniform blocks");
    Block b;
    b.name = nm.val, b.packing = q.packing != Packing::kNone ? q.packing : def_packing[buf], b.binding = q.binding, b.storage = buf, b.oversize = oversize;
    Token inst = nm;
    if (is(T::kIdent)) {
        inst = cur(), b.instance = true;
        advance();
        const Type t = array_suffix(mk(Base::kVoid));
        if (t.err()) return;
        if (t.unsized()) error(inst, "block arrays must be sized");
        b.arr = t;
    }
    expect(T::kSemi, "expected ';' after block");
    if (b.binding != kNone && uint64_t{b.binding} + b.arr.count() > (buf ? sh.opt.max_storage_bindings : sh.opt.max_uniform_bindings))
        error(nm, buf ? "layout(binding) exceeds GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS" : "layout(binding) exceeds GL_MAX_UNIFORM_BUFFER_BINDINGS");
    if (dead || failed) return;

    auto taken = [&](uint32_t name) {
        bool clash = lookup_local(name) != nullptr;
        for (size_t i = marks.back(); i < ents.size(); ++i) clash |= ents[i].name == name;
        const char* s = sh.names.str(name);
        if (clash || starts_with(s, "gl_")) {
            Str m;
            m << (clash ? "redefinition of '" : "identifiers starting with 'gl_' are reserved: '") << s << "'";
            error(nm, m.c_str());
        }
        return clash;
    };
    // Blocks of different interfaces may share a name, nothing else may reuse it
    bool other = false;
    for (size_t i = marks.back(); i < ents.size(); ++i)
        if (const Ent& e = ents[i]; e.name == b.name) {
            other = e.kind == kEntBlock && (e.id & kIoName || sh.blocks[e.id].storage != buf);
            if (!other) break;
        }
    if (!other && taken(b.name)) return;
    declare(b.name, kEntBlock, static_cast<uint32_t>(sh.blocks.size()));
    if (b.instance) {
        if (taken(inst.val)) return;
    } else {
        for (const Member& m : mem)
            if (taken(m.name)) return;
    }
    // The same block in another compilation unit of the stage has to match
    for (uint32_t i = 0; i < unit_blocks; ++i) {
        const Block& o = sh.blocks[i];
        if (o.name != b.name || o.storage != buf) continue;
        const Struct& os = sh.structs[o.strct];
        bool same = o.packing == b.packing && o.arr == b.arr && o.instance == b.instance && os.count == mem.size() &&
                    (o.binding == b.binding || o.binding == kNone || b.binding == kNone);
        for (uint32_t k = 0; same && k < os.count; ++k) {
            const Member& m = sh.members[os.first + k];
            same = m.name == mem[k].name && m.type == mem[k].type && m.row_major == mem[k].row_major && m.offset == mem[k].offset && m.align == mem[k].align &&
                   m.mem == mem[k].mem;
        }
        if (!same) {
            error(nm, "block declared differently in another shader of the stage");
        } else if (b.instance) {
            declare(inst.val, kEntVar, o.sym);
        } else {
            for (uint32_t k = 0; k < os.count; ++k) declare(mem[k].name, kEntVar, o.sym + k);
        }
        if (b.binding != kNone) sh.blocks[i].binding = b.binding;
        return;
    }
    Struct s;
    s.name = b.name, s.first = static_cast<uint32_t>(sh.members.size()), s.count = static_cast<uint32_t>(mem.size());
    sh.members.append(mem.data(), mem.size());
    sh.structs.push(s);
    b.strct = static_cast<uint32_t>(sh.structs.size() - 1), b.sym = static_cast<uint32_t>(sh.syms.size());
    const uint32_t id = static_cast<uint32_t>(sh.blocks.size());
    sh.blocks.push(b);
    for (uint32_t k = 0; k < (b.instance ? 1 : s.count); ++k) {
        Symbol y;
        y.name = b.instance ? inst.val : mem[k].name, y.type = b.instance ? mk_struct(b.strct) : mem[k].type;
        if (b.instance) y.type = y.type.wrap(b.arr);
        else y.memb = k;
        y.mem = b.instance ? q.mem : mem[k].mem;
        y.qual = q.q, y.flags = kSymGlobal, y.block = id, y.line = nm.line;
        for (uint32_t g : sh.globals)
            if (g < unit_syms && sh.syms[g].name == y.name)
                error(nm, "global variable declared with a different type in another shader of the stage");
        sh.syms.push(y);
        const uint32_t sid = static_cast<uint32_t>(sh.syms.size() - 1);
        declare(y.name, kEntVar, sid);
        sh.globals.push(sid);
    }
}

// Vertices of the input or output primitive, 0 before the layout that tells
int32_t Parser::vertex_count(bool out) const {
    if (out) return sh.patch_vertices == kNone ? 0 : static_cast<int32_t>(sh.patch_vertices);
    if (sh.stage != Stage::kGeometry) return static_cast<int32_t>(sh.opt.max_patch_vertices);
    return sh.gs_has_in ? static_cast<int32_t>(gs_prim_vertices(sh.gs_in)) : 0;
}

// A layout sizes every array with an element per vertex; sizes and indices used before have to fit
void Parser::set_vertices(bool out, const Token& at) {
    const int32_t n = vertex_count(out);
    const Qual q = out ? Qual::kVertOut : Qual::kVertIn;
    for (Symbol& s : sh.syms) {
        if (s.qual != q || !s.type.arr()) continue;
        const int32_t len = s.type.length();
        if ((len > 0 && len != n) || s.max_vertex >= n)
            error(at, out ? "output array size or index does not match layout(vertices)" : "input array size or index does not match the input primitive");
        s.type = s.type.with_length(n);
    }
    for (IoBlock& b : sh.io_blocks)
        if (b.qual == q) b.arr = b.arr.with_length(n);
}

// Size of such an array: that of the layout if known, all explicit ones have to agree
int32_t Parser::vertex_size(bool out, int32_t n, const Token& at) {
    const int32_t count = vertex_count(out);
    if (n > 0) {
        const int32_t want = count ? count : vertex_len[out];
        if (want && n != want)
            error(at, !count ? "arrays of the vertices have different sizes" : out ? "output array size does not match layout(vertices)"
                      : sh.stage == Stage::kGeometry ? "input array size does not match the input primitive" : "input array size is not gl_MaxPatchVertices");
        vertex_len[out] = n;
    }
    return count ? count : n;
}

// Transform feedback buffer of an output: its own or def; a stride holds for the whole buffer
uint8_t Parser::xfb_buffer(const Quals& q, uint8_t def) {
    if (q.xfb_buffer != kNone && q.xfb_buffer >= sh.opt.max_xfb_buffers) {
        error(q.at, "layout(xfb_buffer) exceeds gl_MaxTransformFeedbackBuffers");
        return def;
    }
    const uint8_t b = q.xfb_buffer != kNone ? static_cast<uint8_t>(q.xfb_buffer) : def;
    if (q.xfb_stride == kNone) return b;
    uint32_t& s = sh.xfb_stride[b];
    if (q.xfb_stride % 4) error(q.at, "layout(xfb_stride) must be a multiple of 4");
    else if (q.xfb_stride / 4 > sh.opt.max_xfb_components) error(q.at, "layout(xfb_stride) exceeds gl_MaxTransformFeedbackInterleavedComponents");
    else if (s != kNone && s != q.xfb_stride) error(q.at, "different layout(xfb_stride) for the same buffer");
    else s = q.xfb_stride;
    return b;
}

// layout(local_size_x = X, local_size_y = Y, local_size_z = Z) in;
void Parser::local_size(const Quals& q) {
    const uint32_t s[3] = {q.size_x == kNone ? 1 : q.size_x, q.size_y == kNone ? 1 : q.size_y, q.size_z == kNone ? 1 : q.size_z};
    for (uint32_t k = 0; k < 3; ++k) {
        if (!s[k]) return error(q.at, "the local size must not be zero");
        if (s[k] > sh.opt.max_group_size[k]) return error(q.at, "the local size exceeds gl_MaxComputeWorkGroupSize");
        if (sh.local_size[0] && sh.local_size[k] != s[k]) return error(q.at, "conflicting local sizes in layout qualifiers");
    }
    if (uint64_t{s[0]} * s[1] * s[2] > sh.opt.max_group_invocations) return error(q.at, "the local size exceeds GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS");
    for (uint32_t k = 0; k < 3; ++k) sh.local_size[k] = s[k];
    for (uint32_t i = 0; i < sh.prelude_syms; ++i)
        for (uint32_t k = 0; k < 3 && sh.syms[i].bi == Bi::kGroupSize; ++k) sh.consts[sh.syms[i].value + k] = s[k];
}

// layout(vertices = N) out;  layout(domain, spacing, winding, point_mode) in;
void Parser::tess_layout(const Quals& q) {
    if (q.vertices != kNone) {
        if (!q.vertices || q.vertices > sh.opt.max_patch_vertices) return error(q.at, "layout(vertices) must be 1 to gl_MaxPatchVertices");
        if (sh.patch_vertices != kNone && sh.patch_vertices != q.vertices) return error(q.at, "conflicting layout(vertices)");
        const bool first = sh.patch_vertices == kNone;
        sh.patch_vertices = q.vertices;
        if (first) set_vertices(true, q.at);
        return;
    }
    for (uint32_t k = 0; k < sizeof(kTessLayouts) / sizeof(kTessLayouts[0]); ++k) {
        if (!(q.tess >> k & 1u)) continue;
        const TessLayout& l = kTessLayouts[k];
        if (!l.group) {
            sh.point_mode = true;
            continue;
        }
        const uint8_t old = l.group == kTessDomain ? static_cast<uint8_t>(sh.domain) : l.group == kTessSpacing ? static_cast<uint8_t>(sh.spacing) : sh.ccw;
        if ((sh.tess_set & l.group) && old != l.value) return error(q.at, "conflicting layout qualifiers of the evaluation shader");
        sh.tess_set |= l.group;
        if (l.group == kTessDomain) sh.domain = static_cast<Domain>(l.value);
        else if (l.group == kTessSpacing) sh.spacing = static_cast<Spacing>(l.value);
        else sh.ccw = l.value;
    }
}

// Vertex stream of an output
uint8_t Parser::stream_of(const Quals& q) const {
    return q.stream != kNone ? static_cast<uint8_t>(q.stream) : def_stream;
}

// layout(primitive, invocations = N) in;  layout(primitive, max_vertices = N, stream = N) out;  layout(xfb_buffer = N, xfb_stride = N) out;
void Parser::stage_layout(const Quals& q) {
    const Token& at = q.at;
    if (q.size_x != kNone || q.size_y != kNone || q.size_z != kNone) return local_size(q);
    if (q.early) {
        sh.flags |= kShEarlyTests;
        return;
    }
    if (q.blend) {
        sh.blend_support |= q.blend;
        return;
    }
    if (q.tess || q.vertices != kNone) return tess_layout(q);
    const bool in = q.q == Qual::kVertIn, xfb = q.xfb_buffer != kNone || q.xfb_stride != kNone;
    const bool other = xfb || q.invocations != kNone || q.stream != kNone;
    if ((!q.prims && q.max_vertices == kNone && !other) || q.xfb_offset != kNone) return error(at, "layout qualifier without a declaration");
    if (xfb) def_xfb = xfb_buffer(q, def_xfb);
    if (q.stream != kNone) def_stream = static_cast<uint8_t>(q.stream);
    if (q.invocations != kNone) {
        if (!in) return error(at, "layout(invocations) only applies to geometry shader inputs");
        if (!q.invocations || q.invocations > sh.opt.max_geometry_invocations) return error(at, "layout(invocations) must be 1 to GL_MAX_GEOMETRY_SHADER_INVOCATIONS");
        if (sh.gs_invocations != kNone && sh.gs_invocations != q.invocations) return error(at, "conflicting layout(invocations)");
        sh.gs_invocations = q.invocations;
    }
    if (!q.prims && q.max_vertices == kNone) return;
    const GsLayout* l = nullptr;
    for (uint32_t k = 0; k < sizeof(kGsLayouts) / sizeof(kGsLayouts[0]); ++k)
        if (q.prims == 1u << k) l = &kGsLayouts[k];
    if ((l && !(l->use & (in ? 1 : 2))) || (in && q.max_vertices != kNone)) return error(at, "layout qualifier not allowed here");
    if (l) {
        bool& has = in ? sh.gs_has_in : sh.gs_has_out;
        GsPrim& prim = in ? sh.gs_in : sh.gs_out;
        if (has && prim != l->prim) return error(at, "conflicting primitive types in layout qualifiers");
        const bool first = !has;
        has = true, prim = l->prim;
        if (in && first) set_vertices(false, at);
    }
    if (q.max_vertices == kNone) return;
    if (q.max_vertices > sh.opt.max_geometry_vertices) error(at, "max_vertices exceeds gl_MaxGeometryOutputVertices");
    else if (sh.gs_max_vertices != kNone && sh.gs_max_vertices != q.max_vertices) error(at, "conflicting max_vertices in layout qualifiers");
    else sh.gs_max_vertices = q.max_vertices;
}

// Shader inputs and outputs are numeric, from GLSL 1.50 on also structures of such members
bool Parser::io_base_ok(const Type& t) const {
    if (t.base == Base::kStruct) return sh.v150() && !has_base(sh, t, Base::kBool) && !has_sampler(sh, t);
    return t.real() || (t.integer() && int130());
}

// Redeclaration of the built-in block: gives arrays their size and hides the members it leaves out
void Parser::per_vertex(const Quals& q, const Vec<Symbol>& mem, const Token& nm) {
    const bool in = q.q == Qual::kVertIn;
    Vec<uint32_t> own; // members of the built-in block
    bool arrays = false; // which has an element per vertex
    for (uint32_t k = 0; k < sh.prelude_syms; ++k) {
        const Symbol& s = sh.syms[k];
        const Bi b = s.bi;
        if (per_vertex_member(b) && (s.qual == Qual::kVertIn) == in) own.push(k);
        arrays |= per_vertex_member(b) && s.qual == q.q && vertex_qual(q.q);
    }
    if (sh.stage == Stage::kFragment) own.clear();
    if (pv_decl[in]) return error(nm, "gl_PerVertex redeclared twice");
    if (sh.per_vertex_bare[in]) return error(nm, "gl_PerVertex redeclared after one of its members was used");
    if (!in && pv_alone) return error(nm, "gl_PerVertex redeclared after one of its members");
    uint32_t mask = 1u << 31;
    for (uint32_t k : own) sh.syms[k].hidden = true;
    for (const Symbol& m : mem) {
        Symbol* o = nullptr;
        for (uint32_t k : own)
            if ((arrays ? sh.syms[k].io_name : sh.syms[k].name) == m.io_name && !view_ext(sh.syms[k])) o = &sh.syms[k];
        const bool arr = o && o->type.dims() > (arrays ? 1u : 0u);
        // The vertex shader extensions put these into the block, too
        for (uint32_t k = 0; !o && sh.stage == Stage::kVertex && k < sh.prelude_syms; ++k)
            if (Symbol& s = sh.syms[k]; (s.bi == Bi::kLayer || s.bi == Bi::kViewport) && s.name == m.io_name && !view_ext(s)) o = &s;
        if (!o || o->type.base_elem() != m.type.base_elem() || arr != (m.type.array != 0) || m.type.dims() > 1) {
            error(nm, "gl_PerVertex redeclared with a member the built-in block does not have");
            continue;
        }
        const uint32_t max = max_elems(o->bi);
        if (m.type.array > 0 && static_cast<uint32_t>(m.type.array) > max) error(nm, "array in gl_PerVertex exceeds its maximum size");
        else if (m.type.array > 0 && (arrays ? o->type.dims() > 1 : true)) o->type.array = m.type.array;
        o->hidden = false;
        if (per_vertex_member(o->bi)) mask |= 1u << static_cast<uint32_t>(o->bi); // geometry shaders do not read the others
        if (m.xfb_offset != kNone) o->xfb_offset = m.xfb_offset, o->xfb_buffer = m.xfb_buffer;
        o->stream = m.stream;
    }
    sum_distances(nm);
    pv_decl[in] = true;
    if (sh.per_vertex[in] && sh.per_vertex[in] != mask) error(nm, "gl_PerVertex redeclared differently in another shader of the stage");
    sh.per_vertex[in] = mask;
}

// in / out Name { members } [instance [ '[' size ']' ]];
void Parser::io_block(const Quals& q) {
    const Token nm = cur();
    const bool gin = q.q == Qual::kVertIn, varr = vertex_qual(q.q), in = gin || q.q == Qual::kPatchIn || (q.q == Qual::kVarying && sh.stage == Stage::kFragment);
    advance(), advance();
    Vec<Symbol> mem;
    uint32_t next_loc = q.loc; // of a member without a location of its own
    bool with_loc = false, without = false;
    const uint8_t xfb = in ? 0 : xfb_buffer(q, def_xfb), stream = in ? 0 : stream_of(q);
    uint32_t next_xfb = q.xfb_offset;
    while (!is(T::kRBrace) && !is(T::kEof) && !dead) {
        Quals mq;
        mq.q = q.q, mq.io = q.io;
        bool io = false;
        for (; qual_start() || is(T::kLayout); advance()) {
            if (is(T::kLayout)) {
                if (!parse_layout(mq, kInIo)) dead = true;
                --p; // the loop advances
                if (dead) break;
                continue;
            }
            const uint16_t interp = is(T::kFlat) ? kSymFlat : is(T::kSmooth) ? kSymSmooth : is(T::kNoPerspective) ? kSymNoPersp : 0;
            if (interp && !mq.interp) mq.interp = interp;
            else if ((is(T::kCentroid) || is(T::kSample)) && !mq.aux()) (is(T::kSample) ? mq.sample : mq.centroid) = true;
            else if (is(T::kPrecise) && !mq.precise) mq.precise = true, sh.flags |= kShPrecise;
            else if (is(T::kInvariant) && !mq.invariant && !in) mq.invariant = true;
            else if (is(T::kPatch) && q.patch) {} // repeats the one of the block
            else if (is(in ? T::kIn : T::kOut) && !io) io = true;
            else if (dead) break;
            else {
                error(cur(), "qualifier not allowed on an interface block member");
                dead = true;
            }
        }
        if (!dead && !check_layout(mq)) dead = true;
        if (!in && mq.layout && xfb_buffer(mq, xfb) != xfb) error(mq.at, "layout(xfb_buffer) differs from that of the block");
        if (mq.stream != kNone && mq.stream != stream) error(mq.at, "layout(stream) differs from that of the block");
        if (is(T::kStruct)) error(cur(), "structures cannot be defined in an interface block");
        const Token mt = cur();
        uint8_t prec = 0;
        const Type base = parse_type(prec, true);
        if (dead || base.err()) break;
        do {
            const Token n = cur();
            if (!expect(T::kIdent, "expected member name")) break;
            Symbol s;
            s.name = kNone, s.io_name = n.val, s.type = array_suffix(base), s.qual = q.q, s.line = n.line;
            if (s.type.err()) break;
            if (!io_base_ok(s.type.base_elem())) error(mt, "interface block members must be numeric");
            const uint16_t interp = mq.interp ? mq.interp : q.interp;
            if (needs_flat(sh, s.type) && sh.stage == Stage::kFragment && interp != kSymFlat) error(n, "integer and double fragment shader inputs must be qualified 'flat'");
            s.stream = stream;
            s.flags = static_cast<uint16_t>(kSymGlobal | interp | (mq.aux() ? mq.aux() : q.aux()) |
                                            (mq.invariant || q.invariant ? kSymInvariant : 0));
            if (is(T::kAssign)) {
                error(cur(), "interface block members cannot be initialized");
                dead = true;
            }
            (mq.loc != kNone ? with_loc : without) = true;
            if (mq.loc != kNone) next_loc = mq.loc;
            s.loc = next_loc;
            if (next_loc != kNone) next_loc += slots(sh, s.type);
            if (mq.component != kNone) s.comp = check_component(mq, s.type, n);
            if (mq.xfb_offset != kNone) next_xfb = mq.xfb_offset;
            // Without an offset of the block only members with their own are captured
            const bool captured = mq.xfb_offset != kNone || q.xfb_offset != kNone, wide = captured && has_base(sh, s.type, Base::kDouble);
            if (mq.xfb_offset != kNone) check_xfb_offset(s.type, next_xfb, n);
            if (captured) s.xfb_offset = wide ? (next_xfb + 7) & ~7u : next_xfb, next_xfb = capture_end(sh, s.type, s.xfb_offset);
            s.xfb_buffer = xfb;
            if (s.xfb_offset != kNone && s.type.unsized()) error(n, "unsized arrays cannot be captured by transform feedback");
            const char* ms = sh.names.str(n.val);
            if (!builtin && starts_with(ms, "gl_") && !str_eq(sh.names.str(nm.val), "gl_PerVertex")) error(n, "identifiers starting with 'gl_' are reserved");
            for (const Symbol& o : mem)
                if (o.io_name == n.val) error(n, "duplicate interface block member name");
            mem.push(s);
        } while (accept(T::kComma));
        expect(T::kSemi, "expected ';' after interface block member");
    }
    if (!expect(T::kRBrace, "expected '}'")) return;
    if (mem.empty()) error(nm, "interface block must have at least one member");
    if (q.loc == kNone && with_loc && without) error(nm, "either all or none of the members need a location in a block without one");
    if (q.component != kNone) error(q.at, "layout(component) does not apply to blocks");
    // GL_ARB_enhanced_layouts: the offset of an aggregate containing a double is a multiple of 8
    if (q.xfb_offset != kNone && q.xfb_offset % 8)
        for (const Symbol& s : mem)
            if (has_base(sh, s.type, Base::kDouble)) {
                error(q.at, "layout(xfb_offset) of a block with doubles must be a multiple of 8");
                break;
            }
    IoBlock b;
    b.name = nm.val, b.qual = q.q, b.count = static_cast<uint32_t>(mem.size());
    Token inst = nm;
    if (is(T::kIdent)) {
        inst = cur(), b.instance = true;
        advance();
        const Type t = array_suffix(mk(Base::kVoid));
        if (t.err()) return;
        b.arr = t;
    }
    expect(T::kSemi, "expected ';' after interface block");
    if (dead || failed) return;
    if (varr && !b.arr.arr()) return error(nm, "blocks with a value per vertex must be arrays");
    if (!varr && b.arr.unsized()) return error(inst, "interface block arrays must be sized");
    if (!varr && b.arr.arr() && with_loc) error(inst, "members of a block array cannot have a location"); // GLSL 4.50 section 4.4.1
    if (varr) b.arr = b.arr.with_length(vertex_size(!gin, b.arr.length(), inst));
    const char* bs = sh.names.str(b.name);
    if (!builtin && starts_with(bs, "gl_")) {
        const bool known = str_eq(bs, "gl_PerVertex") && (varr ? str_eq(sh.names.str(inst.val), gin ? "gl_in" : "gl_out") : !b.instance);
        if (!known) return error(nm, "identifiers starting with 'gl_' are reserved");
        if (b.arr.dims() > (varr ? 1u : 0u)) return error(inst, "gl_PerVertex redeclared with other array dimensions");
        return per_vertex(q, mem, nm);
    }
    auto taken = [&](uint32_t name) {
        const char* s = sh.names.str(name);
        const bool clash = lookup_local(name) != nullptr, res = !builtin && starts_with(s, "gl_");
        if (clash || res) {
            Str m;
            m << (clash ? "redefinition of '" : "identifiers starting with 'gl_' are reserved: '") << s << "'";
            error(nm, m.c_str());
        }
        return clash || res;
    };
    // Blocks of different interfaces may share a name, nothing else may reuse it
    const Ent* e = lookup_local(b.name);
    if (!(e && e->kind == kEntBlock) && taken(b.name)) return;
    if (b.instance && taken(inst.val)) return;
    for (const Symbol& m : mem) {
        if (b.instance) break;
        if (taken(m.io_name)) return;
    }
    uint32_t id = kNone;
    for (uint32_t i = 0; i < sh.io_blocks.size(); ++i) {
        const IoBlock& o = sh.io_blocks[i];
        if (o.name != b.name || o.qual != b.qual) continue;
        if (i >= unit_io) return error(nm, "interface block name used twice");
        // The same block in another compilation unit of the stage has to match
        bool same = o.count == b.count && o.instance == b.instance && (varr ? o.arr.elem() == b.arr.elem() : o.arr == b.arr);
        for (uint32_t k = 0; same && k < o.count; ++k) {
            const Symbol& m = sh.syms[o.first + k];
            same = m.io_name == mem[k].io_name && m.type.base_elem() == mem[k].type.base_elem() && m.loc == mem[k].loc &&
                   m.comp == mem[k].comp && m.xfb_offset == mem[k].xfb_offset && m.xfb_buffer == mem[k].xfb_buffer &&
                   ((m.flags ^ mem[k].flags) & (kSymInterp | kSymAux)) == 0 && m.stream == mem[k].stream;
        }
        if (!same) return error(nm, "interface block declared differently in another shader of the stage");
        id = i;
    }
    if (id == kNone) {
        id = static_cast<uint32_t>(sh.io_blocks.size()), b.first = static_cast<uint32_t>(sh.syms.size());
        sh.io_blocks.push(b);
        for (Symbol& m : mem) {
            Str full;
            full << sh.names.str(b.name) << '.' << sh.names.str(m.io_name); // intern() may move the names
            m.name = sh.names.intern(full.c_str(), full.v.size()), m.io_block = id;
            m.type = m.type.wrap(b.arr);
            sh.syms.push(m);
            sh.globals.push(static_cast<uint32_t>(sh.syms.size() - 1));
        }
    }
    declare(b.name, kEntBlock, id | kIoName);
    if (b.instance) return declare(inst.val, kEntIoBlock, id);
    for (uint32_t k = 0; k < b.count; ++k) declare(mem[k].io_name, kEntVar, sh.io_blocks[id].first + k);
}

Type Parser::struct_spec() {
    DepthGuard dg(*this);
    if (!dg.ok) return err_type();
    const Token at = cur();
    advance();
    uint32_t name = kNone;
    if (is(T::kIdent)) name = cur().val, advance();
    // GLSL 1.10 section 3.7 reserves "gl_" identifiers; Mesa applies it to structure and member names too
    if (!builtin && name != kNone && starts_with(sh.names.str(name), "gl_")) error(at, "identifiers starting with 'gl_' are reserved");
    if (!expect(T::kLBrace, "expected '{' in structure definition")) return err_type();
    if (!global() && !builtin && name != kNone && lookup_local(name)) {
        error(at, "structure name redefined in this scope");
    }
    Vec<Member> mem;
    while (!is(T::kRBrace) && !dead && !is(T::kEof)) {
        uint8_t prec = 0;
        if (qual_start()) error(cur(), "qualifiers are not allowed on structure members");
        const Token mt = cur();
        size_t k = 0;
        while (la(k).kind == T::kLowp || la(k).kind == T::kMediump || la(k).kind == T::kHighp) ++k;
        // GLSL 1.20 and ES 1.00 section 4.1.8 drop the named embedded structures GLSL 1.10 allows
        if (la(k).kind == T::kStruct && (sh.es || sh.version >= 120))
            error(la(k), "embedded structure definitions require GLSL 1.10");
        const Type base = parse_type(prec, true);
        if (base.base == Base::kVoid) error(mt, "structure member cannot be void");
        do {
            const Token nm = cur();
            if (!expect(T::kIdent, "expected member name")) return err_type();
            if (!builtin && starts_with(sh.names.str(nm.val), "gl_")) error(nm, "identifiers starting with 'gl_' are reserved");
            const Type t = array_suffix(base);
            if (t.unsized()) error(nm, "structure member arrays must be sized");
            if (t.base == Base::kImage || t.base == Base::kAtomic) error(nm, "images and atomic counters cannot be structure members");
            for (const Member& m : mem)
                if (m.name == nm.val) error(nm, "duplicate structure member name");
            Member m{nm.val, t};
            m.prec = sh.es3 ? check_prec(t, prec, mt) : prec;
            mem.push(m);
        } while (accept(T::kComma));
        expect(T::kSemi, "expected ';' after structure member");
    }
    expect(T::kRBrace, "expected '}'");
    if (mem.empty()) error(at, "structure must have at least one member");
    Struct s;
    s.name = name != kNone ? name : sh.names.intern("<anonymous>", 11);
    s.first = static_cast<uint32_t>(sh.members.size()), s.count = static_cast<uint32_t>(mem.size());
    // A structure an earlier compilation unit defined identically is the same type (GLSL 1.20 section 4.3.6)
    uint32_t id = kNone;
    for (uint32_t i = 0; i < unit_structs && name != kNone && id == kNone; ++i) {
        const Struct& o = sh.structs[i];
        bool same = o.name == name && o.count == mem.size();
        for (uint32_t k = 0; same && k < o.count; ++k)
            same = sh.members[o.first + k].name == mem[k].name && sh.members[o.first + k].type == mem[k].type;
        if (same) id = i;
    }
    if (id == kNone) {
        sh.members.append(mem.data(), mem.size());
        sh.structs.push(s);
        id = static_cast<uint32_t>(sh.structs.size() - 1);
    }
    if (name != kNone) {
        bool fn_clash = false; // types still share the function namespace in GLSL 1.10
        for (size_t i = marks.back(); i < ents.size(); ++i) fn_clash |= ents[i].name == name && ents[i].kind == kEntFn;
        if (const Ent* e = lookup_local(name); (e || fn_clash) && !builtin) {
            Str m;
            m << "redefinition of '" << sh.names.str(name) << "'";
            error(at, m.c_str());
        }
        declare(name, kEntStruct, id);
    }
    return mk_struct(id);
}

Type Parser::parse_type(uint8_t& prec, bool allow_array) {
    prec = 0;
    for (; const uint8_t p = prec_qual(cur().kind); advance()) prec = p;
    const Token t = cur();
    Type ty_;
    if (t.kind == T::kTypeName) ty_ = kTypeKws[t.val].type, advance();
    else if (t.kind == T::kVoid) ty_ = mk(Base::kVoid), advance();
    else if (t.kind == T::kStruct) ty_ = struct_spec();
    else if (t.kind == T::kIdent && lookup(t.val) && lookup(t.val)->kind == kEntStruct)
        ty_ = mk_struct(lookup(t.val)->id), advance();
    else {
        syntax("expected type name");
        return err_type();
    }
    if (allow_array && is(T::kLBracket)) {
        ty_ = array_suffix(ty_);
        if (!ty_.err() && (sh.es || sh.version < 120)) error(t, "array types require GLSL 1.20");
    }
    if (prec && !ty_.numeric() && !has_sampler(sh, ty_) && !ty_.err())
        error(t, "precision qualifiers only apply to floating-point, integer and sampler types");
    return ty_;
}

// Precision of a variable, parameter or result of type t declared with prec; 0 without any
uint8_t Parser::check_prec(const Type& t, uint8_t prec, const Token& at) {
    if (builtin || t.err()) return prec;
    if (sh.es3) {
        if (t.base == Base::kAtomic && prec && prec != kPrecHigh) error(at, "the precision of atomic counters is highp");
        if (prec || t.base == Base::kBool || t.base == Base::kVoid || t.base == Base::kStruct) return prec;
        const Type k = prec_type(t);
        for (size_t i = precs.size(); i-- > 0;)
            if (precs[i].type == k) return precs[i].prec;
        Str m, tn;
        m << "no precision specified for '" << tname(k, tn) << "' (missing default precision statement)";
        error(at, m.c_str());
        return 0;
    }
    if (!sh.es || prec || sh.stage != Stage::kFragment || t.elem().base != Base::kFloat || precf.back()) return prec;
    error(at, "no precision specified for float (missing default precision statement)");
    return 0;
}

// Precision of an ES declaration of type t, the default one without a qualifier; 0 outside ES and for other types
uint8_t Parser::eff_prec(const Type& t, uint8_t prec) const {
    if (prec || (!sh.es && !sh.es3) || t.base == Base::kBool || t.base == Base::kVoid || t.base == Base::kStruct) return prec;
    const Type k = prec_type(t);
    for (size_t i = precs.size(); i-- > 0;)
        if (precs[i].type == k) return precs[i].prec;
    return 0;
}

// GLSL ES 1.00 section 4.5.3, 3.10 section 4.7.4
void Parser::default_precisions() {
    const bool fs = sh.stage == Stage::kFragment;
    if (!fs) precs.push({mk(Base::kFloat), kPrecHigh});
    precs.push({mk(Base::kInt), fs ? kPrecMedium : kPrecHigh});
    precs.push({mk_samp(Samp::k2D), kPrecLow}), precs.push({mk_samp(Samp::kCube), kPrecLow});
    for (uint32_t k = 0; k < kNumTypeKws; ++k)
        if (kTypeKws[k].type.base == Base::kAtomic) precs.push({kTypeKws[k].type, kPrecHigh});
}

bool image_format(uint32_t gl_enum) {
    for (const ImageFormat& f : kImageFormats)
        if (f.gl == gl_enum) return true;
    return false;
}

} // namespace gpu::shader::glsl
