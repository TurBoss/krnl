// GLSL parser internals: shared parser state and declarations across parse*.cc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/glsl/internal.h"

namespace gpu::shader::glsl {

enum EntKind : uint8_t { kEntVar, kEntStruct, kEntFn, kEntBlock, kEntIoBlock, kEntSubType };

constexpr uint32_t kIoName = 0x80000000u; // Ent::id of a kEntBlock naming an input or output block

struct Ent {
    uint32_t name;
    EntKind kind;
    uint32_t id;
};

struct Quals {
    Qual q = Qual::kNone;
    bool invariant = false, centroid = false, konst = false;
    uint8_t prec = 0;                    // kPrec*
    bool io = false;                     // declared with in / out instead of attribute / varying
    uint16_t interp = 0;                 // kSymFlat, kSymNoPersp or kSymSmooth
    uint32_t loc = kNone, index = kNone; // layout(location = N, index = M)
    Packing packing = Packing::kNone;    // layout(std140 / shared / packed)
    uint8_t major = 0;                   // layout(column_major: 1, row_major: 2)
    uint8_t coord = 0;                   // layout(origin_upper_left: 1, pixel_center_integer: 2)
    uint8_t prims = 0;                   // geometry shader primitive: bit in kGsLayouts
    uint32_t max_vertices = kNone;       // layout(max_vertices = N)
    uint32_t vertices = kNone;           // layout(vertices = N) of a control shader
    uint16_t tess = 0;                   // evaluation shader layouts: bits in kTessLayouts
    bool patch = false, sample = false, precise = false;
    uint32_t invocations = kNone, stream = kNone; // layout(invocations = N) in, layout(stream = N) out
    uint8_t depth = 0;                   // layout(depth_any: 1, depth_greater: 2, depth_less: 3, depth_unchanged: 4)
    uint32_t binding = kNone, component = kNone, offset = kNone, align = kNone;
    uint32_t xfb_buffer = kNone, xfb_offset = kNone, xfb_stride = kNone;
    uint32_t size_x = kNone, size_y = kNone, size_z = kNone; // layout(local_size_x = N, ...)
    uint8_t mem = 0;                     // kMem*
    uint8_t format = 0;                  // image format: index into kImageFormats + 1
    bool early = false;                  // layout(early_fragment_tests)
    uint16_t blend = 0;                  // layout(blend_support_*): bit per kBlendSupport entry
    bool sub = false;                    // 'subroutine', for a function with nsub types at sub_types in Shader::lists
    uint32_t sub_types = 0, nsub = 0;
    uint32_t sub_type = kNone;           // type of a subroutine uniform, a Function
    bool layout = false;                 // has a layout qualifier, the first at token at
    Token at{};
    uint16_t aux() const { return static_cast<uint16_t>((centroid ? kSymCentroid : 0) | (sample ? kSymSample : 0)); }
};

inline uint8_t mem_qual(T k) {
    switch (k) {
    case T::kCoherent: return kMemCoherent;
    case T::kVolatile: return kMemVolatile;
    case T::kRestrict: return kMemRestrict;
    case T::kReadOnly: return kMemReadOnly;
    case T::kWriteOnly: return kMemWriteOnly;
    default: return 0;
    }
}


// Format layout qualifiers of images with their GL enums
struct ImageFormat {
    const char* name;
    uint16_t gl;
    Base base;
};
inline constexpr ImageFormat kImageFormats[] = {
    {"rgba32f", 0x8814, Base::kFloat}, {"rgba16f", 0x881A, Base::kFloat}, {"rg32f", 0x8230, Base::kFloat}, {"rg16f", 0x822F, Base::kFloat},
    {"r11f_g11f_b10f", 0x8C3A, Base::kFloat}, {"r32f", 0x822E, Base::kFloat}, {"r16f", 0x822D, Base::kFloat}, {"rgba16", 0x805B, Base::kFloat},
    {"rgb10_a2", 0x8059, Base::kFloat}, {"rgba8", 0x8058, Base::kFloat}, {"rg16", 0x822C, Base::kFloat}, {"rg8", 0x822B, Base::kFloat},
    {"r16", 0x822A, Base::kFloat}, {"r8", 0x8229, Base::kFloat}, {"rgba16_snorm", 0x8F9B, Base::kFloat}, {"rgba8_snorm", 0x8F97, Base::kFloat},
    {"rg16_snorm", 0x8F99, Base::kFloat}, {"rg8_snorm", 0x8F95, Base::kFloat}, {"r16_snorm", 0x8F98, Base::kFloat}, {"r8_snorm", 0x8F94, Base::kFloat},
    {"rgba32i", 0x8D82, Base::kInt}, {"rgba16i", 0x8D88, Base::kInt}, {"rgba8i", 0x8D8E, Base::kInt}, {"rg32i", 0x823B, Base::kInt},
    {"rg16i", 0x8239, Base::kInt}, {"rg8i", 0x8237, Base::kInt}, {"r32i", 0x8235, Base::kInt}, {"r16i", 0x8233, Base::kInt}, {"r8i", 0x8231, Base::kInt},
    {"rgba32ui", 0x8D70, Base::kUint}, {"rgba16ui", 0x8D76, Base::kUint}, {"rgb10_a2ui", 0x906F, Base::kUint}, {"rgba8ui", 0x8D7C, Base::kUint},
    {"rg32ui", 0x823C, Base::kUint}, {"rg16ui", 0x823A, Base::kUint}, {"rg8ui", 0x8238, Base::kUint}, {"r32ui", 0x8236, Base::kUint},
    {"r16ui", 0x8234, Base::kUint}, {"r8ui", 0x8232, Base::kUint},
};

struct Parser {
    Parser(Shader& s, const Vec<Token>& t, const Vec<uint32_t>& e) : sh(s), tk(t), ext(e) {}
    Shader& sh;
    const Vec<Token>& tk;
    const Vec<uint32_t>& ext;
    size_t p = 0, start = 0; // start: first token of the compilation unit
    uint32_t unit_syms = 0, unit_structs = 0, unit_blocks = 0, unit_io = 0; // those of earlier compilation units lie below
    Packing def_packing[2] = {Packing::kShared, Packing::kShared}; // layout(...) uniform; and layout(...) buffer;
    uint8_t def_major[2] = {1, 1}, def_xfb = 0, def_stream = 0; // layout(xfb_buffer = N, stream = N) out;
    Vec<uint32_t> counter_end; // per binding: offset of the next atomic counter
    Vec<uint32_t> unread;      // nodes of variables that are only written or whose size is taken
    bool coord_used = false, coord_decl = false; // gl_FragCoord used, and redeclared with the layout qualifiers
    uint8_t coord = 0;
    bool depth_used = false; // gl_FragDepth used, and redeclared with a depth layout
    uint8_t depth_decl = 0;
    bool pv_decl[2] = {false, false}, pv_alone = false; // gl_PerVertex redeclared, a member of it redeclared alone
    bool builtin = false, dead = false, failed = false;
    bool own_vertex = false; // lvalue() is below the index gl_InvocationID
    uint32_t cur_fn = kNone;
    bool saw_return = false; // the function body being parsed has a return statement
    int loops = 0, switches = 0, ifs = 0;
    uint32_t depth = 0;
    static constexpr uint32_t kMaxDepth = 128;
    struct DepthGuard {
        Parser& pr;
        bool ok;
        explicit DepthGuard(Parser& parser) : pr(parser), ok(parser.depth < kMaxDepth) {
            if (ok) ++pr.depth;
            else if (!pr.dead) {
                pr.error(pr.cur(), "maximum nesting depth exceeded");
                pr.dead = true;
            }
        }
        ~DepthGuard() {
            if (ok) --pr.depth;
        }
    };
    Vec<Ent> ents;
    Vec<uint32_t> marks;
    Vec<uint8_t> precf; // default float precision set, per scope level
    struct DefPrec {
        Type type;
        uint8_t prec;
    };
    Vec<DefPrec> precs;         // default precisions of GLSL ES 3, the last one of a type counts
    Vec<uint32_t> prec_marks;   // where those of a scope begin
    uint8_t decl_prec = 0;      // of the declaration being parsed

    // Token access
    const Token& cur() const { return tk[p]; }
    const Token& la(size_t k) const { return tk[p + k < tk.size() ? p + k : tk.size() - 1]; }
    bool is(T k) const { return tk[p].kind == k; }
    bool accept(T k) {
        if (!is(k) || dead) return false;
        ++p;
        return true;
    }
    void advance() {
        if (p + 1 < tk.size()) ++p;
    }

    // Diagnostics
    void error_at(uint32_t file, uint32_t line, uint32_t col, const char* m) {
        diag(sh.log, true, file, line, col, m);
        failed = true;
    }
    void error(const Token& t, const char* m) { error_at(t.file, t.line, t.col, m); }
    void error_n(uint32_t n, const char* m) { error_at(cur().file, sh.nodes[n].line, sh.nodes[n].col, m); }
    void warn(const Token& t, const char* m) { diag(sh.log, false, t.file, t.line, t.col, m); }
    void syntax(const char* what) {
        if (dead) return;
        Str s;
        if (is(T::kReserved)) {
            s << "reserved keyword '" << sh.names.str(cur().val) << "'";
            error(cur(), s.c_str());
            dead = true;
            return;
        }
        if (is(T::kIdent) && !sh.es && sh.version < 120) {
            const char* id = sh.names.str(cur().val);
            if (str_eq(id, "invariant") || str_eq(id, "centroid")) {
                s << "'" << id << "' requires GLSL 1.20";
                error(cur(), s.c_str());
                dead = true;
                return;
            }
        }
        s << "syntax error: " << what;
        if (is(T::kEof)) s << " at end of input";
        else if (is(T::kIdent)) s << " near '" << sh.names.str(cur().val) << "'";
        error(cur(), s.c_str());
        dead = true;
    }
    bool expect(T k, const char* what) {
        if (accept(k)) return true;
        syntax(what);
        return false;
    }
    const char* tname(const Type& t, Str& s) {
        type_str(sh, t, s);
        return s.c_str();
    }
    void type_error(uint32_t n, const char* pre, const Type& a, const char* mid = nullptr, const Type* b = nullptr) {
        Str s, ta, tb;
        s << pre << " '" << tname(a, ta) << "'";
        if (b) s << (mid ? mid : " and ") << "'" << tname(*b, tb) << "'";
        error_n(n, s.c_str());
    }

    // Scopes
    void push_scope() {
        marks.push(static_cast<uint32_t>(ents.size()));
        precf.push(precf.empty() ? 0 : precf.back());
        prec_marks.push(static_cast<uint32_t>(precs.size()));
    }
    void pop_scope() {
        ents.resize(marks.back());
        marks.pop();
        precf.pop();
        precs.resize(prec_marks.back());
        prec_marks.pop();
    }
    bool global() const { return marks.size() <= 2; }
    // GLSL 1.10 keeps function names apart from variables and types (GLSL 1.20 section 4.2.6 merges them)
    bool fn_namespace() const { return !sh.es && sh.version == 110; }
    const Ent* lookup(uint32_t name) const {
        for (size_t i = ents.size(); i-- > 0;)
            if (ents[i].name == name && !(ents[i].kind == kEntFn && fn_namespace())) return &ents[i];
        return nullptr;
    }
    const Ent* lookup_local(uint32_t name) const {
        for (size_t i = ents.size(); i-- > marks.back();)
            if (ents[i].name == name && !(ents[i].kind == kEntFn && fn_namespace())) return &ents[i];
        return nullptr;
    }
    void declare(uint32_t name, EntKind k, uint32_t id) { ents.push({name, k, id}); }

    // Nodes
    uint32_t node(NK k, const Type& t, const Token& at, uint32_t a = kNone, uint32_t b = kNone, uint32_t c = kNone,
                  uint32_t d = kNone, uint8_t op = 0) {
        Node n;
        n.kind = k, n.op = op, n.type = t, n.a = a, n.b = b, n.c = c, n.d = d;
        n.line = at.line, n.col = static_cast<uint16_t>(at.col);
        sh.nodes.push(n);
        return static_cast<uint32_t>(sh.nodes.size() - 1);
    }
    uint32_t node_at(NK k, const Type& t, uint32_t at, uint32_t a = kNone, uint32_t b = kNone, uint32_t c = kNone,
                     uint8_t op = 0) {
        Node n;
        n.kind = k, n.op = op, n.type = t, n.a = a, n.b = b, n.c = c;
        n.line = sh.nodes[at].line, n.col = sh.nodes[at].col;
        sh.nodes.push(n);
        return static_cast<uint32_t>(sh.nodes.size() - 1);
    }
    uint32_t err_node(const Token& at) { return node(NK::kConst, err_type(), at); }
    uint32_t list(const Vec<uint32_t>& v) {
        const uint32_t off = static_cast<uint32_t>(sh.lists.size());
        sh.lists.append(v.data(), v.size());
        return off;
    }
    uint32_t cnode(const Type& t, const uint32_t* v, uint32_t n, const Token& at) {
        const uint32_t off = static_cast<uint32_t>(sh.consts.size());
        sh.consts.append(v, n);
        return node(NK::kConst, t, at, off);
    }
    const Type& ty(uint32_t n) const { return sh.nodes[n].type; }
    bool is_const(uint32_t n) const { return sh.nodes[n].kind == NK::kConst && !ty(n).err(); }
    uint32_t cval(uint32_t n, uint32_t i = 0) const { return sh.consts[sh.nodes[n].a + i]; }
    bool erroneous(uint32_t n) const { return ty(n).err(); }

    bool v130() const { return !sh.es && sh.version >= 130; }
    bool int130() const { return v130() || ext[kExtGpuShader4]; } // integer types, operators and varyings
    bool allow_conv() const { return !sh.es && !sh.es3 && sh.version >= 120; }
    bool can_conv(const Type& from, const Type& to) const {
        return allow_conv() && conv_ok(from, to, ext[kExtGpuShader5]);
    }

    bool const_all(uint32_t n, float v) const {
        if (!is_const(n) || ty(n).base != Base::kFloat) return false;
        for (uint32_t i = 0; i < ty(n).rows; ++i)
            if (sh.consts[sh.nodes[n].a + i] != f2u(v)) return false;
        return true;
    }
    uint32_t fold(uint32_t n) {
        if (!failed) fold_node(sh, n);
        return n;
    }
    uint32_t conv(uint32_t n, const Type& to) {
        if (ty(n) == to || erroneous(n)) return n;
        Vec<uint32_t> a;
        a.push(n);
        return fold(node_at(NK::kCtor, to, n, kNone, list(a), 1));
    }

    // Expression typing
    uint32_t sym_ref(uint32_t sid, const Token& at);
    bool lvalue(uint32_t n, bool mark, const char* what);
    const Symbol* root(uint32_t n) const;
    uint8_t mem_flags(uint32_t n) const;
    void check_reads(uint32_t first);
    bool check_image(In in, uint32_t arg);
    bool check_gather(In in, const Vec<uint32_t>& args);
    bool check_stage_fn(In in, const Vec<uint32_t>& args);
    uint8_t stream_of(const Quals& q) const;
    uint32_t unary(Uop op, uint32_t a, const Token& at);
    uint32_t binary(Bop op, uint32_t l, uint32_t r, const Token& at);
    Type arith(Bop op, uint32_t& l, uint32_t& r, const Token& at);
    Type int_arith(Bop op, uint32_t& l, uint32_t& r, const Token& at);
    bool to_uint(uint32_t& l, uint32_t& r, Type& a, Type& b);
    // The only function found or, since GLSL 4.00, the one that is better than every other for an argument and worse for
    // none: better(f, g, i) for argument i; kNone if it is ambiguous
    template <class F> uint32_t best_of(const Vec<uint32_t>& found, uint32_t n, const F& better) const {
        if (found.size() == 1) return found[0];
        auto wins = [&](uint32_t f, uint32_t g) {
            bool some = false;
            for (uint32_t i = 0; i < n; ++i) {
                if (better(g, f, i)) return false;
                some |= better(f, g, i);
            }
            return some;
        };
        for (uint32_t f : found) {
            bool first = ext[kExtGpuShader5] || ext[kExtFp64];
            for (uint32_t g : found) first = first && (f == g || wins(f, g));
            if (first) return f;
        }
        return kNone;
    }
    // Whether argument i of type t is better passed to f than to g; outputs convert the other way round
    bool arg_better(const Type& t, uint32_t f, uint32_t g, uint32_t i) const {
        const Symbol& a = sh.syms[sh.lists[sh.fns[f].params + i]];
        const Type& b = sh.syms[sh.lists[sh.fns[g].params + i]].type;
        return a.qual == Qual::kOut ? a.type == t && b != t : conv_better(t, a.type, b);
    }
    uint32_t logical(T op, uint32_t l, uint32_t r, const Token& at);
    uint32_t assign(Bop op, uint32_t l, uint32_t r, const Token& at);
    uint32_t ternary(uint32_t c, uint32_t a, uint32_t b, const Token& at);
    uint32_t index(uint32_t base, uint32_t idx, const Token& at);
    uint32_t field(uint32_t base, const Token& name);
    uint32_t block_member(uint32_t block, uint32_t sym, const Token& at);
    uint32_t ctor(const Type& t, Vec<uint32_t>& args, const Token& at);
    uint32_t call(uint32_t name, Vec<uint32_t>& args, const Token& at);
    uint32_t user_call(uint32_t name, Vec<uint32_t>& args, const Token& at);
    uint32_t sub_call(uint32_t sid, const Token& at);
    Member* unsized_member(uint32_t n);
    void note_index(uint32_t base, uint32_t idx);

    // Grammar
    uint32_t expr();
    uint32_t assignment();
    uint32_t conditional();
    uint32_t binop(int min);
    uint32_t unary_expr();
    uint32_t postfix();
    uint32_t primary();
    void call_args(Vec<uint32_t>& args);
    uint32_t seq_folds = 0; // constant sequences folded so far
    static constexpr int32_t kBadInt = -0x7fffffff - 1; // const_int() result after a reported error
    int32_t const_int(const char* what);

    bool type_start(size_t k = 0) const;
    bool qual_start() const;
    bool parse_quals(Quals& q);
    bool parse_layout(Quals& q, uint8_t member = 0);
    bool layout_value(uint32_t& out);
    uint8_t xfb_buffer(const Quals& q, uint8_t def);
    uint8_t check_component(const Quals& q, const Type& t, const Token& nm);
    void check_xfb_offset(const Type& t, uint32_t offset, const Token& nm);
    bool check_layout(const Quals& q);
    uint32_t init_list(Type t);
    // GLSL 4.20: qualifiers in any order and the other changes of GL_ARB_shading_language_420pack
    bool relaxed() const { return ext[kExt420Pack]; }
    bool any_order() const { return relaxed() || sh.es3 >= 310; }
    void uniform_block(const Quals& q);
    void stage_layout(const Quals& q);
    void local_size(const Quals& q);
    void opaque_uniform(const Quals& q, const Type& t, const Token& nm, Symbol& s);
    void tess_layout(const Quals& q);
    // Arrays with an element per vertex, inputs or outputs
    int32_t vertex_count(bool out) const;
    void set_vertices(bool out, const Token& at);
    int32_t vertex_size(bool out, int32_t n, const Token& at);
    int32_t vertex_len[2] = {0, 0}; // explicit sizes of earlier arrays
    void io_block(const Quals& q);
    const char* view_ext(const Symbol& s) const;
    void need_ext(const Token& at, const Symbol& s, const char* ext_name);
    void per_vertex(const Quals& q, const Vec<Symbol>& mem, const Token& nm);
    bool io_base_ok(const Type& t) const;
    bool block_members(const Quals& q, Vec<Member>& mem, bool& oversize);
    Type parse_type(uint8_t& prec, bool allow_array = true);
    Type struct_spec();
    Type array_suffix(Type t);
    uint8_t check_prec(const Type& t, uint8_t prec, const Token& at);
    uint8_t eff_prec(const Type& t, uint8_t prec) const;

    void external();
    uint32_t declaration(const Quals& q, const Type& t, uint8_t prec, const Token& at);
    uint32_t declarator(const Quals& q, Type t, const Token& name, bool local);
    uint32_t max_elems(Bi b) const;
    void sum_distances(const Token& name);
    void redeclare_builtin(const Quals& q, const Type& t, const Token& name, uint32_t init);
    void check_io_type(const Quals& q, const Type& t, const Token& name);
    uint32_t switch_stmt();
    void function(const Type& ret, const Token& name, const Quals* sub = nullptr, uint8_t prec = 0);
    void subroutine(Quals& q, const Token& at);
    bool subroutine_types(Quals& q);
    uint32_t sub_name(uint32_t name);
    void check_subroutine(uint32_t fid, const Token& at);
    void subroutine_bodies();
    uint32_t statement(bool new_scope = true);
    uint32_t compound(bool new_scope);
    uint32_t simple_or_decl();
    uint32_t condition();
    bool stmt_is_decl() const;
    void precision_stmt();
    void default_precisions();
    static uint8_t prec_qual(T k) { return k == T::kLowp ? kPrecLow : k == T::kMediump ? kPrecMedium : k == T::kHighp ? kPrecHigh : 0; }
    // What a precision statement names for t
    static Type prec_type(const Type& t) { return has_opaque(t) ? t.base_elem() : mk(t.integer() ? Base::kInt : t.base); }
    static bool has_opaque(const Type& t) { return t.base == Base::kSampler || t.base == Base::kImage || t.base == Base::kAtomic; }
    void es3_type(const Quals& q, const Type& t, const Token& nm);
    void invariant_stmt();
    void precise_stmt();

    void run(bool prelude);
    void resolve_prototypes();
    void finish();
};

} // namespace gpu::shader::glsl
