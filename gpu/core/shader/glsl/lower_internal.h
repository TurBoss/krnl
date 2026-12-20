// GLSL lowering internals: shared Lower state, value representation and helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/glsl/internal.h"

namespace gpu::shader::glsl {

inline constexpr float kPi = 3.14159265358979323846f;

// Greatest common divisor, 0 for no value yet
inline uint32_t divisor(uint32_t a, uint32_t b) {
    while (b) {
        const uint32_t r = a % b;
        a = b, b = r;
    }
    return a;
}


inline uint32_t list_at(const Shader& sh, const Node& n, uint32_t i) { return sh.lists[n.b + i]; }


// A value or location: registers (file/index/rel/swizzle), a constant (cv into Shader::consts or an
// immediate index), sampler index, or a dynamically selected vector component. The swizzle of doubles counts these, two to
// a register; matrices and other aggregates have none.
struct Val {
    Type t;
    File file = File::kNone;
    uint16_t buf = 0;
    uint8_t rel_comp = 0, swz = kSwzId;
    uint32_t index = 0, rel = kNoRel;
    bool neg = false, abs = false, fresh = false;
    uint32_t cv = kNone;
    uint32_t samp = kNone;
    uint32_t dyn = kNone; // register holding a dynamic vector component index (.x)
    uint8_t dyn_n = 0;
    uint32_t samp_dyn = kNone; // register (.samp_dyn_comp) holding the unit offset from samp, below samp_n
    uint32_t samp_step = 0;   // that the offset is a multiple of
    uint8_t samp_dyn_comp = 0;
    uint32_t samp_n = 0;
    // Location in a uniform block without a slot per vector: static byte offset, rel counts vec4s
    bool blk = false, rowm = false;
    uint32_t boff = 0;
    uint32_t vtx = 0; // input or output of all vertices: slots per vertex
    // Location in a storage buffer (unit) or in shared memory: byte offset boff plus register moff.x, components step
    // bytes apart, rowm as above
    enum Mem : uint8_t { kNoMem, kBufMem, kSharedMem, kIoMem } mem = kNoMem;
    bool tight = false; // std430 layout
    uint8_t step = 4;
    uint32_t unit = 0, moff = kNone;
    // Element register bdyn.x of an array of bn uniform or storage blocks, buf or unit is that of the first
    uint32_t bdyn = kNone, bn = 0;
    // kIoMem: index counts in Lower::iomap. Dynamic indices other than that of the vertex stay pending: register moff.x
    // is a multiple of dstep to add, within dlen slots from dfirst on
    uint32_t dfirst = 0, dlen = 0, dstep = 0;
    bool reg_mem() const { return mem != kNoMem && mem != kIoMem; }
    bool strided() const { return reg_mem() && step != 4; } // a column of a matrix stored by rows
    uint32_t comp_bytes() const { return t.dbl() && !strided() ? 8 : step; }
};

// Register and components of one slot of a tessellation shader input or output; without register it reads as zero
struct IoSlot {
    uint32_t reg = kNone;
    uint8_t comp = 0, n = 4;
};

struct FnCtx {
    Val ret;
    bool has_ret = false, wrapper = false;
    uint32_t flag = kNone;
    int depth = 0;
    uint32_t loop_returns = 0;
};

// Enclosing statement break and continue refer to
struct Ctl {
    enum Kind : uint8_t { kLoop, kChain, kSwitchLoop } kind; // kChain: switch lowered to an if chain
    uint32_t cont = kNone; // kSwitchLoop: flag register requesting a continue of the enclosing loop
};

struct Shadow {
    Val tmp;
    uint32_t out;
    uint32_t slots;
};

struct Lower {
    const Shader& sh;
    Module& m;
    const SymLink* links = nullptr;
    Vec<char>* log = nullptr;
    bool ok = true;
    Vec<Val> vars;
    Vec<uint8_t> bound;
    Vec<uint32_t> alloc_first, alloc_len, declared;
    Vec<FnCtx> fns;
    Vec<Ctl> ctl;
    Vec<Shadow> shadows;
    Vec<IoSlot> iomap;
    Vec<Use> uses;
    int loop_depth = 0;
    uint32_t cbuf_vec4s = 0;
    // Constant arrays indexed dynamically: read-only data in constant buffer 0 after the uniforms
    struct ConstArr {
        uint32_t cv, slots, slot;
    };
    Vec<ConstArr> const_arrs;
    Vec<uint32_t>* const_data = nullptr;
    uint32_t max_vec4s = 0;

    Lower(const Shader& s, Module& mod) : sh(s), m(mod) {}

    void fail(const char* msg) {
        if (log && ok) {
            log_str(*log, "error: ");
            log_str(*log, msg);
            log_str(*log, "\n");
        }
        ok = false;
    }

    // ---- operand helpers ----
    Val tmp(const Type& t) {
        Val v;
        v.t = t, v.file = File::kTemp, v.fresh = true;
        const uint32_t n = slots(sh, t) ? slots(sh, t) : 1;
        v.index = m.temp(n);
        if (t.arr() || t.matrix() || t.base == Base::kStruct) alloc_first.push(v.index), alloc_len.push(n);
        return v;
    }
    Val fimm(float x) { return uimm(f2u(x), mk(Base::kFloat)); }
    Val iimm(int32_t x) { return uimm(static_cast<uint32_t>(x), mk(Base::kInt)); }
    Val uimm(uint32_t x, const Type& t) {
        Val v;
        v.t = t, v.file = File::kImm, v.index = m.imm_u(x, x, x, x);
        return v;
    }
    Val dimm(double x) {
        uint32_t w[2];
        put_double(w, x);
        Val v;
        v.t = mk(Base::kDouble), v.file = File::kImm, v.swz = swz_rep(0), v.index = m.imm_u(w[0], w[1], w[0], w[1]);
        return v;
    }
    Val rimm(Base b, float x) { return b == Base::kDouble ? dimm(x) : fimm(x); }
    Val vimm(const uint32_t* x, uint8_t n, Base b) {
        Val v;
        v.t = mk(b, n), v.file = File::kImm;
        uint32_t l[4] = {0, 0, 0, 0};
        for (uint8_t i = 0; i < 4; ++i) l[i] = x[i < n ? i : n - 1];
        v.index = m.imm_u(l[0], l[1], l[2], l[3]);
        return v;
    }
    static Val comp(Val v, uint8_t c) {
        v.swz = swz_rep(swz_comp(v.swz, c));
        v.t = mk(v.t.base);
        return v;
    }
    static Val bcast(Val v, uint8_t n) {
        if (n > 1 && v.t.rows == 1 && v.t.cols == 1 && !v.t.arr()) v.swz = swz_rep(swz_comp(v.swz, 0));
        return v;
    }
    static Val with_type(Val v, const Type& t) {
        v.t = t;
        return v;
    }
    static bool basic(const Type& t) { return t.basic() && !t.arr() && t.cols == 1; }

    // Double j of a vector, or with two j and j + 1 of one register, as a location or value of 32-bit words
    static Val words(Val v, uint8_t j, bool two) {
        const uint8_t x = swz_comp(v.swz, j), y = two ? swz_comp(v.swz, static_cast<uint8_t>(j + 1)) : x;
        if (v.reg_mem()) {
            if (v.strided()) v.boff += x * v.step - 8u * (x & 1);
            else v.boff += 16u * (x / 2);
            v.step = 4;
        } else if (v.cv != kNone) {
            v.cv += 4u * (x / 2);
        } else if (v.file != File::kImm) {
            v.index += x / 2;
        }
        v.swz = double_swizzle(swz(x & 1, y & 1, 0, 0)), v.t = mk(Base::kUint, two ? 4 : 2);
        return v;
    }
    // Calls fn with the words of every register of the vectors of doubles d and s, which have the same size
    template <class F> static void each_words(const Val& d, const Val& s, const F& fn) {
        for (uint8_t j = 0; j < d.t.rows;) {
            auto same = [&](const Val& v) { return swz_comp(v.swz, j) / 2 == swz_comp(v.swz, static_cast<uint8_t>(j + 1)) / 2 && !v.strided(); };
            const bool two = j + 1 < d.t.rows && same(d) && same(s);
            fn(words(d, j, two), words(s, j, two));
            j = static_cast<uint8_t>(j + (two ? 2 : 1));
        }
    }
    Src src_doubles(Val v, uint32_t k);
    void move_words(const Val& d, const Val& s);
    Src src(const Val& v, uint32_t k = 0);
    static Dst dst(const Val& v, uint32_t k, uint8_t mask) {
        Dst d;
        d.file = v.file, d.mask = mask, d.index = v.index + k, d.rel = v.rel, d.rel_comp = v.rel_comp;
        return d;
    }
    Inst& emit(Op op, const Dst& d, const Src& a = {}, const Src& b = {}, const Src& c = {}) {
        return m.emit(op, d, a, b, c);
    }
    void mov(const Dst& d, const Val& v);
    Val plain(const Val& v);
    Val reg(const Val& v);
    Val alu(Op op, const Type& rt, Val a, Val b = {}, Val c = {});
    Val alu_doubles(Op op, const Type& rt, Val a, Val b, Val c);
    Val f1(Op op, const Val& a) { return alu(op, a.t, a); }
    Val f2(Op op, const Val& a, const Val& b) { return alu(op, a.t.rows >= b.t.rows ? a.t : b.t, a, b); }
    Val f3(Op op, const Val& a, const Val& b, const Val& c) {
        Type t = a.t;
        if (b.t.rows > t.rows) t = b.t;
        if (c.t.rows > t.rows) t = c.t;
        return alu(op, t, a, b, c);
    }
    static Val neg(Val v) {
        v.neg = !v.neg;
        return v;
    }
    Val boolv(Op op, const Val& a, const Val& b);
    Val sel(const Val& c, const Val& a, const Val& b);
    Val dot(const Val& a, const Val& b);
    Val reduce(Val v, Op op);
    Val convert(const Val& v, Base to);
    Val norm(const Val& v);
    void declare_array(uint32_t idx);
    Val mem_addr(const Val& v, uint32_t off);
    Inst& mem_op(Op buffer, Op shared, const Val& v, const Dst& d, const Src& a, const Src& b = {}, const Src& c = {});
    void mem_dyn(Val& v, const Val& i, uint32_t stride);
    void mem_static_index(Val& v, uint32_t k);
    void mem_dyn_index(Val& v, const Val& i);
    Val mem_load(const Val& v);
    void mem_store(const Val& d, Val s);
    void mem_copy(const Val& d, const Val& s);
    Val buffer_length(const Val& v);
    static AtomOp atom_op(uint32_t op, Base b);
    Val mem_atomic(uint32_t op, const Val& v, const Val& x, const Val& y);
    Val counter(In in, const Val* a);
    void io_dyn_index(Val& v, const Val& i, uint32_t stride, uint32_t len);
    Val io_slot(const Val& v, uint32_t k);
    Val io_load(const Val& v);
    void io_store(const Val& d, Val s);

    // ---- images ----
    // Multisampled images are never bound: their units have no samples (GL_MAX_IMAGE_SAMPLES 0)
    static bool ms_image(const Val& v) { return v.t.samp == Samp::k2DMS || v.t.samp == Samp::k2DMSArray; }
    Val image_unit(In in, const Type& rt, const Val* a, uint32_t unit);
    Val image(In in, const Type& rt, const Val* a);

    // Calls fn with the location in the block element the dynamic index of v names, the others are not accessed
    template <class F>
    void each_block(const Val& v, const F& fn) {
        const Val idx{.t = mk(Base::kInt), .file = File::kTemp, .swz = swz_rep(0), .index = v.bdyn};
        for (uint32_t k = 0; k < v.bn; ++k) {
            Val e = v;
            e.bdyn = kNone;
            if (v.mem) e.unit += k;
            else e.buf = static_cast<uint16_t>(e.buf + k);
            emit(Op::kIf, {}, src(bcast(alu(Op::kIEq, mk(Base::kBool), idx, iimm(static_cast<int32_t>(k))), 4)));
            fn(e);
            emit(Op::kEndIf, {});
        }
    }
    void block_index(Val& v, const Val& i);
    void copy(const Val& d, const Val& s);
    void store(const Val& d, Val s);

    // Whether storing the vector s of doubles in d, a register after the other, may overwrite a part of s still to be read
    static bool overlaps(const Val& d, const Val& s) {
        if (d.file != s.file || d.file != File::kTemp || (d.index == s.index && d.rel == s.rel && d.swz == s.swz)) return false;
        return d.rel != kNoRel || s.rel != kNoRel || (d.index < s.index + 2 && s.index < d.index + 2);
    }
    Val gathered(const Val& s);
    void put(Val d, uint8_t col, uint8_t row, const Val& s);
    Val load(Val v);
    Val const_array(const Val& v);
    Val materialize(const Val& v);

    // ---- variables ----
    Type eff_type(uint32_t sym) const {
        Type t = sh.syms[sym].type;
        // Linker-computed active size (trimmed uniforms, gl_TexCoord/gl_FragData, implicit sizes)
        const uint32_t sd = sized_dim(sh, sh.syms[sym]);
        if (t.dims() > sd && links && links[sym].size) t = t.with_dim(sd, static_cast<int32_t>(links[sym].size));
        else if (t.dim(sd) < 0) t = t.with_dim(sd, sh.syms[sym].max_index >= 0 ? sh.syms[sym].max_index + 1 : 1);
        return t;
    }
    void bind(uint32_t sym, const Val& v) {
        vars[sym] = v;
        bound[sym] = 1;
    }
    Val var(uint32_t sym);
    Val block_slots(Val v);
    // Row r of a matrix stored by rows, as a vector of its columns
    static Val block_row(Val v, uint8_t r) {
        v.t = mk(v.t.base, v.t.cols), v.blk = v.rowm = false, v.index = v.boff / 16 + r * v.t.regs();
        return v;
    }
    void block_copy(const Val& d, const Val& s);
    Val pack_norm(const Val& in, uint8_t n, uint32_t bits, bool snorm);
    Val unpack_norm(const Val& in, uint8_t n, uint32_t bits, bool snorm);
    Val half_bits(const Val& f);
    Val half_float(const Val& p, uint32_t shift);
    Val minor_det(const Val& m, uint8_t cols, uint8_t rows);
    void static_index(Val& v, uint32_t k);
    void dyn_index(Val& v, Val i);
    void samp_offset(Val& v, const Val& off);
    void add_rel(Val& v, const Val& i, uint32_t stride);
    void block_dyn_index(Val& v, const Val& i);
    bool is_block(const Type& t) const {
        for (const Block& b : sh.blocks)
            if (b.strct == t.strct) return true;
        return false;
    }
    void field_off(Val& v, uint32_t mi);
    Val pinned(Val v);
    Val ref(uint32_t id);

    // ---- expressions ----
    Val constant(const Node& n) {
        Val v;
        v.t = n.type, v.file = File::kImm, v.cv = n.a;
        return v;
    }
    bool pure(uint32_t id) const;
    bool reads_writable_global(uint32_t id) const;
    Val expr(uint32_t id);
    void expr_void(uint32_t id);
    Val binary(uint8_t op, const Val& a, const Val& b, const Type& rt);
    Val product(const Val& a, const Val& b, const Type& rt);
    Val compare(const Val& a, const Val& b, bool eq);
    Val assign(const Node& n, bool want);
    Val incdec(const Node& n, bool want);
    void diagonal(const Val& r, uint32_t first, const Val& x);
    Val ctor(const Node& n);
    Val call(const Node& n);
    Val intrin(const Node& n);
    Val sample(In in, const Type& rt, const Val* a);
    Val sample_unit(In in, const Type& rt, const Val* a);
    Val gather(In in, const Val* a);
    Val interp_at(In in, uint32_t arg, const Type& rt, const Val& at);
    Val msb(const Val& v, const Type& rt);
    Val exponent(const Val& v);
    Val high_words(const Val& v);
    Val with_exponent(const Val& v, const Val& e);
    Val ldexp_doubles(const Val& v, const Val& e);
    Val split(In in, const Val* a, const Val* d);
    Val bit_op(In in, const Type& rt, const Val* a);
    bool native_offset(const Val& off, TexTarget tt, int8_t out[3]) const;
    Val offset_coord(const Val& sv, Val coord, uint8_t mode, const Val* extra, const Val& off);
    Val txs(const Val& sv, const Val& lod);
    Val atan01(const Val& t);
    Val acos_(const Val& x);
    Val sym_by_name(const char* name);

    // ---- statements ----
    void stmt(uint32_t id, bool tail);
    void loop(const Node& n);
    void do_loop(const Node& n);
    void switch_stmt(const Node& n, bool tail);
    void cont();
    void check_return(uint32_t returns);
    void ret(const Node& n, bool tail);
    void inline_body(uint32_t body, const Val* retv);

    bool run(LowerIn& in);
    // Sem::kGeneric index of an attribute or of the second half of a dvec3 or dvec4 one
    uint8_t attrib_input(uint32_t loc, uint32_t half) {
        for (size_t k = 0; half && halves && k < halves->size(); ++k)
            if ((*halves)[k].location == loc) return (*halves)[k].input;
        if (half) fail("internal error: attribute without its second half");
        return static_cast<uint8_t>(loc);
    }
    const Vec<AttribHalf>* halves = nullptr;
    void prologue();
    void epilogue();
    void dist_in(uint32_t sym, const Type& t);
    void geom_in(uint32_t sym);
    void tess_io(uint32_t sym);
    void packed_io(uint32_t sym, const Val& v, bool out);
    const Vec<Io>* need = nullptr;
    bool clip_out = true; // clip distances of this stage reach the clipper
    uint32_t scalar_shadow = 0, sampler_lod = kNone, sbuf_size = kNone, image_size = kNone, tex_samples = kNone;
};

} // namespace gpu::shader::glsl
