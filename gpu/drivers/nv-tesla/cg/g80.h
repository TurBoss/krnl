// G80 (Tesla sm_1x) long instruction encoders used by the shader code generator
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

// Only 64-bit (long) forms are emitted, so every instruction is 8-byte aligned. Register fields hold 0 as a
// placeholder that the allocator ORs the physical register into. Field layout: envytools isa.rst "Other fields";
// opcodes: Mesa nv50_ir_emit_nv50.cpp and envydis g80.c (citations in tmp/g80-test/part_s.md).
namespace fb::nvt::g80 {

using Insn = uint64_t;

constexpr Insn W(uint32_t w0, uint32_t w1) { return Insn{w0} | Insn{w1} << 32; }
constexpr uint32_t lo(Insn i) { return static_cast<uint32_t>(i); }
constexpr uint32_t hi(Insn i) { return static_cast<uint32_t>(i >> 32); }

constexpr uint8_t kRZ = 63;       // first register above the allocation limit: reads 0
constexpr uint8_t kMaxGpr = 63;   // r0..r62 allocatable (6-bit immediate form fields)
constexpr unsigned kPosD = 2, kPosA = 9, kPosB = 16, kPosC = 46; // 7-bit register fields

// Predicate / set condition codes (isa.rst "Predicates")
enum Cc : uint8_t {
    kNever = 0, kLt = 1, kEq = 2, kLe = 3, kGt = 4, kNe = 5, kGe = 6,
    kLtu = 9, kEqu = 0xa, kLeu = 0xb, kGtu = 0xc, kNeu = 0xd, kGeu = 0xe, kAlways = 0xf,
};

struct Pred {
    uint8_t cc = kAlways, c = 0; // condition on $c register c
};

// Source in the B (bits 16..22) or C (bits 46..52) field: register or c[bank][word]
struct Opnd {
    bool cb = false;
    uint8_t reg = 0, bank = 0;
    uint8_t word = 0; // c[] word offset, 7 bits
};
constexpr Opnd R(uint8_t r) { return Opnd{false, r, 0, 0}; }
constexpr Opnd C(uint8_t bank, uint8_t word) { return Opnd{true, 0, bank, word}; }

constexpr Insn field(Insn i, unsigned pos, uint32_t v) { return i | Insn{v} << pos; }

// Long normal base: no predicate means condition "always" on $c0 (0x780)
constexpr Insn normal(uint32_t w0, uint32_t w1) { return W(w0 | 1, w1 | 0x780); }
constexpr Insn with_pred(Insn i, Pred p) {
    return (i & ~(Insn{0x7f} << 39)) | Insn{p.cc & 0x1fu} << 39 | Insn{p.c & 3u} << 44;
}
constexpr bool predicated(Insn i) { return ((i >> 39) & 0x1f) != kAlways; }
constexpr Insn cwrite(Insn i, uint8_t c) { return i | Insn{(c & 3u) << 4 | 0x40} << 32; }
constexpr Insn discard_dst(Insn i) { return i | Insn{127u << 2} | Insn{8} << 32; }
constexpr Insn set_exit(Insn i) { return i | Insn{1} << 32; }
constexpr Insn set_join(Insn i) { return i | Insn{2} << 32; }

constexpr Insn regs(Insn i, uint8_t d, uint8_t a) { return field(field(i, kPosD, d), kPosA, a); }
constexpr Insn opb(Insn i, Opnd b) {
    return b.cb ? i | Insn{(b.word & 0x7fu) << 16 | 0x00800000u} | Insn{(b.bank & 0xfu) << 22} << 32 : field(i, kPosB, b.reg);
}
constexpr Insn opc(Insn i, Opnd c) {
    return c.cb ? i | Insn{0x01000000u} | Insn{(c.word & 0x7fu) << 14 | (c.bank & 0xfu) << 22} << 32 : field(i, kPosC, c.reg);
}

// Long immediate: 6-bit dst / src1, imm low 6 bits at 16, high 26 bits in w1 2..27
constexpr Insn immediate(uint32_t w0, uint8_t d, uint8_t a, uint32_t imm) {
    return W(w0 | 1 | (d & 0x3fu) << 2 | (a & 0x3fu) << 9 | (imm & 0x3fu) << 16, 3 | (imm >> 6) << 2);
}

// --- float arithmetic ---
constexpr Insn fadd(uint8_t d, uint8_t a, Opnd b, bool na, bool nb) { // ADD form: b in the C field
    return opc(regs(normal(0xb0000000, (na ? 1u << 26 : 0) | (nb ? 1u << 27 : 0)), d, a), b);
}
constexpr Insn fadd_imm(uint8_t d, uint8_t a, uint32_t imm, bool na, bool nb) {
    return immediate(0xb0000000 | (na ? 1u << 15 : 0) | (nb ? 1u << 22 : 0), d, a, imm);
}
constexpr Insn fmul(uint8_t d, uint8_t a, Opnd b, bool neg, bool rz = false) {
    return opb(regs(normal(0xc0000000, (neg ? 0x08000000u : 0) | (rz ? 0xc000u : 0)), d, a), b);
}
constexpr Insn fmul_imm(uint8_t d, uint8_t a, uint32_t imm, bool neg) { return immediate(0xc0000000 | (neg ? 0x8000u : 0), d, a, imm); }
constexpr Insn fmad(uint8_t d, uint8_t a, Opnd b, Opnd c, bool nmul, bool nadd) {
    return opc(opb(regs(normal(0xe0000000, (nmul ? 1u << 26 : 0) | (nadd ? 1u << 27 : 0)), d, a), b), c);
}
struct FMods {
    bool na = false, aa = false, nb = false, ab = false;
};
constexpr uint32_t fmods(FMods m) {
    return (m.na ? 1u << 26 : 0) | (m.nb ? 1u << 27 : 0) | (m.aa ? 1u << 20 : 0) | (m.ab ? 1u << 19 : 0);
}
constexpr Insn fminmax(uint8_t d, uint8_t a, Opnd b, bool max, FMods m) {
    return opb(regs(normal(0xb0000000, (max ? 0x80000000u : 0xa0000000u) | fmods(m)), d, a), b);
}
constexpr Insn fset(uint8_t d, Cc cc, uint8_t a, Opnd b, FMods m) {
    return opb(regs(normal(0xb0000000, 0x60000000u | (cc & 0xfu) << 14 | fmods(m)), d, a), b);
}

// --- conversions and special functions ---
enum CvtType : uint32_t {
    kF32F32 = 0xc4004000, kF32S32 = 0x44014000, kF32U32 = 0x44004000,
    kS32F32 = 0x8c004000, kU32F32 = 0x84004000, kS32S32 = 0x0c014000,
    kF32F16 = 0xc4000000, kF16F32 = 0xc0004000, // the f16 operand is a half register (Ref::half)
};
enum Rnd : uint32_t {
    kRn = 0, kRm = 0x00020000, kRp = 0x00040000, kRz = 0x00060000, // to float: nearest, down, up, zero
    kRni = 0x08000000, kRmi = 0x08020000, kRpi = 0x08040000, kRzi = 0x08060000, // round to integer value
};
constexpr Insn cvt(uint8_t d, uint8_t a, CvtType t, Rnd r, bool neg = false, bool abs = false, bool sat = false) {
    return regs(normal(0xa0000000, uint32_t{t} | uint32_t{r} | (neg ? 1u << 29 : 0) | (abs ? 1u << 20 : 0) | (sat ? 1u << 19 : 0)), d, a);
}
constexpr Insn preop(uint8_t d, uint8_t a, bool ex2, bool neg = false, bool abs = false) {
    return regs(normal(0xb0000000, (ex2 ? 0xc0004000u : 0xc0000000u) | (neg ? 1u << 26 : 0) | (abs ? 1u << 20 : 0)), d, a);
}
enum Sfu : uint8_t { kRcp = 0, kRsq = 2, kLg2 = 3, kSin = 4, kCos = 5, kEx2 = 6 };
constexpr Insn sfu(uint8_t d, uint8_t a, Sfu f, bool neg = false, bool abs = false) {
    return regs(normal(0x90000000, uint32_t{f} << 29 | (neg ? 1u << 26 : 0) | (abs ? 1u << 20 : 0)), d, a);
}

// --- integer ---
constexpr Insn iadd(uint8_t d, uint8_t a, Opnd b, bool na = false, bool nb = false) { // na: subr, nb: sub
    return opc(regs(normal(0x20000000 | (na ? 1u << 28 : 0) | (nb ? 1u << 22 : 0), 0x04000000), d, a), b);
}
constexpr Insn iadd_imm(uint8_t d, uint8_t a, uint32_t imm, bool na = false, bool nb = false) {
    return immediate(0x20008000 | (na ? 1u << 28 : 0) | (nb ? 1u << 22 : 0), d, a, imm);
}
constexpr Insn imad24(uint8_t d, uint8_t a, Opnd b, Opnd c) { // d = lo32(u24(a) * u24(b)) + c
    return opc(opb(regs(normal(0x60000000, 0x60000000), d, a), b), c);
}
constexpr Insn iminmax(uint8_t d, uint8_t a, Opnd b, bool max, bool sgn) {
    return opb(regs(normal(0x30000000, (max ? 0x80000000u : 0xa0000000u) | (sgn ? 0x0c000000u : 0x04000000u)), d, a), b);
}
constexpr Insn iset(uint8_t d, Cc cc, uint8_t a, Opnd b, bool sgn) {
    return opb(regs(normal(0x30000000, 0x60000000u | (sgn ? 0x0c000000u : 0x04000000u) | (cc & 7u) << 14), d, a), b);
}
enum Logic : uint8_t { kAnd = 0, kOr = 1, kXor = 2 };
constexpr Insn logic(uint8_t d, Logic op, uint8_t a, Opnd b, bool nota = false, bool notb = false) {
    return opb(regs(normal(0xd0000000, uint32_t{op} << 14 | 0x04000000u | (nota ? 1u << 16 : 0) | (notb ? 1u << 17 : 0)), d, a), b);
}
constexpr Insn logic_imm(uint8_t d, Logic op, uint8_t a, uint32_t imm) {
    return immediate(0xd0000000 | (op == kOr ? 0x100u : op == kXor ? 0x8000u : 0), d, a, imm);
}
constexpr Insn inot(uint8_t d, uint8_t a) { // pass-through of ~B, the source in both A and B (Mesa emitNOT)
    return field(regs(normal(0xd0000000, 0x0402c000), d, a), kPosB, a);
}
constexpr Insn shift(uint8_t d, uint8_t a, uint8_t b, bool right, bool sgn) {
    return field(regs(normal(0x30000000, (right ? 0xe0000000u : 0xc0000000u) | 0x04000000u | (sgn ? 1u << 27 : 0)), d, a), kPosB, b);
}
constexpr Insn shift_imm(uint8_t d, uint8_t a, uint32_t cnt, bool right, bool sgn) {
    return regs(normal(0x30000000 | (cnt & 0x7fu) << 16, (right ? 0xe0000000u : 0xc0000000u) | 0x04000000u | 1u << 20 | (sgn ? 1u << 27 : 0)), d, a);
}

// --- data movement ---
constexpr Insn mov(uint8_t d, uint8_t a, uint8_t lanes = 0xf) { return regs(normal(0x10000000, 0x04000000u | (lanes & 0xfu) << 14), d, a); }
constexpr Insn mov_imm(uint8_t d, uint32_t imm) { return immediate(0x10008000, d, 0, imm); }
constexpr Insn ld_c(uint8_t d, uint8_t bank, uint32_t word, uint8_t areg = 0) { // c[bank][$a + word * 4], word < 0x4000
    return field(normal(0x10000000 | (word & 0x3fffu) << 9 | (areg & 3u) << 26, 0x2400c000u | (bank & 0xfu) << 22 | (areg & 4u)), kPosD, d);
}
constexpr Insn ld_a(uint8_t d, uint32_t word) { return field(normal(0x10000000 | (word & 0x7fu) << 9, 0x0423c000), kPosD, d); }
constexpr Insn st_o(uint32_t word, uint8_t src) { return field(normal(0x00000000 | (word & 0x3fffu) << 9, 0x80c00000), kPosC, src); }
constexpr Insn ld_l(uint8_t d, uint32_t off, uint8_t areg = 0) { // b32 at l[$a + off] (bytes)
    return field(normal(0xd0000000 | (off & 0xffffu) << 9 | (areg & 3u) << 26, 0x40c00000u | (areg & 4u)), kPosD, d);
}
constexpr Insn st_l(uint32_t off, uint8_t src, uint8_t areg = 0) {
    return field(normal(0xd0000000 | (off & 0xffffu) << 9 | (areg & 3u) << 26, 0x60c00000u | (areg & 4u)), kPosD, src);
}
constexpr Insn shl_a(uint8_t areg, uint8_t a, uint32_t cnt) { // $a(areg) = $r(a) << cnt, areg 1..4
    return field(normal(0x00000000 | (areg & 7u) << 2 | (cnt & 0xfu) << 16, 0xc0000000), kPosA, a);
}
constexpr Insn nop() { return W(0xf0000001, 0xe0000000); }

// --- geometry programs (Mesa nv50 emitPFETCH / emitLOAD / emitOUT): a[v] holds the address of vertex v of the
// primitive, a[$a + slot] then reads input slot `slot` of the vertex at $a; a[6] is the primitive id ---
inline constexpr uint32_t kGpPrimIdWord = 6;
constexpr Insn pfetch_a(uint8_t areg, uint32_t v) { return normal((areg & 7u) << 2 | (v & 0x7fu) << 9, 0xc0200000); } // shl $a a[v] 0
constexpr Insn ld_a_rel(uint8_t d, uint32_t word, uint8_t areg) { // b32 a[$a + word * 4]
    return field(normal((word & 0x7fu) << 9 | (areg & 3u) << 26, 0x0423c000u | (areg & 4u)), kPosD, d);
}
constexpr Insn ld_a_vtx(uint8_t d, uint32_t slot, uint8_t areg) {
    return field(normal(0x11800000 | (slot & 0x7fu) << 9 | (areg & 3u) << 26, 0x0423c000u | (areg & 4u)), kPosD, d);
}
constexpr Insn gp_emit() { return normal(0xf0000200, 0xc0000000); }
constexpr Insn gp_restart() { return normal(0xf0000400, 0xc0000000); }

// --- compute (G84+, Mesa emitLOAD / emitSTORE / emitATOM / emitBAR, checked with envydis -O cp) ---
constexpr Insn ld_s(uint8_t d, uint32_t off, uint8_t areg) { // b32 at s[$a + off], off bytes, 4 aligned
    return field(normal(0x10000000 | (off >> 2 & 0x3fffu) << 9 | (areg & 3u) << 26, 0x4400c000u | (areg & 4u)), kPosD, d);
}
constexpr Insn ld_s_u16(uint8_t d, uint32_t off) { // u16 at s[off] zero extended, off 2 aligned
    return field(normal(0x10000000 | (off >> 1 & 0x3fffu) << 9, 0x44004000u), kPosD, d);
}
constexpr Insn st_s(uint32_t off, uint8_t src, uint8_t areg) {
    return field(normal(0x00000000 | (off >> 2 & 0x3fffu) << 9 | (areg & 3u) << 26, 0xe4200000u | (areg & 4u)), kPosC, src);
}
enum GSize : uint32_t { kGU8 = 0, kGS8 = 1, kGU16 = 2, kGS16 = 3, kGB32 = 6 }; // g[] / l[] access size (Mesa emitLoadStoreSizeLG)
constexpr Insn ld_g(uint8_t d, uint8_t slot, uint8_t a, GSize sz = kGB32) { // at g[slot][$r(a)] bytes, zero / sign extended
    return regs(normal(0xd0000000 | (slot & 0xfu) << 16, 0x80000000u | uint32_t{sz} << 21), d, a);
}
constexpr Insn st_g(uint8_t slot, uint8_t a, uint8_t src, GSize sz = kGB32) { // the value is in the D field
    return regs(normal(0xd0000000 | (slot & 0xfu) << 16, 0xa0000000u | uint32_t{sz} << 21), src, a);
}
enum AtomSub : uint8_t { kAtomAdd = 0, kAtomExch = 1, kAtomCas = 2, kAtomMax = 6, kAtomMin = 7, kAtomAnd = 0xa, kAtomOr = 0xb, kAtomXor = 0xc };
// d = old g[slot][$r(a)]; operand in B; cas compares with B and stores C
constexpr Insn atom_g(uint8_t d, uint8_t slot, uint8_t a, uint8_t b, AtomSub op, bool sgn, uint8_t c = 0) {
    return field(field(regs(normal(0xd0000000 | (slot & 0xfu) << 23, 0xe0c00000u | uint32_t{op} << 2 | (sgn ? 1u << 21 : 0)), d, a), kPosB, b), kPosC, c);
}
constexpr Insn bar_sync() { return W(0x86000003, 0x00004000); } // barrier 0, all threads of the block

// --- fragment ---
enum Interp : uint32_t { kLinear = 0, kPerspective = 2, kFlat = 4 };
constexpr Insn interp(uint8_t d, uint32_t addr, Interp m, bool centroid, uint8_t w = 0) { // addr <= 0x1fc or 0x3fc
    return field(normal(0x80000000 | (addr >> 2 & 0xffu) << 16, (m | (centroid && m != kFlat ? 1u : 0)) << 16), kPosD, d) |
           (m == kPerspective ? Insn{uint32_t{w} << kPosA} : 0);
}
// Quad lane exchange: A is read from lane `lane` (4: horizontal neighbour, 5: vertical), C is the own value
constexpr Insn quadop(uint8_t d, uint8_t a, uint8_t c, uint8_t qop, uint8_t lane) {
    return field(regs(normal(0xc0000000 | (lane & 7u) << 16 | (qop & 3u) << 20, 0x80000000u | (qop & 0xfcu) << 20), d, a), kPosC, c);
}
constexpr uint8_t kQopAdd = 0, kQopSubr = 1, kQopSub = 2, kQopMov2 = 3;
constexpr uint8_t quadop_ops(uint8_t ul, uint8_t ur, uint8_t ll, uint8_t lr) {
    return static_cast<uint8_t>(ul << 6 | ur << 4 | ll << 2 | lr);
}

// --- texture: arguments and results share the register tuple at the D field ---
enum TexKind : uint8_t { kTexAuto, kTexBias, kTexLod, kTexFetch, kTexSize };
constexpr Insn tex(uint8_t r, TexKind k, uint8_t unit, uint32_t argc, uint8_t mask, bool cube, bool deriv = false) {
    const uint32_t w1 = k == kTexBias ? 0x20000000u : k == kTexLod ? 0x40000000u : k == kTexSize ? 0x60000000u : 0;
    const uint32_t w0 = 0xf0000001u | uint32_t{unit} << 9 | uint32_t{unit} << 17 | (k == kTexFetch ? 0x01000000u : 0) |
                        (k == kTexSize ? 0 : (argc - 1) << 22) | (mask & 3u) << 25 | (cube ? 0x08000000u : 0);
    return field(W(w0, w1 | 0x780 | (mask & 0xcu) << 12 | (deriv ? 8u : 0)), kPosD, r);
}

// TIC binding other than the TSC unit (TEX bits 9-16, Mesa E:1715; TIC slots above 15 verified on the G86)
constexpr Insn with_tic(Insn i, uint8_t tic) { return (i & ~(Insn{0xffu} << 9)) | Insn{tic} << 9; }

// Constant texel offsets of non-cube lookups, 4 bits per axis (Mesa nv50_ir_emit_nv50.cpp emitTEX)
constexpr Insn tex_offsets(Insn i, const int8_t* o) {
    return i | Insn{(o[0] & 0xfu) << 24 | (o[1] & 0xfu) << 20 | (o[2] & 0xfu) << 16} << 32;
}

// --- long control (code addresses are absolute and relocated by the driver) ---
enum Flow : uint8_t { kDiscard = 0, kBra = 1, kRet = 3, kPreBrk = 4, kBrk = 5, kQuadOn = 6, kQuadPop = 7, kJoinAt = 0xa };
constexpr Insn flow(Flow op, bool pred) { return W(0x00000003u | uint32_t{op} << 28, pred ? 0x780u : 0); }
constexpr Insn with_target(Insn i, uint32_t addr) {
    return (i & ~(Insn{0xffffu} << 11) & ~(Insn{0x3fu} << 46)) | Insn{(addr >> 2) & 0xffffu} << 11 | Insn{(addr >> 18) & 0x3fu} << 46;
}
constexpr uint32_t target_of(uint32_t w0, uint32_t w1) { return ((w0 >> 11) & 0xffffu) << 2 | ((w1 >> 14) & 0x3fu) << 18; }

} // namespace fb::nvt::g80
