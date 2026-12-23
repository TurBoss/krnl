// Host test of the SM35 re-encoder: GK104 words of all sm20 / sm30 forms against their GK110 words with envydis
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Usage: sm35_enc_test [-e envydis] [-d dir] [-v]; see run_sm35_enc.sh

#include "drivers/nv-fermi/sm20.h"
#include "drivers/nv-kepler/cg/sm30.h"
#include "drivers/nv-kepler/cg/sm35.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

using namespace fb::nvf;
namespace kc = fb::kep::cg;

static int g_fail = 0;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                         \
            std::printf(__VA_ARGS__);                                                                                  \
            std::printf("\n");                                                                                         \
        }                                                                                                              \
    } while (0)

constexpr Insn bit(unsigned b) { return Insn{1} << b; }
constexpr Insn bits(unsigned lo, unsigned n) { return ((Insn{1} << n) - 1) << lo; }

// --- hand-checked words: the comments give the envydis -m gk110 text at address 0 ---
static_assert(kc::sched_sm35({0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26}) == 0x089894908c888480ull); // sched 0x20 .. 0x26
static_assert(kc::sched_sm30({0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26}) == 0x2262524232221207ull); // same bytes, GK104

static void goldens() {
    const Insn tex2d = texop(TexOp::kTex, Reg{0}, Reg{2}, RZ, 0, 0, 0xf, TexHwDim::k2d, false, TexLod::kAuto);
    const struct {
        Insn w, want;
    } g[] = {
        {nop(), 0x85800000001c3c02ull},                                        // nop
        {nop_sync(), 0x85800000005c3c02ull},                                   // join nop
        {exit(), 0x18000000001c003cull},                                       // exit
        {bra(-8), 0x12007ffffc1c003cull},                                      // bra 0x0
        {ssy(0x40), 0x14800000201c0000ull},                                    // joinat 0x48 [unknown: 001c0000 00000000]
        {fadd(Reg{1}, Reg{2}, Reg{3}), 0xe2c00000019c0806ull},                 // add rn f32 $r1 $r2 $r3
        {fadd(Reg{1}, Reg{2}, fimm(1.0f), Mod::kNegB), 0xcac001fc001c0805ull}, // add rn f32 $r1 $r2 0xbf800000
        {mov(Reg{5}, IImm{0x12345678u}), 0x74091a2b3c1fc016ull},               // mov b32 $r5 0x12345678
        {fmul(Reg{0}, Reg{62}, CBuf{3, 0x104}), 0x63400060209cf802ull},       // mul rn f32 $r0 $r62 c3[0x104]
        {ffma(Reg{0}, Reg{1}, Reg{2}, CBuf{1, 0x10}), 0x8c000820021c0402ull},  // fma rn f32 $r0 $r1 $r2 c1[0x10]
        {fsetp(Pred{1}, Cmp::kLt, Reg{1}, Reg{2}), 0xdd881c00011c043eull},     // set $p1 0x1 lt f32 $r1 $r2
        {shl(Reg{4}, Reg{4}, IImm{2}), 0xc2400400011c1011ull},                 // shl b32 $r4 $r4 wrap 0x2
        {ldg(Reg{2}, Reg{4}, 0x10, true), 0xc4800000081c1008ull},              // ld b32 $r2 ca g[$r4d+0x10]
        {kc::texbar(1), 0x77000000009c003eull},                                // texbar 0x1 [unknown: 0000003c 00000000]
        // tex p lauto all dfp $r0:$r1:$r2:$r3 t2d c[0x120] xy__ $r2:$r3 0x0
        {kc::tex_handle(tex2d, 0x48), 0x602400be7f9c0801ull},
        // tld4 g (component 2) of handle 0x10, no envydis entry: Mesa emitTEX OP_TXG gives 700840be 021c0801
        {kc::tex_handle(texop(TexOp::kTld4, Reg{0}, Reg{2}, Reg{4}, 0, 0, 0xf, TexHwDim::k2d, false, TexLod::kAuto, false, 2),
                        0x10),
         0x700840be021c0801ull},
    };
    for (const auto& x : g)
        CHECK(kc::sm35_encode(x.w) == x.want, "golden %016llx: %016llx, want %016llx", (unsigned long long)x.w,
              (unsigned long long)kc::sm35_encode(x.w), (unsigned long long)x.want);
}

// --- cases ---
struct Case {
    std::string name; // form, then ':' details; the form selects the normalisation
    Insn w;           // GK104 word as the compiler emits it
    Insn ref;         // GK104 word whose envydis text the GK110 one has to match (w with b modifiers folded)
    Insn b110;        // GK110 bits envydis does not decode, documented per form
    bool envy;        // envydis has a GK110 entry for the form
    Insn b104;        // GK104 bits envydis does not decode
};
static std::vector<Case> g_cases;
static unsigned g_seq = 0;

// Guard predicates cycled over the cases of forms that take one
static Insn pred(Insn w) {
    static const Pred ps[] = {PT, P0, Pred{3, true}, Pred{6}, PT, Pred{7, true}};
    return with_pred(w, ps[g_seq++ % (sizeof ps / sizeof ps[0])]);
}

static void add(const std::string& n, Insn w, Insn ref = 0, Insn b110 = 0, bool envy = true, Insn b104 = 0) {
    if (w == kBadInsn) return;
    g_cases.push_back({n, w, ref ? ref : w, b110, envy, b104});
}
static void addp(const std::string& n, Insn w, Insn ref = 0, Insn b110 = 0, Insn b104 = 0) {
    if (w == kBadInsn) return;
    const Insn p = pred(w);
    add(n, p, ref ? (ref & ~bits(10, 4)) | (p & bits(10, 4)) : 0, b110, true, b104);
}

static const Reg kRegs[] = {Reg{0}, Reg{1}, Reg{17}, Reg{62}, RZ};
static const Src kRegB[] = {Reg{3}, RZ, Reg{62}};
static const CBuf kCb[] = {{0, 0}, {3, 0x104}, {15, 0xfffc}, {1, 0x7ffc}};
static const uint32_t kF20[] = {0x3f800000u, 0xc0200000u, 0x3f000000u, 0x7f800000u, 0x80000000u, 0x00000000u};
static const uint32_t kF32[] = {0x3f8ccccdu, 0x3f800001u, 0xbf800001u};
static const uint32_t kI20[] = {0u, 1u, 0x7ffffu, 0xfff80000u, 0xffffffffu, 0x12345u};
static const uint32_t kI32[] = {0x80000u, 0x12345678u, 0xfff7ffffu, 0x80000000u};

static std::string hex(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "%x", v);
    return b;
}

// b sources of the two-source forms: registers, c[], 20-bit and 32-bit immediates
template <class F> static void each_b(bool fl, bool i32, F fn) {
    for (const Src& b : kRegB) fn(b, "r");
    for (const CBuf& c : kCb) fn(Src(c), "c");
    if (fl) {
        for (uint32_t v : kF20) fn(Src(FImm{v}), "i");
        if (i32)
            for (uint32_t v : kF32) fn(Src(FImm{v}), "l");
    } else {
        for (uint32_t v : kI20) fn(Src(IImm{v}), "i");
        if (i32)
            for (uint32_t v : kI32) fn(Src(IImm{v}), "l");
    }
}

static uint32_t fold_sign(uint32_t v, bool neg, bool abs) { return (abs ? v & 0x7fffffffu : v) ^ (neg ? 0x80000000u : 0); }

static Mod mod_of(unsigned m) {
    static const Mod all[] = {Mod::kSat, Mod::kNegA, Mod::kNegB, Mod::kAbsA, Mod::kAbsB, Mod::kFtz, Mod::kDnz};
    Mod r = Mod::kNone;
    for (unsigned i = 0; i < 7; ++i)
        if (m & (1u << i)) r = r | all[i];
    return r;
}
static Mod drop(Mod m, Mod x) { return Mod(uint8_t(m) & ~uint8_t(x)); }

static void float_cases() {
    unsigned k = 0;
    const Reg ds[] = {Reg{0}, Reg{17}, Reg{62}};
    for (unsigned mi = 0; mi < 128; ++mi) {
        const Mod m = mod_of(mi);
        const Reg d = ds[mi % 3], a = kRegs[mi % 5];
        each_b(true, true, [&](const Src& b, const char* bk) {
            const bool imm20 = *bk == 'i';
            const std::string sfx = std::string(bk) + ":" + hex(mi) + ":" + std::to_string(k++);
            // fadd: b negation / abs folded into a 20-bit immediate
            Insn ref = imm20 ? fadd(d, a, FImm{fold_sign(b.v, has(m, Mod::kNegB), has(m, Mod::kAbsB))},
                                    drop(m, Mod::kNegB | Mod::kAbsB))
                             : 0;
            if (!has(m, Mod::kDnz)) addp("fadd:" + sfx, fadd(d, a, b, m), ref);
            const bool neg = has(m, Mod::kNegA) ^ has(m, Mod::kNegB);
            ref = imm20 ? fmul(d, a, FImm{fold_sign(b.v, neg, false)}, drop(m, Mod::kNegA | Mod::kNegB)) : 0;
            addp("fmul:" + sfx, fmul(d, a, b, m), ref);
            if (has(m, Mod::kSat) || has(m, Mod::kDnz)) return;
            for (bool mx : {false, true}) {
                ref = imm20 ? fmnmx(d, a, FImm{fold_sign(b.v, has(m, Mod::kNegB), has(m, Mod::kAbsB))}, mx,
                                    drop(m, Mod::kNegB | Mod::kAbsB))
                            : 0;
                addp("fmnmx:" + sfx, fmnmx(d, a, b, mx, m), ref);
            }
            static const Cmp cmps[] = {Cmp::kLt, Cmp::kEq, Cmp::kGe, Cmp::kNeu, Cmp::kGtu, Cmp::kT, Cmp::kF, Cmp::kLeu};
            const Cmp cc = cmps[k % 8];
            const Pred pd{uint8_t(k % 8)};
            ref = imm20 ? fsetp(pd, cc, a, FImm{fold_sign(b.v, has(m, Mod::kNegB), has(m, Mod::kAbsB))},
                                drop(m, Mod::kNegB | Mod::kAbsB))
                        : 0;
            addp("fsetp:" + sfx, fsetp(pd, cc, a, b, m), ref);
        });
    }
    // ffma: b register / c[] / immediate, c register / c[]
    for (unsigned mi = 0; mi < 128; ++mi) {
        const Mod m = mod_of(mi);
        if (has(m, Mod::kAbsA) || has(m, Mod::kAbsB) || has(m, Mod::kDnz)) continue;
        const Reg d = kRegs[mi % 5], a = kRegs[(mi + 2) % 5];
        const Src cs[] = {Reg{5}, RZ, CBuf{2, 0x40}, CBuf{0, 0xfffc}};
        each_b(true, false, [&](const Src& b, const char* bk) {
            for (const Src& c : cs) addp(std::string("ffma:") + bk + ":" + hex(mi), ffma(d, a, b, c, m));
        });
    }
    // fadd / fmul 32-bit immediates
    for (unsigned mi = 0; mi < 128; ++mi)
        for (uint32_t v : kF32) {
            const Mod m = mod_of(mi);
            addp("fadd32:" + hex(mi), fadd(kRegs[mi % 5], kRegs[(mi + 1) % 5], FImm{v}, m));
            addp("fmul32:" + hex(mi), fmul(kRegs[mi % 5], kRegs[(mi + 3) % 5], FImm{v}, m));
        }
    for (Reg d : kRegs)
        for (Reg a : kRegs)
            for (unsigned op = 0; op < 6; ++op)
                for (Mod m : {Mod::kNone, Mod::kSat}) addp("mufu:" + std::to_string(op), mufu(Mufu(op), d, a, m));
    for (unsigned mi = 0; mi < 4; ++mi) {
        const Mod m = mod_of(mi & 1 ? 0x08 : 0) | (mi & 2 ? Mod::kNegA : Mod::kNone);
        for (const Src& s : {Src(Reg{4}), Src(RZ), Src(CBuf{2, 0x80})})
            for (bool ex2 : {false, true}) addp("rro", rro(Reg{(uint8_t)(mi * 7)}, s, ex2, m));
    }
    // ipa: modes, w, centroid, sat; benign: sat 50 and the sample mode 51..52 (not in envydis tabm interp)
    const Insn ipa_benign = bits(50, 3);
    for (uint16_t addr : {0x7c, 0x80, 0x84, 0x3fc})
        for (Reg d : kRegs) {
            addp("ipa:lin", ipa(d, addr, Ipa::kLinear), 0, ipa_benign);
            addp("ipa:flat", ipa(d, addr, Ipa::kFlat, RZ, Mod::kSat), 0, ipa_benign);
            addp("ipa:persp", ipa(d, addr, Ipa::kPerspective, Reg{5}), 0, ipa_benign);
            addp("ipa:cent", ipa(d, addr, Ipa::kPerspective, Reg{62}, true), 0, ipa_benign);
            addp("ipa:centl", ipa(d, addr, Ipa::kLinear, RZ, true), 0, ipa_benign);
        }
    for (uint8_t lane = 0; lane < 6; ++lane)
        for (uint8_t q : {kQopDdx, kQopDdy, uint8_t(0), uint8_t(0x5a), uint8_t(0xff)})
            addp("quadop", quadop(kRegs[lane % 5], kRegs[(lane + 1) % 5], kRegs[(lane + 3) % 5], q, lane));
}

static void int_cases() {
    unsigned k = 0;
    for (unsigned v = 0; v < 16; ++v) {
        const Reg d = kRegs[v % 5], a = kRegs[(v + 1) % 5];
        const bool f0 = v & 1, f1 = v & 2, f2 = v & 4;
        each_b(false, true, [&](const Src& b, const char* bk) {
            const std::string sfx = std::string(bk) + ":" + hex(v) + ":" + std::to_string(k++);
            const bool i20 = *bk == 'i';
            // iadd .x in the immediate form: bit 46 (Mesa emitUADD, envydis tabi has no carry in)
            addp("iadd:" + sfx, iadd(d, a, b, f0, f1));
            addp("iadd_cc:" + sfx, iadd_cc(d, a, b));
            addp("iadd_x:" + sfx, iadd_x(d, a, b), 0, i20 ? bit(46) : 0);
            addp("imul:" + sfx, imul(d, a, b, f0, f1));
            for (LogicOp op : {LogicOp::kAnd, LogicOp::kOr, LogicOp::kXor, LogicOp::kPassB}) {
                // not b folded into the immediate; not a at 42 (Mesa / NAK), envydis tabi reads 58 / 59 instead
                const Insn ref = i20 ? lop(d, op, a, IImm{f2 ? ~b.v : b.v}, f0, false) : 0;
                addp("lop:" + sfx, lop(d, op, a, b, f0, f2), ref, i20 ? bit(42) : 0);
            }
            addp("imnmx:" + sfx, imnmx(d, a, b, f0, f1));
            addp("selp:" + sfx, selp(d, a, b, Pred{uint8_t(v % 8), f2}));
            static const Cmp cmps[] = {Cmp::kF, Cmp::kLt, Cmp::kEq, Cmp::kLe, Cmp::kGt, Cmp::kNe, Cmp::kGe, Cmp(7)};
            // "and not pt" (always false): both envydis noop setlop patterns skip the not bit
            const Pred pp{uint8_t((v + 3) % 8), f2};
            const bool notpt = pp.n == 7 && pp.neg;
            addp("isetp:" + sfx, isetp(Pred{uint8_t(v % 8)}, cmps[k % 8], a, b, f0, pp), 0, notpt ? bit(45) : 0, notpt ? bit(52) : 0);
        });
        for (const Src& b : {Src(Reg{9}), Src(RZ), Src(CBuf{4, 0x20}), Src(IImm{0}), Src(IImm{5}), Src(IImm{31}), Src(IImm{63})}) {
            addp("shl", shl(d, a, b, f0));
            addp("shr", shr(d, a, b, f1, f0));
        }
    }
}

static void move_cases() {
    unsigned k = 0;
    for (Reg d : kRegs) {
        for (uint8_t lanes : {uint8_t(0xf), uint8_t(1), uint8_t(0xa), uint8_t(0)}) {
            for (const Src& s : {Src(Reg{8}), Src(RZ), Src(CBuf{0, 0x10}), Src(CBuf{14, 0xfff0})}) addp("mov", mov(d, s, lanes));
            for (uint32_t v : kI32) addp("mov32", mov(d, IImm{v}, lanes));
            addp("mov32f", mov(d, FImm{0x3f800000u}, lanes));
        }
        for (SReg s : {SReg::kLaneId, SReg::kInvocationId, SReg::kTidX, SReg::kTidY, SReg::kTidZ, SReg::kCtaIdX,
                       SReg::kCtaIdZ, SReg::kNtidX, SReg::kNctaIdY})
            addp("s2r", s2r(d, s));
        const Src cs[] = {Reg{3}, RZ, CBuf{1, 0x8}};
        for (const Src& s : cs) {
            for (Rnd r : {Rnd::kN, Rnd::kM, Rnd::kP, Rnd::kZ}) {
                for (unsigned mi = 0; mi < 16; ++mi) {
                    const Mod m = (mi & 1 ? Mod::kSat : Mod::kNone) | (mi & 2 ? Mod::kNegA : Mod::kNone) |
                                  (mi & 4 ? Mod::kAbsA : Mod::kNone) | (mi & 8 ? Mod::kFtz : Mod::kNone);
                    // f32 to f32 rounding without integer rounding: Mesa emitCVT writes it, neither envydis decodes it
                    addp("f2f", f2f(d, s, r, mi & 1, m), 0, mi & 1 ? 0 : bits(42, 2), mi & 1 ? 0 : bits(49, 2));
                    // f2i sat at 53: Mesa emitCVT; envydis tabcvtf2i lacks it
                    addp("f2i", f2i(d, s, k++ & 1, r, m, mi & 2 ? 2 : 4), 0, bit(53), bit(5));
                }
                addp("i2f", i2f(d, s, true, r));
                addp("i2f", i2f(d, s, false, r));
            }
            for (unsigned mi = 0; mi < 8; ++mi) addp("i2i", i2i(d, s, mi & 1, mi & 2, mi & 4));
        }
        for (uint32_t v : kF20) {
            addp("f2f:i", f2f(d, FImm{v}, Rnd::kN, false));
            addp("f2f:ii", f2f(d, FImm{v}, Rnd::kZ, true, Mod::kNegA));
            addp("f2i:i", f2i(d, FImm{v}, true, Rnd::kZ));
        }
        for (uint32_t v : kI20) {
            addp("i2f:i", i2f(d, IImm{v}, true));
            addp("i2i:i", i2i(d, IImm{v}, true, false, false));
        }
        for (Reg s : kRegs) {
            addp("f2f_from_half", f2f_from_half(d, s));
            addp("f2f_to_half", f2f_to_half(d, s, Rnd::kZ));
        }
    }
    add("bar_sync", bar_sync());
    add("bar_sync:p", with_pred(bar_sync(), P0));
}

static void mem_cases() {
    unsigned k = 0;
    for (Reg d : kRegs)
        for (Reg a : kRegs) {
            for (uint32_t off : {0u, 4u, 0x7ffffcu, 0x800000u, 0xfffffcu}) {
                addp("ldl", ldl(d, a, off));
                addp("stl", stl(a, off, d));
                addp("lds", lds(d, a, off));
                addp("sts", sts(a, off, d));
                const Pred pd{uint8_t(k++ % 8)};
                addp("ld_lock", kc::ld_lock(d, pd, a, off));
                addp("st_unlock", kc::st_unlock(pd, a, off, d));
            }
            for (uint32_t off : {0u, 0x10u, 0x7fffffffu, 0x80000000u, 0xfffffff0u})
                for (bool wide : {false, true})
                    for (MemType t : {MemType::kU8, MemType::kS16, MemType::kB32, MemType::kB64, MemType::kB128}) {
                        addp("ldg", ldg(d, a, off, wide, t));
                        addp("stg", stg(a, off, d, wide, t));
                    }
            for (uint16_t off : {0, 4, 0x7ffc, 0x8000, 0xfffc})
                for (uint8_t bank : {0, 1, 15}) addp("ldc", ldc(d, a, bank, off));
            for (int32_t off : {0, 4, -4, 0x7fffc, -0x80000, 0x12344})
                for (bool wide : {false, true})
                    for (unsigned op = 0; op < 9; ++op)
                        for (bool sgn : {false, true}) addp("atomg", atomg(AtomHw(op), d, a, off, Reg{6}, wide, sgn));
            for (Reg data : {Reg{0}, Reg{4}, Reg{61}})
                addp("atomg:cas", atomg(AtomHw::kCas, d, a, 0x100, data, true, false, data + 1));
        }
    for (uint8_t s = 0; s < 3; ++s) add("membar", membar(s));
}

static void attr_cases() {
    for (Reg d : kRegs) {
        for (uint16_t addr : {0x70, 0x80, 0x84, 0x3f0})
            for (unsigned c = 1; c <= 4; ++c) {
                addp("ald", ald(d, addr, c));
                addp("ald:vtx", ald(d, addr, c, Reg{7}));
                addp("ast", ast(addr, d, c));
                addp("ast:out", ast(addr, d, c, Reg{9}));
            }
        for (uint16_t v : {0, 1, 5, 0x7f}) addp("pfetch", pfetch(d, Reg{3}, v));
        addp("pfetch:rz", pfetch(d, RZ, 2));
        for (uint8_t st = 0; st < 4; ++st) {
            addp("gs_out", gs_out(d, Reg{2}, true, false, st));
            addp("gs_out", gs_out(d, RZ, false, true, st));
            addp("gs_out", gs_out(d, Reg{62}, true, true, st));
        }
    }
}

// Texture ops get their handle (sm30 tex_handle); envydis decodes it only at 47 in tex, the other forms compare
// with handle 0 and the handle position is checked on the words
static void tex_cases() {
    const TexHwDim dims[] = {TexHwDim::k1d, TexHwDim::k1dArray, TexHwDim::k2d, TexHwDim::k2dArray, TexHwDim::k3d,
                             TexHwDim::kCube, TexHwDim::kCubeArray};
    unsigned k = 0;
    for (TexHwDim dim : dims)
        for (uint8_t mask : {uint8_t(0xf), uint8_t(1), uint8_t(0xa), uint8_t(7)}) {
            const Reg d = kRegs[k % 5], s0 = kRegs[(k + 1) % 5], s1 = kRegs[(k + 2) % 5];
            const uint8_t h = uint8_t(k++ % 0x80);
            for (TexLod lod : {TexLod::kAuto, TexLod::kZero, TexLod::kBias, TexLod::kLod})
                for (unsigned f = 0; f < 8; ++f) {
                    const Insn t = texop(TexOp::kTex, d, s0, s1, 0, 0, mask, dim, f & 1, lod, f & 2);
                    // shadow 42: Mesa emitTEX / NAK OpTex z_cmpr, envydis tabi tex does not decode it
                    addp("tex", kc::tex_handle(f & 4 ? tex_offsets(t) : t, h), 0, bit(42));
                }
            for (unsigned f = 0; f < 8; ++f) {
                const Insn t = texop(TexOp::kTld, d, s0, s1, 0, 0, mask, dim, false, f & 1 ? TexLod::kLod : TexLod::kZero);
                Insn w = f & 2 ? tex_offsets(t) : t;
                add("tld", kc::tex_handle(f & 4 ? tex_ms(w) : w, 0));
            }
            for (uint8_t g = 0; g < 4; ++g)
                for (unsigned f = 0; f < 4; ++f) {
                    const Insn t = texop(TexOp::kTld4, d, s0, s1, 0, 0, mask, dim, f & 1, TexLod::kAuto, false, g);
                    add("tld4", kc::tex_handle(f & 2 ? tex_offsets(t) : t, 0), 0, 0, false);
                }
            add("tmml", kc::tex_handle(texop(TexOp::kTmml, d, s0, s1, 0, 0, mask, dim, false, TexLod::kAuto), 0), 0, 0, false);
            for (bool offs : {false, true}) {
                if (uint8_t(dim) > uint8_t(TexHwDim::k2dArray)) break;
                const Insn t = texop(TexOp::kTxd, d, s0, s1, 0, 0, mask, dim, false, TexLod::kAuto);
                // offsets at 54 (Mesa emitTEX, NAK OpTxd) lie in the envydis texgrad opcode mask
                add("txd", kc::tex_handle(offs ? tex_offsets(t) : t, 0), 0, 0, !offs);
            }
            add("txq", kc::tex_handle(txq(d, s0, 0, 0, mask), 0));
        }
    add("tex:legacy", kc::tex_handle(tex(Reg{4}, Reg{0}, 0, 0, 0xf, TexDim::k2d), 0x11));
    for (uint8_t n : {0, 1, 7, 62, 63}) add("texbar", kc::texbar(n), 0, bits(2, 5)); // cc 2..6 as Mesa emitTEXBAR
}

static void flow_cases() {
    for (int32_t rel : {-8, 0, 8, 0x40, -0x48, 0x7ffff8, -0x800000}) {
        addp("bra", bra(rel));
        // joinat / prebrk / precont have no predicate in envydis tabc: the guard pt reads as undecoded
        add("ssy", ssy(rel), 0, bits(18, 4));
        add("pbk", pbk(rel), 0, bits(18, 4));
        add("pcnt", pcnt(rel), 0, bits(18, 4));
    }
    for (unsigned i = 0; i < 6; ++i) {
        addp("exit", exit());
        addp("kil", kil());
        addp("brk", brk());
        addp("cont", cont());
    }
    add("kil:p", kil(Pred{2, true}));
    add("quadon", quadon(), 0, bits(18, 4));
    add("quadpop", quadpop(), 0, bits(18, 4));
    add("nop", nop());
    add("nop_sync", nop_sync());
    addp("nop", nop());
}

// --- envydis ---
static std::vector<std::string> disasm(const std::string& envydis, const std::string& file, bool gk110) {
    const std::string cmd = envydis + (gk110 ? " -m gk110" : " -m gf100 -V gk104") + " -i -n " + file;
    std::vector<std::string> lines;
    FILE* f = popen(cmd.c_str(), "r");
    if (!f) return lines;
    char buf[1024];
    while (std::fgets(buf, sizeof buf, f)) {
        std::string l = buf;
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        if (!l.empty()) lines.push_back(l);
    }
    pclose(f);
    return lines;
}

static bool write_words(const std::string& path, const std::vector<Insn>& w) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    for (Insn x : w) { // little-endian file whatever the host order
        uint8_t b[8];
        for (unsigned i = 0; i < 8; ++i) b[i] = uint8_t(x >> 8 * i);
        std::fwrite(b, 1, 8, f);
    }
    return std::fclose(f) == 0;
}

// Text after "address: lo hi"
static std::string text(const std::string& line) {
    size_t at = line.find(':');
    if (at == std::string::npos) return line;
    ++at;
    for (int k = 0; k < 2; ++k) {
        while (at < line.size() && line[at] == ' ') ++at;
        while (at < line.size() && line[at] != ' ') ++at;
    }
    std::string t = line.substr(at);
    while (!t.empty() && t.back() == ' ') t.pop_back();
    while (!t.empty() && t.front() == ' ') t.erase(0, 1);
    return t;
}

static std::vector<std::string> tokens(const std::string& t) {
    std::vector<std::string> v;
    size_t i = 0;
    while (i < t.size()) {
        while (i < t.size() && t[i] == ' ') ++i;
        size_t j = i;
        while (j < t.size() && t[j] != ' ') ++j;
        if (j > i) v.push_back(t.substr(i, j - i));
        i = j;
    }
    return v;
}
static std::string join(const std::vector<std::string>& v) {
    std::string s;
    for (const std::string& x : v) s += (s.empty() ? "" : " ") + x;
    return s;
}

// Removes "[unknown: lo hi]" and returns its value (0: none); more than one is reported as ~0
static Insn take_unknown(std::string& t) {
    const size_t u = t.find("[unknown: ");
    if (u == std::string::npos) return 0;
    const size_t e = t.find(']', u);
    if (e == std::string::npos) return ~Insn{0};
    unsigned lo = 0, hi = 0;
    if (std::sscanf(t.c_str() + u, "[unknown: %x %x]", &lo, &hi) != 2) return ~Insn{0};
    t.erase(u, e + 1 - u);
    if (t.find("[unknown") != std::string::npos) return ~Insn{0};
    return Insn{hi} << 32 | lo;
}


// --- normalisation of the envydis text: gf100 -V gk104 and gk110 print some fields differently ---
using Toks = std::vector<std::string>;

static bool starts(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
static bool in(const std::string& s, std::initializer_list<const char*> l) {
    for (const char* x : l)
        if (s == x) return true;
    return false;
}
static int find(const Toks& t, std::initializer_list<const char*> l) {
    for (size_t i = 0; i < t.size(); ++i)
        if (in(t[i], l)) return int(i);
    return -1;
}
static int find_prefix(const Toks& t, const char* p) {
    for (size_t i = 0; i < t.size(); ++i)
        if (starts(t[i], p)) return int(i);
    return -1;
}
static unsigned erase_all(Toks& t, std::initializer_list<const char*> l) {
    unsigned n = 0;
    for (size_t i = 0; i < t.size();)
        if (in(t[i], l)) t.erase(t.begin() + long(i)), ++n;
        else ++i;
    return n;
}
// Moves the tokens in l to the end, in their order (operand modifier and cache placement differ)
static void to_end(Toks& t, std::initializer_list<const char*> l) {
    Toks rest, moved;
    for (const std::string& x : t) (in(x, l) ? moved : rest).push_back(x);
    rest.insert(rest.end(), moved.begin(), moved.end());
    t = rest;
}

// Memory operand: RZ base ($r63 / $r63d on gk104) dropped, gk110 64-bit wrapped negative offsets as -0x..
static std::string mem_operand(const std::string& t) {
    const size_t lb = t.find('[');
    if (lb == std::string::npos || t.back() != ']') return t;
    std::string v = t.substr(lb + 1, t.size() - lb - 2);
    for (const std::string rz : {"$r63d", "$r63"}) {
        if (v == rz) v = "0x0";
        else if (starts(v, rz + "+")) v = v.substr(rz.size() + 1);
        else if (starts(v, rz + "-")) v = v.substr(rz.size());
        else continue;
        break;
    }
    if (starts(v, "0x") && v.size() == 18 && v[2] >= '8') {
        char b[24];
        std::snprintf(b, sizeof b, "-0x%llx", (unsigned long long)(0 - std::strtoull(v.c_str() + 2, nullptr, 16)));
        v = b;
    }
    return t.substr(0, lb + 1) + v + "]";
}

// gf100 register syntax to gk110's: register tuples $rN:$rN+1.. as $rNd / t / q (a[] ld / st only), RZ tuples
// ($r63d, a[] $r63) as 0x0 and $r255q (gk110 dstq_r has no RZ name), RZ based vectors from $r255 on
static std::string gk104_regs(std::string t, bool tuple) {
    if ((!starts(t, "$r") && !starts(t, "#")) || t.find('[') != std::string::npos) return t;
    Toks el; // vector elements: $rN or # (not written)
    for (size_t i = 0, j; i <= t.size(); i = j + 1) {
        j = t.find(':', i);
        if (j == std::string::npos) j = t.size();
        el.push_back(t.substr(i, j - i));
    }
    if (el.size() == 1) {
        if (t == "$r63d" || t == "$r63t" || (tuple && t == "$r63")) return "0x0";
        return t == "$r63q" ? "$r255q" : t;
    }
    auto num = [](const std::string& x) { return starts(x, "$r") ? int(std::strtol(x.c_str() + 2, nullptr, 10)) : -1; };
    bool seq = el.size() <= 4;
    for (size_t k = 0; k < el.size(); ++k) seq = seq && num(el[k]) == num(el[0]) + int(k);
    if (tuple && seq) return gk104_regs("$r" + std::to_string(num(el[0])) + "?dtq"[el.size() - 1], tuple);
    size_t b = 0;
    while (b < el.size() && num(el[b]) < 0) ++b;
    if (b == el.size() || num(el[b]) != 63) return t;
    std::string v;
    for (const std::string& x : el) v += (v.empty() ? "" : ":") + (num(x) >= 63 ? "$r" + std::to_string(num(x) + 192) : x);
    return v;
}

static const char* const kDims[] = {"t1d", "a1d", "t2d", "a2d", "t3d", "tcube", "acube"};
static int find_dim(const Toks& t) {
    for (size_t i = 0; i < t.size(); ++i)
        for (const char* d : kDims)
            if (t[i] == d) return int(i);
    return -1;
}

// Both texts to one syntax; false when the rules find them inconsistent (ub: bits gk110 envydis did not decode)
static bool normalise(const Case& c, Toks& a, Toks& b, Insn ub) {
    const std::string form = c.name.substr(0, c.name.find(':'));
    const bool imm = starts(c.name, form + ":i");
    bool ok = true;
    for (Toks* t : {&a, &b}) {
        if (!t->empty() && (t->front() == "B" || t->front() == "C")) t->erase(t->begin()); // branch / call target marks
        erase_all(*t, {"b32"}); // printed by one side only in ld lock, st unlock, ld p[], selp, set, atom
        for (std::string& x : *t) x = mem_operand(x);
    }
    for (std::string& x : a) x = gk104_regs(x, form == "ald" || form == "ast");
    if (form == "ald" || form == "ast") {
        erase_all(a, {"unk39"}); // GK104 bit 57, known benign, not encoded on GK110
        // gk110 prints the a[] index register (SRC1) as its own operand, gk104 inside a[]; the forms use RZ
        const int i = find_prefix(b, "a[");
        const size_t s1 = size_t(i) + (form == "ald" ? 1 : 2);
        ok = i >= 0 && s1 < b.size() && b[s1] == "0x0";
        if (ok) b.erase(b.begin() + long(s1));
    }
    if (form == "ipa") {
        // gk110 interp: a[] SRC2 SRC1 SRC3, gk104: a[SRC1 + ...] SRC2 SRC3; sat and the sample mode are undecoded
        const int i = find_prefix(b, "a[");
        ok = i >= 0 && size_t(i) + 2 < b.size() && b[size_t(i) + 2] == "0x0";
        if (ok) b.erase(b.begin() + i + 2);
        ok = ok && erase_all(a, {"sat"}) == ((ub >> 50) & 1) && erase_all(a, {"cent"}) == ((ub >> 51) & 1);
    }
    if (form == "isetp")
        for (std::string& x : a)
            if (x == "num") x = "true"; // integer condition 7 (always): gf100 prints the float name
    if (form == "f2f_from_half" && !a.empty() && a.back() == "0x0") a.pop_back(); // f16 half selector of gf100
    if (form == "f2f" || form == "f2i" || form == "i2f" || form == "i2i" || starts(form, "f2f_")) {
        to_end(a, {"neg", "abs"});
        to_end(b, {"neg", "abs"});
    }
    if (in(form, {"ldl", "lds", "stl", "sts", "ldg", "stg", "ld_lock", "st_unlock"})) {
        to_end(a, {"ca", "cg", "cs", "cv", "wb", "wt"});
        to_end(b, {"ca", "cg", "cs", "cv", "wb", "wt"});
    }
    if (form == "atomg") {
        erase_all(a, {"ld", "u32"});
        erase_all(b, {"ld", "u32"});
    }
    if (form == "bar_sync") {
        // gk104 bar.sync is "bar popc" with pt / RZ results (envydis gf100.c: sync is a special case of it)
        const int i = find(a, {"popc"});
        ok = i >= 0 && size_t(i) + 2 < a.size() && a[size_t(i) + 1] == "0x1" && a[size_t(i) + 2] == "0x0";
        if (ok) {
            a[size_t(i)] = "sync";
            a.erase(a.begin() + i + 1, a.begin() + i + 3);
        }
    }
    if (form == "iadd_x" && (ub >> 46 & 1)) {
        ok = !a.empty() && a.back() == "$c"; // carry in, undecoded in the gk110 immediate form
        if (ok) a.pop_back();
    }
    if (form == "lop" && imm) {
        // gk110 tabi lop reads not at 58 / 59: the immediate sign prints a "not"; not a is bit 42 (undecoded)
        for (size_t i = 0; i + 1 < b.size(); ++i)
            if (b[i] == "not" && starts(b[i + 1], "-")) b.erase(b.begin() + long(i));
        ok = erase_all(a, {"not"}) == ((ub >> 42) & 1) && erase_all(b, {"not"}) == 0;
    }
    if (in(form, {"tex", "tld", "tld4", "tmml", "txd", "txq"})) {
        // source vectors read differently (gk110 decodes 0x700 bit 60 as indirect): compare up to the target,
        // the sources are checked on the words; the tex handle prints as decimal $t (gk104) and c[4 handle] (gk110)
        if (form == "tex") {
            const int t = find_prefix(a, "$t"), h = find_prefix(b, "c[");
            ok = t >= 0 && h >= 0 &&
                 std::strtoul(a[size_t(t)].c_str() + 2, nullptr, 10) * 4 == std::strtoul(b[size_t(h)].c_str() + 2, nullptr, 16);
            ok = ok && erase_all(a, {"shadow"}) == ((ub >> 42) & 1);
        }
        if (form == "txq") {
            const int d = find_dim(b);
            if (d >= 0) b.erase(b.begin() + d);
            for (Toks* t : {&a, &b}) {
                const int q = find(*t, {"tdims"});
                if (q >= 0) t->resize(size_t(q) + 1);
            }
        } else
            for (Toks* t : {&a, &b}) {
                const int d = find_dim(*t);
                if (d >= 0) t->resize(size_t(d) + 1);
            }
    }
    return ok;
}

// envydis tabm checks shr (0x214, form bits ignored) before mul f32 long immediate: ftz (56) with a negative
// immediate (bit 31 at 54) reads as shr form 00, which no source defines; checked against the word without ftz
static bool shadowed_by_shr(const Case& c, Insn w110) {
    return starts(c.name, "fmul") && (w110 & 3) == 2 && (w110 >> 59) == 4 && ((w110 >> 52) & 0x3fc) == 0x214;
}

// --- texture words: GK110 layout written out from Mesa emitTEX / emitTXQ, independent of the encoder's tables ---
static uint32_t r8(Insn w, unsigned lo) {
    const uint32_t r = uint32_t(w >> lo & 63);
    return r == 63 ? 255 : r;
}
static Insn tex_expect(const std::string& form, Insn w, unsigned handle) {
    auto f = [&](unsigned lo, unsigned n) { return w >> lo & bits(0, n); };
    Insn x = f(10, 3) << 18 | f(13, 1) << 21 | Insn{r8(w, 14)} << 2 | Insn{r8(w, 20)} << 10 | f(7, 2) << 32 |
             f(46, 4) << 34;
    if (form == "txq") return x | 2 | Insn{0x754} << 52 | Insn{handle} << 41 | Insn{1} << 25;
    x |= Insn{r8(w, 26)} << 23 | f(51, 3) << 38;
    if (form == "tex")
        return x | 1 | Insn{0x600} << 52 | Insn{handle} << 47 | f(45, 1) << 41 | f(56, 1) << 42 | f(54, 1) << 43 |
               f(57, 2) << 44;
    if (form == "tld") return x | 2 | Insn{0x700} << 52 | Insn{handle} << 45 | f(54, 1) << 41 | f(55, 1) << 43 | f(57, 1) << 44;
    if (form == "tld4")
        return x | 1 | Insn{0x700} << 52 | Insn{handle} << 47 | f(56, 1) << 42 | f(54, 1) << 43 | f(5, 2) << 45;
    if (form == "tmml") return x | 2 | Insn{0x768} << 52 | Insn{handle} << 41;
    if (form == "txd") return x | 2 | Insn{0x760} << 52 | Insn{handle} << 41 | f(54, 1) << 54;
    return kBadInsn;
}

static void tex_words() {
    unsigned n = 0;
    for (const Case& c : g_cases) {
        const std::string form = c.name.substr(0, c.name.find(':'));
        if (!in(form, {"tex", "tld", "tld4", "tmml", "txd", "txq"})) continue;
        for (unsigned h : {0u, 1u, 0x27u, 0x55u, 0x7fu, 0x80u, 0xffu}) {
            const Insn w = kc::tex_handle(c.w, h);
            CHECK(kc::sm35_encode(w) == (h < 0x80 ? tex_expect(form, w, h) : kBadInsn), "%s handle %x: %016llx -> %016llx, want %016llx",
                  c.name.c_str(), h, (unsigned long long)w, (unsigned long long)kc::sm35_encode(w),
                  (unsigned long long)(h < 0x80 ? tex_expect(form, w, h) : kBadInsn));
            ++n;
        }
    }
    std::printf("texture words: %u checked\n", n);
}

// --- forms without an exact GK110 encoding, and words the compiler does not emit ---
static void bad_words() {
    const Insn t2d = texop(TexOp::kTex, Reg{0}, Reg{2}, Reg{4}, 0, 0, 0xf, TexHwDim::k2d, false, TexLod::kAuto);
    const struct {
        const char* why;
        Insn w;
    } bad[] = {
        {"suld_b (GF100 surface)", suld_b(Reg{0}, MemType::kB32, 1, SuDim::k2d, Reg{2})},
        {"sust_p (GF100 surface)", sust_p(Reg{0}, 0xf, 1, SuDim::k2d, Reg{2})},
        {"sulea (GF100 surface)", sulea(Reg{0}, MemType::kB32, 1, SuDim::k2d, Reg{2})},
        {"ldslk (GF100 shared lock)", ldslk(Reg{0}, P0, Reg{2}, 4)},
        {"stsul (GF100 shared unlock)", stsul(Reg{2}, 4, Reg{0})},
        {"rro immediate (no source)", rro(Reg{1}, FImm{0x3f800000u}, false)},
        {"shl immediate 64", shl(Reg{1}, Reg{2}, IImm{64})},
        {"shr immediate -1", shr(Reg{1}, Reg{2}, IImm{0xffffffffu}, true)},
        {"c[] offset not word aligned", fadd(Reg{1}, Reg{2}, CBuf{0, 2})},
        {"pfetch vertex 0x80 (8-bit signed)", pfetch(Reg{1}, Reg{2}, 0x80)},
        {"mov form B with an immediate", mov(Reg{1}, Reg{2}) | bits(46, 2)},
        {"cas new value r63 = RZ on GK104", atomg(AtomHw::kCas, Reg{0}, Reg{2}, 0, Reg{62}, true, false, RZ)},
        {"atom signed inc", atomg(AtomHw::kInc, Reg{0}, Reg{2}, 0, Reg{3}, true) | bit(9) | bit(59)},
        {"iadd a and b negated (addpo)", iadd(Reg{1}, Reg{2}, Reg{3}) | bit(8) | bit(9)},
        {"iadd sat", iadd(Reg{1}, Reg{2}, Reg{3}) | bit(5)},
        {"tld4 with lod", kc::tex_handle(texop(TexOp::kTld4, Reg{0}, Reg{2}, Reg{4}, 0, 0, 0xf, TexHwDim::k2d, false, TexLod::kLod), 1)},
        {"txd shadow", kc::tex_handle(texop(TexOp::kTxd, Reg{0}, Reg{2}, Reg{4}, 0, 0, 0xf, TexHwDim::k2d, true, TexLod::kAuto), 1)},
        {"txd 3d", kc::tex_handle(texop(TexOp::kTxd, Reg{0}, Reg{2}, Reg{4}, 0, 0, 0xf, TexHwDim::k3d, false, TexLod::kAuto), 1)},
        {"txd cube", kc::tex_handle(texop(TexOp::kTxd, Reg{0}, Reg{2}, Reg{4}, 0, 0, 0xf, TexHwDim::kCube, false, TexLod::kAuto), 1)},
        {"tmml shadow", kc::tex_handle(texop(TexOp::kTmml, Reg{0}, Reg{2}, Reg{4}, 0, 0, 3, TexHwDim::k2d, true, TexLod::kAuto), 1)},
        {"tmml offsets", kc::tex_handle(tex_offsets(texop(TexOp::kTmml, Reg{0}, Reg{2}, Reg{4}, 0, 0, 3, TexHwDim::k2d, false, TexLod::kAuto)), 1)},
        {"tmml dall", kc::tex_handle(texop(TexOp::kTmml, Reg{0}, Reg{2}, Reg{4}, 0, 0, 3, TexHwDim::k2d, false, TexLod::kAuto, true), 1)},
        {"tld dall", kc::tex_handle(texop(TexOp::kTld, Reg{0}, Reg{2}, Reg{4}, 0, 0, 0xf, TexHwDim::k2d, false, TexLod::kLod, true), 1)},
        {"tex without handle (sampler field)", texop(TexOp::kTex, Reg{0}, Reg{2}, Reg{4}, 3, 3, 0xf, TexHwDim::k2d, false, TexLod::kAuto)},
        {"tex live bit 9", kc::tex_handle(t2d, 1) | bit(9)},
        {"txq second source", kc::tex_handle(txq(Reg{0}, Reg{2}, 0, 0, 0xf), 1) & ~bits(26, 6)},
        {"ldg cache bits", ldg(Reg{0}, Reg{2}, 0, false) | bits(8, 2)},
        {"nop with bit 40", nop() | bit(40)},
        {"join on fadd", fadd(Reg{1}, Reg{2}, Reg{3}) | bit(4)},
        {"bar_sync other barrier", bar_sync() | bit(20)},
        {"unknown exec opcode", sm20::base(sm20::Unit::kExec, 0x12)},
        {"unknown unit 1", Insn{1} | Insn{7} << 10},
        {"kBadInsn", kBadInsn},
    };
    for (const auto& x : bad) CHECK(kc::sm35_encode(x.w) == kBadInsn, "%s: %016llx encoded as %016llx", x.why,
                                    (unsigned long long)x.w, (unsigned long long)kc::sm35_encode(x.w));
    std::printf("rejected forms: %zu checked\n", sizeof bad / sizeof bad[0]);
}

int main(int argc, char** argv) {
    std::string envydis = "/home/ai/src/krnl/tmp/envytools/build/envydis/envydis", dir = "tmp/sm35";
    bool verbose = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-e") && i + 1 < argc) envydis = argv[++i];
        else if (!std::strcmp(argv[i], "-d") && i + 1 < argc) dir = argv[++i];
        else if (!std::strcmp(argv[i], "-v")) verbose = true;
    }
    float_cases();
    int_cases();
    move_cases();
    mem_cases();
    attr_cases();
    tex_cases();
    flow_cases();
    goldens();
    tex_words();
    bad_words();

    std::vector<Insn> w104, w110;
    for (const Case& c : g_cases) {
        const Insn x = kc::sm35_encode(c.w);
        CHECK(x != kBadInsn, "%s: %016llx not encoded", c.name.c_str(), (unsigned long long)c.w);
        w104.push_back(c.ref);
        w110.push_back(x == kBadInsn ? 0 : x);
    }
    const std::string f104 = dir + "/gk104.bin", f110 = dir + "/gk110.bin";
    CHECK(write_words(f104, w104) && write_words(f110, w110), "cannot write %s", dir.c_str());
    const auto l104 = disasm(envydis, f104, false), l110 = disasm(envydis, f110, true);
    std::remove(f104.c_str());
    std::remove(f110.c_str());
    CHECK(l104.size() == g_cases.size() && l110.size() == g_cases.size(), "envydis: %zu / %zu lines for %zu words",
          l104.size(), l110.size(), g_cases.size());
    unsigned mism = 0, gaps = 0, benign = 0;
    for (size_t i = 0; i < g_cases.size() && i < l104.size() && i < l110.size(); ++i) {
        const Case& c = g_cases[i];
        std::string a = text(l104[i]), b = text(l110[i]);
        if (verbose) std::printf("%-12s %016llx %016llx\n  gk104: %s\n  gk110: %s\n", c.name.c_str(),
                                 (unsigned long long)c.w, (unsigned long long)w110[i], a.c_str(), b.c_str());
        bool ok;
        if (!c.envy || shadowed_by_shr(c, w110[i])) {
            // no gk110 envydis entry: the word is checked by tex_words / against the same word without ftz
            ok = !shadowed_by_shr(c, w110[i]) || w110[i] == (kc::sm35_encode(c.w & ~bit(6)) | bit(56));
            ++gaps;
        } else {
            const Insn ua = take_unknown(a), ub = take_unknown(b);
            Toks ta = tokens(a), tb = tokens(b);
            ok = ub == (w110[i] & c.b110) && ua == (c.ref & c.b104) && b.find("???") == std::string::npos &&
                 normalise(c, ta, tb, ub) && ta == tb;
            benign += ub || ua;
            if (!ok || verbose) std::printf("  norm: %s\n        %s\n", join(ta).c_str(), join(tb).c_str());
        }
        if (!ok) {
            ++mism;
            std::printf("MISMATCH %s %016llx -> %016llx\n  gk104: %s\n  gk110: %s\n", c.name.c_str(),
                        (unsigned long long)c.w, (unsigned long long)w110[i], text(l104[i]).c_str(), text(l110[i]).c_str());
        }
    }
    std::printf("envydis: %u with known benign undecoded bits, %u without a gk110 entry (word checks)\n", benign, gaps);
    std::printf("sm35_enc_test: %zu cases, %u mismatches\n", g_cases.size(), mism + unsigned(g_fail));
    return g_fail || mism ? 1 : 0;
}
