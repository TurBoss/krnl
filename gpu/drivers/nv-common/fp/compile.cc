// NV30 / NV40 fragment program compiler: instruction selection, register allocation and encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-common/fp/fp.h"
#include "drivers/nv-common/fp/isa.h"
#include "drivers/nv-common/vp/vp.h"
#include "core/shader/webs.h"

// Values, their kinds and virtual registers come from the shared webs analysis (core/shader/webs.h). Selection
// computes each IR result into a fresh register and moves it to its destination (temp, colour or depth result,
// predicated under NV3x if/else or after a return or continue); fold_moves() merges those moves into the
// producing instructions. Registers are allocated by colouring over the structured flow.
namespace fb::nv::fp {
namespace {

namespace ir = gpu::shader;
using gpu::Vec;
using ir::webs::Front;
using ir::webs::ir_reads;
using ir::webs::Kd;
using ir::webs::kB;
using ir::webs::kI;
using ir::webs::sign_test;

constexpr uint32_t kNone = 0xffffffffu;
constexpr uint8_t kNoOut = 0xff, kDepthOut = 0xfe; // result register of an instruction: half register or R1
constexpr uint8_t kDrop = 0xff;                      // component a result does not store
constexpr uint8_t kSwzId = isa::kSwzId;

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
uint8_t rep(uint8_t c) { return ir::swz_rep(c); }

// One component of an inline constant: an immediate or a uniform component patched in
struct Val {
    bool uniform = false;
    Conv conv = Conv::kFloat;
    uint8_t comp = 0;
    uint16_t buf = 0;
    uint32_t bits = 0; // immediate float bits, or the uniform's vec4 index
    bool operator==(const Val& o) const {
        return uniform == o.uniform && bits == o.bits && (!uniform || (buf == o.buf && comp == o.comp && conv == o.conv));
    }
};

enum class File : uint8_t { kNone, kReg, kHalf, kInput, kConst };

struct Opnd {
    File file = File::kNone;
    uint8_t swz = kSwzId; // kConst: positions read c[p] directly until legalize() gives the slot swizzle
    bool neg = false, abs = false;
    uint32_t index = 0; // register, half register or input
    Val c[4];
};

enum class Kind : uint8_t { kOp, kIf, kElse, kEndIf, kLoop, kEndLoop, kBrk };

struct Inst {
    Kind kind = Kind::kOp;
    uint8_t op = isa::kNop;
    Opnd s[3];
    uint32_t dst = kNone; // register
    uint8_t out = kNoOut; // or result register
    uint8_t mask = 0;
    bool sat = false, cc_set = false;
    bool partial = false; // predicated write that keeps the other values of dst alive
    uint8_t cond = isa::kTr, cc_swz = kSwzId;
    uint8_t unit = 0, scale = isa::kX1;
    uint8_t need0 = 0; // texture ops: coordinate components read
    Val slot[4];
    uint8_t slot_used = 0;
};

constexpr bool writes_reg(const Inst& x) { return x.kind == Kind::kOp && x.dst != kNone; }
constexpr bool is_tex(uint8_t op) {
    return op == isa::kTex || op == isa::kTxp || op == isa::kTxb || op == isa::kTxlNv40 || op == isa::kTxd;
}
constexpr bool scalar_op(uint8_t op) {
    return op == isa::kRcp || op == isa::kRsqNv30 || op == isa::kEx2 || op == isa::kLg2 || op == isa::kSin || op == isa::kCos;
}
// Result component c depends only on position c of the sources
constexpr bool componentwise(uint8_t op) {
    switch (op) {
    case isa::kMov: case isa::kMul: case isa::kAdd: case isa::kMad: case isa::kMin: case isa::kMax: case isa::kSlt:
    case isa::kSge: case isa::kSle: case isa::kSgt: case isa::kSne: case isa::kSeq: case isa::kFrc: case isa::kFlr: return true;
    default: return false;
    }
}
// Every result component is the same value
constexpr bool replicated(uint8_t op) { return scalar_op(op) || op == isa::kDp3 || op == isa::kDp4; }

// Positions of source k the instruction reads, before its swizzle
uint8_t need(const Inst& x, uint32_t k) {
    if (x.kind != Kind::kOp) return 0;
    if (is_tex(x.op)) {
        if (k == 0) return x.need0;
        if (x.op == isa::kTxb || x.op == isa::kTxlNv40) return k == 1 ? 1 : 0;
        if (x.op == isa::kTxd) return k < 3 ? static_cast<uint8_t>(x.need0 & 7) : 0;
        return 0;
    }
    if (scalar_op(x.op)) return k == 0 ? 1 : 0;
    switch (x.op) {
    case isa::kNop: case isa::kKil: case isa::kStr: case isa::kSfl: return 0;
    case isa::kMov: case isa::kFrc: case isa::kFlr: case isa::kDdx: case isa::kDdy: return k == 0 ? x.mask : 0;
    case isa::kMad: return x.mask;
    case isa::kDp3: return k < 2 ? 0x7 : 0;
    case isa::kDp4: return k < 2 ? 0xf : 0;
    default: return k < 2 ? x.mask : 0;
    }
}
uint8_t comps(const Opnd& o, uint8_t positions) {
    uint8_t m = 0;
    for (uint32_t p = 0; p < 4; ++p)
        if (positions >> p & 1) m |= static_cast<uint8_t>(1u << ((o.swz >> (2 * p)) & 3));
    return m;
}

struct Code {
    Vec<Inst> insts;
    uint32_t regs = 0;
};

// Where an IR input comes from
struct InputMap {
    uint8_t hw = 0;       // input register
    uint32_t prep = kNone; // or a register the prologue computed it into
};
// Where an IR output goes: result register and the component each IR component lands in
struct OutputMap {
    uint8_t out = kNoOut;
    uint8_t dmap[4] = {0, 1, 2, 3};
    uint32_t shadow = kNone; // written to this register, moved to the result at the end
    uint8_t target = 0;      // colour target
};

constexpr uint8_t kColorHalf[4] = {0, 4, 6, 8}; // H0, H4, H6, H8: R0, R2, R3, R4 (nvfx_fragprog.c:953-961)

void remap_of(Remap r, uint8_t* dmap) {
    for (uint8_t c = 0; c < 4; ++c) dmap[c] = c;
    if (r == Remap::kRtoB) dmap[0] = 2, dmap[1] = dmap[2] = dmap[3] = kDrop;
    if (r == Remap::kRGtoGB) dmap[0] = 1, dmap[1] = 2, dmap[2] = dmap[3] = kDrop;
}

struct Isel {
    const ir::Module& m;
    Front& a;
    Code& code;
    Program& out;
    const Target& t;
    const Key& key;
    const char* why = nullptr;
    Vec<InputMap> inputs;
    Vec<OutputMap> outputs;
    Vec<uint8_t> sat_fold; // per IR instruction: 1 skipped, 2 a saturating move of the skipped one's source
    // Predication: NV3x if/else regions (predicate of the then and else part as 1.0 / 0.0 in .x) and the active
    // return / continue flags (1.0 while running)
    struct Region {
        uint32_t p, q;
        bool in_else;
    };
    Vec<Region> regions;
    Vec<uint32_t> flags;
    uint32_t eff = kNone; // product of the current region predicate and the flags
    bool eff_valid = false;
    uint32_t cc_holds = kNone; // register whose .x the condition register holds
    uint32_t ret_flag = kNone; // return flag, when a return is nested in flow control
    struct Ctl {
        ir::Op op;
        uint32_t cont = kNone; // Loop: continue flag; once: the flag its breaks clear
        bool ret = false;      // Loop: a return inside
        bool once = false;     // Loop ending in a break, predicated instead of run (NV3x: the frontend's return)
        uint32_t brk = kNone;  // Loop: lanes that broke the inner REP of the pair (x != 0)
    };
    Vec<uint8_t> written; // per register: written before in program order
    Vec<Ctl> ctl;
    bool done = false; // a return at the top level: the rest does not run

    Isel(const ir::Module& mod, Front& f, Code& c, Program& p, const Target& tg, const Key& k)
        : m(mod), a(f), code(c), out(p), t(tg), key(k) {}

    bool fail(const char* w) {
        if (!why) why = w;
        return false;
    }
    uint32_t reg() { return code.regs++; }
    bool nv40() const { return t.isa == Isa::kNv40; }

    Opnd regop(uint32_t r, uint8_t swz = kSwzId) {
        Opnd o;
        o.file = File::kReg, o.index = r, o.swz = swz;
        return o;
    }
    Opnd immop(float x) { return imm4(x, x, x, x); }
    Opnd imm4(float x, float y, float z, float w) {
        Opnd o;
        o.file = File::kConst;
        const float v[4] = {x, y, z, w};
        for (uint32_t p = 0; p < 4; ++p) o.c[p].bits = fbits(v[p]);
        return o;
    }
    Inst op(uint8_t opc, uint32_t dst, uint8_t mask, const Opnd& s0 = {}, const Opnd& s1 = {}, const Opnd& s2 = {}) {
        Inst x;
        x.op = opc, x.dst = dst, x.mask = mask;
        x.s[0] = s0, x.s[1] = s1, x.s[2] = s2;
        return x;
    }
    void push(const Inst& x) {
        if (x.kind != Kind::kOp || x.cc_set || (writes_reg(x) && x.dst == cc_holds)) cc_holds = kNone;
        if (x.kind != Kind::kOp) eff_valid = false;
        if (writes_reg(x)) {
            if (written.size() <= x.dst) written.resize(x.dst + 1u);
            written[x.dst] = 1;
        }
        if (x.kind == Kind::kOp && x.cc_set && x.s[0].file == File::kReg && x.dst == kNone && x.mask == 1 &&
            x.s[0].swz == rep(0) && !x.s[0].neg && !x.s[0].abs && x.cond == isa::kTr && x.op == isa::kMov)
            cc_holds = x.s[0].index;
        code.insts.push(x);
    }
    void legalize(Inst& x);
    Opnd materialize(const Opnd& o, uint8_t positions) {
        Inst mv = op(isa::kMov, reg(), positions, o);
        const uint32_t r = mv.dst;
        legalize(mv);
        push(mv);
        return regop(r);
    }
    void put(Inst x) {
        legalize(x);
        push(x);
    }
    void marker(Kind k) {
        Inst x;
        x.kind = k;
        push(x);
    }

    // Condition register .x = r.x
    void ensure_cc(uint32_t r) {
        if (cc_holds == r) return;
        Inst x = op(isa::kMov, kNone, 1, regop(r, rep(0)));
        x.cc_set = true;
        put(x);
    }
    uint32_t pred();
    void commit(uint32_t d, uint32_t i);
    void store(uint32_t value, uint8_t mask, uint32_t dst, const OutputMap* om, uint32_t pr);
    Opnd src(uint32_t i, uint32_t k, bool fmods);
    Opnd rel_temp(const ir::Src& s, uint32_t i, uint32_t k);
    Opnd rel_const(const ir::Src& s, uint32_t i, uint32_t k);
    bool inst(uint32_t i);
    bool tex(uint32_t i, uint32_t d);
    bool zread(const ir::Inst& in, const Opnd& c, uint32_t d);
    bool ftex(uint32_t i, const Opnd& c, uint32_t d);
    void tex_out(const ir::Inst& in, uint32_t r, uint32_t d);
    bool flow(uint32_t i, uint32_t& next);
    void find_clamps();
    bool map_io();
    bool prologue();
    bool epilogue();
    bool run();
};

// Effective predicate: the NV3x region predicate times the active flags, kNone when every lane writes
uint32_t Isel::pred() {
    if (eff_valid) return eff;
    uint32_t r = regions.empty() ? kNone : regions.back().in_else ? regions.back().q : regions.back().p;
    for (uint32_t f : flags) {
        if (r == kNone) {
            r = f;
            continue;
        }
        const uint32_t n = reg();
        put(op(isa::kMul, n, 1, regop(r, rep(0)), regop(f, rep(0))));
        r = n;
    }
    eff = r, eff_valid = true;
    return r;
}

void Isel::legalize(Inst& x) {
    // abs only on source 0 (nvfx_fragprog.c:150 sets other bits for it, RPCS3 SRC1 / SRC2 have them elsewhere)
    for (uint32_t k = 1; k < 3; ++k) {
        Opnd& o = x.s[k];
        if (!o.abs || !need(x, k)) continue;
        Opnd plain = o;
        plain.neg = false;
        Opnd r = materialize(plain, need(x, k));
        r.neg = o.neg;
        o = r;
    }
    // One input register per instruction
    int ik = -1;
    for (uint32_t k = 0; k < 3; ++k) {
        Opnd& o = x.s[k];
        if (o.file != File::kInput || !need(x, k)) continue;
        if (ik < 0) {
            ik = static_cast<int>(k);
        } else if (x.s[ik].index != o.index) {
            Opnd plain = o;
            plain.neg = plain.abs = false;
            Opnd r = materialize(plain, need(x, k));
            r.neg = o.neg, r.abs = o.abs;
            o = r;
        }
    }
    // One inline constant: up to four distinct values across the constant sources
    for (;;) {
        Val vals[4];
        uint32_t nv = 0;
        int over = -1;
        for (uint32_t k = 0; k < 3 && over < 0; ++k) {
            const Opnd& o = x.s[k];
            if (o.file != File::kConst) continue;
            const uint8_t nd = need(x, k);
            uint32_t n0 = nv;
            for (uint32_t p = 0; p < 4; ++p) {
                if (!(nd >> p & 1)) continue;
                uint32_t v = 0;
                while (v < nv && !(vals[v] == o.c[p])) ++v;
                if (v < nv) continue;
                if (nv == 4) {
                    over = static_cast<int>(k), nv = n0;
                    break;
                }
                vals[nv++] = o.c[p];
            }
        }
        if (over < 0) {
            x.slot_used = static_cast<uint8_t>((1u << nv) - 1);
            for (uint32_t v = 0; v < nv; ++v) x.slot[v] = vals[v];
            for (uint32_t k = 0; k < 3; ++k) {
                Opnd& o = x.s[k];
                if (o.file != File::kConst) continue;
                const uint8_t nd = need(x, k);
                uint8_t sw = 0;
                for (uint32_t p = 0; p < 4; ++p) {
                    uint32_t v = 0;
                    if (nd >> p & 1)
                        while (v < nv && !(vals[v] == o.c[p])) ++v;
                    sw |= static_cast<uint8_t>((v < nv ? v : 0) << (2 * p));
                }
                o.swz = sw;
            }
            return;
        }
        Opnd& o = x.s[over];
        Opnd plain = o;
        plain.neg = plain.abs = false;
        Opnd r = materialize(plain, need(x, static_cast<uint32_t>(over)));
        r.neg = o.neg, r.abs = o.abs;
        o = r;
    }
}

// Relative temp read: the element is selected by condition code tests, out of range reads 0
Opnd Isel::rel_temp(const ir::Src& s, uint32_t i, uint32_t k) {
    const ir::TempArray* arr = nullptr;
    for (const ir::TempArray& ta : m.arrays)
        if (s.index >= ta.first && s.index < ta.first + ta.len) arr = &ta;
    const uint32_t r = a.vreg(a.u(i, k, 4)), d = reg();
    put(op(isa::kMov, d, 0xf, immop(0.0f)));
    for (uint32_t j = 0; j < arr->len; ++j) {
        Inst tst = op(isa::kAdd, kNone, 0xf, regop(r, rep(s.rel_comp)),
                      immop(static_cast<float>(static_cast<int32_t>(s.index - arr->first) - static_cast<int32_t>(j))));
        tst.cc_set = true;
        put(tst);
        Inst mv = op(isa::kMov, d, 0xf, regop(a.vreg((arr->first + j) * 4), s.swizzle));
        mv.partial = true, mv.cond = isa::kEq;
        put(mv);
    }
    return regop(d);
}

// Relative uniform read: constants are part of the instructions, so the element is selected as above
Opnd Isel::rel_const(const ir::Src& s, uint32_t i, uint32_t k) {
    uint32_t n = 0;
    for (const ir::ConstBuf& cb : m.cbufs)
        if (cb.binding == s.buf) n = cb.vec4s;
    const uint32_t r = a.vreg(a.u(i, k, 4)), d = reg();
    put(op(isa::kMov, d, 0xf, immop(0.0f)));
    for (uint32_t j = 0; j < n; ++j) {
        Inst tst = op(isa::kAdd, kNone, 0xf, regop(r, rep(s.rel_comp)),
                      immop(static_cast<float>(static_cast<int32_t>(s.index) - static_cast<int32_t>(j))));
        tst.cc_set = true;
        put(tst);
        Opnd c;
        c.file = File::kConst;
        for (uint32_t p = 0; p < 4; ++p) {
            Val& v = c.c[p];
            v.uniform = true, v.buf = s.buf, v.bits = j, v.comp = ir::swz_comp(s.swizzle, static_cast<uint8_t>(p));
        }
        Inst mv = op(isa::kMov, d, 0xf, c);
        mv.partial = true, mv.cond = isa::kEq;
        put(mv);
    }
    return regop(d);
}

// Operand for source k of IR instruction i
Opnd Isel::src(uint32_t i, uint32_t k, bool fmods) {
    const ir::Inst& in = m.code[i];
    const ir::Src& s = in.src[k];
    Opnd o;
    const uint8_t rd = ir_reads(in, k);
    switch (s.file) {
    case ir::File::kTemp:
        if (s.rel != ir::kNoRel) {
            o = rel_temp(s, i, k);
            break;
        }
        for (uint32_t p = 0; p < 4; ++p)
            if (rd >> p & 1) o = regop(a.vreg(a.u(i, k, p)), s.swizzle);
        break;
    case ir::File::kInput: {
        const InputMap& im = inputs[s.index];
        if (im.prep != kNone) {
            o = regop(im.prep, s.swizzle);
        } else {
            o.file = File::kInput, o.index = im.hw, o.swz = s.swizzle;
        }
        break;
    }
    case ir::File::kOutput: {
        const OutputMap& om = outputs[s.index];
        o = regop(om.shadow, s.swizzle);
        break;
    }
    case ir::File::kConst: {
        Conv conv[4] = {};
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(rd >> p & 1)) continue;
            const Kd kd = a.kd(a.u(i, k, p));
            conv[p] = kd == kI ? Conv::kInt : kd == kB ? Conv::kBool : Conv::kFloat;
        }
        if (s.rel != ir::kNoRel) {
            for (Conv c : conv)
                if (c != Conv::kFloat) fail("relative integer constant read");
            o = rel_const(s, i, k);
            break;
        }
        o.file = File::kConst;
        for (uint32_t p = 0; p < 4; ++p) {
            Val& v = o.c[p];
            v.uniform = true, v.buf = s.buf, v.bits = s.index, v.conv = conv[p];
            v.comp = ir::swz_comp(s.swizzle, static_cast<uint8_t>(p));
        }
        break;
    }
    case ir::File::kImm:
        o.file = File::kConst;
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(rd >> p & 1)) continue;
            const uint32_t bits = m.imm[s.index * 4 + ir::swz_comp(s.swizzle, static_cast<uint8_t>(p))];
            uint32_t v = bits;
            switch (a.kd(a.u(i, k, p))) {
            case kI: v = fbits(static_cast<float>(static_cast<int32_t>(bits))); break;
            case kB:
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
            o.c[p].bits = v;
        }
        return o;
    default:
        fail("unsupported source file");
        return o;
    }
    if (fmods) o.neg = s.neg, o.abs = s.abs;
    return o;
}

// Moves value (all of mask, IR components) to its destination under predicate pr
void Isel::store(uint32_t value, uint8_t mask, uint32_t dst, const OutputMap* om, uint32_t pr) {
    Inst mv = op(isa::kMov, dst, mask, regop(value));
    if (om && om->shadow == kNone) {
        uint8_t hm = 0, sw = 0;
        for (uint8_t c = 0; c < 4; ++c) {
            if (!(mask >> c & 1) || om->dmap[c] == kDrop) continue;
            hm |= static_cast<uint8_t>(1u << om->dmap[c]);
            sw |= static_cast<uint8_t>(c << (2 * om->dmap[c]));
        }
        if (!hm) return;
        mv.dst = kNone, mv.out = om->out, mv.mask = hm, mv.s[0].swz = sw;
    } else if (om) {
        mv.dst = om->shadow;
    }
    if (pr != kNone) {
        // the old value matters only if the register held one: else the lanes predicated off never read it
        ensure_cc(pr);
        mv.cond = isa::kNe, mv.cc_swz = rep(0);
        mv.partial = mv.dst != kNone && mv.dst < written.size() && written[mv.dst];
    }
    put(mv);
}

// The IR result computed into d to the instruction's destination
void Isel::commit(uint32_t d, uint32_t i) {
    const ir::Inst& in = m.code[i];
    const uint8_t mask = in.dst.mask;
    const uint32_t pr = pred();
    if (in.dst.file == ir::File::kOutput) {
        store(d, mask, kNone, &outputs[in.dst.index], pr);
        return;
    }
    if (in.dst.rel == ir::kNoRel) {
        store(d, mask, a.vreg(a.def[i] + static_cast<uint32_t>(__builtin_ctz(mask))), nullptr, pr);
        return;
    }
    // Relative write: the element is selected by condition code tests, out of range and predicated off ones dropped
    const ir::TempArray* arr = nullptr;
    for (const ir::TempArray& ta : m.arrays)
        if (in.dst.index >= ta.first && in.dst.index < ta.first + ta.len) arr = &ta;
    uint32_t idx = a.vreg(a.use[i * ir::webs::kUses + 15]);
    uint8_t ic = in.dst.rel_comp;
    if (pr != kNone) { // index (i + 1) * p - 1: -1 where the predicate is off
        const uint32_t n = reg();
        put(op(isa::kAdd, n, 1, regop(idx, rep(ic)), immop(1.0f)));
        put(op(isa::kMad, n, 1, regop(n, rep(0)), regop(pr, rep(0)), immop(-1.0f)));
        idx = n, ic = 0;
    }
    for (uint32_t j = 0; j < arr->len; ++j) {
        Inst tst = op(isa::kAdd, kNone, mask, regop(idx, rep(ic)),
                      immop(static_cast<float>(static_cast<int32_t>(in.dst.index - arr->first) - static_cast<int32_t>(j))));
        tst.cc_set = true;
        put(tst);
        Inst mv = op(isa::kMov, a.vreg((arr->first + j) * 4), mask, regop(d));
        mv.partial = true, mv.cond = isa::kEq;
        put(mv);
    }
}

bool Isel::tex(uint32_t i, uint32_t d) {
    const ir::Inst& in = m.code[i];
    if (ir::has_tex_offset(in)) return fail("texel offsets");
    uint8_t ncoord;
    uint8_t swz0 = kSwzId;
    switch (in.target) {
    case ir::TexTarget::k1D: ncoord = 1; break;
    case ir::TexTarget::k2D: case ir::TexTarget::kRect: ncoord = 2; break;
    case ir::TexTarget::k3D: case ir::TexTarget::kCube: case ir::TexTarget::kShadow2D: case ir::TexTarget::kShadowRect: ncoord = 3; break;
    case ir::TexTarget::kShadow1D: ncoord = 3, swz0 = ir::swz(0, 1, 1, 3); break; // reference to .z, where the hardware compares
    default: return fail("texture target the fragment processor does not have");
    }
    for (const ir::Sampler& s : m.samplers)
        if (s.unit == in.unit && s.ret != ir::TexRet::kFloat) return fail("integer texture");
    if (in.unit >= 16) return fail("texture unit beyond 15");
    out.units |= static_cast<uint16_t>(1u << in.unit);
    Opnd c = src(i, 0, true);
    uint8_t sw = 0;
    for (uint32_t p = 0; p < 4; ++p) sw |= static_cast<uint8_t>(ir::swz_comp(c.swz, ir::swz_comp(swz0, static_cast<uint8_t>(p))) << (2 * p));
    if (c.file == File::kConst) {
        Val v[4];
        for (uint32_t p = 0; p < 4; ++p) v[p] = c.c[ir::swz_comp(swz0, static_cast<uint8_t>(p))];
        for (uint32_t p = 0; p < 4; ++p) c.c[p] = v[p];
    } else {
        c.swz = sw;
    }
    if (key.zread[in.unit].kind != ZKind::kNone) return zread(in, c, d);
    if (key.f32[in.unit].on) return ftex(i, c, d);
    if (key.unnorm >> in.unit & 1) { // rectangle codes address texels: s, t times the size, patched in at draw time
        if (in.target != ir::TexTarget::k1D && in.target != ir::TexTarget::k2D && in.target != ir::TexTarget::kShadow1D &&
            in.target != ir::TexTarget::kShadow2D)
            return fail("texture target of a linear texture (NV30)");
        Opnd sz = immop(1.0f);
        for (uint8_t k = 0; k < 2; ++k) sz.c[k].uniform = true, sz.c[k].buf = kTexSizeBuf, sz.c[k].bits = in.unit, sz.c[k].comp = k;
        const uint32_t sc = reg();
        put(op(isa::kMov, sc, 0xf, c));
        put(op(isa::kMul, sc, 3, regop(sc), sz));
        c = regop(sc);
    }
    const uint8_t cmask = static_cast<uint8_t>((1u << ncoord) - 1);
    Inst x;
    x.unit = in.unit, x.dst = d, x.mask = 0xf;
    switch (in.op) {
    case ir::Op::kTex:
        x.op = isa::kTex, x.need0 = cmask, x.s[0] = c;
        break;
    case ir::Op::kTxp:
        x.op = isa::kTxp, x.need0 = static_cast<uint8_t>(cmask | 8), x.s[0] = c;
        break;
    case ir::Op::kTxb: case ir::Op::kTxl: {
        if (in.op == ir::Op::kTxl && !nv40()) return fail("explicit texture level of detail on NV3x");
        // Bias / level in the coordinate's .w (nouveau) and in source 1 .x (RSX, rsx-3d-features.md TXB/TXL)
        const uint32_t cw = reg();
        put(op(isa::kMov, cw, cmask, c));
        Opnd l = src(i, 1, true);
        l.swz = rep(ir::swz_comp(l.swz, 0));
        if (l.file == File::kConst)
            for (uint32_t p = 1; p < 4; ++p) l.c[p] = l.c[0];
        put(op(isa::kMov, cw, 8, l));
        x.op = in.op == ir::Op::kTxb ? isa::kTxb : isa::kTxlNv40;
        x.need0 = static_cast<uint8_t>(cmask | 8);
        x.s[0] = regop(cw), x.s[1] = regop(cw, rep(3));
        break;
    }
    case ir::Op::kTxd:
        x.op = isa::kTxd, x.need0 = cmask, x.s[0] = c, x.s[1] = src(i, 1, true), x.s[2] = src(i, 2, true);
        break;
    default: return fail("texture operation the fragment processor does not have");
    }
    const TexSwz& ts = key.tswz[in.unit];
    if (ts.identity()) {
        x.sat = in.dst.sat;
        put(x);
        return !why;
    }
    x.dst = reg();
    put(x);
    tex_out(in, x.dst, d);
    return !why;
}

// The texel result r into d through the view swizzle the unit cannot apply (Key::tswz)
void Isel::tex_out(const ir::Inst& in, uint32_t r, uint32_t d) {
    const TexSwz& ts = key.tswz[in.unit];
    uint8_t mt = 0, m0 = 0, m1 = 0, tsw[4] = {0, 0, 0, 0};
    for (uint8_t k = 0; k < 4; ++k) {
        if (ts.s[k] < 4) mt = static_cast<uint8_t>(mt | 1u << k), tsw[k] = ts.s[k];
        else if (ts.s[k] == 4) m0 = static_cast<uint8_t>(m0 | 1u << k);
        else m1 = static_cast<uint8_t>(m1 | 1u << k);
    }
    if (mt) {
        Inst mv = op(isa::kMov, d, mt, regop(r, ir::swz(tsw[0], tsw[1], tsw[2], tsw[3])));
        mv.sat = in.dst.sat;
        put(mv);
    }
    if (m0) put(op(isa::kMov, d, m0, immop(0.0f)));
    if (m1) put(op(isa::kMov, d, m1, immop(1.0f)));
}

// Key::f32: GL 2.1 section 3.8.8 in the program as the reference computes it: lambda = log2 of the larger scaled
// derivative plus the clamped bias, clamped to the sampler's range; the mag / min filter by lambda <= 0; mip nearest
// ceil(lambda + 0.5) - 1, linear the two levels around lambda; taps of nearest TXL at texel centres, lerped. Cube maps:
// the face of the major axis (GL 2.1 table 3.21), each face on its own: the program wraps the taps and turns them back
// into directions inside their face
bool Isel::ftex(uint32_t i, const Opnd& c, uint32_t d) {
    const ir::Inst& in = m.code[i];
    const FiltF32& f = key.f32[in.unit];
    if (!nv40()) return fail("32-bit float texture filter (NV30)");
    const bool cube = f.cube;
    if (cube ? in.target != ir::TexTarget::kCube
             : in.target != ir::TexTarget::k1D && in.target != ir::TexTarget::k2D && in.target != ir::TexTarget::k3D &&
                   in.target != ir::TexTarget::kRect)
        return fail("filtered 32-bit float texture target");
    const uint8_t n = cube ? 2 : f.dims, xyz = static_cast<uint8_t>((1u << n) - 1), cn = cube ? 7 : xyz;
    auto uni = [&](uint16_t buf) { // the four components of a patched buffer of this unit
        Opnd o = immop(0.0f);
        for (uint8_t k = 0; k < 4; ++k) o.c[k].uniform = true, o.c[k].buf = buf, o.c[k].bits = in.unit, o.c[k].comp = k;
        return o;
    };
    auto neg = [](Opnd o) { return o.neg = !o.neg, o; };
    auto x1 = [&](uint32_t r, uint8_t k) { return regop(r, rep(k)); };
    const uint32_t p = reg();
    put(op(isa::kMov, p, in.op == ir::Op::kTxp ? cn | 8 : cn, c));
    if (in.op == ir::Op::kTxp) {
        const uint32_t q = reg();
        put(op(isa::kRcp, q, 1, x1(p, 3)));
        put(op(isa::kMul, p, cn, regop(p), x1(q, 0)));
    }
    const uint32_t lvl = reg(); // base level size, last level
    put(op(isa::kMov, lvl, 0xf, uni(kTexLevelBuf)));
    // cube: sc = S.r, tc = T.r, ma = M.r of the face's signed axes; fc = (sc, tc, ma, 1 / ma); p.xy the face's s, t
    uint32_t rr = 0, S = 0, T = 0, M = 0, fc = 0;
    if (cube) {
        rr = reg(), S = reg(), T = reg(), M = reg(), fc = reg();
        const uint32_t ab = reg(), fl = reg(), g = reg(), sg = reg();
        put(op(isa::kMov, rr, 7, regop(p)));
        Opnd a = regop(rr);
        a.abs = true;
        put(op(isa::kMov, ab, 7, a));
        put(op(isa::kSge, fl, 1, x1(ab, 0), x1(ab, 1))); // x major: |x| >= |y|, |z|; then y: |y| >= |z|; else z
        put(op(isa::kSge, g, 1, x1(ab, 0), x1(ab, 2)));
        put(op(isa::kMul, fl, 1, x1(fl, 0), x1(g, 0)));
        put(op(isa::kSge, fl, 2, x1(ab, 1), x1(ab, 2)));
        put(op(isa::kMad, fl, 2, x1(fl, 1), neg(x1(fl, 0)), x1(fl, 1)));
        put(op(isa::kAdd, fl, 4, immop(1.0f), neg(x1(fl, 0))));
        put(op(isa::kAdd, fl, 4, x1(fl, 2), neg(x1(fl, 1))));
        put(op(isa::kSge, sg, 7, regop(rr), immop(0.0f)));
        put(op(isa::kMad, sg, 7, regop(sg), immop(2.0f), immop(-1.0f)));
        put(op(isa::kMul, M, 7, regop(fl), regop(sg))); // ma: +-x, +-y, +-z
        put(op(isa::kMov, S, 7, immop(0.0f)));          // sc: -sx z, x, sz x
        put(op(isa::kMad, S, 1, x1(fl, 2), x1(sg, 2), x1(fl, 1)));
        put(op(isa::kMov, S, 4, neg(x1(M, 0))));
        put(op(isa::kMov, T, 7, immop(0.0f))); // tc: -y, sy z, -y
        put(op(isa::kAdd, T, 2, neg(x1(fl, 0)), neg(x1(fl, 2))));
        put(op(isa::kMov, T, 4, x1(M, 1)));
        put(op(isa::kDp3, fc, 1, regop(S), regop(rr)));
        put(op(isa::kDp3, fc, 2, regop(T), regop(rr)));
        put(op(isa::kDp3, fc, 4, regop(M), regop(rr)));
        put(op(isa::kRcp, fc, 8, x1(fc, 2)));
        put(op(isa::kMul, p, 3, regop(fc), x1(fc, 3)));
        put(op(isa::kMad, p, 3, regop(p), immop(0.5f), immop(0.5f)));
    }
    // lambda in lam.x, the sampler's LOD values in lod
    const bool need_lam = (f.mip && !f.texels) || f.min_lin != f.mag_lin;
    const uint32_t lam = reg(), lod = reg();
    if (need_lam) {
        put(op(isa::kMov, lod, 0xf, uni(kTexLodBuf)));
        if (in.op == ir::Op::kTxl) {
            Opnd l = src(i, 1, true);
            l.swz = rep(ir::swz_comp(l.swz, 0));
            put(op(isa::kMov, lam, 1, l));
        } else {
            const uint32_t dx = reg(), dy = reg();
            put(op(isa::kMov, dx, 7, immop(0.0f)));
            put(op(isa::kMov, dy, 7, immop(0.0f)));
            // derivatives of what p was made of: DDX / DDY write .xy only (nvfx_fragprog.c), z through the .x of a
            // register of its own
            const uint32_t from = cube ? rr : p;
            const uint8_t dn = cube ? 3 : n, dm = cube ? 7 : xyz;
            const uint32_t ex = cube ? reg() : dx, ey = cube ? reg() : dy;
            if (in.op == ir::Op::kTxd) {
                put(op(isa::kMov, ex, dm, src(i, 1, true)));
                put(op(isa::kMov, ey, dm, src(i, 2, true)));
            } else {
                put(op(isa::kDdx, ex, static_cast<uint8_t>(dm & 3), regop(from)));
                put(op(isa::kDdy, ey, static_cast<uint8_t>(dm & 3), regop(from)));
                if (dn == 3) {
                    const uint32_t zx = reg(), zy = reg();
                    put(op(isa::kDdx, zx, 1, x1(from, 2)));
                    put(op(isa::kDdy, zy, 1, x1(from, 2)));
                    put(op(isa::kMov, ex, 4, x1(zx, 0)));
                    put(op(isa::kMov, ey, 4, x1(zy, 0)));
                }
            }
            if (cube) {
                for (int k = 0; k < 2; ++k) {
                    const uint32_t e = k ? ey : ex, o = k ? dy : dx, t = reg();
                    if (in.op == ir::Op::kTxd) { // the reference: direction plus gradient on the lane's face
                        put(op(isa::kAdd, t, 7, regop(rr), regop(e)));
                        const uint32_t q = reg();
                        put(op(isa::kDp3, q, 1, regop(S), regop(t)));
                        put(op(isa::kDp3, q, 2, regop(T), regop(t)));
                        put(op(isa::kDp3, q, 4, regop(M), regop(t)));
                        put(op(isa::kRcp, q, 8, x1(q, 2)));
                        put(op(isa::kMul, q, 3, regop(q), x1(q, 3)));
                        put(op(isa::kMad, q, 3, regop(q), immop(0.5f), immop(0.5f)));
                        put(op(isa::kAdd, o, 3, regop(q), neg(regop(p))));
                    } else { // the quotient rule on the lane's face: (dsc ma - sc dma) / (2 ma^2)
                        put(op(isa::kDp3, t, 1, regop(S), regop(e)));
                        put(op(isa::kDp3, t, 2, regop(T), regop(e)));
                        put(op(isa::kDp3, t, 4, regop(M), regop(e)));
                        put(op(isa::kMul, o, 3, regop(t), x1(fc, 2)));
                        put(op(isa::kMad, o, 3, neg(regop(fc)), x1(t, 2), regop(o)));
                        put(op(isa::kMul, t, 8, x1(fc, 3), x1(fc, 3)));
                        put(op(isa::kMul, t, 8, x1(t, 3), immop(0.5f)));
                        put(op(isa::kMul, o, 3, regop(o), x1(t, 3)));
                    }
                }
            }
            // rectangles: texel units already; 3D depth scaled as the reference does
            const uint8_t sm = f.texels ? static_cast<uint8_t>(xyz & 4) : xyz;
            if (sm) put(op(isa::kMul, dx, sm, regop(dx), regop(lvl))), put(op(isa::kMul, dy, sm, regop(dy), regop(lvl)));
            put(op(isa::kDp3, dx, 1, regop(dx), regop(dx)));
            put(op(isa::kDp3, dy, 1, regop(dy), regop(dy)));
            put(op(isa::kMax, dx, 1, x1(dx, 0), x1(dy, 0)));
            put(op(isa::kMax, dx, 1, x1(dx, 0), immop(0x1p-126f))); // log2 0: the reference's -128 is as far off
            put(op(isa::kLg2, lam, 1, x1(dx, 0)));
            put(op(isa::kMul, lam, 1, x1(lam, 0), immop(0.5f)));
        }
        const uint32_t b = reg(); // bias of the sampler and the shader, within the max bias
        if (in.op == ir::Op::kTxb) {
            Opnd sb = src(i, 1, true);
            sb.swz = rep(ir::swz_comp(sb.swz, 0));
            put(op(isa::kMov, b, 1, sb));
            put(op(isa::kAdd, b, 1, x1(b, 0), x1(lod, 0)));
        } else {
            put(op(isa::kMov, b, 1, x1(lod, 0)));
        }
        put(op(isa::kMax, b, 1, x1(b, 0), neg(x1(lod, 3))));
        put(op(isa::kMin, b, 1, x1(b, 0), x1(lod, 3)));
        put(op(isa::kAdd, lam, 1, x1(lam, 0), x1(b, 0)));
        put(op(isa::kMax, lam, 1, x1(lam, 0), x1(lod, 1)));
        put(op(isa::kMin, lam, 1, x1(lam, 0), x1(lod, 2)));
    }
    if (const uint8_t cm = f.clamp & xyz) { // GL_CLAMP after the LOD: s in [0, 1], rectangles [0, size]
        if (f.texels) {
            put(op(isa::kMax, p, cm, regop(p), immop(0.0f)));
            put(op(isa::kMin, p, cm, regop(p), regop(lvl)));
        } else {
            Inst sat = op(isa::kMov, p, cm, regop(p));
            sat.sat = true;
            put(sat);
        }
    }
    // linear filter flag lin.x (1.0 / 0.0) unless both filters agree
    const bool any_lin = f.min_lin || f.mag_lin, fixed = f.min_lin == f.mag_lin;
    const uint32_t lin = reg();
    if (!fixed) put(op(f.min_lin ? isa::kSgt : isa::kSle, lin, 1, x1(lam, 0), immop(0.0f)));
    // levels: lev.x (and lev.y with the weight lev.z for mip linear)
    const uint32_t lev = reg();
    uint32_t nlev = 1;
    if (!f.mip || f.texels) {
        put(op(isa::kMov, lev, 1, immop(0.0f)));
    } else if (f.mip == 1) {
        put(op(isa::kAdd, lev, 1, neg(x1(lam, 0)), immop(-0.5f))); // ceil(lambda + 0.5) - 1 = -floor(-lambda - 0.5) - 1
        put(op(isa::kFlr, lev, 1, x1(lev, 0)));
        put(op(isa::kAdd, lev, 1, neg(x1(lev, 0)), immop(-1.0f)));
        const uint32_t g = reg();
        put(op(isa::kSgt, g, 1, x1(lam, 0), immop(0.5f)));
        put(op(isa::kMul, lev, 1, x1(lev, 0), x1(g, 0)));
        put(op(isa::kMin, lev, 1, x1(lev, 0), x1(lvl, 3)));
    } else {
        nlev = 2;
        put(op(isa::kMax, lev, 4, x1(lam, 0), immop(0.0f)));
        put(op(isa::kMin, lev, 4, x1(lev, 2), x1(lvl, 3)));
        put(op(isa::kFlr, lev, 1, x1(lev, 2)));
        put(op(isa::kAdd, lev, 4, x1(lev, 2), neg(x1(lev, 0))));
        put(op(isa::kAdd, lev, 2, x1(lev, 0), immop(1.0f)));
        put(op(isa::kMin, lev, 2, x1(lev, 1), x1(lvl, 3)));
    }
    bool border = false; // cube: the program reads the border colour
    for (uint8_t a = 0; a < n; ++a) border = border || (cube && f.wrap[a] == Wrap::kBorder);
    const uint32_t bord = reg();
    if (border) put(op(isa::kMov, bord, 0xf, uni(kTexBorderBuf)));
    uint32_t res[2];
    for (uint32_t k = 0; k < nlev; ++k) {
        const Opnd lk = x1(lev, static_cast<uint8_t>(k));
        const uint32_t sz = reg(), rs = reg(), tp = reg(), base = reg(), fr = reg();
        if (!f.texels) { // the level's size: max(floor(base size / 2^level), 1)
            put(op(isa::kEx2, sz, 1, neg(lk)));
            put(op(isa::kMul, sz, xyz, regop(lvl), x1(sz, 0)));
            put(op(isa::kFlr, sz, xyz, regop(sz)));
            put(op(isa::kMax, sz, xyz, regop(sz), immop(1.0f)));
            for (uint8_t a = 0; a < n; ++a) put(op(isa::kRcp, rs, static_cast<uint8_t>(1u << a), x1(sz, a)));
            put(op(isa::kMul, tp, xyz, regop(p), regop(sz)));
        } else {
            put(op(isa::kMov, sz, xyz, regop(lvl)));
            put(op(isa::kMov, tp, xyz, regop(p)));
        }
        // texel space: tp - 0.5 lin = base + fr, fr weighted by lin; nearest picks floor(tp)
        if (any_lin) put(fixed ? op(isa::kAdd, tp, xyz, regop(tp), immop(-0.5f)) : op(isa::kMad, tp, xyz, x1(lin, 0), immop(-0.5f), regop(tp)));
        put(op(isa::kFrc, fr, xyz, regop(tp)));
        put(op(isa::kAdd, base, xyz, regop(tp), neg(regop(fr))));
        if (!fixed) put(op(isa::kMul, fr, xyz, regop(fr), x1(lin, 0)));
        if (const uint8_t cm = f.clamp & xyz) { // GL_CLAMP nearest: the last texel at s = 1
            const uint32_t hi = reg();
            put(op(isa::kAdd, hi, cm, regop(sz), immop(-1.0f)));
            put(op(isa::kMin, base, cm, regop(base), regop(hi)));
        }
        if (!cube) put(op(isa::kAdd, base, xyz, regop(base), immop(0.5f)));
        const uint32_t ntap = any_lin ? 1u << n : 1u;
        uint32_t tap[8];
        for (uint32_t t2 = 0; t2 < ntap; ++t2) {
            const uint32_t a = reg();
            put(op(isa::kAdd, a, xyz, regop(base), imm4(float(t2 & 1), float(t2 >> 1 & 1), float(t2 >> 2 & 1), 0.0f)));
            uint32_t out = 0; // cube: border taps (x != 0)
            if (cube) {
                // the face's wrap of texel index a in [0, size), then the direction of its centre: M + S s' + T t'
                for (uint8_t ax = 0; ax < 2; ++ax) {
                    const uint8_t mk = static_cast<uint8_t>(1u << ax);
                    const Opnd szc = x1(sz, ax);
                    const uint32_t q = reg(), h = reg();
                    switch (f.wrap[ax]) {
                    case Wrap::kRepeat:
                        put(op(isa::kMul, q, mk, regop(a), x1(rs, ax)));
                        put(op(isa::kFlr, q, mk, regop(q)));
                        put(op(isa::kMad, a, mk, regop(q), neg(szc), regop(a)));
                        break;
                    case Wrap::kMirror: { // m = a mod 2 size; m < size ? m : 2 size - 1 - m
                        put(op(isa::kMul, q, mk, regop(a), x1(rs, ax)));
                        put(op(isa::kMul, q, mk, regop(q), immop(0.5f)));
                        put(op(isa::kFlr, q, mk, regop(q)));
                        put(op(isa::kMul, h, mk, szc, immop(2.0f)));
                        put(op(isa::kMad, a, mk, regop(q), neg(regop(h)), regop(a)));
                        put(op(isa::kSge, q, mk, regop(a), szc));
                        put(op(isa::kAdd, h, mk, regop(h), immop(-1.0f)));
                        put(op(isa::kMad, h, mk, regop(a), immop(-2.0f), regop(h)));
                        put(op(isa::kMad, a, mk, regop(q), regop(h), regop(a)));
                        break;
                    }
                    case Wrap::kMirrorEdge: // -1 - a below 0, then to the edge
                        put(op(isa::kSlt, q, mk, regop(a), immop(0.0f)));
                        put(op(isa::kMad, h, mk, regop(a), immop(-2.0f), immop(-1.0f)));
                        put(op(isa::kMad, a, mk, regop(q), regop(h), regop(a)));
                        break;
                    case Wrap::kBorder: { // outside: the border colour; the fetch at the edge
                        if (!out) put(op(isa::kMov, out = reg(), 1, immop(0.0f)));
                        put(op(isa::kSlt, q, mk, regop(a), immop(0.0f)));
                        put(op(isa::kSge, h, mk, regop(a), szc));
                        put(op(isa::kAdd, q, mk, regop(q), regop(h)));
                        put(op(isa::kMax, out, 1, x1(out, 0), x1(q, ax)));
                        break;
                    }
                    default: break;
                    }
                    if (f.wrap[ax] != Wrap::kRepeat && f.wrap[ax] != Wrap::kMirror) { // to the edge
                        put(op(isa::kAdd, h, mk, szc, immop(-1.0f)));
                        put(op(isa::kMin, a, mk, regop(a), regop(h)));
                        put(op(isa::kMax, a, mk, regop(a), immop(0.0f)));
                    }
                }
                put(op(isa::kAdd, a, 3, regop(a), immop(0.5f)));
                put(op(isa::kMul, a, 3, regop(a), regop(rs)));
                put(op(isa::kMad, a, 3, regop(a), immop(2.0f), immop(-1.0f)));
                const uint32_t dir = reg();
                put(op(isa::kMad, dir, 7, regop(S), x1(a, 0), regop(M)));
                put(op(isa::kMad, dir, 7, regop(T), x1(a, 1), regop(dir)));
                put(op(isa::kMov, dir, 8, lk));
                Inst x = op(isa::kTxlNv40, tap[t2] = reg(), 0xf, regop(dir), x1(dir, 3));
                x.unit = in.unit, x.need0 = 0xf;
                put(x);
                if (out) { // the border where outside
                    const uint32_t bt = reg();
                    put(op(isa::kAdd, bt, 0xf, regop(bord), neg(regop(tap[t2]))));
                    put(op(isa::kMad, tap[t2], 0xf, regop(bt), x1(out, 0), regop(tap[t2])));
                }
                continue;
            }
            if (!f.texels) put(op(isa::kMul, a, xyz, regop(a), regop(rs)));
            put(op(isa::kMov, a, 8, lk));
            Inst x = op(isa::kTxlNv40, tap[t2] = reg(), 0xf, regop(a), x1(a, 3));
            x.unit = in.unit, x.need0 = static_cast<uint8_t>(xyz | 8);
            put(x);
        }
        // lerps along x, then y, then z
        for (uint8_t a = 0, cnt = static_cast<uint8_t>(ntap); cnt > 1; ++a, cnt = static_cast<uint8_t>(cnt / 2))
            for (uint32_t j = 0; j < cnt / 2u; ++j) {
                const uint32_t t0 = tap[2 * j], t1 = tap[2 * j + 1], l2 = reg();
                put(op(isa::kAdd, l2, 0xf, regop(t1), neg(regop(t0))));
                put(op(isa::kMad, l2, 0xf, regop(l2), x1(fr, a), regop(t0)));
                tap[j] = l2;
            }
        res[k] = tap[0];
    }
    if (nlev == 2) {
        const uint32_t l2 = reg();
        put(op(isa::kAdd, l2, 0xf, regop(res[1]), neg(regop(res[0]))));
        put(op(isa::kMad, l2, 0xf, regop(l2), x1(lev, 2), regop(res[0])));
        res[0] = l2;
    }
    if (key.tswz[in.unit].identity()) {
        Inst mv = op(isa::kMov, d, 0xf, regop(res[0]));
        mv.sat = in.dst.sat;
        put(mv);
    } else {
        tex_out(in, res[0], d);
    }
    return !why;
}

// A depth buffer read through its bytes (Key::zread): texels reach the program at FP16 precision, so each byte is
// rounded back to an integer before the depth is assembled
bool Isel::zread(const ir::Inst& in, const Opnd& c, uint32_t d) {
    const ZRead& z = key.zread[in.unit];
    const bool rect = in.target == ir::TexTarget::kRect;
    if (in.target != ir::TexTarget::k1D && in.target != ir::TexTarget::k2D && !rect) return fail("depth texture target");
    if (in.op == ir::Op::kTxd) return fail("depth texture read with derivatives");
    auto size = [&](uint8_t k0, uint8_t k1) { // width, height (0, 1) or their reciprocals (2, 3) of the unit
        Opnd o = immop(1.0f);
        o.c[0].uniform = o.c[1].uniform = true, o.c[0].buf = o.c[1].buf = kTexSizeBuf, o.c[0].bits = o.c[1].bits = in.unit;
        o.c[0].comp = k0, o.c[1].comp = k1;
        return o;
    };
    const uint8_t xy = in.target == ir::TexTarget::k1D ? 1 : 3;
    const uint32_t p = reg();
    put(op(isa::kMov, p, in.op == ir::Op::kTxp ? xy | 8 : xy, c)); // only what is read: a computed coordinate may have no more
    if (in.op == ir::Op::kTxp) { // the projection first: the taps are plain lookups
        const uint32_t q = reg();
        put(op(isa::kRcp, q, 1, regop(p, rep(3))));
        put(op(isa::kMul, p, 3, regop(p), regop(q, rep(0))));
    }
    uint32_t dep = reg();
    if (z.kind == ZKind::kZ16X16) {
        Inst tx = op(isa::kTex, dep, 0xf, regop(p));
        tx.unit = in.unit, tx.need0 = xy;
        put(tx);
        put(op(isa::kMov, dep, 1, regop(dep, rep(1))));
    }
    auto decode = [&](const Opnd& at, uint32_t dst) { // the depth of the texel at hardware coordinate at, into dst.x
        const uint32_t t = reg();
        Inst tx = op(isa::kTex, t, 0xf, at);
        tx.unit = in.unit, tx.need0 = xy;
        put(tx);
        put(op(isa::kMad, t, 0xf, regop(t), immop(255.0f), immop(0.5f)));
        put(op(isa::kFlr, t, 0xf, regop(t)));
        if (z.kind == ZKind::kZ24) put(op(isa::kDp3, dst, 1, regop(t, ir::swz(3, 0, 1, 1)), imm4(65536.0f, 256.0f, 1.0f, 0.0f)));
        else put(op(isa::kMad, dst, 1, regop(t, rep(3)), immop(256.0f), regop(t, rep(0))));
    };
    if (z.kind == ZKind::kZ16X16) {
    } else if (!z.linear) {
        if (z.texels && !rect) put(op(isa::kMul, p, xy, regop(p), size(0, 1)));
        decode(regop(p), dep);
    } else {
        // texel space: p - 0.5 = base + f, taps at base + 0.5 and base + 1.5
        if (!rect) put(op(isa::kMul, p, xy, regop(p), size(0, 1)));
        put(op(isa::kAdd, p, xy, regop(p), immop(-0.5f)));
        const uint32_t f = reg(), b = reg();
        put(op(isa::kFrc, f, xy, regop(p)));
        put(op(isa::kAdd, b, xy, regop(p), [&] { Opnd o = regop(f); o.neg = true; return o; }()));
        put(op(isa::kAdd, b, xy, regop(b), immop(0.5f)));
        uint32_t tap[4];
        for (uint32_t k = 0; k < (xy == 1 ? 2u : 4u); ++k) {
            const uint32_t a = reg();
            put(op(isa::kAdd, a, xy, regop(b), imm4(float(k & 1), float(k >> 1), 0.0f, 0.0f)));
            if (!z.texels) put(op(isa::kMul, a, xy, regop(a), size(2, 3)));
            decode(regop(a), tap[k] = reg());
        }
        auto lerp = [&](uint32_t dst, uint32_t a0, uint32_t a1, uint8_t comp) {
            Opnd na = regop(a0, rep(0));
            na.neg = true;
            put(op(isa::kAdd, dst, 1, regop(a1, rep(0)), na));
            put(op(isa::kMad, dst, 1, regop(dst, rep(0)), regop(f, rep(comp)), regop(a0, rep(0))));
        };
        lerp(dep, tap[0], tap[1], 0);
        if (xy == 3) {
            const uint32_t up = reg(), both = reg();
            lerp(up, tap[2], tap[3], 0);
            lerp(both, dep, up, 1);
            dep = both;
        }
    }
    if (z.kind != ZKind::kZ16X16)
        put(op(isa::kMul, dep, 1, regop(dep, rep(0)), immop(z.kind == ZKind::kZ24 ? 1.0f / 16777215.0f : 1.0f / 65535.0f)));
    uint8_t md = 0, m0 = 0, m1 = 0;
    for (uint8_t k = 0; k < 4; ++k) {
        const uint8_t s = z.swz[k];
        if (s == 0) md = static_cast<uint8_t>(md | 1u << k);
        else if (s == 3 || s == 5) m1 = static_cast<uint8_t>(m1 | 1u << k);
        else m0 = static_cast<uint8_t>(m0 | 1u << k);
    }
    if (md) put(op(isa::kMov, d, md, regop(dep, rep(0))));
    if (m0) put(op(isa::kMov, d, m0, immop(0.0f)));
    if (m1) put(op(isa::kMov, d, m1, immop(1.0f)));
    out.units |= static_cast<uint16_t>(1u << in.unit);
    return !why;
}

// min(max(x, 0), 1) and max(min(x, 1), 0) of a value nothing else reads: a saturated move
void Isel::find_clamps() {
    auto imm_all = [&](const ir::Src& s, float v, uint8_t mask) {
        if (s.file != ir::File::kImm || s.neg || s.abs) return false;
        for (uint32_t p = 0; p < 4; ++p)
            if ((mask >> p & 1) && m.imm[s.index * 4 + ir::swz_comp(s.swizzle, static_cast<uint8_t>(p))] != fbits(v)) return false;
        return true;
    };
    for (uint32_t i = 1; i < m.code.size(); ++i) {
        const ir::Inst& in = m.code[i];
        const ir::Inst& pv = m.code[i - 1];
        const bool lo_hi = pv.op == ir::Op::kMax && in.op == ir::Op::kMin, hi_lo = pv.op == ir::Op::kMin && in.op == ir::Op::kMax;
        if (!(lo_hi || hi_lo) || sat_fold[i - 1] || pv.dst.file != ir::File::kTemp || pv.dst.rel != ir::kNoRel || pv.dst.sat)
            continue;
        const float pv_k = lo_hi ? 0.0f : 1.0f, in_k = lo_hi ? 1.0f : 0.0f;
        const int pk = imm_all(pv.src[1], pv_k, pv.dst.mask) ? 0 : imm_all(pv.src[0], pv_k, pv.dst.mask) ? 1 : -1;
        const int ik = imm_all(in.src[1], in_k, in.dst.mask) ? 0 : imm_all(in.src[0], in_k, in.dst.mask) ? 1 : -1;
        if (pk < 0 || ik < 0) continue;
        const ir::Src& ps = pv.src[pk];
        const ir::Src& is = in.src[ik];
        if (ps.file == ir::File::kImm || ps.rel != ir::kNoRel || is.file != ir::File::kTemp || is.rel != ir::kNoRel || is.neg ||
            is.abs || is.index != pv.dst.index)
            continue;
        bool ok = true;
        for (uint32_t p = 0; p < 4 && ok; ++p) {
            if (!(in.dst.mask >> p & 1)) continue;
            const uint8_t c = ir::swz_comp(is.swizzle, static_cast<uint8_t>(p));
            ok = (pv.dst.mask >> c & 1) && a.u(i, static_cast<uint32_t>(ik), p) != ir::webs::kNone &&
                 a.u(i, static_cast<uint32_t>(ik), p) == a.def[i - 1] + c;
        }
        for (uint32_t c = 0; c < 4 && ok; ++c)
            if (pv.dst.mask >> c & 1) ok = a.reads[a.def[i - 1] + c] <= 1;
        if (!ok) continue;
        sat_fold[i - 1] = 1, sat_fold[i] = 2;
    }
}

bool Isel::inst(uint32_t i) {
    const ir::Inst& in = m.code[i];
    const ir::OpInfo& info = ir::op_info(in.op);
    if (in.op == ir::Op::kNop || sat_fold[i] == 1) return true;
    const bool fmods = info.cls == ir::OpClass::kF || info.cls == ir::OpClass::kAny || info.cls == ir::OpClass::kTex;
    const uint8_t mask = in.dst.mask;
    if (in.dst.sat && info.cls == ir::OpClass::kI) return fail("saturated integer result");
    if (info.cls != ir::OpClass::kF && info.cls != ir::OpClass::kI && info.cls != ir::OpClass::kAny &&
        info.cls != ir::OpClass::kTex)
        return fail("memory, double and other operations the fragment processor does not have");
    if (ir::is_interp(in.op) || in.op == ir::Op::kVoteAny) return fail("operation the fragment processor does not have");
    // the predicate in the condition register before the operation, so that its result can take it
    if (const uint32_t pr = pred(); pr != kNone) ensure_cc(pr);
    auto S = [&](uint32_t k) { return src(i, k, fmods); };
    auto kd_dst = [&](uint32_t c) { return a.kd(a.def[i] + c); };
    const uint32_t d = reg();
    auto fin = [&](Inst x) {
        x.sat = in.dst.sat;
        put(x);
    };
    auto at = [&](const Opnd& o, uint32_t p) { // position p of o in every position
        Opnd c = o;
        if (c.file == File::kConst) {
            for (uint32_t q = 0; q < 4; ++q) c.c[q] = o.c[p];
        } else {
            c.swz = rep(ir::swz_comp(o.swz, static_cast<uint8_t>(p)));
        }
        return c;
    };
    auto same = [&](const Opnd& o, uint32_t p, uint32_t q) {
        if (o.file == File::kNone) return true;
        if (o.file == File::kConst) return o.c[p] == o.c[q];
        return ir::swz_comp(o.swz, static_cast<uint8_t>(p)) == ir::swz_comp(o.swz, static_cast<uint8_t>(q));
    };
    // Scalar operations read .x: one instruction per distinct source component, f writes it to d
    auto scalar = [&](const Opnd& x, const Opnd& y, auto f) {
        uint8_t done = 0;
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(mask >> p & 1) || (done >> p & 1)) continue;
            uint8_t grp = 0;
            for (uint32_t q = p; q < 4; ++q)
                if ((mask >> q & 1) && same(x, p, q) && same(y, p, q)) grp |= static_cast<uint8_t>(1u << q);
            done |= grp;
            f(at(x, p), y.file == File::kNone ? y : at(y, p), grp);
        }
    };

    switch (in.op) {
    case ir::Op::kMov: case ir::Op::kI2F: case ir::Op::kU2F:
        fin(op(isa::kMov, d, mask, S(0)));
        break;
    case ir::Op::kINeg: {
        Opnd s = S(0);
        s.neg = !s.neg;
        fin(op(isa::kMov, d, mask, s));
        break;
    }
    case ir::Op::kIAbs: {
        Opnd s = S(0);
        s.abs = true, s.neg = false;
        fin(op(isa::kMov, d, mask, s));
        break;
    }
    case ir::Op::kSel: {
        Opnd c = S(0), x = S(1), y = S(2);
        Inst tst = op(isa::kMov, kNone, mask, c);
        tst.cc_set = true;
        put(tst);
        Inst m0 = op(isa::kMov, d, mask, y), m1 = op(isa::kMov, d, mask, x);
        m0.cond = isa::kEq, m1.cond = isa::kNe, m1.partial = true;
        m0.sat = m1.sat = in.dst.sat;
        put(m0);
        put(m1);
        break;
    }
    case ir::Op::kAdd: case ir::Op::kIAdd: fin(op(isa::kAdd, d, mask, S(0), S(1))); break;
    case ir::Op::kISub: {
        Opnd b = S(1);
        b.neg = !b.neg;
        fin(op(isa::kAdd, d, mask, S(0), b));
        break;
    }
    case ir::Op::kMul: case ir::Op::kIMul: fin(op(isa::kMul, d, mask, S(0), S(1))); break;
    case ir::Op::kMad: fin(op(isa::kMad, d, mask, S(0), S(1), S(2))); break;
    case ir::Op::kDp3: fin(op(isa::kDp3, d, mask, S(0), S(1))); break;
    case ir::Op::kDp4: fin(op(isa::kDp4, d, mask, S(0), S(1))); break;
    case ir::Op::kDp2: {
        Opnd x = S(0), y = S(1);
        const uint32_t tm = reg();
        put(op(isa::kMul, tm, 1, at(x, 1), at(y, 1)));
        fin(op(isa::kMad, d, mask, at(x, 0), at(y, 0), regop(tm, rep(0))));
        break;
    }
    case ir::Op::kMin: case ir::Op::kMax:
        if (sat_fold[i] == 2) {
            const ir::Inst& pv = m.code[i - 1];
            const uint32_t pk = pv.src[0].file == ir::File::kImm ? 1 : 0, ik = in.src[0].file == ir::File::kImm ? 1 : 0;
            Opnd o = src(i - 1, pk, true);
            if (o.file == File::kConst) {
                Val v[4];
                for (uint32_t p = 0; p < 4; ++p) v[p] = o.c[ir::swz_comp(in.src[ik].swizzle, static_cast<uint8_t>(p))];
                for (uint32_t p = 0; p < 4; ++p) o.c[p] = v[p];
            } else {
                uint8_t sw = 0;
                for (uint32_t p = 0; p < 4; ++p)
                    sw |= static_cast<uint8_t>(ir::swz_comp(o.swz, ir::swz_comp(in.src[ik].swizzle, static_cast<uint8_t>(p))) << (2 * p));
                o.swz = sw;
            }
            Inst x = op(isa::kMov, d, mask, o);
            x.sat = true;
            put(x);
            break;
        }
        fin(op(in.op == ir::Op::kMin ? isa::kMin : isa::kMax, d, mask, S(0), S(1)));
        break;
    case ir::Op::kIMin: case ir::Op::kUMin: fin(op(isa::kMin, d, mask, S(0), S(1))); break;
    case ir::Op::kIMax: case ir::Op::kUMax: fin(op(isa::kMax, d, mask, S(0), S(1))); break;
    case ir::Op::kFloor: fin(op(isa::kFlr, d, mask, S(0))); break;
    case ir::Op::kFract: fin(op(isa::kFrc, d, mask, S(0))); break;
    case ir::Op::kSign: { // x, then 1.0 where x > 0 and -1.0 where x < 0
        Inst x = op(isa::kMov, d, mask, S(0));
        x.cc_set = true;
        put(x);
        Inst g = op(isa::kStr, d, mask);
        g.cond = isa::kGt, g.partial = true;
        put(g);
        Inst l = op(isa::kMov, d, mask, immop(-1.0f));
        l.cond = isa::kLt, l.partial = true;
        put(l);
        break;
    }
    case ir::Op::kCeil: {
        Opnd x = S(0);
        x.neg = !x.neg;
        const uint32_t tm = reg();
        put(op(isa::kFlr, tm, mask, x));
        Opnd r = regop(tm);
        r.neg = true;
        fin(op(isa::kMov, d, mask, r));
        break;
    }
    case ir::Op::kTrunc: case ir::Op::kF2I: { // floor(|x|), negated where x < 0
        Opnd x = S(0), ax = x;
        ax.abs = true, ax.neg = false;
        Inst tst = op(isa::kMov, kNone, mask, x);
        tst.cc_set = true;
        put(tst);
        put(op(isa::kFlr, d, mask, ax));
        Opnd nd = regop(d);
        nd.neg = true;
        Inst l = op(isa::kMov, d, mask, nd);
        l.cond = isa::kLt, l.partial = true;
        put(l);
        break;
    }
    case ir::Op::kF2U: {
        const uint32_t tm = reg();
        put(op(isa::kMax, tm, mask, S(0), immop(0.0f)));
        fin(op(isa::kFlr, d, mask, regop(tm)));
        break;
    }
    case ir::Op::kRound: { // half to even: floor + (f > 0.5 || (f == 0.5 && floor odd))
        Opnd x = S(0);
        const uint32_t r = reg(), f = reg(), g = reg(), e = reg(), h = reg(), tm = reg();
        put(op(isa::kFlr, r, mask, x));
        put(op(isa::kFrc, f, mask, x));
        put(op(isa::kSgt, g, mask, regop(f), immop(0.5f)));
        put(op(isa::kSeq, e, mask, regop(f), immop(0.5f)));
        put(op(isa::kMul, h, mask, regop(r), immop(0.5f)));
        put(op(isa::kFrc, h, mask, regop(h)));
        put(op(isa::kMul, e, mask, regop(e), regop(h)));
        put(op(isa::kMad, tm, mask, regop(e), immop(2.0f), regop(g)));
        fin(op(isa::kAdd, d, mask, regop(r), regop(tm)));
        break;
    }
    case ir::Op::kSlt: case ir::Op::kILt: case ir::Op::kULt: fin(op(isa::kSlt, d, mask, S(0), S(1))); break;
    case ir::Op::kSge: case ir::Op::kIGe: case ir::Op::kUGe: fin(op(isa::kSge, d, mask, S(0), S(1))); break;
    case ir::Op::kSle: fin(op(isa::kSle, d, mask, S(0), S(1))); break;
    case ir::Op::kSgt: fin(op(isa::kSgt, d, mask, S(0), S(1))); break;
    case ir::Op::kSeq: case ir::Op::kIEq: fin(op(isa::kSeq, d, mask, S(0), S(1))); break;
    case ir::Op::kSne: case ir::Op::kINe: fin(op(isa::kSne, d, mask, S(0), S(1))); break;
    case ir::Op::kShl: case ir::Op::kIShr: case ir::Op::kUShr: {
        if (in.src[1].file != ir::File::kImm) return fail("shift by a variable count");
        if (sign_test(m, in)) {
            fin(op(isa::kSlt, d, mask, S(0), immop(0.0f)));
            break;
        }
        Opnd x = S(0), k = immop(0.0f);
        for (uint32_t p = 0; p < 4; ++p) {
            const uint32_t n = m.imm[in.src[1].index * 4 + ir::swz_comp(in.src[1].swizzle, static_cast<uint8_t>(p))] & 31;
            k.c[p].bits = fbits(in.op == ir::Op::kShl ? static_cast<float>(1u << n) : 1.0f / static_cast<float>(1u << n));
        }
        if (in.op == ir::Op::kShl) {
            fin(op(isa::kMul, d, mask, x, k));
        } else {
            const uint32_t tm = reg();
            put(op(isa::kMul, tm, mask, x, k));
            fin(op(isa::kFlr, d, mask, regop(tm)));
        }
        break;
    }
    case ir::Op::kNot: {
        Opnd x = S(0), one = immop(0.0f);
        x.neg = !x.neg;
        for (uint32_t c = 0; c < 4; ++c) one.c[c].bits = fbits(kd_dst(c) == kB ? 1.0f : -1.0f);
        fin(op(isa::kAdd, d, mask, x, one));
        break;
    }
    case ir::Op::kAnd: case ir::Op::kOr: case ir::Op::kXor: {
        const int ik = in.src[1].file == ir::File::kImm ? 1 : in.src[0].file == ir::File::kImm ? 0 : -1;
        bool booleans = true;
        for (uint32_t c = 0; c < 4; ++c)
            if ((mask >> c & 1) && kd_dst(c) != kB) booleans = false;
        const uint8_t opc = in.op == ir::Op::kAnd ? isa::kMul : in.op == ir::Op::kOr ? isa::kMax : isa::kSne;
        if (ik < 0) {
            if (!booleans) return fail("bitwise operation on integers");
            fin(op(opc, d, mask, S(0), S(1)));
            break;
        }
        Opnd x = S(static_cast<uint32_t>(1 - ik)), k = S(static_cast<uint32_t>(ik));
        if (!booleans) { // b & K: K where b is true, in the kind of the result
            if (in.op != ir::Op::kAnd) return fail("bitwise operation on integers");
            for (uint32_t c = 0; c < 4; ++c)
                if ((mask >> c & 1) && !finite(k.c[c].bits)) return fail("bitwise operation on integers");
        }
        fin(op(opc, d, mask, x, k));
        break;
    }
    case ir::Op::kDiv: {
        Opnd x = S(0), y = S(1);
        if (y.file == File::kConst) {
            bool ok = true;
            for (uint32_t p = 0; p < 4; ++p) {
                if (!(mask >> p & 1)) continue;
                if (y.c[p].uniform || !finite(y.c[p].bits) || !finite(fbits(1.0f / bitsf(y.c[p].bits)))) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                for (uint32_t p = 0; p < 4; ++p)
                    if (mask >> p & 1) y.c[p].bits = fbits(1.0f / bitsf(y.c[p].bits));
                fin(op(isa::kMul, d, mask, x, y));
                break;
            }
        }
        const uint32_t tm = reg();
        scalar(y, Opnd{}, [&](const Opnd& c, const Opnd&, uint8_t grp) { put(op(isa::kRcp, tm, grp, c)); });
        fin(op(isa::kMul, d, mask, x, regop(tm)));
        break;
    }
    case ir::Op::kRcp: case ir::Op::kExp2: case ir::Op::kLog2: case ir::Op::kSin: case ir::Op::kCos: {
        const uint8_t opc = in.op == ir::Op::kRcp ? isa::kRcp : in.op == ir::Op::kExp2 ? isa::kEx2
                          : in.op == ir::Op::kLog2 ? isa::kLg2 : in.op == ir::Op::kSin ? isa::kSin : isa::kCos;
        scalar(S(0), Opnd{}, [&](const Opnd& c, const Opnd&, uint8_t grp) {
            Inst x = op(opc, d, grp, c);
            x.sat = in.dst.sat;
            put(x);
        });
        break;
    }
    case ir::Op::kRsq: case ir::Op::kSqrt: {
        // NV4x: 2^(-+log2(x) / 2) as nouveau (nvfx_fragprog.c:650-660), NV3x has RSQ; sqrt(0) = 0 that way
        const bool sq = in.op == ir::Op::kSqrt;
        scalar(S(0), Opnd{}, [&](Opnd c, const Opnd&, uint8_t grp) {
            if (!sq && !nv40()) {
                c.abs = true, c.neg = false;
                Inst x = op(isa::kRsqNv30, d, grp, c);
                x.sat = in.dst.sat;
                put(x);
                return;
            }
            if (!sq) c.abs = true, c.neg = false;
            const uint32_t tm = reg();
            Inst l = op(isa::kLg2, tm, 1, c);
            l.scale = isa::kD2;
            put(l);
            Opnd e = regop(tm, rep(0));
            e.neg = !sq;
            Inst x = op(isa::kEx2, d, grp, e);
            x.sat = in.dst.sat;
            put(x);
        });
        break;
    }
    case ir::Op::kPow:
        scalar(S(0), S(1), [&](const Opnd& x, const Opnd& y, uint8_t grp) {
            const uint32_t tm = reg();
            put(op(isa::kLg2, tm, 1, x));
            put(op(isa::kMul, tm, 1, regop(tm, rep(0)), y));
            Inst e = op(isa::kEx2, d, grp, regop(tm, rep(0)));
            e.sat = in.dst.sat;
            put(e);
        });
        break;
    case ir::Op::kDdx: case ir::Op::kDdy: {
        // DDX / DDY write .xy only (nvfx_shader.h:233): .zw go through .xy of a temp
        const uint8_t opc = in.op == ir::Op::kDdx ? isa::kDdx : isa::kDdy;
        Opnd x = S(0);
        if (opc == isa::kDdy && key.ddy_neg) x.neg = !x.neg;
        if (mask & 0xc) {
            const uint32_t tm = reg();
            Opnd hi = x;
            if (hi.file == File::kConst) {
                hi.c[0] = x.c[2], hi.c[1] = x.c[3];
            } else {
                hi.swz = static_cast<uint8_t>((x.swz >> 4) | (x.swz & 0xf0));
            }
            Inst h = op(opc, tm, static_cast<uint8_t>(mask >> 2), hi);
            h.sat = in.dst.sat;
            put(h);
            put(op(isa::kMov, d, static_cast<uint8_t>(mask & 0xc), regop(tm, ir::swz(0, 1, 0, 1))));
        }
        if (mask & 3) {
            Inst l = op(opc, d, static_cast<uint8_t>(mask & 3), x);
            l.sat = in.dst.sat;
            put(l);
        }
        break;
    }
    case ir::Op::kTex: case ir::Op::kTxp: case ir::Op::kTxb: case ir::Op::kTxl: case ir::Op::kTxd:
        if (!tex(i, d)) return false;
        break;
    case ir::Op::kIDiv: case ir::Op::kUDiv: case ir::Op::kIMod: case ir::Op::kUMod:
        return fail("integer division");
    default:
        return fail("operation the fragment processor does not have");
    }
    if (why) return false;
    commit(d, i);
    return !why;
}

// Discard where the predicate pr (or every lane: kNone) holds and, with c, where c.x != 0
bool kill(Isel& s, uint32_t pr, const Opnd* c) {
    Inst k = s.op(isa::kKil, kNone, 0);
    if (c) {
        if (pr == kNone) {
            Inst tst = s.op(isa::kMov, kNone, 1, *c);
            tst.cc_set = true;
            s.put(tst);
        } else {
            const uint32_t q = s.reg();
            s.put(s.op(isa::kSne, q, 1, *c, s.immop(0.0f)));
            s.put(s.op(isa::kMul, q, 1, s.regop(q, rep(0)), s.regop(pr, rep(0))));
            s.ensure_cc(q);
        }
        k.cond = isa::kNe, k.cc_swz = rep(0);
    } else if (pr != kNone) {
        s.ensure_cc(pr);
        k.cond = isa::kNe, k.cc_swz = rep(0);
    }
    s.put(k);
    s.out.kills = true;
    return true;
}

bool Isel::flow(uint32_t i, uint32_t& next) {
    const ir::Inst& in = m.code[i];
    auto innermost_loop = [&]() -> Ctl* {
        for (uint32_t l = static_cast<uint32_t>(ctl.size()); l; --l)
            if (ctl[l - 1].op == ir::Op::kLoop) return &ctl[l - 1];
        return nullptr;
    };
    auto set_flag = [&](uint32_t f) { // f.x = 0 where the lanes run, f active from here
        const uint32_t pr = pred();
        Inst z = op(isa::kMov, f, 1, immop(0.0f));
        if (pr != kNone) {
            ensure_cc(pr);
            z.cond = isa::kNe, z.cc_swz = rep(0), z.partial = true;
        }
        put(z);
        bool active = false;
        for (uint32_t x : flags) active = active || x == f;
        if (!active) flags.push(f);
        eff_valid = false;
        return pr;
    };
    switch (in.op) {
    case ir::Op::kIf: {
        Opnd c = src(i, 0, false);
        if (c.file == File::kConst)
            for (uint32_t k = 1; k < 4; ++k) c.c[k] = c.c[0];
        else
            c.swz = rep(ir::swz_comp(c.swz, 0));
        if (t.branches) {
            Inst tst = op(isa::kMov, kNone, 1, c);
            tst.cc_set = true;
            put(tst);
            Inst ife;
            ife.kind = Kind::kIf, ife.cond = isa::kNe, ife.cc_swz = rep(0);
            push(ife);
            ctl.push(Ctl{in.op});
            break;
        }
        // NV3x: then predicate p = outer * (c.x != 0), else predicate q = outer - p
        const uint32_t outer = regions.empty() ? kNone : regions.back().in_else ? regions.back().q : regions.back().p;
        const uint32_t p = reg(), q = reg();
        put(op(isa::kSne, p, 1, c, immop(0.0f)));
        if (outer != kNone) put(op(isa::kMul, p, 1, regop(p, rep(0)), regop(outer, rep(0))));
        Opnd np = regop(p, rep(0));
        np.neg = true;
        put(op(isa::kAdd, q, 1, np, outer != kNone ? regop(outer, rep(0)) : immop(1.0f)));
        regions.push(Region{p, q, false});
        ctl.push(Ctl{in.op});
        eff_valid = false;
        break;
    }
    case ir::Op::kElse:
        if (t.branches) marker(Kind::kElse);
        else regions.back().in_else = true;
        eff_valid = false;
        break;
    case ir::Op::kEndIf:
        if (t.branches) marker(Kind::kEndIf);
        else regions.pop();
        ctl.pop();
        eff_valid = false;
        break;
    case ir::Op::kLoop: {
        Ctl c{in.op};
        if (!t.branches) {
            // a loop whose body ends in a break and has no continue runs once: its breaks clear a flag
            uint32_t depth = 0, j = i + 1;
            bool cont = false;
            for (; j < m.code.size(); ++j) {
                const ir::Op o = m.code[j].op;
                if (o == ir::Op::kLoop) ++depth;
                if (o == ir::Op::kEndLoop) {
                    if (!depth) break;
                    --depth;
                }
                if (o == ir::Op::kCont && !depth) cont = true;
            }
            if (cont || j >= m.code.size() || m.code[j - 1].op != ir::Op::kBreak) return fail("loop in an NV3x fragment program");
            c.once = true, c.cont = reg();
            put(op(isa::kMov, c.cont, 1, immop(1.0f)));
            ctl.push(c);
            break;
        }
        // a continue flag when a continue belongs to this loop
        uint32_t depth = 0;
        for (uint32_t j = i + 1; j < m.code.size(); ++j) {
            const ir::Op o = m.code[j].op;
            if (o == ir::Op::kLoop) ++depth;
            if (o == ir::Op::kEndLoop) {
                if (!depth) break;
                --depth;
            }
            if (o == ir::Op::kCont && !depth && c.cont == kNone) c.cont = reg();
        }
        // REP counts are 8 bits: a loop is a pair of REP 255 for up to 65025 iterations, the outer one left by the lanes
        // that broke the inner one (g70-validation.md "300 caps at 255", ps3 Mesa 41633be1c9d, there up to nesting 2)
        uint32_t loops = 0;
        for (const Ctl& o : ctl) loops += o.op == ir::Op::kLoop;
        if (loops >= 2) return fail("fragment program loops nested deeper than 2");
        c.brk = reg();
        put(op(isa::kMov, c.brk, 1, immop(0.0f)));
        Inst l;
        l.kind = Kind::kLoop;
        push(l);
        push(l);
        if (c.cont != kNone) put(op(isa::kMov, c.cont, 1, immop(1.0f)));
        ctl.push(c);
        break;
    }
    case ir::Op::kEndLoop: {
        const Ctl c = ctl.back();
        ctl.pop();
        eff_valid = false;
        if (c.once) {
            for (uint32_t k = 0; k < flags.size(); ++k)
                if (flags[k] == c.cont) {
                    for (uint32_t j = k + 1; j < flags.size(); ++j) flags[j - 1] = flags[j];
                    flags.pop();
                    break;
                }
            break;
        }
        if (c.cont != kNone)
            for (uint32_t k = 0; k < flags.size(); ++k)
                if (flags[k] == c.cont) {
                    for (uint32_t j = k + 1; j < flags.size(); ++j) flags[j - 1] = flags[j];
                    flags.pop();
                    break;
                }
        marker(Kind::kEndLoop);
        ensure_cc(c.brk);
        Inst bo;
        bo.kind = Kind::kBrk, bo.cond = isa::kNe, bo.cc_swz = rep(0);
        push(bo);
        if (c.ret) {
            ensure_cc(ret_flag);
            Inst br;
            br.kind = Kind::kBrk, br.cond = isa::kEq, br.cc_swz = rep(0);
            push(br);
        }
        marker(Kind::kEndLoop);
        if (c.ret) { // lanes that returned leave the enclosing loop too
            if (Ctl* o = innermost_loop()) {
                o->ret = true;
                ensure_cc(ret_flag);
                Inst b;
                b.kind = Kind::kBrk, b.cond = isa::kEq, b.cc_swz = rep(0);
                push(b);
            }
        }
        eff_valid = false;
        break;
    }
    case ir::Op::kBreak: case ir::Op::kCont: {
        Ctl* l = innermost_loop();
        if (!l) return fail("break outside of a loop");
        if (l->once) {
            // the break that ends the body: nothing runs after it
            if (!(&ctl.back() == l && i + 1 < m.code.size() && m.code[i + 1].op == ir::Op::kEndLoop)) set_flag(l->cont);
            break;
        }
        const uint32_t pr = in.op == ir::Op::kCont ? set_flag(l->cont) : pred();
        if (in.op == ir::Op::kCont) break;
        Inst f = op(isa::kMov, l->brk, 1, immop(1.0f));
        if (pr != kNone) {
            ensure_cc(pr);
            f.cond = isa::kNe, f.cc_swz = rep(0), f.partial = true;
        }
        put(f);
        Inst b;
        b.kind = Kind::kBrk;
        if (pr != kNone) {
            ensure_cc(pr);
            b.cond = isa::kNe, b.cc_swz = rep(0);
        }
        push(b);
        break;
    }
    case ir::Op::kKill: {
        if (in.src[0].file == ir::File::kNone) return kill(*this, pred(), nullptr);
        Opnd c = src(i, 0, false);
        if (c.file == File::kConst)
            for (uint32_t k = 1; k < 4; ++k) c.c[k] = c.c[0];
        else
            c.swz = rep(ir::swz_comp(c.swz, 0));
        return kill(*this, pred(), &c);
    }
    case ir::Op::kRet: {
        if (ctl.empty()) {
            done = true;
            break;
        }
        const uint32_t pr = set_flag(ret_flag);
        if (Ctl* l = innermost_loop(); l && !l->once) {
            l->ret = true;
            Inst b;
            b.kind = Kind::kBrk;
            if (pr != kNone) {
                ensure_cc(pr);
                b.cond = isa::kNe, b.cc_swz = rep(0);
            }
            push(b);
        }
        break;
    }
    default:
        return fail("control flow the fragment processor does not have");
    }
    (void)next;
    return !why;
}

bool Isel::map_io() {
    if (!inputs.resize(m.inputs.size()) || !outputs.resize(m.outputs.size())) return fail("out of memory");
    uint32_t used_tc = 0;
    int pcoord = -1;
    for (uint32_t k = 0; k < m.inputs.size(); ++k) {
        const ir::Io& io = m.inputs[k];
        InputMap& im = inputs[k];
        // FragCoord is the window position whatever its interpolation (poly_stipple_fs declares it noperspective)
        if (io.sem != ir::Sem::kFragCoord && io.interp != ir::Interp::kSmooth && !(io.interp == ir::Interp::kFlat && io.sem == ir::Sem::kColor))
            return fail("flat or linear interpolation of a varying");
        switch (io.sem) {
        case ir::Sem::kFragCoord: im.hw = isa::kWpos; break;
        case ir::Sem::kColor:
            if (io.index > 1) return fail("fragment input the hardware does not have");
            im.hw = static_cast<uint8_t>(isa::kCol0 + io.index);
            break;
        case ir::Sem::kFog: im.hw = isa::kFogc; break;
        case ir::Sem::kFrontFace:
            if (!t.facing) return fail("gl_FrontFacing on NV3x");
            im.hw = isa::kFacing;
            break;
        case ir::Sem::kTexCoord: case ir::Sem::kGeneric: {
            const uint8_t tc = vp::texcoord_of(io.sem, io.index, t.texcoords);
            if (tc == vp::kNoTexcoord || (used_tc >> tc & 1)) return fail("more varyings than texcoords");
            used_tc |= 1u << tc;
            im.hw = static_cast<uint8_t>(isa::kTex0 + tc);
            break;
        }
        case ir::Sem::kPointCoord: pcoord = static_cast<int>(k); break;
        default: return fail("fragment input the hardware does not have");
        }
    }
    if (pcoord >= 0) {
        uint8_t tc = 0;
        while (tc < t.texcoords && (used_tc >> tc & 1)) ++tc;
        if (tc == t.texcoords) return fail("more varyings than texcoords");
        used_tc |= 1u << tc;
        inputs[static_cast<uint32_t>(pcoord)].hw = static_cast<uint8_t>(isa::kTex0 + tc);
        out.pcoord = tc;
    }
    out.texcoords = used_tc;
    // Outputs read by the program, or gl_FragColor to several targets: through a register
    Vec<uint8_t> read;
    if (!read.resize(m.outputs.size())) return fail("out of memory");
    for (const ir::Inst& in : m.code)
        for (const ir::Src& s : in.src)
            if (s.file == ir::File::kOutput) read[s.index] = 1;
    for (uint32_t k = 0; k < m.outputs.size(); ++k) {
        const ir::Io& io = m.outputs[k];
        OutputMap& om = outputs[k];
        if (io.sem == ir::Sem::kColor) {
            if (io.index >= t.targets) return fail("more colour results than the hardware has");
            om.out = kColorHalf[io.index], om.target = io.index;
            remap_of(key.remap[io.index], om.dmap);
            out.colors |= static_cast<uint8_t>(1u << io.index);
            if (read[k] || (m.color0_all && io.index == 0 && key.targets > 1)) om.shadow = reg();
        } else if (io.sem == ir::Sem::kDepth) {
            om.out = kDepthOut, om.dmap[0] = 2, om.dmap[1] = om.dmap[2] = om.dmap[3] = kDrop;
            out.depth = true;
            if (read[k]) om.shadow = reg();
        } else {
            return fail("fragment output the hardware does not have");
        }
    }
    if (m.color0_all)
        for (uint8_t n = 1; n < key.targets && n < t.targets; ++n) out.colors |= static_cast<uint8_t>(1u << n);
    return true;
}

// Inputs the program cannot read as they are: fog .yzw, the point coordinate and the facing
bool Isel::prologue() {
    for (uint32_t k = 0; k < m.inputs.size(); ++k) {
        const ir::Io& io = m.inputs[k];
        InputMap& im = inputs[k];
        Opnd hw;
        hw.file = File::kInput, hw.index = im.hw;
        if (io.sem == ir::Sem::kFog && (io.mask & 0xe)) {
            // hardware .yzw are not (0, 0, 1) (nvfx_fragprog.c:474-485); NV4x VP keeps clip distances there
            im.prep = reg();
            hw.swz = rep(0);
            put(op(isa::kMad, im.prep, 0xf, hw, imm4(1, 0, 0, 0), imm4(0, 0, 0, 1)));
        } else if (io.sem == ir::Sem::kPointCoord) {
            // (s, t, 0, 1), t flipped for the lower left origin (rsx-3d-features.md point sprites)
            im.prep = reg();
            hw.swz = ir::swz(0, 1, 0, 0);
            const float f = key.pcoord_flip ? -1.0f : 1.0f;
            put(op(isa::kMad, im.prep, 0xf, hw, imm4(1, f, 0, 0), imm4(0, key.pcoord_flip ? 1.0f : 0.0f, 0, 1)));
        } else if (io.sem == ir::Sem::kFrontFace) {
            // FACING .x is +1 front, -1 back (NV_fragment_program2 fragment.facing): to 1.0 / 0.0
            im.prep = reg();
            hw.swz = rep(0);
            put(op(isa::kSgt, im.prep, 0xf, hw, immop(0.0f)));
        }
    }
    for (const OutputMap& om : outputs)
        if (om.shadow != kNone) put(op(isa::kMov, om.shadow, 0xf, immop(0.0f)));
    // Zero for the values a use may see before any write: the interpreter starts with zeroed temps
    Vec<uint8_t> zero;
    if (!zero.resize(a.vregs)) return fail("out of memory");
    for (uint32_t x = 0; x < a.nt * 4; ++x)
        if (a.used[x] || a.pinned[x / 4]) zero[a.vreg(x)] |= static_cast<uint8_t>(1u << (x & 3));
    for (uint32_t r = 0; r < a.vregs; ++r)
        if (zero[r]) put(op(isa::kMov, r, zero[r], immop(0.0f)));
    // A return inside flow control: the flag that predicates what follows it
    for (uint32_t i = 0, depth = 0; i < m.code.size(); ++i) {
        const ir::Op o = m.code[i].op;
        if (o == ir::Op::kIf || o == ir::Op::kLoop) ++depth;
        if (o == ir::Op::kEndIf || o == ir::Op::kEndLoop) --depth;
        if (o == ir::Op::kRet && depth && ret_flag == kNone) {
            ret_flag = reg();
            put(op(isa::kMov, ret_flag, 1, immop(1.0f)));
        }
    }
    return !why;
}

// Results kept in registers to their result registers, gl_FragColor to the other targets
bool Isel::epilogue() {
    for (uint32_t k = 0; k < outputs.size(); ++k) {
        const OutputMap& om = outputs[k];
        if (om.shadow == kNone) continue;
        const uint8_t mask = m.outputs[k].mask;
        OutputMap direct = om;
        direct.shadow = kNone;
        store(om.shadow, mask, kNone, &direct, kNone);
        if (!(m.color0_all && m.outputs[k].sem == ir::Sem::kColor && m.outputs[k].index == 0)) continue;
        for (uint8_t n = 1; n < key.targets && n < t.targets; ++n) {
            OutputMap o;
            o.out = kColorHalf[n], o.target = n;
            remap_of(key.remap[n], o.dmap);
            store(om.shadow, mask, kNone, &o, kNone);
        }
    }
    return !why;
}

bool Isel::run() {
    if (!sat_fold.resize(m.code.size())) return fail("out of memory");
    code.regs = a.vregs;
    if (!map_io()) return false;
    find_clamps();
    if (!prologue()) return false;
    for (uint32_t i = 0; i < m.code.size() && !why && !done;) {
        const ir::Inst& in = m.code[i];
        uint32_t next = i + 1;
        if (ir::op_info(in.op).cls == ir::OpClass::kCtl && in.op != ir::Op::kNop) {
            if (in.op == ir::Op::kIf && t.branches && pred() == kNone && i + 2 < m.code.size() &&
                m.code[i + 1].op == ir::Op::kBreak && m.code[i + 2].op == ir::Op::kEndIf) {
                // if (c) break: a conditional BRK
                Opnd c = src(i, 0, false);
                if (c.file == File::kConst)
                    for (uint32_t k = 1; k < 4; ++k) c.c[k] = c.c[0];
                else
                    c.swz = rep(ir::swz_comp(c.swz, 0));
                bool in_loop = false;
                for (const Ctl& x : ctl) in_loop = in_loop || x.op == ir::Op::kLoop;
                if (!in_loop) return fail("break outside of a loop");
                Inst tst = op(isa::kMov, kNone, 1, c);
                tst.cc_set = true;
                put(tst);
                Inst b;
                b.kind = Kind::kBrk, b.cond = isa::kNe, b.cc_swz = rep(0);
                push(b);
                next = i + 3;
            } else {
                flow(i, next);
            }
        } else {
            inst(i);
        }
        i = next;
        if (code.insts.failed()) return fail("out of memory");
    }
    if (why) return false;
    return epilogue();
}

// Moves of a register only they read into the instructions writing it just before: those write the destination
void fold_moves(Code& code) {
    Vec<uint32_t> reads;
    if (!reads.resize(code.regs)) return;
    for (const Inst& x : code.insts) {
        for (uint32_t k = 0; k < 3; ++k)
            if (x.s[k].file == File::kReg && need(x, k)) ++reads[x.s[k].index];
        if (writes_reg(x) && x.partial) ++reads[x.dst];
    }
    size_t o = 0;
    for (size_t j = 0; j < code.insts.size(); ++j) {
        Inst mv = code.insts[j];
        const Opnd& s = mv.s[0];
        bool fold = o && mv.kind == Kind::kOp && mv.op == isa::kMov && !mv.cc_set && s.file == File::kReg && !s.neg && !s.abs &&
                    reads[s.index] == 1 && (mv.dst == kNone || mv.dst != s.index);
        // the writers of s.index right before the move, each unpredicated and not reading it
        size_t first = o;
        uint8_t cover = 0;
        while (fold && first > 0) {
            const Inst& p = code.insts[first - 1];
            if (!writes_reg(p) || p.dst != s.index) break;
            if (p.partial || p.cond != isa::kTr || p.cc_set || p.out != kNoOut) {
                fold = false;
                break;
            }
            for (uint32_t k = 0; k < 3; ++k)
                if (p.s[k].file == File::kReg && p.s[k].index == s.index && need(p, k)) fold = false;
            cover |= p.mask;
            --first;
        }
        fold = fold && first < o && (comps(s, mv.mask) & ~cover) == 0;
        // each writer must be able to take the move's mapping: result component h is the writer's component swz[h]
        for (size_t q = first; q < o && fold; ++q) {
            const Inst& p = code.insts[q];
            const bool ident = [&] {
                for (uint32_t h = 0; h < 4; ++h)
                    if ((mv.mask >> h & 1) && (p.mask >> ir::swz_comp(s.swz, static_cast<uint8_t>(h)) & 1) &&
                        ir::swz_comp(s.swz, static_cast<uint8_t>(h)) != h)
                        return false;
                return true;
            }();
            if (!componentwise(p.op) && !replicated(p.op) && !ident) fold = false;
            if ((p.op == isa::kDdx || p.op == isa::kDdy) && !ident) fold = false;
            // a later writer must not read the destination an earlier one already wrote
            if (mv.dst != kNone)
                for (size_t r = first; r < q; ++r)
                    for (uint32_t k = 0; k < 3; ++k)
                        if (p.s[k].file == File::kReg && p.s[k].index == mv.dst && need(p, k)) fold = false;
        }
        if (!fold) {
            code.insts[o++] = mv;
            continue;
        }
        for (size_t q = first; q < o; ++q) {
            Inst& p = code.insts[q];
            uint8_t nm = 0;
            Opnd ns[3] = {p.s[0], p.s[1], p.s[2]};
            uint8_t nd[3] = {need(p, 0), need(p, 1), need(p, 2)};
            for (uint32_t h = 0; h < 4; ++h) {
                if (!(mv.mask >> h & 1)) continue;
                const uint8_t c = ir::swz_comp(s.swz, static_cast<uint8_t>(h));
                if (!(p.mask >> c & 1)) continue;
                nm |= static_cast<uint8_t>(1u << h);
                if (!componentwise(p.op)) continue;
                for (uint32_t k = 0; k < 3; ++k) {
                    if (!(nd[k] >> c & 1)) continue;
                    if (ns[k].file == File::kConst) {
                        ns[k].c[h] = p.s[k].c[c];
                    } else {
                        const uint8_t sc = ir::swz_comp(p.s[k].swz, c);
                        ns[k].swz = static_cast<uint8_t>((ns[k].swz & ~(3u << (2 * h))) | (sc << (2 * h)));
                    }
                }
            }
            for (uint32_t k = 0; k < 3; ++k) p.s[k] = ns[k];
            p.mask = nm, p.dst = mv.dst, p.out = mv.out;
            p.cond = mv.cond, p.cc_swz = mv.cc_swz, p.partial = mv.partial, p.sat = p.sat || mv.sat;
        }
        // writers left without components (none of theirs is moved) disappear
        size_t w = first;
        for (size_t q = first; q < o; ++q)
            if (code.insts[q].mask) code.insts[w++] = code.insts[q];
        o = w;
    }
    while (code.insts.size() > o) code.insts.pop();
}

// Condition updates fold into the instruction that computes the tested value when nothing else reads it
void fold_tests(Code& code) {
    Vec<uint32_t> reads;
    if (!reads.resize(code.regs)) return;
    for (const Inst& x : code.insts) {
        for (uint32_t k = 0; k < 3; ++k)
            if (x.s[k].file == File::kReg && need(x, k)) ++reads[x.s[k].index];
        if (writes_reg(x) && x.partial) ++reads[x.dst];
    }
    size_t o = 0;
    for (size_t j = 0; j < code.insts.size(); ++j) {
        const Inst& tst = code.insts[j];
        if (o && tst.kind == Kind::kOp && tst.op == isa::kMov && tst.cc_set && tst.dst == kNone && tst.out == kNoOut &&
            tst.cond == isa::kTr && tst.s[0].file == File::kReg && !tst.s[0].neg && !tst.s[0].abs) {
            Inst& p = code.insts[o - 1];
            const uint8_t used = comps(tst.s[0], tst.mask);
            bool ok = writes_reg(p) && p.dst == tst.s[0].index && reads[p.dst] == 1 && !p.partial && p.cond == isa::kTr &&
                      !p.cc_set && (p.mask & used) == used && !is_tex(p.op) && p.op != isa::kDdx && p.op != isa::kDdy;
            for (uint32_t h = 0; h < 4 && ok; ++h)
                if (tst.mask >> h & 1) ok = ir::swz_comp(tst.s[0].swz, static_cast<uint8_t>(h)) == h || replicated(p.op);
            if (ok) {
                p.cc_set = true, p.dst = kNone;
                if (replicated(p.op)) p.mask = tst.mask;
                continue;
            }
        }
        code.insts[o++] = code.insts[j];
    }
    while (code.insts.size() > o) code.insts.pop();
}

// Liveness per register component over the structured flow, interference of registers whose components overlap
// in time, colouring with the result registers reserved
bool allocate(Code& code, uint32_t temps, uint32_t reserved, uint32_t& used_regs, const char** why) {
    const uint32_t n = code.regs, ni = static_cast<uint32_t>(code.insts.size());
    const uint32_t w = (n * 4 + 63) / 64;
    // successors of each instruction
    Vec<uint32_t> s0, s1, match;
    if (!s0.resize(ni) || !s1.resize(ni) || !match.resize(ni)) return *why = "out of memory", false;
    {
        Vec<uint32_t> st;
        Vec<uint32_t> loops;
        for (uint32_t i = 0; i < ni; ++i) {
            match[i] = kNone;
            const Kind k = code.insts[i].kind;
            if (k == Kind::kIf || k == Kind::kLoop) st.push(i);
            if (k == Kind::kElse) match[st.back()] = i, match[i] = st.back();
            if (k == Kind::kEndIf || k == Kind::kEndLoop) {
                const uint32_t o = st.back();
                st.pop();
                if (code.insts[o].kind == Kind::kIf && match[o] != kNone) match[match[o]] = i; // else -> endif
                else match[o] = i;
                if (code.insts[o].kind == Kind::kLoop) match[i] = o;
            }
        }
        for (uint32_t i = 0; i < ni; ++i) {
            const Inst& x = code.insts[i];
            s0[i] = i + 1 < ni ? i + 1 : kNone, s1[i] = kNone;
            switch (x.kind) {
            case Kind::kIf: {
                const uint32_t e = match[i];
                s1[i] = code.insts[e].kind == Kind::kElse ? e + 1 : e;
                break;
            }
            case Kind::kElse: s0[i] = match[i]; break;
            case Kind::kLoop: s1[i] = match[i] + 1 < ni ? match[i] + 1 : kNone; break;
            case Kind::kEndLoop: s1[i] = match[i] + 1; break;
            case Kind::kBrk: {
                uint32_t depth = 0, e = i + 1;
                for (; e < ni; ++e) {
                    if (code.insts[e].kind == Kind::kLoop) ++depth;
                    if (code.insts[e].kind == Kind::kEndLoop) {
                        if (!depth) break;
                        --depth;
                    }
                }
                s1[i] = e + 1 < ni ? e + 1 : kNone;
                break;
            }
            default: break;
            }
        }
    }
    auto set = [](uint64_t* s, uint32_t b) { s[b / 64] |= 1ull << (b % 64); };
    auto clr = [](uint64_t* s, uint32_t b) { s[b / 64] &= ~(1ull << (b % 64)); };
    auto reads = [&](const Inst& x, auto f) {
        for (uint32_t k = 0; k < 3; ++k)
            if (x.s[k].file == File::kReg) {
                const uint8_t mk = comps(x.s[k], need(x, k));
                if (mk) f(x.s[k].index, mk);
            }
        if (writes_reg(x) && x.partial) f(x.dst, x.mask);
    };
    Vec<uint64_t> live_in, live_out;
    if (!live_in.resize(size_t(ni) * w) || !live_out.resize(size_t(ni) * w)) return *why = "out of memory", false;
    Vec<uint64_t> tmp;
    if (!tmp.resize(w)) return *why = "out of memory", false;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t i = ni; i--;) {
            uint64_t* lo = &live_out[size_t(i) * w];
            for (uint32_t j = 0; j < w; ++j) {
                uint64_t v = 0;
                if (s0[i] != kNone) v |= live_in[size_t(s0[i]) * w + j];
                if (s1[i] != kNone) v |= live_in[size_t(s1[i]) * w + j];
                lo[j] = v;
                tmp[j] = v;
            }
            const Inst& x = code.insts[i];
            if (writes_reg(x) && !x.partial)
                for (uint32_t c = 0; c < 4; ++c)
                    if (x.mask >> c & 1) clr(tmp.data(), x.dst * 4 + c);
            reads(x, [&](uint32_t r, uint8_t mk) {
                for (uint32_t c = 0; c < 4; ++c)
                    if (mk >> c & 1) set(tmp.data(), r * 4 + c);
            });
            uint64_t* li = &live_in[size_t(i) * w];
            for (uint32_t j = 0; j < w; ++j)
                if (li[j] != tmp[j]) li[j] = tmp[j], changed = true;
        }
    }
    for (uint32_t j = 0; j < w && ni; ++j)
        if (live_in[j]) return *why = "fragment program reads a value before writing it (compiler error)", false;
    // Interference: a write conflicts with every other register live after it on the same component
    const uint32_t aw = (n + 63) / 64;
    Vec<uint64_t> adj;
    Vec<uint8_t> seen;
    Vec<uint32_t> partner;
    if (!adj.resize(size_t(n) * aw) || !seen.resize(n) || !partner.resize(n)) return *why = "out of memory", false;
    for (uint32_t& p : partner) p = kNone;
    for (uint32_t i = 0; i < ni; ++i) {
        const Inst& x = code.insts[i];
        reads(x, [&](uint32_t r, uint8_t) { seen[r] = 1; });
        if (!writes_reg(x)) continue;
        seen[x.dst] = 1;
        const uint64_t* lo = &live_out[size_t(i) * w];
        for (uint32_t j = 0; j < w; ++j)
            for (uint64_t v = lo[j]; v; v &= v - 1) {
                const uint32_t bit = j * 64 + static_cast<uint32_t>(__builtin_ctzll(v));
                if ((x.mask >> (bit & 3) & 1) && bit / 4 != x.dst) {
                    set(&adj[size_t(x.dst) * aw], bit / 4);
                    set(&adj[size_t(bit / 4) * aw], x.dst);
                }
            }
        if (x.op == isa::kMov && x.s[0].file == File::kReg && x.cond == isa::kTr && !x.sat && !x.s[0].neg && !x.s[0].abs) {
            if (partner[x.dst] == kNone) partner[x.dst] = x.s[0].index;
            if (partner[x.s[0].index] == kNone) partner[x.s[0].index] = x.dst;
        }
    }
    Vec<uint32_t> degree, stack, color;
    Vec<uint8_t> removed;
    if (!degree.resize(n) || !color.resize(n) || !removed.resize(n)) return *why = "out of memory", false;
    uint32_t left = 0;
    for (uint32_t r = 0; r < n; ++r) {
        for (uint32_t j = 0; j < aw; ++j) degree[r] += static_cast<uint32_t>(__builtin_popcountll(adj[size_t(r) * aw + j]));
        if (seen[r]) ++left;
        else removed[r] = 1;
    }
    while (left) {
        uint32_t pick = kNone;
        for (uint32_t r = 0; r < n; ++r)
            if (!removed[r] && (pick == kNone || degree[r] < degree[pick])) pick = r;
        removed[pick] = 1, --left;
        stack.push(pick);
        for (uint32_t j = 0; j < aw; ++j)
            for (uint64_t v = adj[size_t(pick) * aw + j]; v; v &= v - 1) --degree[j * 64 + static_cast<uint32_t>(__builtin_ctzll(v))];
    }
    for (uint32_t& c : color) c = kNone;
    const uint64_t limit = temps < 64 ? ~((1ull << temps) - 1) : 0;
    used_regs = 0;
    while (!stack.empty()) {
        const uint32_t r = stack.back();
        stack.pop();
        uint64_t busy = limit | reserved;
        for (uint32_t j = 0; j < aw; ++j)
            for (uint64_t v = adj[size_t(r) * aw + j]; v; v &= v - 1) {
                const uint32_t o = j * 64 + static_cast<uint32_t>(__builtin_ctzll(v));
                if (color[o] != kNone) busy |= 1ull << color[o];
            }
        if (busy == ~0ull) return *why = "out of fragment program temporaries", false;
        const uint32_t p = partner[r];
        color[r] = p != kNone && color[p] != kNone && !(busy >> color[p] & 1) ? color[p]
                                                                               : static_cast<uint32_t>(__builtin_ctzll(~busy));
        if (color[r] + 1 > used_regs) used_regs = color[r] + 1;
    }
    for (Inst& x : code.insts) {
        for (Opnd& o : x.s)
            if (o.file == File::kReg) {
                if (color[o.index] == kNone) o = Opnd{};
                else o.index = color[o.index];
            }
        if (writes_reg(x)) x.dst = color[x.dst];
    }
    return true;
}

isa::Src hw_src(const Opnd& o) {
    isa::Src s;
    s.swz = o.swz, s.neg = o.neg, s.abs = o.abs;
    switch (o.file) {
    case File::kReg: s.type = isa::kTemp, s.reg = static_cast<uint8_t>(o.index); break;
    case File::kHalf: s.type = isa::kTemp, s.reg = static_cast<uint8_t>(o.index), s.half = true; break;
    case File::kInput: s.type = isa::kInput; break;
    case File::kConst: s.type = isa::kConst; break;
    default: s = isa::Src{}; break;
    }
    return s;
}

bool emit(const Code& code, const Target& t, const Key& key, uint32_t regs, Program& out, const char** why) {
    const bool nv40 = t.isa == Isa::kNv40;
    const uint32_t ni = static_cast<uint32_t>(code.insts.size());
    // slot of each LIR instruction; markers without code take the slot after them
    Vec<uint32_t> at;
    if (!at.resize(ni + 1)) return *why = "out of memory", false;
    uint32_t slot = 0, depth = 0, last = kNone;
    bool last_top = false;
    for (uint32_t i = 0; i < ni; ++i) {
        const Inst& x = code.insts[i];
        at[i] = slot;
        switch (x.kind) {
        case Kind::kOp:
            last = i, last_top = depth == 0;
            slot += x.slot_used ? 2 : 1;
            break;
        case Kind::kIf: case Kind::kLoop: ++depth, ++slot, last_top = false; break;
        case Kind::kBrk: ++slot, last_top = false; break;
        case Kind::kEndIf: case Kind::kEndLoop: --depth, last_top = false; break;
        default: last_top = false; break;
        }
    }
    at[ni] = slot;
    const bool tail = last == kNone || !last_top;
    const uint32_t total = slot + (tail ? 1 : 0);
    if (total > t.slots) return *why = "fragment program longer than the hardware runs", false;
    if (!out.words.resize(size_t(total) * 4)) return *why = "out of memory", false;
    Vec<uint32_t> st;
    for (uint32_t i = 0; i < ni; ++i) {
        const Inst& x = code.insts[i];
        isa::Insn h;
        uint32_t* wd = &out.words[size_t(at[i]) * 4];
        switch (x.kind) {
        case Kind::kOp: {
            h.op = x.op, h.mask = x.mask, h.sat = x.sat, h.cc_set = x.cc_set, h.cond = x.cond, h.cc_swz = x.cc_swz;
            h.unit = x.unit, h.scale = x.scale;
            if (x.out == kDepthOut) h.dst = 1;
            else if (x.out != kNoOut) h.dst = key.fp32_out ? x.out / 2 : x.out, h.half = !key.fp32_out;
            else if (x.dst != kNone) h.dst = static_cast<uint8_t>(x.dst);
            else h.no_dest = true;
            if (x.op == isa::kKil) h.no_dest = true, h.dst = 0, h.mask = 0; // as nouveau: KIL writes nothing
            for (uint32_t k = 0; k < 3; ++k) {
                if (!need(x, k)) continue;
                h.s[k] = hw_src(x.s[k]);
                if (x.s[k].file == File::kInput) h.input = static_cast<uint8_t>(x.s[k].index);
            }
            h.end = i == last && !tail;
            isa::encode(h, nv40, wd);
            if (x.slot_used) {
                for (uint32_t c = 0; c < 4; ++c) {
                    const Val& v = x.slot[c];
                    if (!(x.slot_used >> c & 1)) {
                        wd[4 + c] = 0;
                    } else if (!v.uniform) {
                        wd[4 + c] = v.bits;
                    } else {
                        wd[4 + c] = 0;
                        Patch p;
                        p.word = at[i] * 4 + 4 + c, p.buf = v.buf, p.index = v.bits, p.comp = v.comp, p.conv = v.conv;
                        if (!out.patches.push(p)) return *why = "out of memory", false;
                    }
                }
            }
            break;
        }
        case Kind::kIf: case Kind::kLoop:
            st.push(i);
            break;
        case Kind::kBrk:
            h.op = isa::kBrk, h.no_dest = true, h.cond = x.cond, h.cc_swz = x.cc_swz;
            isa::encode(h, nv40, wd);
            break;
        case Kind::kElse:
            out.words[size_t(at[st.back()]) * 4 + 2] = isa::kBranchFlag | at[i] * 4; // else part
            break;
        case Kind::kEndIf: case Kind::kEndLoop: {
            const uint32_t o = st.back();
            st.pop();
            const Inst& b = code.insts[o];
            uint32_t* bw = &out.words[size_t(at[o]) * 4];
            const uint32_t else_w = bw[2] ? bw[2] & ~isa::kBranchFlag : at[i] * 4;
            isa::Insn f;
            f.no_dest = true, f.precision = 1; // FP16 as nouveau nv40_fp_if / nv40_fp_rep
            if (b.kind == Kind::kIf) {
                f.op = isa::kIfe, f.cond = b.cond, f.cc_swz = b.cc_swz, f.w2 = else_w, f.w3 = at[i] * 4;
            } else {
                f.op = isa::kRep, f.w2 = isa::rep_w2(kRepCount), f.w3 = at[i] * 4;
            }
            isa::encode(f, nv40, bw);
            break;
        }
        }
    }
    if (tail) out.words[size_t(slot) * 4] = 1; // NOP with END, also the target of flow ending there
    const uint32_t r = regs < 2 ? 2 : regs;
    out.control = (out.kills ? 0x80u : 0) | (out.depth ? 0xeu : 0);
    out.control |= nv40 ? r << 24 : (r - 1) / 2;
    if (nv40 && key.fp32_out) out.control |= 0x40; // libgcm CELL_GCM_SHADER_CONTROL_32_BITS_EXPORTS (mesa 6a4762ba93c)
    return true;
}

} // namespace

bool compile(const ir::Module& fs, const Target& t, const Key& k, Program& out, const char** why) {
    *why = nullptr;
    out = Program{};
    if (fs.stage != ir::Stage::kFragment) return *why = "not a fragment shader", false;
    Front f(fs);
    if (!f.run()) return *why = f.why, false;
    Code code;
    Isel sel(fs, f, code, out, t, k);
    if (!sel.run()) return *why = sel.why ? sel.why : "out of memory", false;
    fold_moves(code);
    fold_tests(code);
    uint32_t reserved = 0;
    for (uint8_t n = 0; n < t.targets; ++n)
        if (out.colors >> n & 1) reserved |= 1u << (kColorHalf[n] / 2);
    if (out.depth) reserved |= 2;
    uint32_t regs = 0;
    if (!allocate(code, t.temps, reserved, regs, why)) return false;
    for (uint32_t r = 0; r < 32; ++r)
        if ((reserved >> r & 1) && r + 1 > regs) regs = r + 1;
    return emit(code, t, k, regs, out, why);
}

} // namespace fb::nv::fp
