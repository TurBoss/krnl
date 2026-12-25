// Apple AGX shader compiler: instruction selection from the krnl shader IR and the compile entry point
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/cg_lir.h"
#include "core/util/line_vs.h"

namespace fb::apple_agx {
namespace {

// Vertex j of primitive p is the draw's vertex (p >> shift) * mul + row[p & 1][j], -1 its vertex 0 (sw_pipe_geom.cc
// put(): strips alternate the order, fans and polygons pivot on vertex 0, quads split through the provoking vertex)
struct SoPattern {
    uint32_t vpp = 0, shift = 0, mul = 1;
    int8_t row[2][6] = {};
    bool wrap = false;      // line loops: vertex n is vertex 0
    bool strip_adj = false; // triangle strips with adjacency: the first and last triangles' exceptions (strip_adj_fix)
};

// adj: geometry shader input, every vertex of adjacency primitives (GL 3.2 2.6.1 table 2.4, sw_pipe_geom.cc put_adj());
// otherwise the primitives stream output captures (GL 3.2 table 2.9)
bool so_pattern(abi::PipePrim prim, bool ff, bool adj, SoPattern& o) {
    using P = abi::PipePrim;
    auto rows = [&](uint32_t vpp, uint32_t shift, uint32_t mul, int a0, int a1, int a2, int b0, int b1, int b2) {
        o.vpp = vpp, o.shift = shift, o.mul = mul;
        const int r[2][3] = {{a0, a1, a2}, {b0, b1, b2}};
        for (uint32_t i = 0; i < 2; ++i)
            for (uint32_t j = 0; j < 3; ++j) o.row[i][j] = static_cast<int8_t>(r[i][j]);
        return true;
    };
    auto seq = [&](uint32_t vpp, uint32_t mul) {
        o.vpp = vpp, o.mul = mul;
        for (uint32_t j = 0; j < vpp; ++j) o.row[0][j] = o.row[1][j] = static_cast<int8_t>(j);
        return true;
    };
    o = SoPattern{};
    if (adj) {
        switch (prim) {
        case P::kLinesAdj: return seq(4, 4);
        case P::kLineStripAdj: return seq(4, 1);
        case P::kTrianglesAdj: return seq(6, 6);
        case P::kTriangleStripAdj: {
            // triangle i from vertex 2i: even (0, -2, 2, 6, 4, 3), odd (2, -2, 0, 3, 4, 6)
            static constexpr int8_t kRow[2][6] = {{0, -2, 2, 6, 4, 3}, {2, -2, 0, 3, 4, 6}};
            o.vpp = 6, o.mul = 2, o.strip_adj = true;
            __builtin_memcpy(o.row, kRow, sizeof(kRow));
            return true;
        }
        default: return false;
        }
    }
    switch (prim) {
    case P::kPoints: return rows(1, 0, 1, 0, 0, 0, 0, 0, 0);
    case P::kLines: return rows(2, 0, 2, 0, 1, 0, 0, 1, 0);
    case P::kLineStrip: return rows(2, 0, 1, 0, 1, 0, 0, 1, 0);
    case P::kLineLoop: o.wrap = true; return rows(2, 0, 1, 0, 1, 0, 0, 1, 0);
    case P::kTriangles: return rows(3, 0, 3, 0, 1, 2, 0, 1, 2);
    case P::kTriangleStrip: return ff ? rows(3, 0, 1, 0, 1, 2, 0, 2, 1) : rows(3, 0, 1, 0, 1, 2, 1, 0, 2);
    case P::kTriangleFan: return ff ? rows(3, 0, 1, 1, 2, -1, 1, 2, -1) : rows(3, 0, 1, -1, 1, 2, -1, 1, 2);
    case P::kQuads: return ff ? rows(3, 1, 4, 0, 1, 2, 0, 2, 3) : rows(3, 1, 4, 0, 1, 3, 1, 2, 3);
    case P::kQuadStrip: return ff ? rows(3, 1, 2, 0, 1, 3, 0, 3, 2) : rows(3, 1, 2, 0, 1, 3, 2, 0, 3);
    case P::kPolygon: return rows(3, 0, 1, -1, 1, 2, -1, 1, 2);
    case P::kLinesAdj: return rows(2, 0, 4, 1, 2, 0, 1, 2, 0);
    case P::kLineStripAdj: return rows(2, 0, 1, 1, 2, 0, 1, 2, 0);
    case P::kTrianglesAdj: return rows(3, 0, 6, 0, 2, 4, 0, 2, 4);
    case P::kTriangleStripAdj: return ff ? rows(3, 0, 2, 0, 2, 4, 0, 4, 2) : rows(3, 0, 2, 0, 2, 4, 2, 0, 4);
    default: return false;
    }
}

// Triangle strips with adjacency: the first triangle's vertex 1 is the draw's vertex 1, the last triangle takes
// vertex 2i + 5 after it (even: j 3, odd: j 5)
int strip_adj_fix(uint32_t p, uint32_t j, bool last, int k) {
    if (!p && j == 1) return 1;
    return last && j == ((p & 1) ? 5u : 3u) ? k - 1 : k;
}

} // namespace

bool is_adj(abi::PipePrim p) {
    using P = abi::PipePrim;
    return p == P::kLinesAdj || p == P::kLineStripAdj || p == P::kTrianglesAdj || p == P::kTriangleStripAdj;
}

uint32_t so_vpp(abi::PipePrim p, bool adj) {
    SoPattern s;
    return so_pattern(p, false, adj, s) ? s.vpp : 0;
}

uint32_t so_prims(abi::PipePrim p, uint32_t n) {
    using P = abi::PipePrim;
    switch (p) {
    case P::kPoints: return n;
    case P::kLines: return n / 2;
    case P::kLineStrip: return n >= 2 ? n - 1 : 0;
    case P::kLineLoop: return n >= 2 ? n : 0;
    case P::kTriangles: return n / 3;
    case P::kTriangleStrip: case P::kTriangleFan: case P::kPolygon: return n >= 3 ? n - 2 : 0;
    case P::kQuads: return n / 4 * 2;
    case P::kQuadStrip: return n >= 4 ? (n / 2 - 1) * 2 : 0;
    case P::kLinesAdj: return n / 4;
    case P::kLineStripAdj: return n >= 4 ? n - 3 : 0;
    case P::kTrianglesAdj: return n / 6;
    case P::kTriangleStripAdj: return n >= 6 ? n / 2 - 2 : 0;
    default: return 0;
    }
}

uint32_t so_vertex(abi::PipePrim prim, bool flat_first, uint32_t n, uint32_t p, uint32_t j, bool adj) {
    SoPattern s;
    if (!so_pattern(prim, flat_first, adj, s) || j >= s.vpp) return 0;
    const int e = s.row[p & 1][j];
    if (s.strip_adj) return static_cast<uint32_t>(strip_adj_fix(p, j, p + 1 == so_prims(prim, n), static_cast<int>(2 * p) + e));
    const uint32_t k = e < 0 ? 0 : (p >> s.shift) * s.mul + static_cast<uint32_t>(e);
    return s.wrap && k == n ? 0 : k;
}

namespace cg {
namespace {

namespace sh = gpu::shader;
using gpu::Vec;
using isa::Conv;
using isa::FCond;
using isa::FUnop;
using isa::ICond;
using sh::kNoRel;

constexpr uint32_t f2u(float f) { return __builtin_bit_cast(uint32_t, f); }
constexpr uint32_t kTrue = 0xffffffffu;
// r0l of discarded lanes: no nesting brings it back to 0
constexpr uint32_t kKilledMask = 0x4000;
constexpr uint8_t kTtAnd = 0x8, kTtOr = 0xe, kTtXor = 0x6, kTtNot = 0x5;

// How an operand is used: float source (float immediates), integer or select source (raw 8-bit immediates),
// no immediate, or a register
enum class Use : uint8_t { kFloat, kInt, kNoImm, kReg };

constexpr uint8_t kNo = 0xff, kRefS1 = 0xfe;
struct TexLayout {
    uint8_t dims, layer, ref;
    isa::TexDim dim;
    bool ok;
};

TexLayout tex_layout(sh::TexTarget t) {
    using T = sh::TexTarget;
    using D = isa::TexDim;
    switch (t) {
    case T::k1D: return {1, kNo, kNo, D::k1D, true};
    case T::kBuffer: return {1, kNo, kNo, D::k2D, true}; // size queries; fetches in tex_buffer
    case T::k2D: case T::kRect: return {2, kNo, kNo, D::k2D, true};
    case T::k3D: return {3, kNo, kNo, D::k3D, true};
    case T::kCube: return {3, kNo, kNo, D::kCube, true};
    case T::k1DArray: return {1, 1, kNo, D::k1DArray, true};
    case T::k2DArray: return {2, 2, kNo, D::k2DArray, true};
    case T::kCubeArray: return {3, 3, kNo, D::kCubeArray, true};
    case T::kShadow1D: return {1, kNo, 2, D::k1D, true};
    case T::kShadow2D: case T::kShadowRect: return {2, kNo, 2, D::k2D, true};
    case T::kShadowCube: return {3, kNo, 3, D::kCube, true};
    case T::kShadow2DArray: return {2, 2, 3, D::k2DArray, true};
    case T::kShadow1DArray: return {1, 1, 2, D::k1DArray, true};
    case T::kShadowCubeArray: return {3, 3, kRefS1, D::kCubeArray, true};
    case T::k2DMS: return {2, kNo, kNo, D::k2DMs, true};
    case T::k2DMSArray: return {2, 2, kNo, D::k2DMsArray, true};
    default: return {0, kNo, kNo, D::k2D, false};
    }
}

bool io_varying(sh::Sem s) {
    switch (s) {
    case sh::Sem::kGeneric: case sh::Sem::kColor: case sh::Sem::kBackColor: case sh::Sem::kTexCoord: case sh::Sem::kFog:
    case sh::Sem::kPointCoord: case sh::Sem::kCullDist: return true;
    default: return false;
    }
}

// Result of one component: the value and the instruction that defined it, when that is a fresh register
struct Res {
    Opd o;
    uint32_t at = kNoV;
    bool sat_done = false;
};

struct Isel {
    const sh::Module& m;
    const Key& key;
    Program& out;
    Lir& L;
    const bool cbuf_load, const_mov;
    const char* why = nullptr;
    bool oom = false, any_cf = false, ret = false;
    bool fs = false;
    bool cs = false;
    bool so = false; // stream output variant of a vertex shader
    uint32_t so_ok = kNoV, so_p = kNoV, so_j = kNoV, so_i = kNoV;
    bool early = false, stores = false; // FS: depth/stencil tests at the start; memory writes
    uint32_t img_read = 0;              // image units the shader loads from
    uint32_t backfacing = kNoV;         // FS: get_sr of the facing, once
    uint32_t culled = kNoV;             // FS: 1 where a cull distance drops the primitive
    Opd live_mask; // FS after early tests: samples st_tile may write (16-bit), none: all
    LInst dummy;

    Vec<uint32_t> temps, outs, ins;
    Vec<Uniform> unis;
    Vec<uint8_t> uaddr;
    Vec<uint8_t> cf; // 1 if, 2 loop: execution mask stack levels

    Isel(const sh::Module& mod, const Key& k, Program& o, Lir& l, bool cl, bool cm)
        : m(mod), key(k), out(o), L(l), cbuf_load(cl), const_mov(cm) {}

    bool fail(const char* w) {
        if (!why) why = w;
        return false;
    }

    uint32_t nv() { return L.new_vreg(); }
    // Emitted instruction by index: a reference into the code would dangle once a later emit grows it
    struct At {
        Isel* s;
        uint32_t i;
        LInst* operator->() const { return i == kNoV ? &s->dummy : &s->L.code[i]; }
    };
    At emit(LOp op) {
        LInst i;
        i.op = op;
        if (!L.code.push(i)) {
            oom = true;
            dummy = i;
            return {this, kNoV};
        }
        return {this, last()};
    }
    uint32_t last() const { return static_cast<uint32_t>(L.code.size() - 1); }

    uint32_t A(LOp op, Opd a, Opd b = {}, Opd c = {}, Opd e = {}, uint32_t aux = 0, uint32_t aux2 = 0, bool sat = false,
               uint32_t d = kNoV) {
        if (d == kNoV) d = nv();
        const At i = emit(op);
        i->d = d, i->s[0] = a, i->s[1] = b, i->s[2] = c, i->s[3] = e, i->aux = aux, i->aux2 = aux2, i->sat = sat;
        return d;
    }
    uint32_t fadd(Opd a, Opd b, bool sat = false) { return A(LOp::kFAdd, a, b, {}, {}, 0, 0, sat); }
    uint32_t fmul(Opd a, Opd b, bool sat = false) { return A(LOp::kFMul, a, b, {}, {}, 0, 0, sat); }
    uint32_t fma(Opd a, Opd b, Opd c, bool sat = false) { return A(LOp::kFMa, a, b, c, {}, 0, 0, sat); }
    uint32_t fun(FUnop op, Opd a, bool sat = false) { return A(LOp::kFUn, a, {}, {}, {}, static_cast<uint32_t>(op), 0, sat); }
    uint32_t iadd(Opd a, Opd b, bool sub = false, uint32_t shift = 0, uint32_t d = kNoV) {
        return A(LOp::kIAdd, a, b, {}, {}, sub, shift, false, d);
    }
    uint32_t imad(Opd a, Opd b, Opd c) { return A(LOp::kIMad, a, b, c); }
    uint32_t bitop(uint8_t tt, Opd a, Opd b, uint32_t d = kNoV) { return A(LOp::kBitop, a, b, {}, {}, tt, 0, false, d); }
    uint32_t bfi(Opd a, Opd b, Opd c) { return A(LOp::kBfi, a, b, c); }
    uint32_t bfeil(Opd a, Opd b, Opd c) { return A(LOp::kBfeil, a, b, c); }
    uint32_t asr(Opd a, Opd b) { return A(LOp::kAsr, a, b); }
    uint32_t conv(Conv mode, Opd a, isa::Round r, uint32_t d = kNoV) {
        return A(LOp::kConv, a, {}, {}, {}, static_cast<uint32_t>(mode), static_cast<uint32_t>(r), false, d);
    }
    uint32_t icsel(ICond cc, Opd a, Opd b, Opd x, Opd y, uint32_t d = kNoV) {
        return A(LOp::kICmpSel, a, b, x, y, static_cast<uint32_t>(cc), 0, false, d);
    }
    uint32_t fcsel(FCond cc, Opd a, Opd b, Opd x, Opd y) { return A(LOp::kFCmpSel, a, b, x, y, static_cast<uint32_t>(cc)); }
    uint32_t movi(uint32_t v, uint32_t d = kNoV) {
        if (d == kNoV) d = nv();
        const At i = emit(LOp::kMovImm);
        i->d = d, i->aux = v;
        return d;
    }
    uint32_t mov(Opd a, uint32_t d = kNoV) { return A(LOp::kMov, a, {}, {}, {}, 0, 0, false, d); }
    uint32_t umulhi(Opd a, Opd b) {
        const uint32_t g = L.new_group(2);
        const At i = emit(LOp::kIMad);
        i->d = g, i->d64 = true, i->s[0] = a, i->s[1] = b, i->s[2] = oimm(0);
        return g + 1;
    }

    // Uniform registers, address pairs flagged so that they go first
    uint32_t uni(UniformKind k, uint32_t a, uint32_t b, uint32_t value) {
        for (size_t i = 0; i < unis.size(); ++i)
            if (!uaddr[i] && unis[i].kind == k && unis[i].a == a && unis[i].b == b && unis[i].value == value)
                return static_cast<uint32_t>(i);
        if (!unis.push(Uniform{k, a, b, value}) || !uaddr.push(0)) oom = true;
        return static_cast<uint32_t>(unis.size() - 1);
    }
    uint32_t uni_addr(UniformKind lo, UniformKind hi, uint32_t a) {
        for (size_t i = 0; i + 1 < unis.size(); ++i)
            if (uaddr[i] && unis[i].kind == lo && unis[i].a == a) return static_cast<uint32_t>(i);
        if (!unis.push(Uniform{lo, a, 0, 0}) || !uaddr.push(1) || !unis.push(Uniform{hi, a, 0, 0}) || !uaddr.push(1)) oom = true;
        return static_cast<uint32_t>(unis.size() - 2);
    }
    Opd kconst(uint32_t v) { return const_mov ? ov(movi(v)) : ou(uni(UniformKind::kConstant, 0, 0, v)); }
    Opd kint(uint32_t v) { return v < 256 ? oimm(v) : kconst(v); }
    Opd kflt(float f) {
        uint8_t e = 0;
        if (isa::float_imm8(f, e)) return oimm(e);
        return kconst(f2u(f));
    }
    Opd imm_opd(uint32_t bits, Use u) {
        uint8_t e = 0;
        if (u == Use::kFloat && isa::float_imm8(__builtin_bit_cast(float, bits), e)) return oimm(e);
        if (u == Use::kInt && bits < 256) return oimm(bits);
        const Opd o = kconst(bits);
        return u == Use::kReg && o.k != Opd::K::kV ? ov(mov(o)) : o;
    }
    Opd as_use(Opd o, Use u) {
        if (u == Use::kReg && o.k != Opd::K::kV) return ov(mov(o));
        return o;
    }

    // Constant buffers
    bool cbuf_size(uint16_t binding, uint32_t& vec4s) const {
        for (const sh::ConstBuf& c : m.cbufs)
            if (c.binding == binding) {
                vec4s = c.vec4s;
                return true;
            }
        return false;
    }
    uint32_t load_word(uint16_t binding, Opd off, uint32_t imm) {
        const uint32_t base = uni_addr(UniformKind::kCbufAddrLo, UniformKind::kCbufAddrHi, binding);
        const uint32_t g = L.new_group(1);
        const At i = emit(LOp::kLoad);
        i->d = g, i->s[0] = ou(base), i->s[1] = off, i->aux = static_cast<uint32_t>(isa::MemFmt::kI32), i->aux2 = 1, i->aux3 = imm;
        emit(LOp::kWait)->aux = 0;
        return g;
    }
    Opd cbuf(const sh::Src& s, uint32_t sw, Use u) {
        uint32_t vec4s = 0;
        if (!cbuf_size(s.buf, vec4s)) return imm_opd(0, u);
        if (s.rel == kNoRel) {
            if (s.index >= vec4s) return imm_opd(0, u);
            const uint32_t word = s.index * 4 + sw;
            if (!cbuf_load) return as_use(ou(uni(UniformKind::kCbufWord, s.buf, word * 4, 0)), u);
            if (word < 0x8000) return ov(load_word(s.buf, {}, word));
            return ov(load_word(s.buf, ov(movi(word)), 0));
        }
        const uint32_t i = iadd(kint(s.index), ov(temps[s.rel * 4 + s.rel_comp]));
        const Opd lim = kint(vec4s);
        const uint32_t safe = icsel(ICond::kUlt, ov(i), lim, ov(i), oimm(0));
        const uint32_t off = iadd(kint(sw), ov(safe), false, 2);
        const uint32_t v = load_word(s.buf, ov(off), 0);
        return ov(icsel(ICond::kUlt, ov(i), lim, ov(v), oimm(0)));
    }

    const sh::TempArray* array_of(uint32_t index) const {
        for (const sh::TempArray& a : m.arrays)
            if (index >= a.first && index - a.first < a.len) return &a;
        return nullptr;
    }

    // Raw 32-bit value of component c of s, without modifiers
    Opd raw(const sh::Src& s, uint32_t c, Use u) {
        const uint32_t sw = sh::swz_comp(s.swizzle, static_cast<uint8_t>(c));
        switch (s.file) {
        case sh::File::kNone: return imm_opd(0, u);
        case sh::File::kTemp: {
            if (s.rel == kNoRel) return ov(temps[s.index * 4 + sw]);
            const sh::TempArray* a = array_of(s.index);
            if (!a) return imm_opd(0, u);
            const uint32_t i = iadd(kint(s.index), ov(temps[s.rel * 4 + s.rel_comp]));
            Opd acc = oimm(0);
            for (uint32_t j = a->first; j < a->first + a->len; ++j)
                acc = ov(icsel(ICond::kUeq, ov(i), kint(j), ov(temps[j * 4 + sw]), acc));
            return as_use(acc, u);
        }
        case sh::File::kInput:
            if (s.rel != kNoRel || s.buf) {
                fail("relative or per-vertex inputs");
                return oimm(0);
            }
            if (ins[s.index * 4 + sw] == kNoV) return imm_opd(0, u);
            return ov(ins[s.index * 4 + sw]);
        case sh::File::kOutput: return ov(outs[s.index * 4 + sw]);
        case sh::File::kImm: {
            const uint32_t idx = s.index * 4 + sw;
            return imm_opd(idx < m.imm.size() ? m.imm[idx] : 0u, u);
        }
        case sh::File::kConst: return cbuf(s, sw, u);
        }
        return oimm(0);
    }
    Opd fsrc(const sh::Src& s, uint32_t c) {
        Opd o = raw(s, c, Use::kFloat);
        if (s.abs) o.abs = true;
        if (s.neg) o.neg = true;
        return o;
    }
    Opd isrc(const sh::Src& s, uint32_t c, Use u = Use::kInt) { return raw(s, c, u); }
    // Float modifiers applied to the bits: abs clears, neg flips the sign
    Res asrc(const sh::Src& s, uint32_t c, Use u) {
        Res r;
        r.o = raw(s, c, s.abs || s.neg ? Use::kNoImm : u);
        if (s.abs) r.o = ov(bitop(kTtAnd, r.o, kconst(0x7fffffffu))), r.at = last();
        if (s.neg) r.o = ov(bitop(kTtXor, r.o, kconst(0x80000000u))), r.at = last();
        if (u == Use::kReg && r.o.k != Opd::K::kV) r.o = ov(mov(r.o)), r.at = last();
        return r;
    }
    Opd fsel_src(const sh::Src& s, uint32_t c) { return asrc(s, c, Use::kNoImm).o; }

    Res R(uint32_t v) { return {ov(v), last(), false}; }
    Res RS(uint32_t v) { return {ov(v), last(), true}; }

    uint32_t ifs_in_loop() const {
        uint32_t n = 0;
        for (size_t i = cf.size(); i-- > 0 && cf[i] == 1;) ++n;
        return n;
    }
    uint32_t depth() const {
        uint32_t n = 0;
        for (uint8_t c : cf) n += c;
        return n;
    }
    void r0l(uint32_t v) {
        emit(LOp::kR0l)->aux = v;
        emit(LOp::kPop)->aux = 0;
    }

    // Unsigned division and remainder by the reciprocal and two corrections; by 0 both are 0
    void udivmod(Opd n, Opd d, uint32_t* q_out, uint32_t* r_out) {
        const uint32_t fd = conv(Conv::kU32ToF, d, isa::Round::kRte);
        const uint32_t t = fmul(ov(fun(FUnop::kRcp, ov(fd))), kflt(4294966784.0f));
        const uint32_t rc = conv(Conv::kFToU32, ov(t), isa::Round::kRtz);
        const uint32_t e = imad(ov(iadd(oimm(0), d, true)), ov(rc), oimm(0));
        const uint32_t rc2 = iadd(ov(rc), ov(umulhi(ov(rc), ov(e))));
        uint32_t q = umulhi(n, ov(rc2));
        uint32_t r = iadd(n, ov(imad(ov(q), d, oimm(0))), true);
        for (int k = 0; k < 2; ++k) {
            const uint32_t q1 = iadd(ov(q), oimm(1)), r1 = iadd(ov(r), d, true);
            const uint32_t nq = icsel(isa::inv(ICond::kUlt), ov(r), d, ov(q1), ov(q));
            r = icsel(isa::inv(ICond::kUlt), ov(r), d, ov(r1), ov(r));
            q = nq;
        }
        if (q_out) *q_out = icsel(ICond::kUeq, d, oimm(0), oimm(0), ov(q));
        if (r_out) *r_out = icsel(ICond::kUeq, d, oimm(0), oimm(0), ov(r));
    }
    uint32_t iabs(Opd a) { return icsel(ICond::kSlt, a, oimm(0), ov(iadd(oimm(0), a, true)), a); }

    // Writes the results to the destination
    bool commit(const sh::Inst& in, Res* res, bool float_result) {
        const sh::Dst& d = in.dst;
        if (d.file != sh::File::kTemp && d.file != sh::File::kOutput) return d.file == sh::File::kNone || fail("destination file");
        if (d.rel != kNoRel && d.file != sh::File::kTemp) return fail("relative output");
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(d.mask >> c & 1) || !d.sat || !float_result || res[c].sat_done) continue;
            res[c] = RS(fadd(res[c].o, oimm(0), true));
        }
        bool alias = d.rel != kNoRel;
        for (const sh::Src& s : in.src)
            alias |= s.rel != kNoRel || (s.file == d.file && s.index == d.index);
        // a source read directly may be a variable that an earlier component overwrites
        if (alias)
            for (uint32_t c = 0; c < 4; ++c)
                if ((d.mask >> c & 1) && res[c].o.k == Opd::K::kV && res[c].at == kNoV) res[c] = R(mov(res[c].o));
        Vec<uint32_t>& vars = d.file == sh::File::kTemp ? temps : outs;
        uint32_t renamed_from[4] = {kNoV, kNoV, kNoV, kNoV}, renamed_to[4] = {};
        uint32_t idx = kNoV;
        const sh::TempArray* arr = nullptr;
        if (d.rel != kNoRel) {
            arr = array_of(d.index);
            if (!arr) return true;
            idx = iadd(kint(d.index), ov(temps[d.rel * 4 + d.rel_comp]));
        }
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(d.mask >> c & 1)) continue;
            Opd v = res[c].o;
            if (arr) {
                for (uint32_t j = arr->first; j < arr->first + arr->len; ++j) {
                    const uint32_t var = temps[j * 4 + c];
                    icsel(ICond::kUeq, ov(idx), kint(j), v, ov(var), var);
                }
                continue;
            }
            const uint32_t var = vars[d.index * 4 + c];
            if (v.k == Opd::K::kV)
                for (uint32_t k = 0; k < c; ++k)
                    if (renamed_from[k] == v.v) v = ov(renamed_to[k]);
            const uint32_t at = res[c].at;
            if (!alias && at != kNoV && v.k == Opd::K::kV && v.v == res[c].o.v && L.code[at].d == v.v && !L.code[at].d16 &&
                !L.code[at].d64 && L.vregs[v.v].group == kNoV) {
                L.code[at].d = var;
                renamed_from[c] = v.v, renamed_to[c] = var;
                continue;
            }
            if (v.k == Opd::K::kV && v.v == var) continue;
            mov(v, var);
        }
        return true;
    }

    // Buffer texel fetch from the linear 2D view: index i + tail at (x % width, x / width), indices outside the
    // elements read the view's outside values (agx_nir_lower_texture.c:118-122, 137-155; sw_tex.cc tex_fetch)
    bool tex_buffer(const sh::Inst& in, Res* res) {
        if (in.op != sh::Op::kTxf) return fail("buffer texture operation");
        if (!in.dst.mask) return true;
        const Opd i = isrc(in.src[0], 0, Use::kNoImm), n = ou(uni(UniformKind::kTexSize, in.unit, 0, 0));
        const uint32_t x = icsel(ICond::kUlt, i, n, ov(iadd(i, ou(uni(UniformKind::kTexBuf, in.unit, 0, 0)))), oimm(0));
        static_assert(kTexBufWidth == 1u << 14);
        const uint32_t g = L.new_group(2);
        bitop(kTtAnd, ov(x), kint(kTexBufWidth - 1), g);
        A(LOp::kBfeil, oimm(0), ov(x), oimm(14), {}, 0, 0, false, g + 1);
        const uint32_t h = movi(0);
        L.code.back().d16 = true;
        Opd r4[4];
        emit_tex(tex_layout(sh::TexTarget::k2D), g, ov16(h), {}, isa::LodMode::kLodReg, in.dst.mask & 0xfu, true, in.unit, 0, false,
                 false, false, r4);
        for (uint32_t c = 0; c < 4; ++c)
            if (in.dst.mask >> c & 1) res[c] = R(icsel(ICond::kUlt, i, n, r4[c], ou(uni(UniformKind::kTexBuf, in.unit, 1 + c, 0))));
        return true;
    }

    bool tex(const sh::Inst& in, Res* res) {
        using O = sh::Op;
        const TexLayout tl = tex_layout(in.target);
        if (in.unit + 1u > out.tex_units) out.tex_units = in.unit + 1u;
        if (in.target == sh::TexTarget::kBuffer && in.op != O::kTxs) return tex_buffer(in, res);
        if (in.op == O::kTxs) {
            if (!tl.ok) return fail("texture target");
            const Opd lod = isrc(in.src[0], 0, Use::kNoImm);
            auto size = [&](uint32_t b) { return ou(uni(UniformKind::kTexSize, in.unit, b, 0)); };
            auto minified = [&](uint32_t b) {
                const uint32_t t = bfeil(oimm(0), size(b), lod);
                return ov(icsel(ICond::kUlt, ov(t), oimm(1), oimm(1), ov(t)));
            };
            const bool a1 = in.target == sh::TexTarget::k1DArray || in.target == sh::TexTarget::kShadow1DArray;
            const Opd levels = size(3);
            for (uint32_t c = 0; c < 4; ++c) {
                if (!(in.dst.mask >> c & 1)) continue;
                Opd v = oimm(0);
                if (c == 0) v = minified(0);
                else if (c == 1) v = a1 ? size(2) : tl.dims >= 2 ? minified(1) : oimm(0);
                else if (c == 2) v = in.target == sh::TexTarget::k3D ? minified(2) : tl.layer != kNo && tl.dims >= 2 ? size(2) : oimm(0);
                else v = levels;
                res[c] = R(icsel(ICond::kUlt, lod, levels, v, oimm(0)));
            }
            return true;
        }
        if (!tl.ok) return fail("texture target");
        const bool txf = in.op == O::kTxf, txp = in.op == O::kTxp, ms = sh::is_ms(in.target);
        const bool tg4 = in.op == O::kTg4, lodq = in.op == O::kLodq;
        const bool cube = tl.dim == isa::TexDim::kCube || tl.dim == isa::TexDim::kCubeArray;
        const bool txd = in.op == O::kTxd && !cube;
        if (ms && !txf) return fail("multisampled lookup other than a texel fetch");
        if (lodq && !fs) return fail("LOD query outside fragment shaders");
        if (!in.dst.mask) return true;
        Opd rq;
        if (txp) rq = ov(fun(FUnop::kRcp, fsrc(in.src[0], 3)));
        const uint32_t n = tl.dims + (tl.layer != kNo || ms ? 1u : 0u);
        const uint32_t g = L.new_group(n);
        for (uint32_t k = 0; k < tl.dims; ++k) {
            if (txf) {
                const Opd c = isrc(in.src[0], k);
                const int32_t o = in.offset[k];
                if (o > 0) iadd(c, oimm(static_cast<uint32_t>(o)), false, 0, g + k);
                else if (o < 0) iadd(c, oimm(static_cast<uint32_t>(-o)), true, 0, g + k);
                else mov(c, g + k);
            } else if (txp) {
                A(LOp::kFMul, fsrc(in.src[0], k), rq, {}, {}, 0, 0, false, g + k);
            } else {
                mov(asrc(in.src[0], k, Use::kInt).o, g + k);
            }
        }
        if (ms) {
            // Sample index in the low half, layer in the high half (agx_compile.c:1152-1165)
            const Opd smp = isrc(in.src[1], 0, Use::kNoImm);
            if (tl.layer != kNo) A(LOp::kBfi, smp, isrc(in.src[0], tl.layer, Use::kNoImm), oimm(16), {}, 0, 0, false, g + tl.dims);
            else mov(smp, g + tl.dims);
        } else if (tl.layer != kNo) {
            if (txf) {
                mov(isrc(in.src[0], tl.layer), g + tl.dims);
            } else {
                conv(Conv::kFToU16, fsrc(in.src[0], tl.layer), isa::Round::kRte, g + tl.dims);
                L.code.back().d16 = true;
            }
        }
        isa::LodMode mode = isa::LodMode::kAuto;
        Opd lod;
        auto half_of = [&](Opd f) {
            const uint32_t h = A(LOp::kFAdd, f, oimm(0));
            L.code.back().d16 = true;
            return ov16(h);
        };
        // GL 4.6 eq. 8.6: the sampler bias adds to every LOD but texel fetches and gathers (base level)
        const bool sbias = !txf && !tg4 && in.unit < 32 && (key.lod_bias >> in.unit & 1);
        const Opd bias = sbias ? ou(uni(UniformKind::kLodBias, in.unit, 0, 0)) : Opd{};
        auto biased = [&](Opd f) { return sbias ? ov(fadd(f, bias)) : f; };
        if (ms || tg4) {
            mode = isa::LodMode::kAuto; // single level (agx_compile.c:1168-1172), gathers as agx_lod_mode_for_nir
            if (tg4 && fs) out.derivs = true;
        } else if (txf) {
            mode = isa::LodMode::kLodReg;
            lod = ov16(isrc(in.src[1], 0, Use::kReg).v);
        } else if (in.op == O::kTxb) {
            mode = isa::LodMode::kBiasReg;
            lod = half_of(biased(fsrc(in.src[1], 0)));
        } else if (in.op == O::kTxl) {
            mode = isa::LodMode::kLodReg;
            lod = half_of(biased(fsrc(in.src[1], 0)));
        } else if (in.op == O::kTxd && cube) {
            // nir_lower_tex.c lower_gradient_cube_map: the LOD of the face coordinates by the quotient rule
            mode = isa::LodMode::kLodReg;
            lod = half_of(biased(cube_grad_lod(in)));
        } else if (txd) {
            // Gradients scaled by 2^bias for the sampler bias (nir_lower_tex.c lower_sampler_lod_bias)
            mode = isa::LodMode::kGrad;
            const uint32_t gg = L.new_group(2 * tl.dims);
            const Opd scale = sbias ? ov(fun(FUnop::kExp2, bias)) : Opd{};
            for (uint32_t k = 0; k < tl.dims; ++k)
                for (uint32_t j = 0; j < 2; ++j) {
                    const Opd d = fsrc(in.src[1 + j], k);
                    if (sbias) A(LOp::kFMul, d, scale, {}, {}, 0, 0, false, gg + 2 * k + j);
                    else mov(asrc(in.src[1 + j], k, Use::kInt).o, gg + 2 * k + j);
                }
            lod = ov(gg);
        } else if (!fs) {
            mode = isa::LodMode::kLodReg;
            if (sbias) {
                lod = half_of(bias);
            } else {
                const uint32_t h = movi(0);
                L.code.back().d16 = true;
                lod = ov16(h);
            }
        } else {
            out.derivs = true;
            if (sbias) mode = isa::LodMode::kBiasReg, lod = half_of(bias);
        }
        Opd ref;
        if (tl.ref == kRefS1) {
            ref = ov(mov(asrc(in.src[1], 1, Use::kInt).o));
        } else if (tl.ref != kNo) {
            if (txp && tl.ref < 3) ref = ov(fmul(fsrc(in.src[0], tl.ref), rq));
            else ref = ov(mov(asrc(in.src[0], tl.ref, Use::kInt).o));
        }
        // Texel offsets of sampled lookups: 4 bits per coordinate (agx_nir_lower_texture.c), after the reference
        uint32_t packed = 0;
        for (uint32_t k = 0; !txf && k < tl.dims && k < 3; ++k) packed |= (static_cast<uint32_t>(in.offset[k]) & 0xfu) << 4 * k;
        const bool offset = packed != 0;
        Opd ro;
        if (offset) {
            const uint32_t og = L.new_group(ref.k == Opd::K::kNone ? 1 : 2);
            if (ref.k != Opd::K::kNone) mov(ref, og);
            movi(packed, og + (ref.k != Opd::K::kNone ? 1 : 0));
            ro = ov(og);
        } else {
            ro = ref;
        }
        // Gathers write all four components (agx_compile.c:2370-2376), LOD queries two
        uint32_t gather = 0;
        if (tg4) {
            if (tl.ref != kNo) {
                gather = 1;
            } else {
                // sh::validate: the component is an immediate
                const uint32_t idx = in.src[1].index * 4 + sh::swz_comp(in.src[1].swizzle, 0);
                gather = 2 * ((in.src[1].file == sh::File::kImm && idx < m.imm.size() ? m.imm[idx] : 0u) & 3u) + 1;
            }
        }
        const uint32_t mask = tg4 ? 0xfu : lodq ? 0x3u : in.dst.mask & 0xfu;
        Opd r4[4];
        emit_tex(tl, g, lod, ro, mode, mask, txf, in.unit, gather, lodq, ref.k != Opd::K::kNone, offset, r4);
        for (uint32_t c = 0; c < 4; ++c)
            if (in.dst.mask >> c & 1) res[c] = {lodq && c >= 2 ? oimm(0) : r4[c], kNoV, false};
        return true;
    }

    void emit_tex(const TexLayout& tl, uint32_t g, Opd lod, Opd ro, isa::LodMode mode, uint32_t mask, bool txf, uint32_t unit,
                  uint32_t gather, bool lodq, bool compare, bool offset, Opd r4[4]) {
        const uint32_t cnt = static_cast<uint32_t>(__builtin_popcount(mask));
        const uint32_t dg = L.new_group(cnt);
        const At t = emit(LOp::kTex);
        t->d = dg, t->s[0] = ov(g), t->s[1] = lod, t->s[2] = ro;
        t->aux = static_cast<uint32_t>(tl.dim) | mask << 4 | (txf ? 1u : 0u) << 8 | static_cast<uint32_t>(mode) << 12 |
                (compare ? 1u : 0u) << 16 | (offset ? 1u : 0u) << 17 | gather << 18 | (lodq ? 1u : 0u) << 21;
        t->aux2 = unit, t->aux3 = unit;
        emit(LOp::kWait)->aux = 0;
        for (uint32_t c = 0, k = 0; c < 4; ++c) r4[c] = mask >> c & 1 ? ov(dg + k++) : oimm(0);
    }

    // nir_lower_tex.c lower_gradient_cube_map: the major axis selects the face, its derivatives by the quotient rule,
    // LOD = -1 + 0.5 log2(L^2 max(dot(dx, dx), dot(dy, dy))) with L the base level width
    Opd cube_grad_lod(const sh::Inst& in) {
        Opd p[3], dx[3], dy[3], a[3];
        for (uint32_t k = 0; k < 3; ++k) {
            p[k] = fsrc(in.src[0], k), dx[k] = fsrc(in.src[1], k), dy[k] = fsrc(in.src[2], k);
            a[k] = p[k], a[k].abs = true, a[k].neg = false;
        }
        auto fmax = [&](Opd x, Opd y) { return ov(fcsel(FCond::kLt, x, y, y, x)); };
        // z major when |z| >= max(|x|, |y|), else y major when |y| >= max(|x|, |z|), else x major
        const Opd mxy = fmax(a[0], a[1]), mxz = fmax(a[0], a[2]);
        auto pick = [&](const Opd v[3], uint32_t c) {
            static constexpr uint8_t kY[3] = {0, 2, 1}, kX[3] = {1, 2, 0};
            const Opd ysel = ov(fcsel(FCond::kLt, a[1], mxz, v[kX[c]], v[kY[c]]));
            return ov(fcsel(FCond::kLt, a[2], mxy, ysel, v[c]));
        };
        Opd q[3], qx[3], qy[3];
        for (uint32_t c = 0; c < 3; ++c) q[c] = pick(p, c), qx[c] = pick(dx, c), qy[c] = pick(dy, c);
        const Opd rz = ov(fun(FUnop::kRcp, q[2]));
        Opd m[2];
        for (uint32_t j = 0; j < 2; ++j) {
            const Opd* dq = j ? qy : qx;
            const Opd t = ov(fmul(dq[2], rz));
            Opd dot = kflt(0.0f);
            for (uint32_t c = 0; c < 2; ++c) {
                Opd qt = ov(fmul(q[c], t));
                qt.neg = true;
                const Opd d = ov(fmul(rz, ov(fadd(dq[c], qt))));
                dot = c ? ov(fma(d, d, dot)) : ov(fmul(d, d));
            }
            m[j] = dot;
        }
        const Opd w = ov(conv(Conv::kU32ToF, ou(uni(UniformKind::kTexSize, in.unit, 0, 0)), isa::Round::kRte));
        const Opd l2m = ov(fmul(ov(fmul(w, w)), fmax(m[0], m[1])));
        return ov(fma(ov(fun(FUnop::kLog2, l2m)), kflt(0.5f), kflt(-1.0f)));
    }

    // Storage buffer dword at byte address a of binding b: the buffer's address and word index when the dword lies
    // inside (aligned, below the limit), else the scratch bytes and index 0 (sw_compute.cc dword())
    struct MemAddr {
        uint32_t base;
        Opd idx, lo, hi; // the access is inside when lo <u hi
    };
    MemAddr sbuf_addr(uint32_t b, Opd a) {
        const Opd lim = ou(uni(UniformKind::kSbufLimit, b, 0, 0));
        const Opd m = ov(icsel(ICond::kUeq, ov(bitop(kTtAnd, a, oimm(3))), oimm(0), a, kconst(~0u)));
        const uint32_t sb = uni_addr(UniformKind::kSbufAddrLo, UniformKind::kSbufAddrHi, b);
        const uint32_t nb = uni_addr(UniformKind::kNullAddrLo, UniformKind::kNullAddrHi, 0);
        const uint32_t g = L.new_group(2);
        for (uint32_t k = 0; k < 2; ++k) icsel(ICond::kUlt, m, lim, ou(sb + k), ou(nb + k), g + k);
        const Opd idx = ov(icsel(ICond::kUlt, m, lim, ov(bfeil(oimm(0), m, oimm(2))), oimm(0)));
        return {g, idx, m, lim};
    }

    static isa::AtomicOp atomic_op(sh::AtomOp a) {
        using A = sh::AtomOp;
        using H = isa::AtomicOp;
        switch (a) {
        case A::kAdd: return H::kAdd;
        case A::kIMin: return H::kIMin;
        case A::kIMax: return H::kIMax;
        case A::kUMin: return H::kUMin;
        case A::kUMax: return H::kUMax;
        case A::kAnd: return H::kAnd;
        case A::kOr: return H::kOr;
        case A::kXor: return H::kXor;
        case A::kXchg: return H::kXchg;
        case A::kCmpXchg: return H::kCmpXchg;
        }
        return H::kAdd;
    }

    // Old value of a 32-bit device atomic; out of range it goes to the scratch bytes and reads 0
    uint32_t atomic(const MemAddr& ma, sh::AtomOp op, Opd x, Opd cmp, bool ret) {
        const bool cx = op == sh::AtomOp::kCmpXchg;
        const uint32_t data = L.new_group(cx ? 2 : 1);
        mov(x, data);
        if (cx) mov(cmp, data + 1);
        const uint32_t d = ret ? L.new_group(1) : kNoV;
        const At i = emit(LOp::kAtomic);
        i->d = d, i->s[0] = ov(ma.base), i->s[1] = ma.idx, i->s[2] = ov(data), i->aux = static_cast<uint32_t>(atomic_op(op));
        if (!ret) return kNoV;
        emit(LOp::kWait)->aux = 0;
        return icsel(ICond::kUlt, ma.lo, ma.hi, ov(d), oimm(0));
    }

    // Memory ordering of earlier device and image accesses (agx_compile.c:1509-1556 sequence), then the threadgroup
    void barrier(bool exec) {
        emit(LOp::kWait)->aux = 0;
        auto mb = [&](uint32_t a, uint32_t b, uint32_t c) { emit(LOp::kBarrier)->aux = a << 8 | b << 4 | c; };
        mb(1, 2, 9), mb(2, 2, 10), mb(3, 2, 10);
        if (exec) emit(LOp::kBarrier)->aux = 0;
        mb(2, 1, 10), mb(3, 1, 10);
    }

    // Texture reads after image writes: PBE stores, or device memory with mem (fence_pbe/mem_to_tex_agx)
    void image_fence(bool mem) {
        auto mb = [&](uint32_t a, uint32_t b, uint32_t c) { emit(LOp::kBarrier)->aux = a << 8 | b << 4 | c; };
        if (mem) emit(LOp::kWait)->aux = 0, mb(1, 2, 9), mb(2, 2, 9);
        mb(2, 2, 10), mb(3, 2, 10), mb(2, 1, 10), mb(3, 1, 10);
        if (mem) mb(0, 0, 4);
    }

    // Image coordinates: a group of 32-bit words (x, y, layer or z per dim), the bounds test as 1 inside / 0
    struct ImgAccess {
        uint32_t g = kNoV, n = 0;
        isa::TexDim dim = isa::TexDim::k2D;
        Opd c[3], ok;
    };
    bool img_access(const sh::Inst& in, ImgAccess& a) {
        using T = sh::TexTarget;
        using D = isa::TexDim;
        const bool slice = key.img_slice >> in.unit & 1;
        uint32_t dims = 0, layer = kNo;
        switch (in.target) {
        case T::k1D: a.dim = D::k1D, dims = 1; break;
        case T::k1DArray: a.dim = D::k1DArray, dims = 1, layer = 1; break;
        case T::k2D: a.dim = slice ? D::k3D : D::k2D, dims = 2; break;
        case T::k3D: a.dim = D::k3D, dims = 3; break;
        case T::k2DArray: a.dim = D::k2DArray, dims = 2, layer = 2; break; // also cube faces (sh::image_target)
        default: return fail("image target");
        }
        const uint32_t u = in.unit;
        a.n = dims + (layer != kNo || slice ? 1u : 0u);
        a.g = L.new_group(a.n);
        Opd ok = kint(1);
        auto test = [&](Opd v, uint32_t which) { ok = ov(icsel(ICond::kUlt, v, ou(uni(UniformKind::kImgSize, u, which, 0)), ok, oimm(0))); };
        for (uint32_t k = 0; k < dims; ++k) {
            a.c[k] = isrc(in.src[0], k, Use::kNoImm);
            mov(a.c[k], a.g + k);
            test(a.c[k], k);
        }
        if (layer != kNo) {
            a.c[dims] = isrc(in.src[0], layer, Use::kNoImm);
            mov(a.c[dims], a.g + dims);
            test(a.c[dims], 2);
        } else if (slice) {
            mov(ou(uni(UniformKind::kImgSize, u, 3, 0)), a.g + dims);
        }
        a.ok = ok;
        if (u + 1u > out.images) out.images = u + 1u;
        return true;
    }
    const sh::Image* image_decl(uint8_t unit) const {
        for (const sh::Image& im : m.images)
            if (im.unit == unit) return &im;
        return nullptr;
    }
    // Spread the low 7 bits to the even bits (Morton order inside a tile, layout.cc tiled_offset)
    Opd spread7(Opd v) {
        v = ov(bitop(kTtAnd, ov(bitop(kTtOr, v, ov(bfi(oimm(0), v, oimm(4))))), kint(0x0f0f)));
        v = ov(bitop(kTtAnd, ov(bitop(kTtOr, v, ov(bfi(oimm(0), v, oimm(2))))), kint(0x3333)));
        return ov(bitop(kTtAnd, ov(bitop(kTtOr, v, ov(bfi(oimm(0), v, oimm(1))))), kint(0x5555)));
    }

    bool image(const sh::Inst& in, Res* res) {
        using O = sh::Op;
        const sh::Image* im = image_decl(in.unit);
        if (!im || in.unit >= (cs ? gpu::pipe::kMaxImages : gpu::pipe::kMaxGfxImages)) return fail("image unit");
        ImgAccess a;
        if (!img_access(in, a)) return false;
        const uint32_t u = in.unit;
        if (in.op == O::kLdImg) {
            const uint32_t mask = in.dst.mask & 0xfu;
            if (!mask) return true;
            const uint32_t h = movi(0);
            L.code.back().d16 = true;
            const uint32_t dg = L.new_group(static_cast<uint32_t>(__builtin_popcount(mask)));
            const At t = emit(LOp::kTex);
            t->d = dg, t->s[0] = ov(a.g), t->s[1] = ov16(h);
            t->aux = static_cast<uint32_t>(a.dim) | mask << 4 | 1u << 8 | static_cast<uint32_t>(isa::LodMode::kLodReg) << 12 |
                    1u << 22 | (im->writes ? 1u : 0u) << 23;
            t->aux2 = u, t->aux3 = 0;
            emit(LOp::kWait)->aux = 0;
            for (uint32_t c = 0, k = 0; c < 4; ++c) {
                if (!(mask >> c & 1)) continue;
                const Opd outside = c == 3 ? ou(uni(UniformKind::kImgSize, u, 4, 0)) : oimm(0);
                res[c] = R(icsel(ICond::kUeq, a.ok, oimm(0), outside, ov(dg + k++)));
            }
            return true;
        }
        out.stores = true;
        if (in.op == O::kStImg) {
            const uint32_t dg = L.new_group(4);
            for (uint32_t c = 0; c < 4; ++c) mov(asrc(in.src[1], c, Use::kInt).o, dg + c);
            // Stores outside are dropped: the image_write runs only for lanes inside
            any_cf = true;
            emit(LOp::kIf)->s[0] = a.ok;
            const At st = emit(LOp::kImgStore);
            st->s[0] = ov(dg), st->s[1] = ov(a.g), st->aux = static_cast<uint32_t>(a.dim), st->aux2 = u;
            emit(LOp::kEndIf);
            if (img_read >> u & 1) image_fence(false); // later loads see the store (agx_nir_lower_texture.c:24-38)
            return true;
        }
        // Atomics on the texel address (agx_nir_lower_texture.c:723-729 over libagx texture.cl:126-205), R32 formats
        Opd ok = a.ok;
        const Opd fmts = ou(uni(UniformKind::kImgAtom, u, 5, 0));
        ok = ov(icsel(ICond::kUeq, ov(bitop(kTtAnd, fmts, oimm(in.atom == sh::AtomOp::kXchg ? 3 : 1))), oimm(0), oimm(0), ok));
        if (fs) ok = ov(icsel(ICond::kUeq, ov(A(LOp::kGetSr, {}, {}, {}, {}, static_cast<uint32_t>(isa::Sr::kActiveThread))), oimm(0),
                              oimm(0), ok));
        const Opd x = a.c[0];
        const Opd y = a.dim == isa::TexDim::k1D || a.dim == isa::TexDim::k1DArray ? oimm(0) : a.c[1];
        const uint32_t zi = a.dim == isa::TexDim::k1DArray ? 1u : 2u;
        const Opd z = a.dim == isa::TexDim::k1D || (a.dim == isa::TexDim::k2D) || (key.img_slice >> u & 1) ? oimm(0) : a.c[zi];
        const Opd ltw = ou(uni(UniformKind::kImgAtom, u, 1, 0)), lth = ou(uni(UniformKind::kImgAtom, u, 2, 0));
        const Opd tx = ov(bfeil(oimm(0), x, ltw)), ty = ov(bfeil(oimm(0), y, lth));
        const Opd ix = ov(iadd(x, ov(bfi(oimm(0), tx, ltw)), true)), iy = ov(iadd(y, ov(bfi(oimm(0), ty, lth)), true));
        const Opd mort = ov(bitop(kTtOr, spread7(ix), ov(bfi(oimm(0), spread7(iy), oimm(1)))));
        Opd e = ov(imad(ty, ou(uni(UniformKind::kImgAtom, u, 3, 0)), mort));
        e = ov(imad(tx, ou(uni(UniformKind::kImgAtom, u, 4, 0)), e));
        if (z.k != Opd::K::kImm) e = ov(imad(z, ou(uni(UniformKind::kImgAtom, u, 0, 0)), e));
        const uint32_t ib = uni_addr(UniformKind::kImgAddrLo, UniformKind::kImgAddrHi, u);
        const uint32_t nb = uni_addr(UniformKind::kNullAddrLo, UniformKind::kNullAddrHi, 0);
        MemAddr ma;
        ma.base = L.new_group(2);
        for (uint32_t k = 0; k < 2; ++k) icsel(ICond::kUeq, ok, oimm(0), ou(nb + k), ou(ib + k), ma.base + k);
        ma.idx = ov(icsel(ICond::kUeq, ok, oimm(0), oimm(0), e));
        ma.lo = oimm(0), ma.hi = ok;
        const Opd val = isrc(in.src[1], 0), cmp = in.atom == sh::AtomOp::kCmpXchg ? isrc(in.src[2], 0) : Opd{};
        const uint32_t old = atomic(ma, in.atom, val, cmp, in.dst.mask & 0xf);
        if (img_read >> u & 1) image_fence(true); // agx_compile.c:1566-1579
        for (uint32_t c = 0; c < 4; ++c)
            if (in.dst.mask >> c & 1) res[c] = R(c ? movi(0) : old);
        return true;
    }

    bool mem(const sh::Inst& in, Res* res) {
        using O = sh::Op;
        if (in.op == O::kLdImg || in.op == O::kStImg || in.op == O::kAtomImg) return image(in, res);
        if (in.op != O::kLdG && in.op != O::kStG && in.op != O::kAtomG) return fail("operation not supported by the AGX backend");
        if (in.unit >= (cs ? gpu::pipe::kMaxStorageBufs : gpu::pipe::kMaxGfxStorageBufs)) return fail("storage buffer binding");
        if (in.op == O::kAtomG) {
            out.stores = true;
            Opd a = isrc(in.src[0], 0, Use::kNoImm);
            // Helper invocations: the hardware drops their plain stores only (agx_nir_lower_frag_sidefx.c:67-72)
            if (fs) a = ov(icsel(ICond::kUeq, ov(A(LOp::kGetSr, {}, {}, {}, {}, static_cast<uint32_t>(isa::Sr::kActiveThread))), oimm(0),
                                 kconst(~0u), a));
            const MemAddr ma = sbuf_addr(in.unit, a);
            const Opd x = isrc(in.src[1], 0), cmp = in.atom == sh::AtomOp::kCmpXchg ? isrc(in.src[2], 0) : Opd{};
            const uint32_t old = atomic(ma, in.atom, x, cmp, in.dst.mask & 0xf);
            for (uint32_t c = 0; c < 4; ++c)
                if (in.dst.mask >> c & 1) res[c] = R(c ? movi(0) : old);
            return true;
        }
        const bool st = in.op == O::kStG;
        if (st) out.stores = true;
        const uint32_t mask = st ? in.dst.mask : in.dst.mask & 0xfu;
        const Opd a = isrc(in.src[0], 0, Use::kNoImm);
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(mask >> c & 1)) continue;
            const Opd ac = c ? ov(iadd(a, oimm(4 * c))) : a;
            const MemAddr ma = sbuf_addr(in.unit, ac);
            if (st) {
                const Opd data = asrc(in.src[1], c, Use::kReg).o; // its move goes ahead of the store
                const At i = emit(LOp::kStore);
                i->s[0] = ov(ma.base), i->s[1] = ma.idx, i->s[2] = data;
                i->aux = static_cast<uint32_t>(isa::MemFmt::kI32), i->aux2 = 1;
                continue;
            }
            const uint32_t g = L.new_group(1);
            const At i = emit(LOp::kLoad);
            i->d = g, i->s[0] = ov(ma.base), i->s[1] = ma.idx, i->aux = static_cast<uint32_t>(isa::MemFmt::kI32), i->aux2 = 1;
            emit(LOp::kWait)->aux = 0;
            res[c] = R(icsel(ICond::kUlt, ma.lo, ma.hi, ov(g), oimm(0)));
        }
        return true;
    }

    // Threadgroup memory: a dword at byte a + 4c inside the module's shared bytes, else the scratch bytes after
    // them (loads 0, stores dropped, sw_compute.cc dword()); 16-bit byte addresses (agx_nir_lower_shared_bitsize.c)
    Opd shared_addr(Opd a, Opd& inside) {
        const uint32_t lim = m.shared_bytes >= 4 ? m.shared_bytes - 3 : 0u;
        const Opd al = ov(icsel(ICond::kUeq, ov(bitop(kTtAnd, a, oimm(3))), oimm(0), a, kconst(~0u)));
        inside = ov(icsel(ICond::kUlt, al, kint(lim), oimm(1), oimm(0)));
        return ov16(icsel(ICond::kUlt, al, kint(lim), al, kint((m.shared_bytes + 3) & ~3u)));
    }

    bool shared(const sh::Inst& in, Res* res) {
        using O = sh::Op;
        if (!cs) return fail("shared memory outside compute shaders");
        out.local_bytes = ((m.shared_bytes + 3) & ~3u) + 16;
        const Opd a = isrc(in.src[0], 0, Use::kNoImm);
        if (in.op == O::kAtomS) {
            Opd inside;
            const Opd ad = shared_addr(a, inside);
            const bool cx = in.atom == sh::AtomOp::kCmpXchg, ret = in.dst.mask & 0xf;
            const uint32_t data = L.new_group(cx ? 2 : 1);
            mov(isrc(in.src[1], 0), data);
            if (cx) mov(isrc(in.src[2], 0), data + 1);
            const uint32_t d = ret ? L.new_group(1) : kNoV;
            const At i = emit(LOp::kLocalAtomic);
            i->d = d, i->s[0] = ad, i->s[1] = ov(data), i->aux = static_cast<uint32_t>(atomic_op(in.atom));
            for (uint32_t c = 0; c < 4; ++c)
                if (in.dst.mask >> c & 1) res[c] = R(c ? movi(0) : icsel(ICond::kUeq, inside, oimm(0), oimm(0), ov(d)));
            return true;
        }
        const bool st = in.op == O::kStS;
        const uint32_t mask = st ? in.dst.mask : in.dst.mask & 0xfu;
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(mask >> c & 1)) continue;
            Opd inside;
            const Opd ad = shared_addr(c ? ov(iadd(a, oimm(4 * c))) : a, inside);
            if (st) {
                const Opd data = asrc(in.src[1], c, Use::kReg).o;
                const At i = emit(LOp::kLocalStore);
                i->s[0] = ad, i->s[1] = data;
                continue;
            }
            const uint32_t d = L.new_vreg();
            const At ll = emit(LOp::kLocalLoad);
            ll->d = d, ll->s[0] = ad;
            res[c] = R(icsel(ICond::kUeq, inside, oimm(0), oimm(0), ov(d)));
        }
        return true;
    }

    // Compute inputs: thread and threadgroup positions from special registers, group counts from the grid words
    bool cs_inputs() {
        using S = isa::Sr;
        for (uint32_t i = 0; i < m.inputs.size(); ++i) {
            const sh::Io& io = m.inputs[i];
            if ((io.sem == sh::Sem::kLocalId || io.sem == sh::Sem::kGlobalId || io.sem == sh::Sem::kLocalIndex) && io.index)
                return fail("compute input sets");
            auto sr = [&](uint32_t base, uint32_t n) {
                for (uint32_t c = 0; c < 4; ++c)
                    ins[i * 4 + c] = c < n ? A(LOp::kGetSr, {}, {}, {}, {}, base + c) : movi(0);
            };
            switch (io.sem) {
            case sh::Sem::kLocalId: sr(static_cast<uint32_t>(S::kThreadPosInThreadgroupX), 3); break;
            case sh::Sem::kGroupId: sr(static_cast<uint32_t>(S::kThreadgroupPosX), 3); break;
            case sh::Sem::kGlobalId: sr(static_cast<uint32_t>(S::kThreadPosInGridX), 3); break;
            case sh::Sem::kLocalIndex: sr(static_cast<uint32_t>(S::kThreadIndexInThreadgroup), 1); break;
            case sh::Sem::kNumGroups: {
                // agx_nir_lower_sysvals.c:219-220: the grid words, the indirect buffer for indirect dispatches
                const uint32_t g = L.new_group(3);
                const At ld = emit(LOp::kLoad);
                ld->d = g, ld->s[0] = ou(uni_addr(UniformKind::kGridAddrLo, UniformKind::kGridAddrHi, 0)), ld->s[1] = oimm(0);
                ld->aux = static_cast<uint32_t>(isa::MemFmt::kI32), ld->aux2 = 7;
                emit(LOp::kWait)->aux = 0;
                for (uint32_t c = 0; c < 4; ++c) ins[i * 4 + c] = c < 3 ? mov(ov(g + c)) : movi(0);
                break;
            }
            default: return fail("compute shader input");
            }
        }
        return true;
    }

    bool inst(const sh::Inst& in) {
        using O = sh::Op;
        Res res[4];
        const uint8_t mask = in.dst.mask;
        const sh::Src *s0 = &in.src[0], *s1 = &in.src[1], *s2 = &in.src[2];
        auto each = [&](auto fn) {
            for (uint32_t c = 0; c < 4; ++c)
                if (mask >> c & 1) res[c] = fn(c);
        };
        const bool sat = in.dst.sat;
        bool fl = true;
        switch (in.op) {
        case O::kNop: return true;
        case O::kMov:
            if (sat) each([&](uint32_t c) { return RS(fadd(fsrc(*s0, c), oimm(0), true)); });
            else each([&](uint32_t c) { return asrc(*s0, c, Use::kInt); });
            break;
        case O::kSel:
            each([&](uint32_t c) {
                const Opd cond = isrc(*s0, c);
                const Opd b = asrc(*s1, c, Use::kInt).o, e = asrc(*s2, c, Use::kInt).o;
                return R(icsel(ICond::kUeq, cond, oimm(0), e, b));
            });
            break;
        case O::kAdd: each([&](uint32_t c) { return RS(fadd(fsrc(*s0, c), fsrc(*s1, c), sat)); }); break;
        case O::kMul: each([&](uint32_t c) { return RS(fmul(fsrc(*s0, c), fsrc(*s1, c), sat)); }); break;
        case O::kMad:
            each([&](uint32_t c) {
                if (in.exact) return RS(fadd(ov(fmul(fsrc(*s0, c), fsrc(*s1, c))), fsrc(*s2, c), sat));
                return RS(fma(fsrc(*s0, c), fsrc(*s1, c), fsrc(*s2, c), sat));
            });
            break;
        case O::kDiv: each([&](uint32_t c) { return RS(fmul(fsrc(*s0, c), ov(fun(FUnop::kRcp, fsrc(*s1, c))), sat)); }); break;
        case O::kDp2: case O::kDp3: case O::kDp4: {
            const uint32_t nc = in.op == O::kDp2 ? 2 : in.op == O::kDp3 ? 3 : 4;
            uint32_t acc = fmul(fsrc(*s0, 0), fsrc(*s1, 0), sat && nc == 1);
            for (uint32_t k = 1; k < nc; ++k) acc = fma(fsrc(*s0, k), fsrc(*s1, k), ov(acc), sat && k + 1 == nc);
            const Res r = RS(acc);
            each([&](uint32_t) { return r; });
            break;
        }
        case O::kMin: case O::kMax:
            each([&](uint32_t c) {
                const Opd a = fsel_src(*s0, c), b = fsel_src(*s1, c);
                const uint32_t t = fcsel(in.op == O::kMin ? FCond::kLt : FCond::kGt, b, a, b, a);
                return R(fcsel(FCond::kEq, a, a, ov(t), b));
            });
            break;
        case O::kRcp: each([&](uint32_t c) { return RS(fun(FUnop::kRcp, fsrc(*s0, c), sat)); }); break;
        case O::kRsq: each([&](uint32_t c) { return RS(fun(FUnop::kRsqrt, fsrc(*s0, c), sat)); }); break;
        case O::kSqrt:
            each([&](uint32_t c) { return RS(fmul(ov(fun(FUnop::kRsqrtSpecial, fsrc(*s0, c))), fsrc(*s0, c), sat)); });
            break;
        case O::kExp2: each([&](uint32_t c) { return RS(fun(FUnop::kExp2, fsrc(*s0, c), sat)); }); break;
        case O::kLog2: each([&](uint32_t c) { return RS(fun(FUnop::kLog2, fsrc(*s0, c), sat)); }); break;
        case O::kPow:
            each([&](uint32_t c) {
                return RS(fun(FUnop::kExp2, ov(fmul(fsrc(*s1, c), ov(fun(FUnop::kLog2, fsrc(*s0, c))))), sat));
            });
            break;
        case O::kSin: case O::kCos:
            // applegpu sin_pt_1 / sin_pt_2: angle reduced to [0, 4) as 4 fract(x / tau)
            each([&](uint32_t c) {
                const Opd inv_tau = kflt(0.159154943f);
                const uint32_t t = in.op == O::kSin ? fmul(fsrc(*s0, c), inv_tau) : fma(fsrc(*s0, c), inv_tau, kflt(0.25f));
                Opd fl_t = ov(fun(FUnop::kFloor, ov(t)));
                fl_t.neg = true;
                const uint32_t r4 = fmul(ov(fadd(ov(t), fl_t)), kflt(4.0f));
                const uint32_t p1 = fun(FUnop::kSinPt1, ov(r4));
                const uint32_t p2 = fun(FUnop::kSinPt2, ov(p1));
                return RS(fmul(ov(p1), ov(p2), sat));
            });
            break;
        case O::kFloor: each([&](uint32_t c) { return RS(fun(FUnop::kFloor, fsrc(*s0, c), sat)); }); break;
        case O::kCeil: each([&](uint32_t c) { return RS(fun(FUnop::kCeil, fsrc(*s0, c), sat)); }); break;
        case O::kTrunc: each([&](uint32_t c) { return RS(fun(FUnop::kTrunc, fsrc(*s0, c), sat)); }); break;
        case O::kRound: each([&](uint32_t c) { return RS(fun(FUnop::kRint, fsrc(*s0, c), sat)); }); break;
        case O::kFract:
            each([&](uint32_t c) {
                Opd f = ov(fun(FUnop::kFloor, fsrc(*s0, c)));
                f.neg = true;
                return RS(fadd(fsrc(*s0, c), f, sat));
            });
            break;
        case O::kSign:
            each([&](uint32_t c) {
                const Opd x = fsrc(*s0, c);
                const uint32_t t = fcsel(FCond::kLt, x, oimm(0), kconst(f2u(-1.0f)), oimm(0));
                return R(fcsel(FCond::kGt, x, oimm(0), kconst(f2u(1.0f)), ov(t)));
            });
            break;
        case O::kDdx: case O::kDdy:
            if (fs) out.derivs = true;
            each([&](uint32_t c) {
                if (!fs) return R(movi(0));
                return RS(fun(in.op == O::kDdx ? FUnop::kDfdx : FUnop::kDfdy, fsrc(*s0, c), sat));
            });
            break;
        case O::kSlt: case O::kSle: case O::kSeq: case O::kSne: case O::kSge: case O::kSgt:
            fl = false;
            each([&](uint32_t c) {
                Opd a = fsrc(*s0, c), b = fsrc(*s1, c);
                if (in.op == O::kSge || in.op == O::kSgt) {
                    const Opd t = a;
                    a = b, b = t;
                }
                const Opd t = kconst(kTrue);
                switch (in.op) {
                case O::kSlt: case O::kSgt: return R(fcsel(FCond::kLt, a, b, t, oimm(0)));
                case O::kSeq: return R(fcsel(FCond::kEq, a, b, t, oimm(0)));
                case O::kSne: return R(fcsel(isa::inv(FCond::kEq), a, b, t, oimm(0)));
                default: {
                    const uint32_t lt = fcsel(FCond::kLt, a, b, t, oimm(0));
                    return R(fcsel(FCond::kEq, a, b, t, ov(lt)));
                }
                }
            });
            break;
        case O::kIAdd: fl = false; each([&](uint32_t c) { return R(iadd(isrc(*s0, c), isrc(*s1, c))); }); break;
        case O::kISub: fl = false; each([&](uint32_t c) { return R(iadd(isrc(*s0, c), isrc(*s1, c), true)); }); break;
        case O::kIMul: fl = false; each([&](uint32_t c) { return R(imad(isrc(*s0, c), isrc(*s1, c), oimm(0))); }); break;
        case O::kINeg: fl = false; each([&](uint32_t c) { return R(iadd(oimm(0), isrc(*s0, c), true)); }); break;
        case O::kIAbs: fl = false; each([&](uint32_t c) { return R(iabs(isrc(*s0, c))); }); break;
        case O::kIMin: case O::kIMax: case O::kUMin: case O::kUMax:
            fl = false;
            each([&](uint32_t c) {
                const ICond cc = in.op == O::kIMin ? ICond::kSlt : in.op == O::kIMax ? ICond::kSgt : in.op == O::kUMin ? ICond::kUlt : ICond::kUgt;
                const Opd a = isrc(*s0, c), b = isrc(*s1, c);
                return R(icsel(cc, a, b, a, b));
            });
            break;
        case O::kUDiv: case O::kUMod:
            fl = false;
            each([&](uint32_t c) {
                uint32_t q = kNoV, r = kNoV;
                udivmod(isrc(*s0, c, Use::kNoImm), isrc(*s1, c, Use::kNoImm), in.op == O::kUDiv ? &q : nullptr, in.op == O::kUMod ? &r : nullptr);
                return R(in.op == O::kUDiv ? q : r);
            });
            break;
        case O::kIDiv: case O::kIMod:
            fl = false;
            each([&](uint32_t c) {
                const Opd a = isrc(*s0, c, Use::kNoImm), b = isrc(*s1, c, Use::kNoImm);
                const Opd aa = ov(iabs(a)), ab = ov(iabs(b));
                uint32_t q = kNoV, r = kNoV;
                if (in.op == O::kIDiv) {
                    udivmod(aa, ab, &q, nullptr);
                    const uint32_t sg = bitop(kTtXor, a, b);
                    return R(icsel(ICond::kSlt, ov(sg), oimm(0), ov(iadd(oimm(0), ov(q), true)), ov(q)));
                }
                udivmod(aa, ab, nullptr, &r);
                return R(icsel(ICond::kSlt, a, oimm(0), ov(iadd(oimm(0), ov(r), true)), ov(r)));
            });
            break;
        case O::kShl: case O::kIShr: case O::kUShr:
            fl = false;
            each([&](uint32_t c) {
                Opd n = isrc(*s1, c);
                n = n.k == Opd::K::kImm ? oimm(n.v & 31u) : ov(bitop(kTtAnd, n, oimm(31)));
                const Opd a = isrc(*s0, c);
                if (in.op == O::kShl) return R(bfi(oimm(0), a, n));
                if (in.op == O::kUShr) return R(bfeil(oimm(0), a, n));
                return R(asr(a, n));
            });
            break;
        case O::kAnd: fl = false; each([&](uint32_t c) { return R(bitop(kTtAnd, isrc(*s0, c), isrc(*s1, c))); }); break;
        case O::kOr: fl = false; each([&](uint32_t c) { return R(bitop(kTtOr, isrc(*s0, c), isrc(*s1, c))); }); break;
        case O::kXor: fl = false; each([&](uint32_t c) { return R(bitop(kTtXor, isrc(*s0, c), isrc(*s1, c))); }); break;
        case O::kNot: fl = false; each([&](uint32_t c) { return R(bitop(kTtNot, isrc(*s0, c), oimm(0))); }); break;
        case O::kILt: case O::kIGe: case O::kIEq: case O::kINe: case O::kULt: case O::kUGe:
            fl = false;
            each([&](uint32_t c) {
                const ICond cc = in.op == O::kILt ? ICond::kSlt : in.op == O::kIGe ? isa::inv(ICond::kSlt)
                               : in.op == O::kIEq ? ICond::kUeq : in.op == O::kINe ? isa::inv(ICond::kUeq)
                               : in.op == O::kULt ? ICond::kUlt : isa::inv(ICond::kUlt);
                return R(icsel(cc, isrc(*s0, c), isrc(*s1, c), kconst(kTrue), oimm(0)));
            });
            break;
        case O::kI2F: case O::kU2F:
            fl = false;
            each([&](uint32_t c) {
                return R(conv(in.op == O::kI2F ? Conv::kS32ToF : Conv::kU32ToF, isrc(*s0, c, Use::kNoImm), isa::Round::kRte));
            });
            break;
        case O::kF2I: case O::kF2U:
            fl = false;
            each([&](uint32_t c) {
                return R(conv(in.op == O::kF2I ? Conv::kFToS32 : Conv::kFToU32, isrc(*s0, c, Use::kNoImm), isa::Round::kRtz));
            });
            break;
        case O::kTex: case O::kTxb: case O::kTxl: case O::kTxp: case O::kTxd: case O::kTxf: case O::kTxs: case O::kTg4:
        case O::kLodq:
            fl = false;
            if (!tex(in, res)) return false;
            break;
        case O::kIf: {
            any_cf = true;
            const Opd c = isrc(*s0, 0);
            emit(LOp::kIf)->s[0] = c;
            return cf.push(1) || fail("out of memory");
        }
        case O::kElse: emit(LOp::kElse); return true;
        case O::kEndIf:
            emit(LOp::kEndIf);
            cf.pop();
            return true;
        case O::kLoop:
            any_cf = true;
            emit(LOp::kLoop);
            return cf.push(2) || fail("out of memory");
        case O::kEndLoop:
            emit(LOp::kEndLoop);
            cf.pop();
            return true;
        case O::kBreak:
            r0l(ifs_in_loop() + 2);
            emit(LOp::kBreak);
            return true;
        case O::kCont:
            r0l(ifs_in_loop() + 1);
            emit(LOp::kCont);
            return true;
        case O::kKill:
            if (!fs) return fail("kill outside fragment shaders");
            any_cf = true, out.kills = true;
            if (s0->file != sh::File::kNone) emit(LOp::kIf)->s[0] = isrc(*s0, 0);
            if (!early) emit(LOp::kDiscard); // after early tests the exit alone keeps the colour
            r0l(kKilledMask);
            emit(LOp::kExit);
            if (s0->file != sh::File::kNone) emit(LOp::kEndIf);
            return true;
        case O::kRet:
            any_cf = true, ret = true;
            r0l(depth() + 1);
            emit(LOp::kExit);
            return true;
        case O::kMemBar: case O::kBarrier:
            barrier(in.op == O::kBarrier && cs);
            return true;
        case O::kLdG: case O::kStG: case O::kAtomG: case O::kLdImg: case O::kStImg: case O::kAtomImg:
            fl = false;
            if (!mem(in, res)) return false;
            break;
        case O::kLdS: case O::kStS: case O::kAtomS:
            fl = false;
            if (!shared(in, res)) return false;
            break;
        default: return fail("operation not supported by the AGX backend");
        }
        return commit(in, res, fl);
    }

    // Stream output: primitive p, vertex j and instance i of thread (t, i) and the draw's vertex and instance index;
    // threads past the primitives shade a vertex of the last one and store nothing
    // remap: a vertex shader drawing a list, t and i its vertex and instance index
    bool so_ids(uint32_t& vid, uint32_t& iid, uint32_t t = kNoV, uint32_t i = kNoV) {
        SoPattern pat;
        const bool adj = key.so.vpp > so_vpp(key.so.prim);
        if (!so_pattern(key.so.prim, key.so.flat_first, adj, pat) || pat.vpp != key.so.vpp) return fail("stream output topology");
        if (t == kNoV) {
            t = A(LOp::kGetSr, {}, {}, {}, {}, static_cast<uint32_t>(isa::Sr::kThreadPosInGridX));
            i = A(LOp::kGetSr, {}, {}, {}, {}, static_cast<uint32_t>(isa::Sr::kThreadPosInGridY));
        }
        so_i = i;
        uint32_t p = t, j = kNoV;
        if (pat.vpp > 1) udivmod(ov(t), kint(pat.vpp), &p, &j);
        else j = movi(0);
        const Opd prims = ou(uni(UniformKind::kSoPrims, 0, 0, 0));
        so_ok = icsel(ICond::kUlt, ov(p), prims, oimm(1), oimm(0));
        so_p = icsel(ICond::kUlt, ov(p), prims, ov(p), ov(iadd(prims, oimm(1), true)));
        so_j = j;
        // Restart: run r with base[r] <= p < base[r + 1] by binary search, p counted from its base and positions
        // from its start (enc::SoRun: base, start, count)
        uint32_t lp = so_p;
        Opd count = ou(uni(UniformKind::kSoCount, 0, 0, 0)), first = ou(uni(UniformKind::kSoFirst, 0, 0, 0));
        if (key.so.run_steps) {
            const uint32_t tab = uni_addr(UniformKind::kSoRunsAddrLo, UniformKind::kSoRunsAddrHi, 0);
            const Opd nr = ou(uni(UniformKind::kSoRuns, 0, 0, 0));
            uint32_t lo = movi(0);
            for (int s = key.so.run_steps - 2; s >= 0; --s) {
                const uint32_t c = iadd(ov(lo), kint(1u << s));
                const uint32_t ci = icsel(ICond::kUlt, ov(c), nr, ov(c), oimm(0));
                const uint32_t at = imad(ov(ci), oimm(4), oimm(0)), g = L.new_group(1);
                const At ld = emit(LOp::kLoad);
                ld->d = g, ld->s[0] = ou(tab), ld->s[1] = ov(at);
                ld->aux = static_cast<uint32_t>(isa::MemFmt::kI32), ld->aux2 = 1;
                emit(LOp::kWait)->aux = 0;
                const uint32_t t = icsel(ICond::kUgt, ov(g), ov(so_p), ov(lo), ov(c));
                lo = icsel(ICond::kUlt, ov(c), nr, ov(t), ov(lo));
            }
            const uint32_t at = imad(ov(lo), oimm(4), oimm(0)), g = L.new_group(3);
            const At ld = emit(LOp::kLoad);
            ld->d = g, ld->s[0] = ou(tab), ld->s[1] = ov(at);
            ld->aux = static_cast<uint32_t>(isa::MemFmt::kI32), ld->aux2 = 0x7;
            emit(LOp::kWait)->aux = 0;
            lp = iadd(ov(so_p), ov(g), true);
            first = ov(iadd(first, ov(g + 1))), count = ov(g + 2);
        }
        const uint32_t par = bitop(kTtAnd, ov(lp), oimm(1));
        bool pivot = false;
        auto entry = [&](uint32_t c) {
            const int a = pat.row[0][c], b = pat.row[1][c];
            pivot |= a == -1 || b == -1;
            const Opd oa = kint(static_cast<uint32_t>(a)), ob = kint(static_cast<uint32_t>(b));
            return a == b ? oa : ov(icsel(ICond::kUeq, ov(par), oimm(0), oa, ob));
        };
        Opd e = entry(pat.vpp - 1);
        for (int c = static_cast<int>(pat.vpp) - 2; c >= 0; --c) e = ov(icsel(ICond::kUeq, ov(j), oimm(static_cast<uint32_t>(c)), entry(c), e));
        Opd base = ov(lp);
        if (pat.shift) base = ov(asr(base, oimm(pat.shift)));
        if (pat.mul != 1) base = ov(imad(base, oimm(pat.mul), oimm(0)));
        uint32_t k = iadd(base, e);
        if (pivot) k = icsel(ICond::kUeq, e, kint(~0u), oimm(0), ov(k));
        if (pat.wrap) k = icsel(ICond::kUeq, ov(k), count, oimm(0), ov(k));
        if (pat.strip_adj) {
            // strip_adj_fix: the last triangle of a run has lp + 3 = positions / 2
            k = icsel(ICond::kUeq, ov(j), oimm(1), ov(icsel(ICond::kUeq, ov(lp), oimm(0), oimm(1), ov(k))), ov(k));
            const uint32_t jl = icsel(ICond::kUeq, ov(par), oimm(0), oimm(3), oimm(5));
            const uint32_t last = icsel(ICond::kUeq, ov(iadd(ov(lp), oimm(3))), ov(asr(count, oimm(1))), ov(iadd(ov(k), oimm(1), true)), ov(k));
            k = icsel(ICond::kUeq, ov(j), ov(jl), ov(last), ov(k));
        }
        const uint32_t at = iadd(ov(k), first);
        if (!key.so.index_bytes) {
            vid = at;
        } else {
            const uint8_t ib = key.so.index_bytes;
            if (ib != 1 && ib != 2 && ib != 4) return fail("index size");
            const isa::MemFmt f = ib == 1 ? isa::MemFmt::kI8 : ib == 2 ? isa::MemFmt::kI16 : isa::MemFmt::kI32;
            const uint32_t addr = uni_addr(UniformKind::kIndexAddrLo, UniformKind::kIndexAddrHi, 0);
            const uint32_t g = L.new_group(1);
            const At ld = emit(LOp::kLoad);
            ld->d = g, ld->s[0] = ou(addr), ld->s[1] = ov(at), ld->aux = static_cast<uint32_t>(f), ld->aux2 = 1;
            emit(LOp::kWait)->aux = 0;
            vid = iadd(ov(g), ou(uni(UniformKind::kSoBaseVertex, 0, 0, 0)));
        }
        iid = so_i;
        return true;
    }

    // Stream output stores: vertex (i P + p) vpp + j of each buffer from its start while i P + p is below the
    // primitives written; others go to the scratch bytes
    bool so_outputs() {
        const uint32_t nb = key.so.nbuf, vpp = key.so.vpp;
        if (!nb || nb > abi::kPipeMaxStreamBuffers) return fail("stream output buffers");
        const uint32_t q = imad(ov(so_i), ou(uni(UniformKind::kSoPrims, 0, 0, 0)), ov(so_p));
        const uint32_t en = icsel(ICond::kUlt, ov(q), ou(uni(UniformKind::kSoWritten, 0, 0, 0)), ov(so_ok), oimm(0));
        const uint32_t vtx = imad(ov(q), kint(vpp), ov(so_j));
        const uint32_t null = uni_addr(UniformKind::kNullAddrLo, UniformKind::kNullAddrHi, 0);
        uint32_t base[abi::kPipeMaxStreamBuffers], byte[abi::kPipeMaxStreamBuffers];
        for (uint32_t b = 0; b < nb; ++b) {
            const uint32_t addr = uni_addr(UniformKind::kSoAddrLo, UniformKind::kSoAddrHi, b);
            base[b] = L.new_group(2);
            for (uint32_t k = 0; k < 2; ++k) icsel(ICond::kUeq, ov(en), oimm(0), ou(null + k), ou(addr + k), base[b] + k);
            byte[b] = imad(ov(vtx), ou(uni(UniformKind::kSoStride, b, 0, 0)), oimm(0));
        }
        for (const SoDecl& d : key.so.decls) {
            if (d.buffer >= nb || !d.count || d.first + d.count > 4 || d.offset & 3) return fail("stream output declaration");
            uint32_t o = kNoV;
            for (uint32_t k = 0; k < m.outputs.size(); ++k)
                if (m.outputs[k].sem == d.sem && m.outputs[k].index == d.index) o = k;
            for (uint32_t c = 0; c < d.count; ++c) {
                const uint32_t v = o != kNoV ? mov(ov(outs[o * 4 + d.first + c])) : movi(0);
                const Opd at = ov(iadd(ov(byte[d.buffer]), kint(d.offset + 4u * c)));
                const uint32_t idx = icsel(ICond::kUeq, ov(en), oimm(0), oimm(0), ov(bfeil(oimm(0), at, oimm(2))));
                const At st = emit(LOp::kStore);
                st->s[0] = ov(base[d.buffer]), st->s[1] = ov(idx), st->s[2] = ov(v);
                st->aux = static_cast<uint32_t>(isa::MemFmt::kI32), st->aux2 = 1;
            }
        }
        out.stores = true;
        return true;
    }

    // Line list vertex t of key.line_vs per segment (line_vs()): the segment's ends 2 s and 2 s + 1 of the source
    // pattern; quads take corners 0, 1, 2 and 2, 1, 3 as two triangles
    bool line_ids(uint32_t t, uint32_t i) {
        uint32_t seg = kNoV, r = kNoV;
        if (key.line_vs == 2) {
            seg = asr(ov(t), oimm(1)), r = bitop(kTtAnd, ov(t), oimm(1));
        } else {
            if (key.line_vs != 6) return fail("line corners");
            udivmod(ov(t), kint(6), &seg, &r);
            const uint32_t c45 = icsel(ICond::kUeq, ov(r), oimm(4), oimm(1), oimm(3));
            r = icsel(ICond::kUlt, ov(r), oimm(3), ov(r), ov(icsel(ICond::kUeq, ov(r), oimm(3), oimm(2), ov(c45))));
        }
        const uint32_t t0 = iadd(ov(seg), ov(seg)), t1 = iadd(ov(t0), oimm(1));
        uint32_t v0 = kNoV, v1 = kNoV, iid = kNoV;
        if (!so_ids(v1, iid, t1, i) || !so_ids(v0, iid, t0, i)) return false;
        return vs_inputs(v0, iid, v1, conv(Conv::kU32ToF, ov(r), isa::Round::kRte));
    }

    // Vertex shader inputs: the shader loads attributes itself from vertex or instance index; line_vs() variants
    // those of the segment's end at kLineEndLoc from vid_end, the corner number at kLineCornerLoc
    bool vs_inputs(uint32_t vid, uint32_t iid, uint32_t vid_end = kNoV, uint32_t corner = kNoV) {
        for (uint32_t i = 0; i < m.inputs.size(); ++i) {
            const sh::Io& io = m.inputs[i];
            uint32_t loc = io.index, at = vid;
            if (key.line_vs && io.sem == sh::Sem::kGeneric) {
                if (io.index == gpu::core::util::kLineCornerLoc) {
                    ins[i * 4] = corner;
                    for (uint32_t c = 1; c < 4; ++c) ins[i * 4 + c] = movi(0);
                    continue;
                }
                if (io.index & gpu::core::util::kLineEndLoc) loc = io.index & ~gpu::core::util::kLineEndLoc, at = vid_end;
            }
            if (io.sem == sh::Sem::kVertexId || io.sem == sh::Sem::kInstanceId) {
                ins[i * 4] = io.sem == sh::Sem::kVertexId ? vid : iid;
                for (uint32_t c = 1; c < 4; ++c) ins[i * 4 + c] = movi(0);
                continue;
            }
            if (io.sem != sh::Sem::kGeneric) return fail("vertex shader input");
            if (loc >= kMaxAttribs) return fail("attribute location");
            const VertexAttrib& a = key.attribs[loc];
            if (!a.used) {
                for (uint32_t c = 0; c < 4; ++c) ins[i * 4 + c] = movi(c == 3 ? f2u(1.0f) : 0u);
                continue;
            }
            const uint32_t item = isa::mem_fmt_item(a.fmt);
            if (a.comps < 1 || a.comps > 4 || a.stride % item) return fail("attribute layout");
            Opd elem = ov(at);
            if (a.divisor) {
                elem = ov(iid);
                if (a.divisor > 1) {
                    uint32_t q = kNoV;
                    udivmod(ov(iid), kconst(a.divisor), &q, nullptr);
                    elem = ov(q);
                }
                // counted from the base instance, which gl_InstanceID leaves out (ARB_base_instance)
                elem = ov(iadd(elem, ou(uni(UniformKind::kBaseInstance, 0, 0, 0))));
            }
            const uint32_t base = uni_addr(UniformKind::kAttribAddrLo, UniformKind::kAttribAddrHi, loc);
            const uint32_t g = L.new_group(a.comps);
            Opd off;
            if (a.stride) off = ov(imad(elem, kint(a.stride / item), oimm(0)));
            const At ld = emit(LOp::kLoad);
            ld->d = g, ld->s[0] = ou(base), ld->s[1] = off, ld->aux = static_cast<uint32_t>(a.fmt), ld->aux2 = (1u << a.comps) - 1u;
            emit(LOp::kWait)->aux = 0;
            const bool small = a.fmt == isa::MemFmt::kI8 || a.fmt == isa::MemFmt::kI16;
            const uint32_t sh_bits = a.fmt == isa::MemFmt::kI8 ? 24 : 16;
            for (uint32_t c = 0; c < 4; ++c) {
                if (c >= a.comps) {
                    ins[i * 4 + c] = movi(c < 3 ? 0u : a.alpha_int || a.conv == AttribConv::kSext ? 1u : f2u(1.0f));
                    continue;
                }
                uint32_t v = g + c;
                if (small && (a.conv == AttribConv::kSext || a.conv == AttribConv::kI2F))
                    v = asr(ov(bfi(oimm(0), ov(v), oimm(sh_bits))), oimm(sh_bits));
                if (a.conv == AttribConv::kU2F || a.conv == AttribConv::kI2F)
                    v = conv(a.conv == AttribConv::kU2F ? Conv::kU32ToF : Conv::kS32ToF, ov(v), isa::Round::kRte);
                ins[i * 4 + c] = v;
            }
        }
        return true;
    }

    uint32_t link_slot(const sh::Io& io, uint32_t& extra) {
        for (uint32_t k = 0; k < key.link.size(); ++k)
            if (key.link[k].sem == io.sem && key.link[k].index == io.index) return kFsCfFirst + 4 * k;
        return kFsCfFirst + 4 * (static_cast<uint32_t>(key.link.size()) + extra++);
    }

    // A varying's four components, flat ones the provoking vertex's value
    bool varying(const sh::Io& io, uint32_t& extra, uint32_t (&r)[4]) {
        const uint32_t slot = link_slot(io, extra);
        const bool flat = io.interp == sh::Interp::kFlat ||
                          (key.flat_colors && (io.sem == sh::Sem::kColor || io.sem == sh::Sem::kBackColor));
        Varying v;
        v.sem = io.sem, v.index = io.index, v.interp = flat ? sh::Interp::kFlat : io.interp, v.slot = slot, v.comps = 4;
        if (!out.varyings.push(v)) return fail("out of memory");
        const uint32_t g = L.new_group(flat ? 12 : 4);
        const At it = emit(flat ? LOp::kLdcf : LOp::kIter);
        it->d = g, it->aux = slot, it->aux2 = 4;
        it->aux3 = io.interp == sh::Interp::kSmooth && io.sem != sh::Sem::kPointCoord;
        for (uint32_t c = 0; c < 4; ++c) r[c] = flat ? g + 3 * c + 2 : g + c;
        return true;
    }

    // Polygon stipple (GL 2.1 section 3.5.6, agx_nir_lower_poly_stipple): pattern bit 31 - (x & 31) of row y & 31,
    // killed with the culled pixels before any test
    bool poly_stipple() {
        const uint32_t x = A(LOp::kGetSr, {}, {}, {}, {}, static_cast<uint32_t>(isa::Sr::kThreadPosInGridX));
        const uint32_t y = A(LOp::kGetSr, {}, {}, {}, {}, static_cast<uint32_t>(isa::Sr::kThreadPosInGridY));
        const uint32_t base = uni_addr(UniformKind::kStippleAddrLo, UniformKind::kStippleAddrHi, 0);
        const uint32_t row = bitop(kTtAnd, ov(y), oimm(31)), g = L.new_group(1);
        const At ld = emit(LOp::kLoad);
        ld->d = g, ld->s[0] = ou(base), ld->s[1] = ov(row), ld->aux = static_cast<uint32_t>(isa::MemFmt::kI32), ld->aux2 = 1;
        emit(LOp::kWait)->aux = 0;
        const uint32_t sh = bitop(kTtXor, ov(bitop(kTtAnd, ov(x), oimm(31))), oimm(31));
        uint32_t off = icsel(ICond::kUeq, ov(bitop(kTtAnd, ov(bfeil(oimm(0), ov(g), ov(sh))), oimm(1))), oimm(0), oimm(1), oimm(0));
        if (key.poly_stipple != 3) {
            if (backfacing == kNoV) backfacing = A(LOp::kGetSr, {}, {}, {}, {}, static_cast<uint32_t>(isa::Sr::kBackfacing));
            const bool front = key.poly_stipple & 1;
            off = icsel(ICond::kUeq, ov(backfacing), oimm(0), front ? ov(off) : oimm(0), front ? oimm(0) : ov(off));
        }
        culled = culled == kNoV ? off : bitop(kTtOr, ov(culled), ov(off));
        return true;
    }

    bool fs_inputs() {
        uint32_t extra = 0;
        for (uint32_t i = 0; i < m.inputs.size(); ++i) {
            const sh::Io& io = m.inputs[i];
            if (io.sem == sh::Sem::kFragCoord) {
                for (uint32_t c = 0; c < 2; ++c) {
                    const uint32_t p = A(LOp::kGetSr, {}, {}, {}, {}, static_cast<uint32_t>(c ? isa::Sr::kThreadPosInGridY : isa::Sr::kThreadPosInGridX));
                    ins[i * 4 + c] = fadd(ov(conv(Conv::kU32ToF, ov(p), isa::Round::kRte)), kflt(0.5f));
                }
                for (uint32_t c = 2; c < 4; ++c) {
                    const uint32_t g = L.new_group(1);
                    const At it = emit(LOp::kIter);
                    it->d = g, it->aux = c == 2 ? kFsCfZ : kFsCfW, it->aux2 = 1, it->aux3 = 0;
                    ins[i * 4 + c] = g;
                }
                continue;
            }
            if (io.sem == sh::Sem::kFrontFace) {
                const uint32_t bf = A(LOp::kGetSr, {}, {}, {}, {}, static_cast<uint32_t>(isa::Sr::kBackfacing));
                ins[i * 4] = icsel(ICond::kUeq, ov(bf), oimm(0), kconst(kTrue), oimm(0));
                for (uint32_t c = 1; c < 4; ++c) ins[i * 4 + c] = movi(0);
                continue;
            }
            if (!io_varying(io.sem) || (io.sem == sh::Sem::kCullDist && io.index >= 2)) return fail("fragment shader input");
            if (io.sample) return fail("per-sample interpolation");
            uint32_t front[4];
            if (!varying(io, extra, front)) return false;
            // Two-sided colour (nir_lower_two_sided_color.c): the back colour on back faces
            if (io.sem == sh::Sem::kColor && io.index < 8 && (key.two_side >> io.index & 1)) {
                sh::Io b = io;
                b.sem = sh::Sem::kBackColor;
                uint32_t back[4];
                if (!varying(b, extra, back)) return false;
                if (backfacing == kNoV) backfacing = A(LOp::kGetSr, {}, {}, {}, {}, static_cast<uint32_t>(isa::Sr::kBackfacing));
                for (uint32_t c = 0; c < 4; ++c) front[c] = icsel(ICond::kUeq, ov(backfacing), oimm(0), ov(front[c]), ov(back[c]));
            }
            for (uint32_t c = 0; c < 4; ++c) ins[i * 4 + c] = front[c];
        }
        if (key.poly_stipple && !poly_stipple()) return false;
        // Cull distances (agx_nir_lower_cull_distance.c:105-131): culled where a flag's coefficients are all 0
        for (uint32_t gi = 0; gi < 2; ++gi) {
            const uint32_t gm = key.cull_mask >> (4 * gi) & 0xfu;
            if (!gm) continue;
            sh::Io io;
            io.sem = sh::Sem::kCullDist, io.index = static_cast<uint8_t>(2 + gi), io.interp = sh::Interp::kNoPerspective;
            const uint32_t slot = link_slot(io, extra);
            Varying v;
            v.sem = io.sem, v.index = io.index, v.interp = io.interp, v.slot = slot, v.comps = 4;
            if (!out.varyings.push(v)) return fail("out of memory");
            const uint32_t g = L.new_group(12);
            const At ld = emit(LOp::kLdcf);
            ld->d = g, ld->aux = slot, ld->aux2 = 4;
            for (uint32_t c = 0; c < 4; ++c) {
                if (!(gm >> c & 1)) continue;
                const uint32_t z = fcsel(FCond::kEq, ov(g + 3 * c), oimm(0),
                                         ov(fcsel(FCond::kEq, ov(g + 3 * c + 1), oimm(0),
                                                  ov(fcsel(FCond::kEq, ov(g + 3 * c + 2), oimm(0), oimm(1), oimm(0))), oimm(0))),
                                         oimm(0));
                culled = culled == kNoV ? z : bitop(kTtOr, ov(culled), ov(z));
            }
        }
        return true;
    }

    bool vs_outputs() {
        uint32_t pos = kNoV, psz = kNoV, layer = kNoV, clip[2] = {kNoV, kNoV}, cull[2] = {kNoV, kNoV};
        for (uint32_t o = 0; o < m.outputs.size(); ++o) {
            const sh::Sem s = m.outputs[o].sem;
            if (s == sh::Sem::kPosition) pos = o;
            else if (s == sh::Sem::kPointSize) psz = o;
            else if (s == sh::Sem::kLayer) layer = o;
            else if (s == sh::Sem::kClipDist && m.outputs[o].index < 2) clip[m.outputs[o].index] = o;
            else if (s == sh::Sem::kCullDist && m.outputs[o].index < 2) cull[m.outputs[o].index] = o;
            else if (!io_varying(s) || s == sh::Sem::kPointCoord) return fail("vertex shader output");
        }
        struct St { uint32_t v, slot; };
        Vec<St> st;
        bool ok = true;
        for (uint32_t c = 0; c < 4; ++c) ok &= st.push({pos != kNoV ? outs[pos * 4 + c] : movi(c == 3 ? f2u(1.0f) : 0u), c});
        // GL clip z in [-w, w] to the hardware's [0, w] (nir_lower_clip_halfz)
        if (key.clip_z_minus_one && pos != kNoV) st[2].v = fmul(ov(fadd(ov(outs[pos * 4 + 2]), ov(outs[pos * 4 + 3]))), kflt(0.5f));
        uint32_t slot = 4;
        auto add = [&](uint32_t o, const sh::Io& io) {
            Varying v;
            v.sem = io.sem, v.index = io.index, v.interp = io.interp, v.slot = slot, v.comps = 4;
            ok &= out.varyings.push(v);
            for (uint32_t c = 0; c < 4; ++c) ok &= st.push({o != kNoV ? outs[o * 4 + c] : movi(0), slot + c});
            slot += 4;
        };
        // Cull flags d >= 0 (NaN 0) of the written distances, 1.0 for the others (agx_nir_lower_cull_distance.c:39-73)
        auto add_cull = [&](const sh::Io& io) {
            const uint32_t gi = io.index - 2u, gm = key.cull_mask >> (4 * gi) & 0xfu;
            Varying v;
            v.sem = io.sem, v.index = io.index, v.interp = io.interp, v.slot = slot, v.comps = 4;
            ok &= out.varyings.push(v);
            for (uint32_t c = 0; c < 4; ++c) {
                const Opd one = kint(f2u(1.0f));
                uint32_t f = kNoV;
                if ((gm >> c & 1) && cull[gi] != kNoV) {
                    const Opd d = ov(outs[cull[gi] * 4 + c]);
                    f = fcsel(FCond::kGt, d, oimm(0), one, ov(fcsel(FCond::kEq, d, oimm(0), one, oimm(0))));
                } else {
                    f = mov(one);
                }
                ok &= st.push({f, slot + c});
            }
            slot += 4;
        };
        if (key.link.size()) {
            for (const sh::Io& l : key.link) {
                uint32_t o = kNoV;
                if (l.sem == sh::Sem::kCullDist && l.index >= 2) {
                    add_cull(l);
                    continue;
                }
                for (uint32_t k = 0; k < m.outputs.size(); ++k)
                    if (m.outputs[k].sem == l.sem && m.outputs[k].index == l.index) o = k;
                add(o, l);
            }
        } else {
            for (uint32_t o = 0; o < m.outputs.size(); ++o)
                if (o != pos && o != psz && o != layer && m.outputs[o].sem != sh::Sem::kClipDist) add(o, m.outputs[o]);
        }
        // agx_nir_lower_point_size.c:18-60: the shader's size at least 1 unless a fixed size overrides it
        uint32_t psv = psz != kNoV ? outs[psz * 4] : kNoV;
        if (key.points) {
            const Opd fixed = ou(uni(UniformKind::kPointSize, 0, psz == kNoV, 0));
            if (psz == kNoV) {
                psv = mov(fixed);
            } else {
                const Opd one = kint(f2u(1.0f));
                const uint32_t atl1 = fcsel(FCond::kGt, ov(psv), one, ov(psv), one);
                psv = fcsel(FCond::kGt, fixed, oimm(0), fixed, ov(atl1));
            }
        }
        if (psv != kNoV) {
            Varying v;
            v.sem = sh::Sem::kPointSize, v.slot = slot, v.comps = 1;
            ok &= out.varyings.push(v) && st.push({psv, slot});
            ++slot;
        }
        // Layered targets: layer | viewport 0 << 16 after the point size (agx_nir_lower_uvs.c:119-130); others ignore it
        if (key.layered) {
            Varying v;
            v.sem = sh::Sem::kLayer, v.slot = slot, v.comps = 1;
            const uint32_t lv = layer != kNoV ? bitop(kTtAnd, ov(outs[layer * 4]), kint(0xffff)) : movi(0);
            ok &= out.varyings.push(v) && st.push({lv, slot});
            ++slot;
        }
        // Clip distances after the point size (agx_uvs.h:15-21), planes 0 to the highest enabled one; disabled or
        // unwritten ones read 0 and clip nothing
        if (key.clip_planes) {
            const uint32_t n = 32u - static_cast<uint32_t>(__builtin_clz(key.clip_planes));
            Varying v;
            v.sem = sh::Sem::kClipDist, v.slot = slot, v.comps = n;
            ok &= out.varyings.push(v);
            for (uint32_t i = 0; i < n; ++i) {
                const uint32_t o = clip[i / 4];
                const bool on = (key.clip_planes >> i & 1) && o != kNoV && (m.outputs[o].mask >> (i % 4) & 1);
                ok &= st.push({on ? outs[o * 4 + i % 4] : movi(0), slot + i});
            }
            slot += n;
        }
        if (!ok) return fail("out of memory");
        out.vs_slots = slot;
        for (size_t k = 0; k < st.size(); ++k) {
            const At i = emit(LOp::kStVar);
            i->s[0] = ov(st[k].v), i->aux = st[k].slot, i->aux2 = k + 1 == st.size();
        }
        return true;
    }

    // Blending, logic ops and colour masks (GL 4.6 sections 17.3.6-17.3.9) on the tile buffer contents
    using BF = ::abi::PipeBlendFactor;
    static bool norm(RtKind k) { return k == RtKind::kUnorm || k == RtKind::kSnorm; }
    Opd one_minus(Opd x) {
        x.neg = !x.neg;
        return ov(fadd(kflt(1.0f), x));
    }
    // Select instructions take their sources as raw bits: no float immediates
    Opd fbits(float x) { return kint(f2u(x)); }
    Opd clamp_to(RtKind k, Opd x) {
        if (k == RtKind::kUnorm) return ov(fadd(x, kflt(0.0f), true));
        if (k != RtKind::kSnorm) return x;
        const Opd m1 = fbits(-1.0f), p1 = fbits(1.0f);
        const uint32_t lo = fcsel(FCond::kLt, x, m1, m1, x);
        const uint32_t hi = fcsel(FCond::kGt, ov(lo), p1, p1, ov(lo));
        return ov(fcsel(FCond::kEq, x, x, ov(hi), oimm(0))); // NaN to 0
    }
    // Agx_nir_lower_tilebuffer.c:104-128: F16 read as 16-bit integers and widened, norm formats clamped
    void load_tile(const RenderTarget& t, Opd d[4], Opd samples) {
        const uint32_t n = t.comps;
        const bool f16 = t.fmt == isa::MemFmt::kF16;
        emit(LOp::kWaitPix)->aux = 0x8; // agx_compile.c:730
        const uint32_t g = L.new_group(n);
        const At ld = emit(LOp::kLdTile);
        ld->d = g, ld->aux = static_cast<uint32_t>(f16 ? isa::MemFmt::kI16 : t.fmt), ld->aux2 = (1u << n) - 1u;
        ld->aux3 = t.offset, ld->s[1] = samples;
        for (uint32_t c = 0; c < 4; ++c) {
            if (c >= n) {
                d[c] = fbits(c == 3 ? 1.0f : 0.0f);
                continue;
            }
            d[c] = ov(g + c);
            if (f16) d[c] = clamp_to(t.kind, ov(fadd(ov16(g + c), kflt(0.0f))));
        }
    }
    static bool one_minus_factor(BF f) {
        return f == BF::kOneMinusSrcColor || f == BF::kOneMinusDstColor || f == BF::kOneMinusSrcAlpha || f == BF::kOneMinusDstAlpha ||
               f == BF::kOneMinusConstColor || f == BF::kOneMinusConstAlpha || f == BF::kOneMinusSrc1Color ||
               f == BF::kOneMinusSrc1Alpha;
    }
    Opd factor(BF f, uint32_t c, const Opd* s, const Opd* s1, const Opd* d, const Opd* k) {
        switch (f) {
        case BF::kZero: return kflt(0.0f);
        case BF::kOne: return kflt(1.0f);
        case BF::kSrcColor: return s[c];
        case BF::kOneMinusSrcColor: return one_minus(s[c]);
        case BF::kDstColor: return d[c];
        case BF::kOneMinusDstColor: return one_minus(d[c]);
        case BF::kSrcAlpha: return s[3];
        case BF::kOneMinusSrcAlpha: return one_minus(s[3]);
        case BF::kDstAlpha: return d[3];
        case BF::kOneMinusDstAlpha: return one_minus(d[3]);
        case BF::kConstColor: return k[c];
        case BF::kOneMinusConstColor: return one_minus(k[c]);
        case BF::kConstAlpha: return k[3];
        case BF::kOneMinusConstAlpha: return one_minus(k[3]);
        case BF::kSrcAlphaSaturate: {
            if (c == 3) return fbits(1.0f);
            const Opd m = one_minus(d[3]);
            return ov(fcsel(FCond::kLt, s[3], m, s[3], m));
        }
        case BF::kSrc1Color: return s1[c];
        case BF::kOneMinusSrc1Color: return one_minus(s1[c]);
        case BF::kSrc1Alpha: return s1[3];
        case BF::kOneMinusSrc1Alpha: return one_minus(s1[3]);
        }
        return kflt(0.0f);
    }
    Opd blend_comp(const RenderTarget& t, uint32_t c, const Opd* s, const Opd* s1, const Opd* d, const Opd* k) {
        using Eq = ::abi::PipeBlendEq;
        const gpu::pipe::Blend& b = t.blend;
        const Eq eq = c == 3 ? b.eq_a : b.eq_rgb;
        if (eq == Eq::kMin || eq == Eq::kMax) {
            const FCond cc = eq == Eq::kMin ? FCond::kLt : FCond::kGt;
            return ov(fcsel(cc, s[c], d[c], s[c], d[c]));
        }
        // x * 1 is x and x * 0 drops the term
        // Signed normalized targets clamp the factors to [-1, 1] (GL 4.6 section 17.3.6): only 1 - x of x in [-1, 1] exceeds
        auto fac = [&](BF f) {
            const Opd r = factor(f, c, s, s1, d, k);
            if (t.kind != RtKind::kSnorm || !one_minus_factor(f)) return r;
            return ov(fcsel(FCond::kLt, r, fbits(1.0f), r, fbits(1.0f)));
        };
        auto term = [&](Opd x, BF f) { return f == BF::kZero ? Opd{} : f == BF::kOne ? x : ov(fmul(x, fac(f))); };
        Opd ts = term(s[c], c == 3 ? b.src_a : b.src_rgb), td = term(d[c], c == 3 ? b.dst_a : b.dst_rgb);
        if (eq == Eq::kReverseSubtract) {
            const Opd x = ts;
            ts = td, td = x;
        }
        const bool sub = eq != Eq::kAdd;
        if (td.k == Opd::K::kNone) return ts.k == Opd::K::kNone ? kflt(0.0f) : ts;
        if (sub) td.neg = !td.neg;
        if (ts.k == Opd::K::kNone) return ov(fadd(kflt(0.0f), td));
        return ov(fadd(ts, td));
    }
    // GL logic op on unsigned values: truth table bit (s + 2 d) of the bitop (GL 4.6 table 17.3)
    Opd logic_comp(const RenderTarget& t, uint32_t c, Opd s, Opd d) {
        static constexpr uint8_t kTt[16] = {0x0, 0x8, 0x2, 0xa, 0x4, 0xc, 0x6, 0xe, 0x1, 0x9, 0x3, 0xb, 0x5, 0xd, 0x7, 0xf};
        const uint8_t tt = kTt[static_cast<uint32_t>(t.blend.logic_op) & 15];
        // Tables of d alone are not defined (applegpu bitop): the transposed one on swapped sources
        auto op = [&](Opd a, Opd b) {
            if (tt != 0xc && tt != 0x3) return bitop(tt, a, b);
            return bitop(static_cast<uint8_t>((tt & 0x9) | (tt & 2) << 1 | (tt & 4) >> 1), b, a);
        };
        if (t.kind == RtKind::kInt) return ov(op(s, d));
        // Unorm: the packed channel bits, x * max rounded half up exactly as sw_fmt.h unorm(): the nearest integer of
        // the rounded product, corrected by the exact remainder (fma); a single fma rounds 16-bit values up early
        const uint32_t max = (1u << t.bits[c]) - 1u;
        auto bits = [&](Opd x) {
            const Opd r = ov(conv(Conv::kFToU32, ov(fmul(x, kflt(static_cast<float>(max)))), isa::Round::kRte));
            Opd rf = ov(conv(Conv::kU32ToF, r, isa::Round::kRte));
            rf.neg = true;
            const Opd e = ov(fma(x, kflt(static_cast<float>(max)), rf));
            const Opd adj = ov(fcsel(FCond::kLt, e, kflt(-0.5f), kint(~0u), ov(fcsel(FCond::kLt, e, kflt(0.5f), kint(0), kint(1)))));
            return ov(iadd(r, adj));
        };
        const uint32_t r = bitop(kTtAnd, ov(op(bits(clamp_to(RtKind::kUnorm, s)), bits(d))), kint(max));
        return ov(fmul(ov(conv(Conv::kU32ToF, ov(r), isa::Round::kRte)), kflt(1.0f / static_cast<float>(max))));
    }

    bool store_target(uint32_t rt, uint32_t o, uint32_t o1, bool& first) {
        const RenderTarget& t = key.rts[rt];
        const gpu::pipe::Blend& b = t.blend;
        const uint32_t n = t.comps >= 1 && t.comps <= 4 ? t.comps : 4, all = (1u << n) - 1u;
        const uint32_t mask0 = b.color_mask & all;
        if (!mask0) return true;
        // GL 4.6 17.3.9, Vulkan 29.2: no logic op on float and sRGB targets, still unblended
        const bool logic = b.logic && (t.kind == RtKind::kUnorm || t.kind == RtKind::kInt) && t.fmt != isa::MemFmt::kSrgba8;
        const bool blend = b.enable && !b.logic && t.kind != RtKind::kInt;
        const bool packed = t.fmt == isa::MemFmt::kRgb10a2 || t.fmt == isa::MemFmt::kRg11b10f || t.fmt == isa::MemFmt::kRgb9e5;
        // Layout.h ail_isa_format_supports_mask: packed formats are written whole
        const bool rmw = mask0 != all && packed;
        if (logic && t.kind == RtKind::kUnorm)
            for (uint32_t c = 0; c < n; ++c)
                if (t.bits[c] < 1 || t.bits[c] > 16) return fail("logic op format");
        const bool reads = blend || logic || rmw;
        if (reads || mask0 != all) out.reads_tib = true;
        // Tile contents are read one sample at a time (agx_nir_lower_tilebuffer.c:149-158): a pass per sample
        const uint32_t ns = key.samples > 1 ? key.samples : 1, passes = reads ? ns : 1;
        for (uint32_t smp = 0; smp < passes; ++smp) {
            Opd sm = reads && ns > 1 ? oimm(1u << smp) : Opd{};
            if (live_mask.k == Opd::K::kImm) sm = oimm((sm.k == Opd::K::kImm ? sm.v : 0xffu) & live_mask.v);
            else if (live_mask.k != Opd::K::kNone) sm = sm.k == Opd::K::kImm ? ov16(bitop(kTtAnd, live_mask, sm)) : live_mask;
            uint32_t mask = mask0;
            Opd v[4];
            for (uint32_t c = 0; c < 4; ++c) v[c] = ov(outs[o * 4 + c]);
            if (reads) {
                Opd d[4];
                load_tile(t, d, sm);
                if (logic) {
                    for (uint32_t c = 0; c < n; ++c) v[c] = logic_comp(t, c, v[c], d[c]);
                } else if (blend) {
                    Opd s[4], s1[4], k[4];
                    const bool clamp = norm(t.kind);
                    for (uint32_t c = 0; c < 4; ++c) {
                        s[c] = clamp ? clamp_to(t.kind, v[c]) : v[c];
                        s1[c] = o1 == kNoV ? kflt(0.0f) : clamp ? clamp_to(t.kind, ov(outs[o1 * 4 + c])) : ov(outs[o1 * 4 + c]);
                        k[c] = ou(uni(UniformKind::kBlendColor, c, static_cast<uint32_t>(t.kind), 0));
                    }
                    for (uint32_t c = 0; c < n; ++c) {
                        v[c] = blend_comp(t, c, s, s1, d, k);
                        // F16 holds norm formats unclamped otherwise
                        if (clamp && t.fmt == isa::MemFmt::kF16) v[c] = clamp_to(t.kind, v[c]);
                    }
                }
                if (rmw) {
                    for (uint32_t c = 0; c < n; ++c)
                        if (!(mask >> c & 1)) v[c] = d[c];
                    mask = all;
                }
            }
            // St_tile reads one register per set mask bit (agx_compile.c:678-693)
            const uint32_t g = L.new_group(static_cast<uint32_t>(__builtin_popcount(mask)));
            uint32_t k = 0;
            for (uint32_t c = 0; c < 4; ++c)
                if (mask >> c & 1) mov(v[c], g + k++);
            // agx_compile.c agx_emit_fragment_out: writeout 0xC200, 0x000C before the first target, 0x0004 later
            if (first) {
                const At w0 = emit(LOp::kWaitPix);
                w0->aux = 0x200, w0->aux2 = 3;
                emit(LOp::kWaitPix)->aux = 0xc;
            } else {
                emit(LOp::kWaitPix)->aux = 0x4;
            }
            first = false;
            const At st = emit(LOp::kStTile);
            st->s[0] = ov(g), st->s[1] = sm, st->aux = static_cast<uint32_t>(t.fmt), st->aux2 = mask, st->aux3 = t.offset;
        }
        return true;
    }

    bool fs_outputs() {
        // Covered samples: the API sample mask and alpha to coverage (colour 0 alpha >= (s + 0.5) / n as sw_pipe.cc:666
        // decides it, NaN none). The others are killed before the depth output and blending (agx_nir_prolog_epilog.c:500-520).
        const uint32_t ns = key.samples > 1 && key.samples <= 4 ? key.samples : 1, all = (1u << ns) - 1u;
        const uint32_t api = key.sample_mask & all;
        // Fragment colour clamping (ARB_color_buffer_float, nir_lower_clamp_color_outputs): not for integer targets
        if (key.clamp_color) {
            uint32_t first = 0;
            while (first < kMaxRenderTargets && !key.rts[first].used) ++first;
            for (uint32_t o = 0; o < m.outputs.size(); ++o) {
                const sh::Io& io = m.outputs[o];
                if (io.sem != sh::Sem::kColor && io.sem != sh::Sem::kColor1) continue;
                const uint32_t t = io.sem == sh::Sem::kColor1 ? 0u : m.color0_all ? first : io.index;
                if (t < kMaxRenderTargets && key.rts[t].used && key.rts[t].kind == RtKind::kInt) continue;
                for (uint32_t c = 0; c < 4; ++c) outs[o * 4 + c] = clamp_to(RtKind::kUnorm, ov(outs[o * 4 + c])).v;
            }
        }
        uint32_t a2c = kNoV;
        for (uint32_t o = 0; key.alpha_to_coverage && o < m.outputs.size(); ++o) {
            if (m.outputs[o].sem != sh::Sem::kColor || m.outputs[o].index != 0) continue;
            Opd acc = oimm(0); // the samples covered are a prefix: thresholds rise with the sample
            for (uint32_t smp = 0; smp < ns; ++smp) {
                const uint32_t below = f2u((static_cast<float>(smp) + 0.5f) / static_cast<float>(ns)) - 1u;
                acc = ov(fcsel(FCond::kGt, ov(outs[o * 4 + 3]), kint(below), kint((2u << smp) - 1u), acc));
            }
            a2c = acc.v;
        }
        Opd kill;
        if (a2c != kNoV) kill = ov16(bitop(kTtXor, api == all ? ov(a2c) : ov(bitop(kTtAnd, ov(a2c), kint(api))), kint(all)));
        else if (api != all) kill = oimm(all & ~api);
        // Samples tested at the start may not be killed: st_tile masks them (agx_nir_lower_sample_mask.c:52-60)
        if (early && kill.k != Opd::K::kNone) {
            live_mask = kill.k == Opd::K::kImm ? oimm(~kill.v & 0xffu) : ov16(bitop(kTtXor, kill, kint(0xff)));
            kill = {};
        }
        if (kill.k != Opd::K::kNone) {
            out.kills = true;
            const At sm = emit(LOp::kSampleMask);
            sm->s[0] = kill, sm->s[1] = oimm(0);
        }
        if (key.alpha_to_one)
            for (uint32_t o = 0; o < m.outputs.size(); ++o)
                if (m.outputs[o].sem == sh::Sem::kColor || m.outputs[o].sem == sh::Sem::kColor1) outs[o * 4 + 3] = movi(f2u(1.0f));
        uint32_t o1 = kNoV;
        for (uint32_t o = 0; o < m.outputs.size(); ++o) {
            const sh::Sem s = m.outputs[o].sem;
            if (s == sh::Sem::kDepth) {
                if (early) continue; // GL 4.6 15.2.4: the shader's depth has no effect after early tests
                out.writes_depth = true;
                emit(LOp::kZs)->s[0] = ov(outs[o * 4]);
            } else if (s == sh::Sem::kColor1 && m.outputs[o].index == 0) {
                o1 = o;
            } else if (s != sh::Sem::kColor) {
                return fail("fragment shader output");
            }
        }
        // Memory writes test late: a depth output of the interpolated Z, NaN to keep the hardware's func NEVER
        // (agx_nir_lower_frag_sidefx.c:20-38)
        if (stores && !early && !out.writes_depth) {
            out.writes_depth = true;
            uint32_t z = kNoV;
            if (key.depth_never) {
                z = movi(0x7fc00000u);
            } else {
                z = L.new_group(1);
                const At it = emit(LOp::kIter);
                it->d = z, it->aux = kFsCfZ, it->aux2 = 1, it->aux3 = 0;
            }
            emit(LOp::kZs)->s[0] = ov(z);
        }
        // Samples not killed run their tests once, zs_emit does that itself (agx_nir_lower_sample_mask.c:36-66, 155-176)
        if (out.kills && !out.writes_depth && !early) {
            const At sm = emit(LOp::kSampleMask);
            sm->s[0] = oimm(0xff), sm->s[1] = oimm(0xff);
        }
        bool first = true;
        for (uint32_t rt = 0; rt < kMaxRenderTargets; ++rt) {
            if (!key.rts[rt].used) continue;
            uint32_t o = kNoV;
            for (uint32_t k = 0; k < m.outputs.size(); ++k)
                if (m.outputs[k].sem == sh::Sem::kColor && m.outputs[k].index == (m.color0_all ? 0u : rt)) o = k;
            if (o != kNoV && !store_target(rt, o, o1, first)) return false;
        }
        return true;
    }

    bool run() {
        if (m.stage != sh::Stage::kVertex && m.stage != sh::Stage::kFragment && m.stage != sh::Stage::kCompute)
            return fail("only vertex, fragment and compute shaders");
        fs = m.stage == sh::Stage::kFragment, cs = m.stage == sh::Stage::kCompute;
        so = !fs && !cs && key.so.vpp;
        const bool remap = so && !key.so.nbuf;
        out.stage = so && !remap ? sh::Stage::kCompute : m.stage;
        if (!temps.resize(m.temps * 4) || !outs.resize(m.outputs.size() * 4) || !ins.resize(m.inputs.size() * 4))
            return fail("out of memory");
        for (uint32_t& v : temps) v = nv();
        for (uint32_t& v : outs) v = nv();
        for (uint32_t& v : ins) v = kNoV;
        if (cs) {
            if (!cs_inputs()) return false;
        } else if (so) {
            uint32_t vid = kNoV, iid = kNoV, t = kNoV, i = kNoV;
            L.fixed_until = 0;
            if (remap) {
                t = mov(ophys(kVsVertexIdReg)), i = mov(ophys(kVsInstanceIdReg));
                L.fixed_until = static_cast<uint32_t>(L.code.size());
            }
            if (key.line_vs ? !line_ids(t, i) : !so_ids(vid, iid, t, i) || !vs_inputs(vid, iid)) return false;
        } else if (!fs) {
            const uint32_t vid = mov(ophys(kVsVertexIdReg)), iid = mov(ophys(kVsInstanceIdReg));
            L.fixed_until = static_cast<uint32_t>(L.code.size());
            if (!vs_inputs(vid, iid)) return false;
        } else if (!fs_inputs()) {
            return false;
        }
        for (const sh::Inst& in : m.code) {
            stores |= in.op == sh::Op::kStG || in.op == sh::Op::kAtomG || in.op == sh::Op::kStImg || in.op == sh::Op::kAtomImg;
            if (in.op == sh::Op::kLdImg && in.unit < 32) img_read |= 1u << in.unit;
        }
        // Culled and stippled pixels are no fragments: dropped before early tests can count them
        if (culled != kNoV) {
            any_cf = out.kills = true;
            emit(LOp::kIf)->s[0] = ov(culled);
            emit(LOp::kDiscard);
            r0l(kKilledMask);
            emit(LOp::kExit);
            emit(LOp::kEndIf);
        }
        // Early fragment tests that matter run at the start (agx_nir_lower_sample_mask.c:182-206)
        if (fs && m.early_depth) {
            bool kills = stores || key.alpha_to_coverage || (key.sample_mask & ((1u << key.samples) - 1u)) != (1u << key.samples) - 1u;
            for (const sh::Inst& in : m.code) kills |= in.op == sh::Op::kKill;
            for (const sh::Io& o : m.outputs) kills |= o.sem == sh::Sem::kDepth;
            if (kills) {
                early = out.kills = true;
                const At sm = emit(LOp::kSampleMask);
                sm->s[0] = oimm(0xff), sm->s[1] = oimm(0xff);
            }
        }
        for (const sh::Inst& in : m.code)
            if (!inst(in)) return false;
        L.end_at = static_cast<uint32_t>(L.code.size());
        if (ret) emit(LOp::kPop)->aux = 1;
        if (!cs && !(fs ? fs_outputs() : so && !remap ? so_outputs() : vs_outputs())) return false;
        emit(LOp::kStop);
        L.any_cf = any_cf;
        return !oom || fail("out of memory");
    }

    // Address pairs first: the base of device_load reaches uniform words 0-127 only (applegpu.py:4951)
    enum class Fin { kOk, kOverflow, kFail };
    Fin finalize() {
        Vec<uint32_t> map;
        if (!map.resize(unis.size())) {
            fail("out of memory");
            return Fin::kFail;
        }
        uint32_t words = 0;
        for (size_t i = 0; i < unis.size(); ++i)
            if (uaddr[i]) map[i] = words++;
        if (words > 128) {
            fail("too many buffer addresses");
            return Fin::kFail;
        }
        for (size_t i = 0; i < unis.size(); ++i)
            if (!uaddr[i]) map[i] = words++;
        if (words > isa::kUniforms) return Fin::kOverflow;
        if (!out.uniforms.resize(words)) {
            fail("out of memory");
            return Fin::kFail;
        }
        for (size_t i = 0; i < unis.size(); ++i) out.uniforms[map[i]] = unis[i];
        for (LInst& i : L.code)
            for (Opd& o : i.s)
                if (o.k == Opd::K::kU) o.v = map[o.v];
        return Fin::kOk;
    }
};

} // namespace
} // namespace cg

bool compile(const gpu::shader::Module& m, const Key& key, Program& out) {
    // Uniform space runs out: constant buffer words through loads, then constants as moves
    for (uint32_t mode = 0; mode < 3; ++mode) {
        out.code.clear();
        out.uniforms.clear();
        out.varyings.clear();
        out.error = nullptr;
        out.kills = out.writes_depth = out.derivs = out.reads_tib = out.stores = false;
        out.images = out.local_bytes = 0;
        out.tex_units = out.vs_slots = out.gprs = out.scratch_dwords = 0;
        cg::Lir L;
        cg::Isel s(m, key, out, L, mode >= 1, mode >= 2);
        if (!s.run()) {
            out.error = s.why;
            return false;
        }
        const auto f = s.finalize();
        if (f == cg::Isel::Fin::kOverflow) continue;
        if (f == cg::Isel::Fin::kFail) {
            out.error = s.why;
            return false;
        }
        return cg::allocate_and_emit(L, out);
    }
    out.error = "uniform registers exhausted";
    return false;
}

} // namespace fb::apple_agx
