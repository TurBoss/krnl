// R300 to R500 programmable vertex shader (PVS) compiler: shader IR vertex modules to PVS code
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-r300/r300_pvs.h"

#include "core/shader/webs.h"

#include <float.h>

// Instruction selection works on virtual registers (the IR webs and temps of its own), masks of 1.0 / 0.0 stand
// for control flow, register allocation keeps the IR component of each register, the encoder lays out the loops.
namespace fb::r300::pvs {
namespace {

namespace ir = gpu::shader;
namespace wb = gpu::shader::webs;
using gpu::Vec;
using wb::kNone;

// Opcodes and fields, R5xx_Acceleration_v1.5.txt:4600-4740 (7.5.9)
enum : uint8_t {
    kVNop, kVDot, kVMul, kVAdd, kVMad, kVDst, kVFrc, kVMax, kVMin, kVSge, kVSlt, kVM2xAdd, kVMulClamp, kVFlt2Fix,
    kVFlt2FixRnd, kVPredEqPush, kVPredGtPush, kVPredGtePush, kVPredNeqPush, kVCondWriteEq, kVCondWriteGt,
    kVCondWriteGte, kVCondWriteNeq, kVCondMuxEq, kVCondMuxGt, kVCondMuxGte, kVSgt, kVSeq, kVSne
};
enum : uint8_t {
    kMNop, kMExp2Dx, kMLog2Dx, kMExpE, kMLit, kMPow, kMRcpDx, kMRcpFf, kMRsqDx, kMRsqFf, kMMul, kMExp2Full, kMLog2Full,
    kMPowClampB, kMPowClampB1, kMPowClamp01, kMSin, kMCos, kMLog2Ieee, kMRcpIeee, kMRsqIeee, kMPredEq, kMPredGt,
    kMPredGte, kMPredNeq, kMPredClr, kMPredInv, kMPredPop, kMPredRestore
};
constexpr uint32_t kDstTemp = 0, kDstA0 = 1, kDstOut = 2, kSrcTemp = 0, kSrcInput = 1, kSrcConst = 2;
constexpr uint32_t kMathInst = 1u << 6, kMacroInst = 1u << 7, kVeSat = 1u << 24, kMeSat = 1u << 25;
constexpr uint32_t kPredEnable = 1u << 26, kPredSense = 1u << 27, kSrcAbs = 1u << 3, kSrcRelA0 = 1u << 4;
constexpr uint8_t kSelZero = 4, kSelOne = 5;
// R300_PVS_MUTATE breaks one encoding on purpose for the host test's mutation check
#if R300_PVS_MUTATE == 1
constexpr uint32_t kSwzShift[4] = {13, 16, 19, 23};
#else
constexpr uint32_t kSwzShift[4] = {13, 16, 19, 22};
#endif
#if R300_PVS_MUTATE == 2
constexpr uint8_t kOpSlt = kVSge, kOpSge = kVSlt;
#else
constexpr uint8_t kOpSlt = kVSlt, kOpSge = kVSge;
#endif
#if R300_PVS_MUTATE == 3
constexpr uint32_t kNegShift = 24;
#else
constexpr uint32_t kNegShift = 25;
#endif

constexpr float kPi = 3.14159265358979323846f;

uint32_t fbits(float v) {
    uint32_t u;
    __builtin_memcpy(&u, &v, 4);
    return u;
}
float bitsf(uint32_t u) {
    float v;
    __builtin_memcpy(&v, &u, 4);
    return v;
}
bool finite(uint32_t bits) { return (bits & 0x7f800000u) != 0x7f800000u; }

// ---- Low-level code

enum class F : uint8_t { kNone, kReg, kIn, kConst, kImm };
struct Opnd {
    F file = F::kNone;             // kNone: every position read is a forced 0 or 1
    uint8_t sel[4] = {0, 1, 2, 3}; // component, kSelZero or kSelOne for each position
    uint8_t neg = 0;               // per position
    bool abs = false, rel = false; // rel: constant address plus A0.x
    uint32_t index = 0;
    uint32_t imm[4] = {};          // kImm: the value at each position
};

enum class K : uint8_t { kVec, kMath, kLoop, kEnd };
enum class D : uint8_t { kNone, kReg, kOut, kA0 };
struct LI {
    K kind = K::kVec;
    uint8_t op = 0;
    D dfile = D::kNone;
    uint32_t dst = 0;
    uint8_t mask = 0;
    bool sat = false, pred = false;
    bool keep = false;  // the write keeps the old value where the predicate is off
    uint32_t count = 0; // kLoop: iterations
    Opnd s[3];          // math: s[0] the operand or base (A), s[1] the exponent (C)
};

bool three_srcs(uint8_t op) { return op == kVMad || op == kVM2xAdd || op == kVMulClamp || (op >= kVCondMuxEq && op <= kVCondMuxGte); }
bool one_src(uint8_t op) { return op == kVFrc || op == kVFlt2Fix || op == kVFlt2FixRnd; }
uint32_t nsrc(const LI& x) {
    if (x.kind == K::kMath) return x.op == kMPow ? 2 : 1;
    if (x.kind != K::kVec || x.op == kVNop) return 0;
    return three_srcs(x.op) ? 3 : one_src(x.op) ? 1 : 2;
}
// Positions of source k the operation reads
uint8_t need(const LI& x, uint32_t k) {
    if (k >= nsrc(x)) return 0;
    if (x.kind == K::kMath) return 0x8;
    return x.op == kVDot ? 0xf : x.mask;
}
uint8_t comps(const Opnd& o, uint8_t positions) {
    uint8_t m = 0;
    for (uint32_t p = 0; p < 4; ++p)
        if ((positions >> p & 1) && o.sel[p] < 4) m |= static_cast<uint8_t>(1u << o.sel[p]);
    return m;
}

Opnd regop(uint32_t r, uint8_t swz = ir::kSwzId) {
    Opnd o;
    o.file = F::kReg, o.index = r;
    for (uint32_t p = 0; p < 4; ++p) o.sel[p] = ir::swz_comp(swz, static_cast<uint8_t>(p));
    return o;
}
Opnd immop(float x) {
    Opnd o;
    o.file = F::kImm;
    for (uint32_t& v : o.imm) v = fbits(x);
    return o;
}
Opnd negop(Opnd o) {
    if (o.file == F::kImm) for (uint32_t& v : o.imm) v ^= 0x80000000u;
    else o.neg ^= 0xf;
    return o;
}
// Position p of o at every position
Opnd at(Opnd o, uint32_t p) {
    for (uint32_t q = 0; q < 4; ++q) {
        o.sel[q] = o.sel[p], o.imm[q] = o.imm[p];
        o.neg = static_cast<uint8_t>((o.neg & ~(1u << q)) | ((o.neg >> p & 1) << q));
    }
    return o;
}
void force0(Opnd& o, uint32_t p) {
    if (o.file == F::kImm) o.imm[p] = 0;
    else o.sel[p] = kSelZero, o.neg &= static_cast<uint8_t>(~(1u << p));
}
bool same_pos(const Opnd& o, uint32_t p, uint32_t q) {
    if (o.file == F::kNone) return true;
    if (o.file == F::kImm) return o.imm[p] == o.imm[q];
    return o.sel[p] == o.sel[q] && (o.neg >> p & 1) == (o.neg >> q & 1);
}

// ---- Constant slots

struct Slots {
    Vec<Const> list;
    Vec<uint8_t> imm_used; // per slot: components holding immediates
    struct Block {
        uint16_t buf;
        uint32_t base, n; // slot base is the zero below buffer vec4 0
    };
    Vec<Block> blocks;
    uint32_t limit = 0;

    const Block* block(uint16_t buf) const {
        for (const Block& b : blocks)
            if (b.buf == buf) return &b;
        return nullptr;
    }
    uint32_t add(const Const& c, uint8_t used) {
        if (list.size() >= limit) return kNone;
        list.push(c);
        imm_used.push(used);
        return static_cast<uint32_t>(list.size() - 1);
    }
    bool in_block(uint32_t s) const {
        for (const Block& b : blocks)
            if (s >= b.base && s < b.base + b.n + 2) return true;
        return false;
    }
    uint32_t uniform(uint16_t buf, uint32_t vec4, uint8_t to_float) {
        if (const Block* b = block(buf); b && !to_float) return b->base + 1 + vec4;
        for (uint32_t s = 0; s < list.size(); ++s) {
            const Const& c = list[s];
            if (!c.imm && c.buf == buf && c.vec4 == vec4 && c.to_float == to_float && !in_block(s)) return s;
        }
        Const c;
        c.buf = buf, c.vec4 = vec4, c.to_float = to_float;
        return add(c, 0);
    }
    // Slot holding the values; comp[v] receives the component of vals[v]
    uint32_t imm(const uint32_t* vals, uint32_t n, uint8_t* comp) {
        for (uint32_t s = 0; s < list.size(); ++s) {
            if (!list[s].imm || in_block(s)) continue;
            uint8_t used = imm_used[s];
            uint32_t v = 0;
            for (; v < n; ++v) {
                uint32_t c = 0;
                while (c < 4 && !((used >> c & 1) && list[s].value[c] == vals[v])) ++c;
                if (c == 4) {
                    c = 0;
                    while (c < 4 && (used >> c & 1)) ++c;
                    if (c == 4) break;
                    used |= static_cast<uint8_t>(1u << c);
                }
                comp[v] = static_cast<uint8_t>(c);
            }
            if (v < n) continue;
            for (v = 0; v < n; ++v) list[s].value[comp[v]] = vals[v];
            imm_used[s] = used;
            return s;
        }
        Const c;
        c.imm = true;
        for (uint32_t v = 0; v < n; ++v) c.value[v] = vals[v], comp[v] = static_cast<uint8_t>(v);
        return add(c, static_cast<uint8_t>((1u << n) - 1));
    }
};

// ---- Loop trip counts: the values of immediates evaluated up to and through the loop; branches on other values
// leave what they write unknown. Iterations up to the break decided by known values, else kLoopCount.

struct Trips {
    const ir::Module& m;
    wb::Front& a;
    Vec<uint32_t> end, els; // If / Loop -> EndIf / EndLoop, If -> Else or kNone
    Vec<uint32_t> val;
    Vec<uint8_t> known, jknown;
    bool maybe_exit = false;

    Trips(const ir::Module& mod, wb::Front& f) : m(mod), a(f) {}

    bool init() {
        const uint32_t n = static_cast<uint32_t>(m.code.size());
        if (!end.resize(n) || !els.resize(n) || !val.resize(size_t(a.nt) * 4) || !known.resize(size_t(a.nt) * 4)) return false;
        Vec<uint32_t> st;
        for (uint32_t i = 0; i < n; ++i) {
            const ir::Op op = m.code[i].op;
            if (op == ir::Op::kIf || op == ir::Op::kLoop) st.push(i), els[i] = kNone;
            if (op == ir::Op::kElse) els[st.back()] = i;
            if (op == ir::Op::kEndIf || op == ir::Op::kEndLoop) end[st.back()] = i, st.pop();
        }
        return !st.failed();
    }
    void unknown(uint32_t from, uint32_t to) {
        for (uint32_t i = from; i <= to; ++i) {
            const ir::Dst& d = m.code[i].dst;
            if (d.file != ir::File::kTemp || m.code[i].op == ir::Op::kIf) continue;
            if (d.rel != ir::kNoRel) {
                for (uint8_t& k : known) k = 0;
                return;
            }
            for (uint32_t c = 0; c < 4; ++c)
                if (d.mask >> c & 1) known[d.index * 4 + c] = 0;
        }
    }
    // Break (or Ret) of this loop level, Cont of this loop level, Ret anywhere inside [from, to]
    bool has(uint32_t from, uint32_t to, ir::Op op) const {
        uint32_t loops = 0;
        for (uint32_t i = from; i <= to; ++i) {
            const ir::Op o = m.code[i].op;
            if (o == ir::Op::kLoop) ++loops;
            if (o == ir::Op::kEndLoop) --loops;
            if (o == op && (!loops || op == ir::Op::kRet)) return true;
        }
        return false;
    }
    bool get(uint32_t i, uint32_t k, uint32_t p, uint32_t& v) const {
        const ir::Src& s = m.code[i].src[k];
        const uint32_t c = ir::swz_comp(s.swizzle, static_cast<uint8_t>(p));
        if (s.file == ir::File::kImm) v = m.imm[s.index * 4 + c];
        else if (s.file == ir::File::kTemp && s.rel == ir::kNoRel && known[s.index * 4 + c]) v = val[s.index * 4 + c];
        else return false;
        if (ir::op_info(m.code[i].op).cls != ir::OpClass::kI) {
            if (s.abs) v &= 0x7fffffffu;
            if (s.neg) v ^= 0x80000000u;
        } else if (s.abs || s.neg) {
            return false;
        }
        return true;
    }
    // Truth of a condition as the compiled code tests it: booleans and integers by bits, floats != 0.0
    bool truth(uint32_t i, uint32_t k, uint32_t p, uint32_t v) const {
        return a.kd(a.u(i, k, p)) == wb::kF ? (v & 0x7fffffffu) != 0 : v != 0;
    }
    void eval(uint32_t i) {
        const ir::Inst& in = m.code[i];
        if (in.dst.file != ir::File::kTemp) return;
        if (in.dst.rel != ir::kNoRel) {
            for (uint8_t& k : known) k = 0;
            return;
        }
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(in.dst.mask >> p & 1)) continue;
            uint32_t x = 0, y = 0, z = 0, r = 0;
            const uint32_t ns = ir::op_info(in.op).srcs;
            bool ok = (ns < 1 || get(i, 0, p, x)) && (ns < 2 || get(i, 1, p, y)) && (ns < 3 || get(i, 2, p, z));
            const float fx = bitsf(x), fy = bitsf(y);
            const int32_t ix = static_cast<int32_t>(x), iy = static_cast<int32_t>(y);
            switch (in.op) {
            case ir::Op::kMov: r = x; break;
            case ir::Op::kSel: r = truth(i, 0, p, x) ? y : z; break;
            case ir::Op::kAdd: r = fbits(fx + fy); break;
            case ir::Op::kMul: r = fbits(fx * fy); break;
            case ir::Op::kSlt: r = fx < fy ? ~0u : 0; break;
            case ir::Op::kSge: r = fx >= fy ? ~0u : 0; break;
            case ir::Op::kSgt: r = fx > fy ? ~0u : 0; break;
            case ir::Op::kSle: r = fx <= fy ? ~0u : 0; break;
            case ir::Op::kSeq: r = fx == fy ? ~0u : 0; break;
            case ir::Op::kSne: r = fx != fy ? ~0u : 0; break;
            case ir::Op::kIAdd: r = x + y; break;
            case ir::Op::kISub: r = x - y; break;
            case ir::Op::kIMul: r = x * y; break;
            case ir::Op::kINeg: r = 0u - x; break;
            case ir::Op::kILt: r = ix < iy ? ~0u : 0; break;
            case ir::Op::kIGe: r = ix >= iy ? ~0u : 0; break;
            case ir::Op::kIEq: r = x == y ? ~0u : 0; break;
            case ir::Op::kINe: r = x != y ? ~0u : 0; break;
            case ir::Op::kULt: r = x < y ? ~0u : 0; break;
            case ir::Op::kUGe: r = x >= y ? ~0u : 0; break;
            case ir::Op::kAnd: r = x & y; break;
            case ir::Op::kOr: r = x | y; break;
            case ir::Op::kXor: r = x ^ y; break;
            case ir::Op::kNot: r = ~x; break;
            case ir::Op::kI2F: r = fbits(static_cast<float>(ix)); break;
            case ir::Op::kU2F: r = fbits(static_cast<float>(x)); break;
            default: ok = false; break;
            }
            known[in.dst.index * 4 + p] = ok;
            val[in.dst.index * 4 + p] = r;
        }
    }
    enum Flow { kNext, kCont, kBrk };
    // One pass over [from, to): taken branches of known conditions, unknown ones skipped
    Flow walk(uint32_t from, uint32_t to, Vec<uint32_t>& joins) {
        for (uint32_t i = from; i < to;) {
            const ir::Op op = m.code[i].op;
            if (op == ir::Op::kIf) {
                const uint32_t j = end[i], e = els[i];
                uint32_t v;
                if (get(i, 0, 0, v)) {
                    const bool tk = truth(i, 0, 0, v);
                    const Flow f = tk ? walk(i + 1, e != kNone ? e : j, joins) : e != kNone ? walk(e + 1, j, joins) : kNext;
                    if (f != kNext) return f;
                } else {
                    if (has(i, j, ir::Op::kBreak) || has(i, j, ir::Op::kRet)) maybe_exit = true;
                    unknown(i, j);
                    if (has(i, j, ir::Op::kCont)) // the state a continue leaves, joined at the end of the iteration
                        for (uint32_t x = 0; x < known.size(); ++x) joins.push(known[x] ? val[x] : 0), jknown.push(known[x]);
                }
                i = j + 1;
                continue;
            }
            if (op == ir::Op::kLoop) {
                if (has(i, end[i], ir::Op::kRet)) maybe_exit = true;
                unknown(i, end[i]);
                i = end[i] + 1;
                continue;
            }
            if (op == ir::Op::kBreak || op == ir::Op::kRet) return kBrk;
            if (op == ir::Op::kCont) return kCont;
            eval(i++);
        }
        return kNext;
    }
    // Iterations of the loop at L: kLoopCount if unknown, kNone for more than kLoopCount
    uint32_t count(uint32_t L) {
        for (uint32_t x = 0; x < known.size(); ++x) known[x] = 1, val[x] = 0;
        for (uint32_t i = 0; i < L;) { // to the loop along the path that reaches it
            const ir::Op op = m.code[i].op;
            if (op == ir::Op::kIf || op == ir::Op::kLoop) {
                const uint32_t j = end[i], e = els[i];
                if (L > i && L < j) {
                    if (op == ir::Op::kLoop) unknown(i, j);
                    i = op == ir::Op::kIf && e != kNone && L > e ? e + 1 : i + 1;
                    continue;
                }
                unknown(i, j);
                i = j + 1;
                continue;
            }
            if (op == ir::Op::kBreak || op == ir::Op::kCont || op == ir::Op::kRet) return kLoopCount;
            if (op != ir::Op::kElse && op != ir::Op::kEndIf) eval(i);
            ++i;
        }
        maybe_exit = false;
        Vec<uint32_t> joins;
        for (uint32_t it = 1; it <= kLoopCount; ++it) {
            joins.clear(), jknown.clear();
            if (walk(L + 1, end[L], joins) == kBrk) return it;
            if (joins.failed() || jknown.failed()) return kLoopCount;
            for (uint32_t s = 0; s < joins.size(); ++s) {
                const uint32_t x = s % static_cast<uint32_t>(known.size());
                if (!jknown[s] || joins[s] != val[x]) known[x] = 0;
            }
        }
        return maybe_exit ? kLoopCount : kNone;
    }
};

// ---- Instruction selection

// Output vectors beyond the IR outputs: copies of another vector's writes, and colours fixed at (0, 0, 0, 1)
struct Extra {
    struct Copy {
        uint8_t from, to;
    };
    Vec<Copy> copies;
    Vec<uint8_t> fills;
};

struct Region {
    enum Type : uint8_t { kTop, kIf, kLoop, kBody } type;
    uint32_t mask; // vreg of 1.0 / 0.0 in x, kNone: all vertices
    uint32_t cond; // kIf: the condition as 1.0 / 0.0 in x
};

struct Target {
    D file = D::kNone;
    uint32_t idx = 0;
    bool merge = false; // value seen outside the region of the write: masked writes keep the old value
};

struct Isel {
    const ir::Module& m;
    wb::Front& a;
    const bool r500;
    const Limits& lim;
    Program& out;
    Vec<LI> code;
    uint32_t regs = 0;
    Slots slots;
    const char* why = nullptr;
    Vec<uint8_t> in_reg, slot_of; // IR input -> PVS input register, IR output -> output vector
    Extra extra;
    Vec<uint32_t> shadow;         // IR output -> vreg collecting its masked writes (R300)
    Vec<uint8_t> merge_reg;       // per vreg of a web: joined at a phi
    Vec<uint32_t> def_of, loop_in; // web id -> defining instruction; instruction -> innermost loop (a loop: its parent)
    Vec<uint8_t> if_exit, loop_cont, out_masked;
    bool cond_ret = false;
    Vec<Region> rs;
    uint32_t pred_mask = kNone; // R500: mask the predicate bit holds
    uint32_t sel_mask = kNone, sel_reg = 0; // R300: register of +-FLT_MAX for the mask
    bool maskop = false;        // emitting control flow bookkeeping: never predicated
    bool a0_valid = false;
    uint32_t a0_reg = 0, a0_comp = 0, a0_index = 0, a0_buf = 0;
    bool rel_copy = false;
    Target tgt;
    bool sat = false;

    Trips trips;

    Isel(const ir::Module& mod, wb::Front& f, bool r5, const Limits& l, Program& p)
        : m(mod), a(f), r500(r5), lim(l), out(p), trips(mod, f) {}

    bool fail(const char* w) {
        if (!why) why = w;
        return false;
    }
    uint32_t reg() { return regs++; }
    uint32_t cur_mask() const { return rs.back().mask; }
    LI vec(uint8_t op, uint32_t dst, uint8_t mask, const Opnd& s0 = {}, const Opnd& s1 = {}, const Opnd& s2 = {}) {
        LI x;
        x.op = op, x.dfile = dst == kNone ? D::kNone : D::kReg, x.dst = dst, x.mask = mask;
        x.s[0] = s0, x.s[1] = s1, x.s[2] = s2;
        return x;
    }
    LI math(uint8_t op, uint32_t dst, uint8_t mask, const Opnd& base, const Opnd& power = {}) {
        LI x;
        x.kind = K::kMath, x.op = op, x.dfile = dst == kNone ? D::kNone : D::kReg, x.dst = dst, x.mask = mask;
        x.s[0] = base, x.s[1] = power;
        return x;
    }
    void push(const LI& x) {
        if (x.dfile == D::kReg) {
            if (a0_valid && x.dst == a0_reg) a0_valid = false;
            if (x.dst == pred_mask) pred_mask = kNone;
            if (x.dst == sel_mask) sel_mask = kNone;
        }
        if (x.kind == K::kLoop || x.kind == K::kEnd) a0_valid = false, pred_mask = kNone, sel_mask = kNone;
        code.push(x);
        // writes of a copied vector repeated to the copy, with the same mask and predicate
        if (x.dfile == D::kOut)
            for (const Extra::Copy& cp : extra.copies)
                if (cp.from == x.dst) {
                    LI c = x;
                    c.dst = cp.to;
                    code.push(c);
                }
    }
    Opnd materialize(const Opnd& o, uint8_t positions) {
        const uint32_t t = reg();
        put(vec(kVAdd, t, positions, o, immop(0.0f)));
        return regop(t);
    }
    void legalize(LI& x);
    void ensure_pred();
    void put(LI x) {
        legalize(x);
        if (r500 && !maskop && cur_mask() != kNone && (x.kind == K::kVec || x.kind == K::kMath)) {
            ensure_pred();
            x.pred = true;
        }
        push(x);
    }
    void mask_put(const LI& x) {
        const bool was = maskop;
        maskop = true;
        put(x);
        maskop = was;
    }
    uint32_t tmp(uint8_t op, uint8_t mask, const Opnd& s0, const Opnd& s1 = {}, const Opnd& s2 = {}) {
        const uint32_t t = reg();
        put(vec(op, t, mask, s0, s1, s2));
        return t;
    }
    void final(LI x);
    void cmp(ir::Op op, uint8_t mask, const Opnd& x, const Opnd& y, bool fin, uint32_t into = kNone);
    uint32_t cmp_tmp(ir::Op op, uint8_t mask, const Opnd& x, const Opnd& y) {
        const uint32_t t = reg();
        cmp(op, mask, x, y, false, t);
        return t;
    }
    Opnd src(uint32_t i, uint32_t k);
    Opnd rel_const(const ir::Src& s, uint32_t i, uint32_t k, uint32_t slot, uint8_t rd);
    void scalar(uint8_t op, uint8_t mask, const Opnd& x, const Opnd& y);
    void clear_masks(uint32_t down_to);
    bool prepass();
    bool old_live(uint32_t i);
    bool inst(uint32_t i);
    bool run();
};

void Isel::ensure_pred() {
    if (pred_mask == cur_mask()) return;
    const uint32_t mk = cur_mask();
    Opnd c = regop(mk, ir::swz_rep(0));
    mask_put(math(kMPredNeq, reg(), 1, c));
    pred_mask = mk;
}

void Isel::legalize(LI& x) {
    const uint32_t ns = nsrc(x);
    // R300 has no absolute value modifier (R5xx_Acceleration_v1.5.txt:3458)
    for (uint32_t k = 0; k < ns && !r500; ++k) {
        Opnd& o = x.s[k];
        if (!o.abs || o.file == F::kImm || o.file == F::kNone) continue;
        Opnd plain = o;
        plain.abs = false, plain.neg = 0;
        const uint8_t neg = o.neg;
        const uint32_t t = reg();
        put(vec(kVMax, t, need(x, k), plain, negop(plain)));
        o = regop(t);
        o.neg = neg;
    }
    // Immediates: 0 and 1 of either sign are forced selects, the others one slot unless another constant is read
    uint32_t vals[12], nv = 0;
    bool other_const = false;
    for (uint32_t k = 0; k < ns; ++k) {
        const Opnd& o = x.s[k];
        if (o.file == F::kConst) other_const = true;
        if (o.file != F::kImm) continue;
        for (uint32_t p = 0; p < 4; ++p) {
            const uint32_t v = o.imm[p];
            if (!(need(x, k) >> p & 1) || (v & 0x7fffffffu) == 0 || (v & 0x7fffffffu) == 0x3f800000u) continue;
            uint32_t j = 0;
            while (j < nv && vals[j] != v) ++j;
            if (j == nv) vals[nv++] = v;
        }
    }
    const bool own = other_const || nv > 4;
    for (uint32_t k = 0; k < ns; ++k) {
        Opnd& o = x.s[k];
        if (o.file != F::kImm) continue;
        const uint8_t nd = need(x, k);
        uint32_t lv[4], ln = 0;
        Opnd c;
        c.neg = 0;
        for (uint32_t p = 0; p < 4; ++p) {
            const uint32_t v = o.imm[p];
            c.sel[p] = kSelZero;
            if (!(nd >> p & 1)) continue;
            if ((v & 0x7fffffffu) == 0 || (v & 0x7fffffffu) == 0x3f800000u) {
                c.sel[p] = (v & 0x7fffffffu) ? kSelOne : kSelZero;
                c.neg |= static_cast<uint8_t>((v >> 31) << p);
                continue;
            }
            uint32_t j = 0;
            while (j < ln && lv[j] != v) ++j;
            if (j == ln) lv[ln++] = v;
        }
        if (!ln) {
            c.file = F::kNone;
            o = c;
            continue;
        }
        const uint32_t* set = own ? lv : vals;
        const uint32_t n = own ? ln : nv;
        uint8_t comp[12] = {};
        const uint32_t s = slots.imm(set, n, comp);
        if (s == kNone) {
            fail("more vertex shader constants than the PVS has");
            return;
        }
        c.file = F::kConst, c.index = s;
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(nd >> p & 1) || c.sel[p] != kSelZero || (c.neg >> p & 1)) continue;
            const uint32_t v = o.imm[p];
            if ((v & 0x7fffffffu) == 0) continue;
            uint32_t j = 0;
            while (j < n && set[j] != v) ++j;
            c.sel[p] = comp[j];
        }
        o = own ? materialize(c, nd) : c;
    }
    // One constant address and one input address per instruction (R5xx_Acceleration_v1.5.txt:3549-3553)
    int ck = -1, ik = -1;
    for (uint32_t k = 0; k < ns; ++k) {
        Opnd& o = x.s[k];
        int& first = o.file == F::kConst ? ck : ik;
        if (o.file != F::kConst && o.file != F::kIn) continue;
        if (first < 0) {
            first = static_cast<int>(k);
            continue;
        }
        const Opnd& f = x.s[first];
        if (f.index == o.index && f.rel == o.rel) continue;
        Opnd plain = o;
        plain.neg = 0, plain.abs = false;
        const uint8_t neg = o.neg;
        const bool abs = o.abs;
        Opnd r = materialize(plain, need(x, k));
        r.neg = neg, r.abs = abs;
        o = r;
    }
    // COND_MUX reads at most two temps (R5xx_Acceleration_v1.5.txt:4818): COND_WRITE into a copy of the third
    if (x.kind == K::kVec && x.op >= kVCondMuxEq && x.op <= kVCondMuxGte) {
        uint32_t seen[3], n = 0;
        for (const Opnd& o : x.s) {
            bool dup = o.file != F::kReg;
            for (uint32_t j = 0; j < n && !dup; ++j) dup = seen[j] == o.index;
            if (!dup) seen[n++] = o.index;
        }
        if (n == 3) {
            const uint32_t t = reg();
            put(vec(kVAdd, t, x.mask, x.s[2], immop(0.0f)));
            LI w = vec(static_cast<uint8_t>(kVCondWriteEq + (x.op - kVCondMuxEq)), t, x.mask, x.s[0], x.s[1]);
            w.keep = true;
            put(w);
            Opnd z;
            for (uint8_t& c : z.sel) c = kSelZero;
            x.op = kVAdd, x.s[0] = regop(t), x.s[1] = z, x.s[2] = Opnd{};
        }
    }
}

// Writes the result of the current IR instruction: saturated, under the mask of the region
void Isel::final(LI x) {
    const bool masked = cur_mask() != kNone, merge = masked && tgt.merge;
    if (r500 || !merge) {
        x.dfile = tgt.file, x.dst = tgt.idx, x.sat = sat && r500, x.keep = merge;
        if (!r500 && sat) {
            const uint32_t t = reg();
            x.dfile = D::kReg, x.dst = t, x.sat = false;
            put(x);
            const uint32_t u = tmp(kVMax, x.mask, regop(t), immop(0.0f));
            LI mn = vec(kVMin, kNone, x.mask, regop(u), immop(1.0f));
            mn.dfile = tgt.file, mn.dst = tgt.idx;
            put(mn);
            return;
        }
        put(x);
        return;
    }
    // R300 under a mask: max(min(new, s), min(old, -s)) with s = +-FLT_MAX, no 0 * inf of masked off values
    const uint8_t mask = x.mask;
    uint32_t t = reg();
    x.dfile = D::kReg, x.dst = t;
    put(x);
    if (sat) {
        const uint32_t u = tmp(kVMax, mask, regop(t), immop(0.0f));
        t = tmp(kVMin, mask, regop(u), immop(1.0f));
    }
    if (sel_mask != cur_mask()) {
        const uint32_t e = tmp(kVMad, 1, regop(cur_mask(), ir::swz_rep(0)), immop(2.0f), immop(-1.0f));
        sel_reg = tmp(kVMul, 1, regop(e), immop(FLT_MAX));
        sel_mask = cur_mask();
    }
    const Opnd s = regop(sel_reg, ir::swz_rep(0));
    const uint32_t pa = tmp(kVMin, mask, regop(t), s), pb = tmp(kVMin, mask, regop(tgt.idx), negop(s));
    put(vec(kVMax, tgt.idx, mask, regop(pa), regop(pb)));
}

// Comparison to 1.0 / 0.0; R300 has only SGE and SLT
void Isel::cmp(ir::Op op, uint8_t mask, const Opnd& x, const Opnd& y, bool fin, uint32_t into) {
    auto emit = [&](uint8_t o, const Opnd& p, const Opnd& q) {
        LI v = vec(o, into, mask, p, q);
        if (fin) final(v);
        else put(v);
    };
    switch (op) {
    case ir::Op::kSlt: emit(kOpSlt, x, y); return;
    case ir::Op::kSge: emit(kOpSge, x, y); return;
    case ir::Op::kSgt: return r500 ? emit(kVSgt, x, y) : emit(kOpSlt, y, x);
    case ir::Op::kSle: emit(kOpSge, y, x); return;
    case ir::Op::kSeq:
        if (r500) return emit(kVSeq, x, y);
        emit(kVMul, regop(tmp(kOpSge, mask, x, y)), regop(tmp(kOpSge, mask, y, x)));
        return;
    default:
        if (r500) return emit(kVSne, x, y);
        emit(kVMax, regop(tmp(kOpSlt, mask, x, y)), regop(tmp(kOpSlt, mask, y, x)));
        return;
    }
}

// Relative constant read: A0.x is the index clamped to one past each end of the buffer, whose zero slots answer it
Opnd Isel::rel_const(const ir::Src& s, uint32_t i, uint32_t k, uint32_t slot, uint8_t rd) {
    const uint32_t r = a.vreg(a.u(i, k, 4));
    const Slots::Block* b = slots.block(s.buf);
    if (!a0_valid || a0_reg != r || a0_comp != s.rel_comp || a0_index != s.index || a0_buf != s.buf) {
        const bool was = maskop;
        maskop = true;
        const uint32_t t = tmp(kVMax, 1, regop(r, ir::swz_rep(s.rel_comp)), immop(-static_cast<float>(s.index) - 1.0f));
        const uint32_t c = tmp(kVMin, 1, regop(t), immop(static_cast<float>(b->n - s.index)));
        LI arl = vec(kVFlt2Fix, kNone, 1, regop(c));
        arl.dfile = D::kA0;
        put(arl);
        maskop = was;
        a0_valid = true, a0_reg = r, a0_comp = s.rel_comp, a0_index = s.index, a0_buf = s.buf;
    }
    Opnd o = regop(0, s.swizzle);
    o.file = F::kConst, o.index = slot, o.rel = true;
    return rel_copy ? materialize(o, rd) : o;
}

// Operand for source k of IR instruction i, in the representation of its kind
Opnd Isel::src(uint32_t i, uint32_t k) {
    const ir::Inst& in = m.code[i];
    const ir::Src& s = in.src[k];
    const ir::OpClass cls = ir::op_info(in.op).cls;
    const bool fmods = cls == ir::OpClass::kF || cls == ir::OpClass::kAny;
    const uint8_t rd = wb::ir_reads(in, k);
    Opnd o;
    switch (s.file) {
    case ir::File::kTemp:
        if (s.rel != ir::kNoRel) {
            fail("relatively addressed temporaries");
            return o;
        }
        for (uint32_t p = 0; p < 4; ++p)
            if (rd >> p & 1) o = regop(a.vreg(a.u(i, k, p)), s.swizzle);
        break;
    case ir::File::kInput:
        o = regop(in_reg[s.index], s.swizzle);
        o.file = F::kIn;
        for (uint32_t p = 0; p < 4; ++p)
            if ((rd >> p & 1) && a.kd(a.u(i, k, p)) == wb::kI) out.int_inputs |= 1u << in_reg[s.index];
        break;
    case ir::File::kConst: {
        uint8_t to_float = 0;
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(rd >> p & 1)) continue;
            const wb::Kd kd = a.kd(a.u(i, k, p));
            if (kd == wb::kB) fail("boolean constant read without a comparison");
            if (kd == wb::kI) to_float |= static_cast<uint8_t>(1u << ir::swz_comp(s.swizzle, static_cast<uint8_t>(p)));
        }
        if (s.rel != ir::kNoRel && to_float) fail("relatively addressed integer constants");
        const uint32_t slot = slots.uniform(s.buf, s.index, to_float);
        if (slot == kNone) {
            fail("more vertex shader constants than the PVS has");
            return o;
        }
        o = regop(slot, s.swizzle);
        o.file = F::kConst;
        if (s.rel != ir::kNoRel) o = rel_const(s, i, k, slot, rd);
        break;
    }
    case ir::File::kImm:
        o.file = F::kImm;
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(rd >> p & 1)) continue;
            const uint32_t bits = m.imm[s.index * 4 + ir::swz_comp(s.swizzle, static_cast<uint8_t>(p))];
            uint32_t v = bits;
            switch (a.kd(a.u(i, k, p))) {
            case wb::kI: v = fbits(static_cast<float>(static_cast<int32_t>(bits))); break;
            case wb::kB:
                if (bits && bits != 0xffffffffu) fail("boolean immediate other than 0 and ~0");
                v = bits ? fbits(1.0f) : 0;
                break;
            default:
                if (fmods) {
                    if (s.abs) v &= 0x7fffffffu;
                    if (s.neg) v ^= 0x80000000u;
                }
                break;
            }
            o.imm[p] = v;
        }
        return o;
    default:
        fail("operand file the vertex shader cannot read");
        return o;
    }
    if (fmods) o.neg = s.neg ? 0xf : 0, o.abs = s.abs;
    return o;
}

// Math engine operation on the positions in mask, one instruction per distinct operand position
void Isel::scalar(uint8_t op, uint8_t mask, const Opnd& x, const Opnd& y) {
    uint8_t done = 0;
    for (uint32_t p = 0; p < 4; ++p) {
        if (!(mask >> p & 1) || (done >> p & 1)) continue;
        uint8_t grp = 0;
        for (uint32_t q = p; q < 4; ++q)
            if ((mask >> q & 1) && same_pos(x, p, q) && same_pos(y, p, q)) grp |= static_cast<uint8_t>(1u << q);
        done |= grp;
        final(math(op, kNone, grp, at(x, p), y.file == F::kNone ? Opnd{} : at(y, p)));
    }
}

// Break, continue and return: the vertices of the current mask leave every region down to rs[down_to]
void Isel::clear_masks(uint32_t down_to) {
    const bool was = maskop;
    maskop = true;
    const uint32_t nb = reg();
    put(vec(kVAdd, nb, 1, negop(regop(cur_mask(), ir::swz_rep(0))), immop(1.0f)));
    for (uint32_t r = static_cast<uint32_t>(rs.size()); r-- > down_to;)
        if (rs[r].mask != kNone) put(vec(kVMul, rs[r].mask, 1, regop(rs[r].mask), regop(nb, ir::swz_rep(0))));
    maskop = was;
}

// R300 runs every branch: the write of instruction i keeps old values of its register that a later instruction, or
// an earlier one of an enclosing loop, still reads
bool Isel::old_live(uint32_t i) {
    const ir::Inst& in = m.code[i];
    auto reads_old = [&](uint32_t j) {
        const ir::Inst& r = m.code[j];
        for (uint32_t k = 0; k < ir::op_info(r.op).srcs; ++k) {
            if (r.src[k].file != ir::File::kTemp) continue;
            const uint8_t rd = wb::ir_reads(r, k);
            for (uint32_t p = 0; p < 4; ++p) {
                const uint32_t id = (rd >> p & 1) ? a.u(j, k, p) : kNone;
                if (id == kNone || (def_of[id] != kNone && def_of[id] >= i)) continue;
                const uint32_t c = ir::swz_comp(r.src[k].swizzle, static_cast<uint8_t>(p));
                if ((in.dst.mask >> c & 1) && a.vreg(id) == a.vreg(a.def[i] + c)) return true;
            }
        }
        return false;
    };
    for (uint32_t j = i + 1; j < m.code.size(); ++j)
        if (reads_old(j)) return true;
    uint32_t outer = loop_in[i];
    while (outer != kNone && loop_in[outer] != kNone) outer = loop_in[outer];
    for (uint32_t j = outer == kNone ? i : outer; j < i; ++j)
        if (reads_old(j)) return true;
    return false;
}

// Loop nesting, exits inside each If, continues of each loop, outputs written under a mask
bool Isel::prepass() {
    const uint32_t n = static_cast<uint32_t>(m.code.size());
    if (!if_exit.resize(n) || !loop_cont.resize(n) || !out_masked.resize(m.outputs.size()) || !def_of.resize(a.nids) ||
        !loop_in.resize(n))
        return fail("out of memory");
    for (uint32_t& d : def_of) d = kNone;
    for (uint32_t i = 0; i < n; ++i)
        if (a.def[i] != kNone)
            for (uint32_t c = 0; c < 4; ++c)
                if (m.code[i].dst.mask >> c & 1) def_of[a.def[i] + c] = i;
    {
        Vec<uint32_t> ls;
        for (uint32_t i = 0; i < n; ++i) {
            if (m.code[i].op == ir::Op::kEndLoop) ls.pop();
            loop_in[i] = ls.empty() ? kNone : ls.back();
            if (m.code[i].op == ir::Op::kLoop) ls.push(i);
        }
        if (ls.failed()) return fail("out of memory");
    }
    Vec<uint32_t> st;
    uint32_t loops = 0, depth = 0, maxdepth = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const ir::Op op = m.code[i].op;
        if (op == ir::Op::kRet && !st.empty()) cond_ret = true;
        if (op == ir::Op::kBreak || op == ir::Op::kCont || op == ir::Op::kRet)
            for (uint32_t j : st)
                if (m.code[j].op == ir::Op::kIf) if_exit[j] = 1;
        if (op == ir::Op::kCont)
            for (uint32_t j = static_cast<uint32_t>(st.size()); j--;)
                if (m.code[st[j]].op == ir::Op::kLoop) {
                    loop_cont[st[j]] = 1;
                    break;
                }
        if (op == ir::Op::kIf || op == ir::Op::kLoop) st.push(i);
        if (op == ir::Op::kLoop) ++loops, maxdepth = ++depth > maxdepth ? depth : maxdepth;
        if (op == ir::Op::kEndIf || op == ir::Op::kEndLoop) {
            if (op == ir::Op::kEndLoop) --depth;
            st.pop();
        }
        if (m.code[i].dst.file == ir::File::kOutput && !st.empty()) out_masked[m.code[i].dst.index] = 1;
    }
    if (cond_ret)
        for (uint8_t& o : out_masked) o = 1;
    if (maxdepth > lim.loops) return fail(r500 ? "loops nested deeper than the 4 levels of R500" : "nested loops: R300 loops do not nest");
    if (loops > kFcOps) return fail("more than 16 loops");
    return true;
}

bool Isel::inst(uint32_t i) {
    const ir::Inst& in = m.code[i];
    const ir::OpInfo& info = ir::op_info(in.op);
    if (in.op == ir::Op::kNop) return true;
    if (info.cls == ir::OpClass::kTex) return fail("vertex texture fetch: R300 to R500 have none");
    if (info.cls != ir::OpClass::kF && info.cls != ir::OpClass::kI && info.cls != ir::OpClass::kAny)
        return fail("memory, double and other operations the vertex shader does not have");
    if (in.op == ir::Op::kDdx || in.op == ir::Op::kDdy || ir::is_interp(in.op)) return fail("fragment shader operation in a vertex shader");
    if (in.dst.sat && info.cls == ir::OpClass::kI) return fail("saturated integer result");
    if (in.dst.rel != ir::kNoRel) return fail("relatively addressed temporaries");
    const uint8_t mask = in.dst.mask;
    sat = in.dst.sat;
    tgt = Target{};
    if (in.dst.file == ir::File::kTemp) {
        tgt.file = D::kReg, tgt.idx = a.vreg(a.def[i] + static_cast<uint32_t>(__builtin_ctz(mask)));
        tgt.merge = merge_reg[tgt.idx] || (!r500 && cur_mask() != kNone && old_live(i));
    } else if (in.dst.file == ir::File::kOutput) {
        if (shadow[in.dst.index] != kNone) tgt.file = D::kReg, tgt.idx = shadow[in.dst.index], tgt.merge = true;
        else tgt.file = D::kOut, tgt.idx = slot_of[in.dst.index];
    } else {
        return fail("result the vertex shader cannot write");
    }
    // Several relative constant reads at different addresses: all but one go through a register
    {
        int first = -1;
        rel_copy = false;
        for (uint32_t k = 0; k < info.srcs; ++k) {
            const ir::Src& s = in.src[k];
            if (s.file != ir::File::kConst || s.rel == ir::kNoRel) continue;
            if (first < 0) {
                first = static_cast<int>(k);
                continue;
            }
            const ir::Src& f = in.src[first];
            if (f.index != s.index || f.buf != s.buf || f.rel_comp != s.rel_comp ||
                a.vreg(a.u(i, static_cast<uint32_t>(first), 4)) != a.vreg(a.u(i, k, 4)))
                rel_copy = true;
        }
    }
    auto S = [&](uint32_t k) { return src(i, k); };
    auto fin = [&](uint8_t op, const Opnd& s0, const Opnd& s1 = {}, const Opnd& s2 = {}) { final(vec(op, kNone, mask, s0, s1, s2)); };
    auto kd_dst = [&](uint32_t c) { return a.kd(a.def[i] + c); };
    auto reads_target = [&]() {
        if (tgt.file != D::kReg) return false;
        for (uint32_t k = 0; k < info.srcs; ++k)
            if (in.src[k].file == ir::File::kTemp)
                for (uint32_t p = 0; p < 4; ++p)
                    if (a.u(i, k, p) != kNone && a.vreg(a.u(i, k, p)) == tgt.idx) return true;
        return false;
    };
    // The result goes to a fresh register first when later steps still read the destination
    auto via = [&](auto&& body) {
        if (!reads_target() || __builtin_popcount(mask) < 2) return body();
        const Target t0 = tgt;
        const bool s0 = sat;
        const uint32_t t = reg();
        tgt = Target{D::kReg, t, false}, sat = false;
        // the steps are unmasked writes of a fresh register
        const Region saved = rs.back();
        rs.back().mask = r500 ? rs.back().mask : kNone;
        body();
        rs.back() = saved;
        tgt = t0, sat = s0;
        fin(kVAdd, regop(t), immop(0.0f));
    };

    switch (in.op) {
    case ir::Op::kMov: case ir::Op::kI2F: case ir::Op::kU2F: fin(kVAdd, S(0), immop(0.0f)); break;
    case ir::Op::kINeg: fin(kVAdd, negop(S(0)), immop(0.0f)); break;
    case ir::Op::kIAbs: {
        Opnd s = S(0);
        if (s.file == F::kImm) for (uint32_t& v : s.imm) v &= 0x7fffffffu;
        else s.abs = true, s.neg = 0;
        fin(kVAdd, s, immop(0.0f));
        break;
    }
    case ir::Op::kSel: {
        const Opnd c = S(0), x = S(1), y = S(2);
        bool booleans = true;
        for (uint32_t p = 0; p < 4; ++p)
            if ((mask >> p & 1) && a.kd(a.u(i, 0, p)) != wb::kB) booleans = false;
        if (r500) {
            fin(kVCondMuxEq, c, y, x);
            break;
        }
        const Opnd cb = booleans ? c : regop(cmp_tmp(ir::Op::kSne, mask, c, immop(0.0f)));
        const Opnd s = regop(tmp(kVMul, mask, regop(tmp(kVMad, mask, cb, immop(2.0f), immop(-1.0f))), immop(FLT_MAX)));
        const uint32_t pa = tmp(kVMin, mask, x, s), pb = tmp(kVMin, mask, y, negop(s));
        fin(kVMax, regop(pa), regop(pb));
        break;
    }
    case ir::Op::kAdd: case ir::Op::kIAdd: fin(kVAdd, S(0), S(1)); break;
    case ir::Op::kISub: fin(kVAdd, S(0), negop(S(1))); break;
    case ir::Op::kMul: case ir::Op::kIMul: fin(kVMul, S(0), S(1)); break;
    case ir::Op::kMad: fin(kVMad, S(0), S(1), S(2)); break;
    case ir::Op::kDp2: case ir::Op::kDp3: case ir::Op::kDp4: {
        Opnd x = S(0), y = S(1);
        for (uint32_t p = in.op == ir::Op::kDp2 ? 2 : in.op == ir::Op::kDp3 ? 3 : 4; p < 4; ++p) force0(x, p), force0(y, p);
        fin(kVDot, x, y);
        break;
    }
    case ir::Op::kMin: case ir::Op::kIMin: case ir::Op::kUMin: fin(kVMin, S(0), S(1)); break;
    case ir::Op::kMax: case ir::Op::kIMax: case ir::Op::kUMax: fin(kVMax, S(0), S(1)); break;
    case ir::Op::kFract: fin(kVFrc, S(0)); break;
    case ir::Op::kFloor: {
        const Opnd x = S(0);
        fin(kVAdd, x, negop(regop(tmp(kVFrc, mask, x))));
        break;
    }
    case ir::Op::kCeil: {
        const Opnd x = S(0);
        fin(kVAdd, x, regop(tmp(kVFrc, mask, negop(x))));
        break;
    }
    case ir::Op::kTrunc: case ir::Op::kF2I: { // floor, plus 1 for negative values with a fraction
        const Opnd x = S(0);
        const uint32_t fr = tmp(kVFrc, mask, x);
        const uint32_t fl = tmp(kVAdd, mask, x, negop(regop(fr)));
        const uint32_t ng = tmp(kOpSlt, mask, x, immop(0.0f));
        const uint32_t nz = tmp(kOpSlt, mask, immop(0.0f), regop(fr));
        fin(kVMad, regop(ng), regop(nz), regop(fl));
        break;
    }
    case ir::Op::kF2U: {
        const uint32_t t = tmp(kVMax, mask, S(0), immop(0.0f));
        fin(kVAdd, regop(t), negop(regop(tmp(kVFrc, mask, regop(t)))));
        break;
    }
    case ir::Op::kRound: { // half to even: floor + (f > 0.5 || (f == 0.5 && floor odd))
        const Opnd x = S(0);
        const uint32_t f = tmp(kVFrc, mask, x);
        const uint32_t r = tmp(kVAdd, mask, x, negop(regop(f)));
        const uint32_t g = tmp(kOpSlt, mask, immop(0.5f), regop(f));
        const uint32_t e = cmp_tmp(ir::Op::kSeq, mask, regop(f), immop(0.5f));
        const uint32_t h = tmp(kVFrc, mask, regop(tmp(kVMul, mask, regop(r), immop(0.5f))));
        const uint32_t eh = tmp(kVMul, mask, regop(e), regop(h));
        const uint32_t t = tmp(kVMad, mask, regop(eh), immop(2.0f), regop(g));
        fin(kVAdd, regop(r), regop(t));
        break;
    }
    case ir::Op::kSign: {
        const Opnd x = S(0);
        const uint32_t p = tmp(kOpSlt, mask, immop(0.0f), x), n = tmp(kOpSlt, mask, x, immop(0.0f));
        fin(kVAdd, regop(p), negop(regop(n)));
        break;
    }
    case ir::Op::kSlt: case ir::Op::kILt: case ir::Op::kULt: cmp(ir::Op::kSlt, mask, S(0), S(1), true); break;
    case ir::Op::kSge: case ir::Op::kIGe: case ir::Op::kUGe: cmp(ir::Op::kSge, mask, S(0), S(1), true); break;
    case ir::Op::kSle: case ir::Op::kSgt: cmp(in.op, mask, S(0), S(1), true); break;
    case ir::Op::kSeq: case ir::Op::kIEq: cmp(ir::Op::kSeq, mask, S(0), S(1), true); break;
    case ir::Op::kSne: case ir::Op::kINe: cmp(ir::Op::kSne, mask, S(0), S(1), true); break;
    case ir::Op::kShl: case ir::Op::kIShr: case ir::Op::kUShr: {
        if (in.src[1].file != ir::File::kImm) return fail("shift by a variable count");
        if (wb::sign_test(m, in)) {
            fin(kOpSlt, S(0), immop(0.0f));
            break;
        }
        Opnd x = S(0), k = immop(0.0f);
        for (uint32_t p = 0; p < 4; ++p) {
            const uint32_t n = m.imm[in.src[1].index * 4 + ir::swz_comp(in.src[1].swizzle, static_cast<uint8_t>(p))] & 31;
            k.imm[p] = fbits(in.op == ir::Op::kShl ? static_cast<float>(1u << n) : 1.0f / static_cast<float>(1u << n));
        }
        if (in.op == ir::Op::kShl) {
            fin(kVMul, x, k);
            break;
        }
        const uint32_t t = tmp(kVMul, mask, x, k);
        fin(kVAdd, regop(t), negop(regop(tmp(kVFrc, mask, regop(t)))));
        break;
    }
    case ir::Op::kNot: {
        Opnd one = immop(0.0f);
        for (uint32_t c = 0; c < 4; ++c) one.imm[c] = fbits(kd_dst(c) == wb::kB ? 1.0f : -1.0f);
        fin(kVAdd, negop(S(0)), one);
        break;
    }
    case ir::Op::kAnd: case ir::Op::kOr: case ir::Op::kXor: {
        const int ik = in.src[1].file == ir::File::kImm ? 1 : in.src[0].file == ir::File::kImm ? 0 : -1;
        bool booleans = true;
        for (uint32_t c = 0; c < 4; ++c)
            if ((mask >> c & 1) && kd_dst(c) != wb::kB) booleans = false;
        Opnd x = S(ik < 0 ? 0 : static_cast<uint32_t>(1 - ik)), k = S(ik < 0 ? 1 : static_cast<uint32_t>(ik));
        if (!booleans) { // b & K: K where b is true, in the kind of the result
            if (ik < 0 || in.op != ir::Op::kAnd) return fail("bitwise operation on integers");
            for (uint32_t c = 0; c < 4; ++c)
                if ((mask >> c & 1) && !finite(k.imm[c])) return fail("bitwise operation on integers");
        }
        if (in.op == ir::Op::kXor) cmp(ir::Op::kSne, mask, x, k, true);
        else fin(in.op == ir::Op::kAnd ? kVMul : kVMax, x, k);
        break;
    }
    case ir::Op::kDiv: {
        Opnd x = S(0), y = S(1);
        if (y.file == F::kImm) {
            bool ok = true;
            for (uint32_t p = 0; p < 4; ++p) {
                if (!(mask >> p & 1)) continue;
                const uint32_t r = fbits(1.0f / bitsf(y.imm[p]));
                ok = ok && finite(r) && finite(y.imm[p]);
                y.imm[p] = r;
            }
            if (ok) {
                fin(kVMul, x, y);
                break;
            }
            y = S(1);
        }
        const uint32_t t = reg();
        const Target t0 = tgt;
        const bool s0 = sat;
        const Region saved = rs.back();
        tgt = Target{D::kReg, t, false}, sat = false;
        if (!r500) rs.back().mask = kNone;
        scalar(r500 ? kMRcpIeee : kMRcpDx, mask, y, Opnd{});
        rs.back() = saved, tgt = t0, sat = s0;
        fin(kVMul, x, regop(t));
        break;
    }
    case ir::Op::kRcp: case ir::Op::kRsq: case ir::Op::kExp2: case ir::Op::kLog2: case ir::Op::kPow:
        via([&]() {
            const uint8_t op = in.op == ir::Op::kRcp ? (r500 ? kMRcpIeee : kMRcpDx)
                             : in.op == ir::Op::kRsq ? (r500 ? kMRsqIeee : kMRsqDx)
                             : in.op == ir::Op::kExp2 ? kMExp2Full
                             : in.op == ir::Op::kLog2 ? (r500 ? kMLog2Ieee : kMLog2Full) : kMPow;
            scalar(op, mask, S(0), in.op == ir::Op::kPow ? S(1) : Opnd{});
        });
        break;
    case ir::Op::kSqrt: { // x * rsq(x), 0 for 0 since the DX reciprocal root of 0 is the largest float
        const Opnd x = S(0);
        const uint32_t t = reg();
        const Target t0 = tgt;
        const bool s0 = sat;
        const Region saved = rs.back();
        tgt = Target{D::kReg, t, false}, sat = false;
        if (!r500) rs.back().mask = kNone;
        scalar(kMRsqDx, mask, x, Opnd{});
        rs.back() = saved, tgt = t0, sat = s0;
        fin(kVMul, x, regop(t));
        break;
    }
    case ir::Op::kSin: case ir::Op::kCos: { // the unit clamps its operand to [-pi, pi] (R5xx_Acceleration_v1.5.txt:4471)
        const uint32_t u = tmp(kVMad, mask, S(0), immop(0.5f / kPi), immop(0.5f));
        const uint32_t f = tmp(kVFrc, mask, regop(u));
        const uint32_t r = tmp(kVMad, mask, regop(f), immop(2.0f * kPi), immop(-kPi));
        scalar(in.op == ir::Op::kSin ? kMSin : kMCos, mask, regop(r), Opnd{});
        break;
    }
    case ir::Op::kIDiv: case ir::Op::kUDiv: case ir::Op::kIMod: case ir::Op::kUMod: return fail("integer division");
    default: return fail("operation the vertex shader does not have");
    }
    return !why;
}

bool Isel::run() {
    slots.limit = lim.consts;
    if (!prepass()) return false;
    if (!trips.init()) return fail("out of memory");
    regs = a.vregs;
    if (!merge_reg.resize(a.vregs) || !shadow.resize(m.outputs.size())) return fail("out of memory");
    for (uint32_t x = 0; x < a.nids; ++x)
        if (a.is_phi[x] && a.used[x]) merge_reg[a.vreg(x)] = 1;
    for (uint32_t t = 0; t < a.nt; ++t)
        if (a.pinned[t]) merge_reg[a.vreg(t * 4)] = 1;
    Region top{Region::kTop, kNone, kNone};
    if (cond_ret) top.mask = reg();
    rs.push(top);
    // Zero for the values a use may see before any write, and for masked outputs
    Vec<uint8_t> zero;
    if (!zero.resize(a.vregs)) return fail("out of memory");
    for (uint32_t x = 0; x < a.nt * 4; ++x)
        if (a.used[x] || a.pinned[x / 4]) zero[a.vreg(x)] |= static_cast<uint8_t>(1u << (x & 3));
    // R300 merges read the old value of every merge web
    for (uint32_t i = 0; i < m.code.size() && !r500; ++i) {
        const ir::Inst& in = m.code[i];
        if (in.dst.file != ir::File::kTemp || a.def[i] == kNone) continue;
        for (uint32_t c = 0; c < 4; ++c)
            if ((in.dst.mask >> c & 1) && merge_reg[a.vreg(a.def[i] + c)]) zero[a.vreg(a.def[i] + c)] |= static_cast<uint8_t>(1u << c);
    }
    maskop = true;
    for (uint32_t r = 0; r < a.vregs; ++r)
        if (zero[r]) put(vec(kVAdd, r, zero[r], immop(0.0f), immop(0.0f)));
    for (uint32_t o = 0; o < m.outputs.size(); ++o) {
        shadow[o] = kNone;
        if (!out_masked[o]) continue;
        if (r500) {
            LI z = vec(kVAdd, kNone, 0xf, immop(0.0f), immop(0.0f));
            z.dfile = D::kOut, z.dst = slot_of[o];
            put(z);
        } else {
            shadow[o] = reg();
            put(vec(kVAdd, shadow[o], 0xf, immop(0.0f), immop(0.0f)));
        }
    }
    if (cond_ret) put(vec(kVAdd, top.mask, 1, immop(1.0f), immop(0.0f)));
    bool pos = false;
    for (const ir::Io& io : m.outputs) pos = pos || io.sem == ir::Sem::kPosition;
    if (!pos) { // the position vector has to be written (R5xx_Acceleration_v1.5.txt:3516)
        LI z = vec(kVAdd, kNone, 0xf, immop(0.0f), immop(0.0f));
        z.dfile = D::kOut, z.dst = 0;
        put(z);
    }
    for (uint8_t fv : extra.fills) {
        Opnd one = immop(0.0f);
        one.imm[3] = fbits(1.0f);
        LI z = vec(kVAdd, kNone, 0xf, one, immop(0.0f));
        z.dfile = D::kOut, z.dst = fv;
        put(z);
    }
    maskop = false;
    // Relatively read constant buffers lie in one block of slots, framed by zeros
    for (uint32_t i = 0; i < m.code.size(); ++i)
        for (uint32_t k = 0; k < ir::op_info(m.code[i].op).srcs; ++k) {
            const ir::Src& s = m.code[i].src[k];
            if (s.file != ir::File::kConst || s.rel == ir::kNoRel || slots.block(s.buf)) continue;
            uint32_t n = 0;
            for (const ir::ConstBuf& cb : m.cbufs)
                if (cb.binding == s.buf) n = cb.vec4s;
            if (slots.list.size() + n + 2 > lim.consts) return fail("relatively addressed constants beyond the 256 of the PVS");
            slots.blocks.push(Slots::Block{s.buf, static_cast<uint32_t>(slots.list.size()), n});
            for (uint32_t v = 0; v < n + 2; ++v) {
                Const c;
                c.imm = v == 0 || v == n + 1, c.buf = s.buf, c.vec4 = v - 1;
                slots.add(c, c.imm ? 0xf : 0);
            }
        }
    bool dead = false;
    uint32_t dead_nest = 0;
    for (uint32_t i = 0; i < m.code.size() && !why; ++i) {
        const ir::Inst& in = m.code[i];
        if (dead) { // code after break, continue and return up to the end of its block
            if (in.op == ir::Op::kIf || in.op == ir::Op::kLoop) {
                ++dead_nest;
                continue;
            }
            if (in.op == ir::Op::kEndIf || in.op == ir::Op::kEndLoop || in.op == ir::Op::kElse) {
                if (dead_nest) {
                    dead_nest -= in.op != ir::Op::kElse;
                    continue;
                }
                dead = false;
            } else {
                continue;
            }
        }
        switch (in.op) {
        case ir::Op::kIf: {
            maskop = true;
            const Opnd c = at(src(i, 0), 0);
            const uint32_t cb = reg();
            // R500: predicated condition webs hold stale values where the mask is off, SNE makes them 0 / 1
            if (a.kd(a.u(i, 0, 0)) == wb::kB && !r500) put(vec(kVAdd, cb, 1, c, immop(0.0f)));
            else cmp(ir::Op::kSne, 1, c, immop(0.0f), false, cb);
            uint32_t mk = cb;
            if (cur_mask() != kNone) put(vec(kVMul, mk = reg(), 1, regop(cur_mask()), regop(cb, ir::swz_rep(0))));
            else if (if_exit[i]) put(vec(kVAdd, mk = reg(), 1, regop(cb), immop(0.0f)));
            maskop = false;
            rs.push(Region{Region::kIf, mk, cb});
            break;
        }
        case ir::Op::kElse: {
            const uint32_t parent = rs[rs.size() - 2].mask, mk = reg();
            const Opnd cb = regop(rs.back().cond, ir::swz_rep(0));
            maskop = true;
            if (parent == kNone) put(vec(kVAdd, mk, 1, negop(cb), immop(1.0f)));
            else put(vec(kVMad, mk, 1, regop(parent, ir::swz_rep(0)), negop(cb), regop(parent, ir::swz_rep(0))));
            maskop = false;
            rs.back().mask = mk;
            break;
        }
        case ir::Op::kEndIf: rs.pop(); break;
        case ir::Op::kLoop: {
            const uint32_t mk = reg(), parent = cur_mask();
            maskop = true;
            put(vec(kVAdd, mk, 1, parent == kNone ? immop(1.0f) : regop(parent, ir::swz_rep(0)), immop(0.0f)));
            LI l;
            l.kind = K::kLoop, l.count = trips.count(i);
            if (l.count == kNone) return fail("loop of more than 255 iterations");
            push(l);
            rs.push(Region{Region::kLoop, mk, kNone});
            if (loop_cont[i]) {
                const uint32_t body = reg();
                put(vec(kVAdd, body, 1, regop(mk, ir::swz_rep(0)), immop(0.0f)));
                rs.push(Region{Region::kBody, body, kNone});
            }
            maskop = false;
            break;
        }
        case ir::Op::kEndLoop: {
            if (rs.back().type == Region::kBody) rs.pop();
            rs.pop();
            LI e;
            e.kind = K::kEnd;
            push(e);
            break;
        }
        case ir::Op::kBreak: case ir::Op::kCont: {
            const Region::Type want = in.op == ir::Op::kBreak ? Region::kLoop : Region::kBody;
            uint32_t r = static_cast<uint32_t>(rs.size());
            while (r-- && rs[r].type != want) {}
            clear_masks(r);
            dead = true;
            break;
        }
        case ir::Op::kRet:
            if (cur_mask() != kNone) clear_masks(0);
            dead = true;
            break;
        default: inst(i); break;
        }
        if (code.failed() || slots.list.failed()) return fail("out of memory");
    }
    // R300: the masked outputs leave their registers at the end
    for (uint32_t o = 0; o < m.outputs.size() && !why; ++o) {
        if (shadow[o] == kNone) continue;
        LI mv = vec(kVAdd, kNone, 0xf, regop(shadow[o]), immop(0.0f));
        mv.dfile = D::kOut, mv.dst = slot_of[o];
        put(mv);
    }
    return !why;
}

// ---- Register allocation: liveness per component over the loops, then per component interval assignment

bool allocate(const Vec<LI>& code, uint32_t regs, uint32_t limit, Vec<uint32_t>& phys, uint32_t& used, const char*& why) {
    const uint32_t n = static_cast<uint32_t>(code.size());
    Vec<uint32_t> loop_of, match; // kLoop / kEnd position -> loop number, partner position
    Vec<uint32_t> st;
    uint32_t loops = 0;
    if (!loop_of.resize(n) || !match.resize(n)) return why = "out of memory", false;
    for (uint32_t j = 0; j < n; ++j) {
        if (code[j].kind == K::kLoop) st.push(j), loop_of[j] = loops++;
        if (code[j].kind == K::kEnd) {
            const uint32_t b = st.back();
            st.pop();
            match[j] = b, match[b] = j, loop_of[j] = loop_of[b];
        }
    }
    Vec<uint8_t> live, body, comp;
    Vec<uint32_t> start, end;
    if (!live.resize(regs) || !body.resize(size_t(loops) * regs) || !comp.resize(regs) || !start.resize(regs) || !end.resize(regs))
        return why = "out of memory", false;
    for (uint32_t v = 0; v < regs; ++v) start[v] = kNone, end[v] = 0;
    auto mark = [&](uint32_t v, uint32_t j) {
        if (start[v] == kNone || j < start[v]) start[v] = j;
        if (j > end[v]) end[v] = j;
    };
    for (bool record = false;;) {
        bool changed = false;
        for (uint8_t& l : live) l = 0;
        for (uint32_t j = n; j--;) {
            const LI& x = code[j];
            if (x.kind == K::kEnd) {
                const uint8_t* b = &body[size_t(loop_of[j]) * regs];
                for (uint32_t v = 0; v < regs; ++v) {
                    live[v] |= b[v];
                    if (record && live[v]) mark(v, j);
                }
                continue;
            }
            if (x.kind == K::kLoop) {
                uint8_t* b = &body[size_t(loop_of[j]) * regs];
                for (uint32_t v = 0; v < regs; ++v) {
                    if ((live[v] | b[v]) != b[v]) b[v] |= live[v], changed = true;
                    if (record && live[v]) mark(v, j);
                }
                continue;
            }
            if (x.dfile == D::kReg) {
                if (!x.keep) live[x.dst] &= static_cast<uint8_t>(~x.mask);
                else live[x.dst] |= x.mask;
                if (record) mark(x.dst, j), comp[x.dst] |= x.mask;
            }
            for (uint32_t k = 0; k < 3; ++k) {
                const Opnd& o = x.s[k];
                if (o.file != F::kReg) continue;
                const uint8_t c = comps(o, need(x, k));
                if (!c) continue;
                live[o.index] |= c;
                if (record) mark(o.index, j), comp[o.index] |= c;
            }
        }
        if (record) break;
        if (!changed) record = true;
    }
    for (uint32_t v = 0; v < regs; ++v)
        if (live[v] && start[v] != kNone) start[v] = 0;
    // in order of their start
    Vec<uint32_t> order, first;
    if (!order.resize(regs) || !first.resize(n + 2) || !phys.resize(regs)) return why = "out of memory", false;
    for (uint32_t v = 0; v < regs; ++v)
        if (start[v] != kNone) ++first[start[v] + 1];
    for (uint32_t j = 0; j <= n; ++j) first[j + 1] += first[j];
    for (uint32_t v = 0; v < regs; ++v)
        if (start[v] != kNone) order[first[start[v]]++] = v;
    const uint32_t count = first[n];
    Vec<int64_t> busy;
    if (!busy.resize(size_t(limit) * 4)) return why = "out of memory", false;
    for (int64_t& b : busy) b = -1;
    used = 0;
    for (uint32_t q = 0; q < count; ++q) {
        const uint32_t v = order[q];
        if (!comp[v]) comp[v] = 1;
        uint32_t p = 0;
        for (; p < limit; ++p) {
            bool ok = true;
            for (uint32_t c = 0; c < 4 && ok; ++c)
                if (comp[v] >> c & 1) ok = busy[p * 4 + c] <= static_cast<int64_t>(start[v]);
            if (ok) break;
        }
        if (p == limit) return why = "more temporaries than the 32 per vertex of the PVS", false;
        for (uint32_t c = 0; c < 4; ++c)
            if (comp[v] >> c & 1) busy[p * 4 + c] = end[v];
        phys[v] = p;
        used = p + 1 > used ? p + 1 : used;
    }
    return true;
}

// ---- Encoding

uint32_t src_word(const Opnd& o, const Vec<uint32_t>& phys) {
    uint32_t type = kSrcTemp, index = o.index;
    if (o.file == F::kReg) index = phys[o.index];
    else if (o.file == F::kIn) type = kSrcInput;
    else if (o.file == F::kConst) type = kSrcConst;
    uint32_t w = type | (o.abs ? kSrcAbs : 0u) | (o.rel ? kSrcRelA0 : 0u) | index << 5;
    for (uint32_t p = 0; p < 4; ++p) w |= static_cast<uint32_t>(o.sel[p]) << kSwzShift[p] | static_cast<uint32_t>(o.neg >> p & 1) << (kNegShift + p);
    return w;
}

bool encode(const LI& x, const Vec<uint32_t>& phys, uint32_t* w, const char*& why) {
    const uint32_t ns = nsrc(x);
    Opnd s[3] = {x.s[0], x.s[1], x.s[2]};
    // Operands of forced values only read the address of another one
    const Opnd* base = nullptr;
    for (uint32_t k = 0; k < ns; ++k)
        if (s[k].file != F::kNone && !base) base = &x.s[k];
    for (uint32_t k = 0; k < ns; ++k)
        if (s[k].file == F::kNone && base) s[k].file = base->file, s[k].index = base->index, s[k].rel = base->rel, s[k].abs = false;
    if (x.kind == K::kMath) { // math operands: A, then the exponent in B and C or A replicated (R5xx_Acceleration_v1.5.txt:3896-3915)
        s[2] = ns == 2 ? s[1] : s[0];
        s[1] = s[2];
    } else {
        for (uint32_t k = ns; k < 3; ++k) {
            s[k] = ns ? s[0] : Opnd{};
            for (uint8_t& c : s[k].sel) c = kSelZero;
            s[k].neg = 0;
        }
    }
    uint32_t op = x.op;
    uint32_t unique[3], nu = 0;
    for (uint32_t k = 0; k < (x.kind == K::kVec ? ns : 0); ++k) {
        if (s[k].file != F::kReg) continue;
        bool dup = false;
        for (uint32_t j = 0; j < nu; ++j) dup = dup || unique[j] == phys[s[k].index];
        if (!dup) unique[nu++] = phys[s[k].index];
    }
    uint32_t flags = x.kind == K::kMath ? kMathInst : 0u;
    if (nu == 3) {
        if (x.kind != K::kVec || (op != kVMad && op != kVM2xAdd)) return why = "three temporaries read by an operation without macro", false;
#if R300_PVS_MUTATE != 4
        flags |= kMacroInst;
        op = op == kVMad ? 0u : 1u; // PVS_MACRO_OP_2CLK_MADD, _M2X_ADD (R5xx_Acceleration_v1.5.txt:4730)
#endif
    }
    uint32_t type = kDstTemp, offset = 0;
    if (x.dfile == D::kReg) offset = phys[x.dst];
    else if (x.dfile == D::kOut) type = kDstOut, offset = x.dst;
    else if (x.dfile == D::kA0) type = kDstA0;
    w[0] = op | flags | type << 8 | offset << 13 | static_cast<uint32_t>(x.mask) << 20;
    if (x.sat) w[0] |= x.kind == K::kMath ? kMeSat : kVeSat;
    if (x.pred) w[0] |= kPredEnable | kPredSense;
    for (uint32_t k = 0; k < 3; ++k) w[1 + k] = src_word(s[k], phys);
    return true;
}

bool layout(const Vec<LI>& code, const Vec<uint32_t>& phys, bool r500, const Limits& lim, Program& out, const char*& why) {
    struct Open {
        uint32_t fc, act, rtn, count;
    };
    Vec<Open> st;
    Vec<uint8_t> marks; // per instruction: 1 loop activation, 2 loop end
    uint32_t pos_last = 0, src_last = 0, nfc = 0;
    bool pos_pending = false, src_pending = false;
    auto emit_word = [&](const LI& x) {
        uint32_t w[4];
        if (!encode(x, phys, w, why)) return false;
        for (uint32_t v : w) out.code.push(v);
        marks.push(0);
        const uint32_t idx = out.insts() - 1;
        bool reads_in = false;
        for (uint32_t k = 0; k < 3; ++k) reads_in = reads_in || (x.s[k].file == F::kIn && need(x, k));
        if (x.dfile == D::kOut && x.dst == 0) {
            if (st.empty()) pos_last = idx, pos_pending = false;
            else pos_pending = true;
        }
        if (reads_in) {
            if (st.empty()) src_last = idx, src_pending = false;
            else src_pending = true;
        }
        return true;
    };
    auto nop = [&]() {
        LI x;
        x.op = kVNop;
        return emit_word(x);
    };
    for (const LI& x : code) {
        if (x.kind == K::kLoop) {
            const uint32_t idx = out.insts();
            if (!idx || marks[idx - 1]) {
                if (!nop()) return false;
            }
            const uint32_t act = out.insts() - 1;
            marks[act] |= 1;
            st.push(Open{nfc++, act, act + 1, x.count});
            continue;
        }
        if (x.kind == K::kEnd) {
            const Open o = st.back();
            if (out.insts() <= o.rtn || marks[out.insts() - 1]) {
                if (!nop()) return false;
            }
            const uint32_t last = out.insts() - 1;
            marks[last] |= 2;
            st.pop();
            out.fc_opc |= 2u << (2 * o.fc); // LOOP
            out.fc_loop_index[o.fc] = 1u << 8; // initial 0, step 1
            if (r500) out.fc_addr[o.fc] = o.act | o.count << 16, out.fc_uw[o.fc] = last | o.rtn << 16;
            else out.fc_addr[o.fc] = o.act | o.count << 8 | last << 16 | o.rtn << 24;
            if (st.empty()) {
                if (pos_pending) pos_last = last, pos_pending = false;
                if (src_pending) src_last = last, src_pending = false;
            }
            continue;
        }
        if (!emit_word(x)) return false;
    }
    if (out.code.failed() || marks.failed()) return why = "out of memory", false;
    if (out.insts() > lim.insts) return why = r500 ? "more than the 1024 instructions of R500" : "more than the 256 instructions of R300", false;
    const uint32_t last = out.insts() - 1;
    out.code_cntl0 = pos_last << 10 | last << 20;
    out.code_cntl1 = src_last;
    return true;
}

// Output vectors in the order of VAP_OUT_VTX_FMT: position, point size, colours 0-3, texcoords (7.5.1)
bool outputs(const ir::Module& m, bool want_wpos, Program& p, Vec<uint8_t>& slot_of, Extra& extra, const char*& why) {
    int pos = -1, psize = -1, color[4] = {-1, -1, -1, -1};
    Vec<uint32_t> tex;
    Vec<uint8_t> written;
    if (!written.resize(m.outputs.size()) || !slot_of.resize(m.outputs.size())) return why = "out of memory", false;
    for (const ir::Inst& in : m.code)
        if (in.dst.file == ir::File::kOutput) written[in.dst.index] |= in.dst.mask;
    for (uint32_t pass = 0; pass < 2; ++pass)
        for (uint32_t o = 0; o < m.outputs.size(); ++o) {
            const ir::Io& io = m.outputs[o];
            const bool clip = io.sem == ir::Sem::kClipDist;
            if (pass == 1) {
                if (clip) {
                    if (p.clip_tex == kNoSlot) p.clip_tex = static_cast<uint8_t>(tex.size());
                    tex.push(o);
                }
                continue;
            }
            switch (io.sem) {
            case ir::Sem::kPosition: pos = static_cast<int>(o); break;
            case ir::Sem::kPointSize: psize = static_cast<int>(o); break;
            case ir::Sem::kColor: case ir::Sem::kBackColor:
                if (io.index > 1) return why = "colour outputs beyond the primary and secondary one", false;
                color[io.index + (io.sem == ir::Sem::kBackColor ? 2 : 0)] = static_cast<int>(o);
                break;
            case ir::Sem::kGeneric: case ir::Sem::kTexCoord: case ir::Sem::kFog: tex.push(o); break;
            case ir::Sem::kClipDist: break;
            default: return why = "vertex output the VAP has no slot for", false;
            }
        }
    if (tex.size() > 8) return why = "more than 8 texture coordinate outputs", false;
    uint32_t v = 1;
    p.out_fmt0 = 1; // VTX_POS_PRESENT
    if (pos >= 0) slot_of[pos] = 0;
    if (psize >= 0) slot_of[psize] = static_cast<uint8_t>(v++), p.out_fmt0 |= 1u << 16, p.psize = true;
    // The VAP takes colours contiguously from colour 0 (7.4.5): a back colour brings all four, colour 1 colour 0
    const bool back = color[2] >= 0 || color[3] >= 0;
    uint8_t cvec[4] = {};
    for (uint32_t c = 0; c < 4; ++c) {
        if (color[c] < 0 && !back && !(c == 0 && color[1] >= 0)) continue;
        cvec[c] = static_cast<uint8_t>(v++);
        p.out_fmt0 |= 1u << (1 + c);
        if (color[c] < 0) { // filler: back colours copy their front one, front colours are (0, 0, 0, 1)
            p.color[c] = Slot{c < 2 ? ir::Sem::kColor : ir::Sem::kBackColor, static_cast<uint8_t>(c & 1), 0};
            if (c < 2) extra.fills.push(cvec[c]);
            else extra.copies.push(Extra::Copy{cvec[c - 2], cvec[c]});
            continue;
        }
        const uint32_t o = static_cast<uint32_t>(color[c]);
        slot_of[o] = cvec[c];
        p.color[c] = Slot{m.outputs[o].sem, m.outputs[o].index, static_cast<uint8_t>(written[o] | m.outputs[o].mask)};
    }
    for (uint32_t t = 0; t < tex.size(); ++t) {
        const uint32_t o = tex[t];
        slot_of[o] = static_cast<uint8_t>(v++);
        const uint8_t mk = static_cast<uint8_t>(written[o] | m.outputs[o].mask);
        p.tex[t] = Slot{m.outputs[o].sem, m.outputs[o].index, mk};
        const uint32_t cnt = mk ? 32u - static_cast<uint32_t>(__builtin_clz(mk)) : 1u;
        p.out_fmt1 |= cnt << (3 * t);
    }
    if (want_wpos) {
        const uint32_t t = static_cast<uint32_t>(tex.size());
        if (t >= 8) return why = "no texture coordinate slot left for the gl_FragCoord position copy", false;
        p.wpos_tex = static_cast<uint8_t>(t);
        extra.copies.push(Extra::Copy{0, static_cast<uint8_t>(v++)});
        p.tex[t] = Slot{ir::Sem::kPosition, 0, 0xf};
        p.out_fmt1 |= 4u << (3 * t);
    }
    if (extra.copies.failed() || extra.fills.failed()) return why = "out of memory", false;
    return true;
}

} // namespace

bool compile(const ir::Module& vs, bool r500, Program& p, const char*& why, const Options& opt) {
    why = nullptr;
    p = Program{};
    const Limits& lim = r500 ? kR500 : kR300;
    if (vs.stage != ir::Stage::kVertex) return why = "not a vertex shader", false;
    if (!vs.samplers.empty()) return why = "vertex texture fetch: R300 to R500 have none", false;
    if (!vs.sbufs.empty() || !vs.images.empty()) return why = "storage buffers and images in a vertex shader", false;
    for (const ir::Inst& in : vs.code)
        for (uint32_t k = 0; k < ir::op_info(in.op).srcs; ++k)
            if (in.src[k].file == ir::File::kOutput) return why = "vertex output read back", false;
    Vec<uint8_t> slot_of;
    Extra extra;
    if (!outputs(vs, opt.want_wpos, p, slot_of, extra, why)) return false;
    // PVS input registers for the generic inputs read
    Vec<uint8_t> in_reg, read;
    if (!in_reg.resize(vs.inputs.size()) || !read.resize(vs.inputs.size())) return why = "out of memory", false;
    for (const ir::Inst& in : vs.code)
        for (uint32_t k = 0; k < ir::op_info(in.op).srcs; ++k)
            if (in.src[k].file == ir::File::kInput) read[in.src[k].index] = 1;
    for (uint32_t i = 0; i < vs.inputs.size(); ++i) {
        if (!read[i]) continue;
        if (vs.inputs[i].sem != ir::Sem::kGeneric) return why = "vertex ID and instance ID: the vertex unit has no such input", false;
        if (p.inputs.size() >= lim.inputs) return why = "more than 16 vertex inputs", false;
        in_reg[i] = static_cast<uint8_t>(p.inputs.size());
        p.inputs.push(static_cast<uint8_t>(i));
    }
    wb::Front f(vs);
    if (!f.run()) return why = f.why, false;
    Isel sel(vs, f, r500, lim, p);
    sel.in_reg.swap(in_reg), sel.slot_of.swap(slot_of);
    sel.extra.copies.swap(extra.copies), sel.extra.fills.swap(extra.fills);
    if (!sel.run()) return why = sel.why, false;
    Vec<uint32_t> phys;
    if (!allocate(sel.code, sel.regs, lim.temps, phys, p.temps, why)) return false;
    if (!layout(sel.code, phys, r500, lim, p, why)) return false;
    if (!p.consts.copy_from(sel.slots.list)) return why = "out of memory", false;
    // VAP_CNTL: NUM_SLOTS <= min(10, IVM / inputs, OVM / outputs), NUM_CNTLRS <= min(5, TRM / temps) (7.5.2)
    uint32_t nout = 1 + static_cast<uint32_t>(__builtin_popcount(p.out_fmt0 >> 1 & 0xf));
    for (const Slot& s : p.tex) nout += s.mask != 0;
    nout += p.psize;
    const uint32_t nin = p.inputs.empty() ? 1 : static_cast<uint32_t>(p.inputs.size()), nt = p.temps ? p.temps : 1;
    p.vap_cntl_slots = lim.mem / nin < lim.mem / nout ? lim.mem / nin : lim.mem / nout;
    if (!p.vap_cntl_slots) return why = "more output vectors than the output vertex memory holds", false;
    if (p.vap_cntl_slots > 10) p.vap_cntl_slots = 10;
    p.vap_cntl_cntlrs = lim.mem / nt < 5 ? lim.mem / nt : 5;
    return true;
}

} // namespace fb::r300::pvs
