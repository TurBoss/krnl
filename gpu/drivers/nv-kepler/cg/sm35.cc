// NVIDIA Kepler SM35 (GK110, GK110B, GK208, GK208B) instruction re-encoder from final GK104 words
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-kepler/cg/sm35.h"

// GK110 layout (envydis gk110.c "Opcode format"): type 0..1 (0 control / long immediate, 1 short immediate,
// 2 normal), dst 2..9, src1 10..17, guard predicate 18..20 + not 21, join 22, src2 23..30, 20-bit immediate
// 23..41 + sign 59, c[] word 23..36 + bank 37..41, src3 42..49, opcode 52..63 with the source form in 62..63.

namespace fb::kep::cg {
namespace {

constexpr Insn ones(unsigned n) { return n >= 64 ? ~Insn{0} : (Insn{1} << n) - 1; }

// Reads GK104 fields and writes GK110 ones; an unread GK104 bit, a value too wide for its field or overlapping
// GK110 fields make the result kBadInsn
class Enc {
public:
    explicit constexpr Enc(Insn w) : w_(w) {}

    constexpr uint32_t get(unsigned lo, unsigned n) {
        used_ |= ones(n) << lo;
        return uint32_t(w_ >> lo & ones(n));
    }
    [[nodiscard]] constexpr uint32_t peek(unsigned lo, unsigned n) const { return uint32_t(w_ >> lo & ones(n)); }
    [[nodiscard]] constexpr Insn word() const { return w_; }
    constexpr void consume_all() { used_ = ~Insn{0}; }

    constexpr void put(uint64_t v, unsigned lo, unsigned n) {
        const Insn m = ones(n) << lo;
        if ((v >> n) || (claim_ & m)) bad_ = true;
        claim_ |= m;
        out_ |= (v & ones(n)) << lo;
    }
    constexpr void op(unsigned type, unsigned opc) {
        const Insn v = Insn{type} | Insn{opc} << 52;
        if ((claim_ & v) || type > 2 || opc > 0xfff) bad_ = true;
        claim_ |= v | 3;
        out_ |= v;
    }
    constexpr void move(unsigned from, unsigned n, unsigned to) { put(get(from, n), to, n); }
    // GPR: RZ (63) becomes 255, the others keep their number
    constexpr void reg(unsigned from, unsigned to) {
        const uint32_t r = get(from, 6);
        put(r == 63 ? 255 : r, to, 8);
    }
    constexpr void need(bool ok) { bad_ |= !ok; }
    [[nodiscard]] constexpr Insn done() const { return bad_ || (w_ & ~used_) ? kBadInsn : out_; }

private:
    Insn w_, used_ = 0, out_ = 0, claim_ = 0;
    bool bad_ = false;
};

inline constexpr uint8_t kDrop = 0xff; // GK104 bit without a GK110 field

struct Mv { uint8_t from = 0, n = 0, to = 0; };

template <size_t N> constexpr void moves(Enc& e, const Mv (&m)[N]) {
    for (const Mv& x : m)
        if (x.n && x.to == kDrop) e.get(x.from, x.n);
        else if (x.n) e.move(x.from, x.n, x.to);
}

// GK104 c[] source: byte offset 26..41, bank 42..45 (sm20 src_b)
constexpr void cbuf(Enc& e) {
    const uint32_t off = e.get(26, 16), bank = e.get(42, 4);
    e.need(!(off & 3));
    e.put(off >> 2, 23, 14);
    e.put(bank, 37, 5);
}

// 20-bit immediate: GK104 26..45, GK110 23..41 + the sign (top) bit at 59 (envydis i3bimmoff / fimmoff)
constexpr void imm20(Enc& e, uint32_t v) {
    e.put(v & 0x7ffff, 23, 19);
    e.put(v >> 19, 59, 1);
}

// How the 20-bit immediate form treats the b modifiers, which the GK110 immediate forms lack
enum class Imm : uint8_t {
    kNone,  // no immediate form
    kInt,   // value as it is, modifiers in mods
    kShift, // shift count 0..63 (envydis shfimmoff)
    kSign,  // float: bmods[0] negates, bmods[1] takes the absolute value of the immediate
    kNot,   // logic: bmods[0] inverts the immediate
};

// Two- and three-source ALU form (Mesa emitForm_21, NAK encode_form_immreg): b in 23..41 as register (form 3),
// c[] (form 1) or immediate (type 1 opcode i); with c3 the register at GK104 49 goes to 42, a c[] third source
// (GK104 kind 2) is form 2 with b in 42
struct Alu {
    uint16_t r, i;  // GK110 opcode without the form bits; immediate form opcode (type 1)
    bool d, a, c3;  // dst 14 -> 2, src1 20 -> 10, src3 49 -> 42
    Mv mods[8];
    Mv bmods[2];    // register and c[] forms only
    Imm imm;
};

constexpr void alu(Enc& e, const Alu& a) {
    if (a.d) e.reg(14, 2);
    if (a.a) e.reg(20, 10);
    if (a.c3) e.reg(49, 42);
    moves(e, a.mods);
    const uint32_t kind = e.get(46, 2);
    if (kind == 3) {
        uint32_t v = e.get(26, 20);
        const uint32_t m0 = a.bmods[0].n ? e.get(a.bmods[0].from, 1) : 0;
        const uint32_t m1 = a.bmods[1].n ? e.get(a.bmods[1].from, 1) : 0;
        switch (a.imm) {
        case Imm::kNone: e.need(false); break;
        case Imm::kInt: break;
        case Imm::kShift: e.need(v < 64); break;
        case Imm::kSign: v = (m1 ? v & 0x7ffff : v) ^ m0 << 19; break;
        case Imm::kNot: v = m0 ? ~v & 0xfffff : v; break;
        }
        e.op(1, a.i);
        imm20(e, v);
        return;
    }
    moves(e, a.bmods);
    if (kind == 0) {
        e.op(2, a.r | 0xc00);
        e.reg(26, 23);
    } else {
        e.need(kind == 1 || a.c3);
        e.op(2, a.r | (kind == 1 ? 0x400 : 0x800));
        cbuf(e);
    }
}

// envydis gk110.c tabm / tabi entries, Mesa emitForm_21 opcodes
constexpr Alu kFadd{0x22c, 0xc2c, true, true, false, {{5, 1, 47}, {7, 1, 49}, {9, 1, 51}, {49, 1, 53}},
                    {{8, 1, 48}, {6, 1, 52}}, Imm::kSign};
constexpr Alu kFmul{0x234, 0xc34, true, true, false, {{5, 1, 53}, {6, 1, 47}, {7, 1, 48}}, {{57, 1, 51}}, Imm::kSign};
constexpr Alu kFfma{0x0c0, 0x940, true, true, true, {{5, 1, 53}, {6, 1, 56}, {9, 1, 51}, {8, 1, 52}}, {}, Imm::kInt};
constexpr Alu kFmnmx{0x230, 0xc30, true, true, false, {{5, 1, 47}, {7, 1, 49}, {9, 1, 51}, {49, 3, 42}, {52, 1, 45}},
                     {{8, 1, 48}, {6, 1, 52}}, Imm::kSign};
// setp: pdstn 14 -> 2, pdst 17 -> 5, combining predicate 49 -> 42, its not 52 -> 45, op 53 -> 48 (tabsetlop3)
constexpr Alu kFsetp{0x1d8, 0xb58, false, true, false,
                     {{14, 3, 2}, {17, 3, 5}, {9, 1, 46}, {7, 1, 9}, {55, 4, 51}, {49, 3, 42}, {52, 1, 45}, {53, 2, 48}},
                     {{8, 1, 8}, {6, 1, 47}}, Imm::kSign};
constexpr Alu kIsetp{0x1b0, 0xb30, false, true, false,
                     {{14, 3, 2}, {17, 3, 5}, {5, 1, 51}, {55, 3, 52}, {49, 3, 42}, {52, 1, 45}, {53, 2, 48}}, {},
                     Imm::kInt};
constexpr Alu kRro{0x248, 0, true, false, false, {{5, 1, 42}, {8, 1, 48}, {6, 1, 52}}, {}, Imm::kNone};
constexpr Alu kMov{0x24c, 0, true, false, false, {{5, 4, 42}}, {}, Imm::kNone};
// iadd: "sub" (b negated) 51, "subr" (a negated) 52 (tabaddop), carry out 50, carry in 46 (Mesa emitUADD)
constexpr Alu kIadd{0x208, 0xc08, true, true, false, {{8, 1, 51}, {9, 1, 52}, {48, 1, 50}, {6, 1, 46}}, {}, Imm::kInt};
constexpr Alu kImul{0x21c, 0xc1c, true, true, false, {{6, 1, 42}, {7, 1, 43}, {5, 1, 44}}, {}, Imm::kInt};
constexpr Alu kShl{0x224, 0xc24, true, true, false, {{9, 1, 42}}, {}, Imm::kShift};
constexpr Alu kShr{0x214, 0xc14, true, true, false, {{5, 1, 51}, {9, 1, 42}}, {}, Imm::kShift};
// lop: not a 42 also in the immediate form (Mesa emitLogicOp, NAK OpLop2; envydis tabi reads 58 / 59 instead)
constexpr Alu kLop{0x220, 0xc20, true, true, false, {{6, 2, 44}, {9, 1, 42}}, {{8, 1, 43}}, Imm::kNot};
constexpr Alu kImnmx{0x210, 0xc10, true, true, false, {{5, 1, 51}, {49, 3, 42}, {52, 1, 45}}, {}, Imm::kInt};
constexpr Alu kSelp{0x250, 0xc50, true, true, false, {{49, 3, 42}, {52, 1, 45}}, {}, Imm::kInt};
constexpr Alu kGsOut{0x1f0, 0xb70, true, true, false, {{5, 1, 42}, {6, 1, 43}}, {}, Imm::kInt};
// cvt: sizes 20 -> 10 (dst) and 23 -> 12 (src), rounding 49 -> 42, integer rounding of f2f 45 (tabcvt*, rint)
constexpr Alu kF2f{0x254, 0xc54, true, false, false,
                   {{5, 1, 53}, {6, 1, 52}, {7, 1, 45}, {8, 1, 48}, {49, 2, 42}, {55, 1, 47}, {20, 2, 10}, {23, 2, 12}},
                   {}, Imm::kInt};
constexpr Alu kF2i{0x258, 0xc58, true, false, false,
                   {{5, 1, 53}, {6, 1, 52}, {7, 1, 14}, {8, 1, 48}, {49, 2, 42}, {55, 1, 47}, {20, 2, 10}, {23, 2, 12}},
                   {}, Imm::kInt};
constexpr Alu kI2f{0x25c, 0xc5c, true, false, false, {{9, 1, 15}, {49, 2, 42}, {20, 2, 10}, {23, 2, 12}}, {}, Imm::kInt};
constexpr Alu kI2i{0x260, 0xc60, true, false, false,
                   {{6, 1, 52}, {7, 1, 14}, {8, 1, 48}, {9, 1, 15}, {20, 2, 10}, {23, 2, 12}}, {}, Imm::kInt};

// Fixed-operand form: GPRs and fields moved as they are
struct Plain {
    uint8_t type;
    uint16_t opc;
    uint8_t regs[4][2]; // {GK104, GK110} positions, from 0 ends
    Mv mv[5];
};

constexpr void plain(Enc& e, const Plain& p) {
    e.op(p.type, p.opc);
    for (const auto& r : p.regs)
        if (r[0]) e.reg(r[0], r[1]);
    moves(e, p.mv);
}

constexpr Plain kMufu{2, 0x840, {{14, 2}, {20, 10}}, {{26, 3, 23}, {5, 1, 53}}};
// qop byte 32 -> 31, lane 6 -> 44, dall 9 -> 41 (tabqop*, tabqs1, Mesa emitQUADOP)
constexpr Plain kQuadop{2, 0x7fc, {{14, 2}, {20, 10}, {26, 23}}, {{32, 8, 31}, {6, 3, 44}, {9, 1, 41}}};
// interp: a[] 32 -> 31, mode 6 -> 53 (tabinterpmode); sample mode 8 -> 51, sat 5 -> 50 (Mesa emitINTERP)
constexpr Plain kIpa{2, 0x748, {{14, 2}, {20, 10}, {26, 23}, {49, 42}}, {{32, 10, 31}, {6, 2, 53}, {8, 2, 51}, {5, 1, 50}}};
constexpr Plain kS2r{2, 0x864, {{14, 2}}, {{26, 8, 23}}};
constexpr Plain kNop{2, 0x858, {}, {{5, 5, 10}, {4, 1, 22}}}; // tabcc2, join (Mesa emitInstruction insn->join)
constexpr Plain kMembar{2, 0x7cc, {}, {{5, 2, 10}}};
// texbar: GK104 cc 5 -> 2 as Mesa emitTEXBAR (0x3e), count 26 -> 23 (texbaroff)
constexpr Plain kTexbar{2, 0x770, {}, {{5, 5, 2}, {26, 6, 23}}};
constexpr Plain kLdc{2, 0x7c8, {{14, 2}, {20, 10}}, {{5, 3, 51}, {26, 16, 23}, {42, 4, 39}}};
constexpr Plain kLdl{2, 0x7a0, {{14, 2}, {20, 10}}, {{5, 3, 51}, {26, 24, 23}}};
constexpr Plain kLds{2, 0x7a4, {{14, 2}, {20, 10}}, {{5, 3, 51}, {26, 24, 23}, {56, 1, kDrop}}};
constexpr Plain kStl{2, 0x7a8, {{14, 2}, {20, 10}}, {{5, 3, 51}, {26, 24, 23}}};
constexpr Plain kSts{2, 0x7ac, {{14, 2}, {20, 10}}, {{5, 3, 51}, {26, 24, 23}, {56, 1, kDrop}}};
constexpr Plain kLdg{0, 0xc00, {{14, 2}, {20, 10}}, {{5, 3, 56}, {26, 32, 23}}};
constexpr Plain kStg{0, 0xe00, {{14, 2}, {20, 10}}, {{5, 3, 56}, {26, 32, 23}}};
constexpr Plain kLdLock{2, 0x774, {{14, 2}, {20, 10}}, {{5, 3, 51}, {26, 24, 23}}};
constexpr Plain kStUnlock{2, 0x784, {{14, 2}, {20, 10}}, {{5, 3, 51}, {26, 24, 23}}};
// a[] ld / st: GK104 bit 57 (envydis "unk39") has no GK110 field in Mesa emitVFETCH / emitEXPORT
constexpr Plain kAld{2, 0x7ec, {{14, 2}, {20, 10}, {26, 42}}, {{5, 2, 50}, {32, 10, 23}, {57, 1, kDrop}}};
constexpr Plain kAst{2, 0x7f0, {{26, 2}, {20, 10}, {49, 42}}, {{5, 2, 50}, {32, 10, 23}, {57, 1, kDrop}}};
// long immediate forms: imm32 26 -> 23
constexpr Plain kIadd32{1, 0x400, {{14, 2}, {20, 10}}, {{26, 32, 23}, {9, 1, 59}}};
constexpr Plain kImul32{2, 0x280, {{14, 2}, {20, 10}}, {{26, 32, 23}, {6, 1, 56}, {7, 1, 57}, {5, 1, 58}}};
constexpr Plain kMov32{2, 0x740, {{14, 2}}, {{26, 32, 23}, {5, 4, 14}}};
constexpr Plain kFadd32{0, 0x400, {{14, 2}, {20, 10}}, {{26, 32, 23}, {5, 1, 58}, {7, 1, 57}, {9, 1, 59}}};
constexpr Plain kFmul32{2, 0x200, {{14, 2}, {20, 10}}, {{26, 32, 23}, {6, 1, 56}, {7, 1, 57}, {5, 1, 58}}};
constexpr Plain kLop32{0, 0x200, {{14, 2}, {20, 10}}, {{26, 32, 23}, {6, 2, 56}, {9, 1, 58}}};

// Control flow (tabc): cc 5 -> 2; relative targets keep their meaning (byte offset from the next instruction)
constexpr Plain flow(uint16_t opc, bool target) {
    return {0, opc, {}, {{5, 5, 2}, target ? Mv{26, 24, 23} : Mv{}}};
}

// Texture ops: GK104 texop layout to Mesa emitTEX (handle per op, fix ece734b3c19); field position 0 = not allowed
struct Tex {
    uint8_t type;
    uint16_t opc;
    uint8_t handle, dall, shadow, offs, ms, lod, lod_n, gcomp;
    uint8_t dims; // highest TexHwDim
};
constexpr Tex kTex{1, 0x600, 47, 41, 42, 43, 0, 44, 3, 0, 7};
constexpr Tex kTld{2, 0x700, 45, 0, 0, 41, 43, 44, 1, 0, 7};
constexpr Tex kTld4{1, 0x700, 47, 0, 42, 43, 0, 0, 0, 45, 7};
constexpr Tex kTmml{2, 0x768, 41, 0, 0, 0, 0, 0, 0, 0, 7};
// txd: 1d and 2d (arrays) only, as Mesa handleTXD and the envydis texgrad sources
constexpr Tex kTxd{2, 0x760, 41, 0, 0, 54, 0, 0, 0, 0, 3};

constexpr void opt(Enc& e, unsigned from, unsigned n, unsigned to) {
    const uint32_t v = e.get(from, n);
    if (to) e.put(v, to, n);
    else e.need(!v);
}

// handle: c[] word of the bound texture (sm30 tex_handle); envydis takes tex bit 54 as opcode bit, so 7 bits
// (kep_cg.h keeps handles below word 0x80); sampler field 0
constexpr void tex_common(Enc& e, unsigned handle) {
    e.reg(14, 2);
    e.reg(20, 10);
    e.move(7, 2, 32);  // .t / .p (tabtexm)
    e.move(46, 4, 34); // write mask (tdst_mask)
    const uint32_t h = e.get(32, 8);
    e.need(h < 0x80);
    e.put(h, handle, 7);
    e.need(!e.get(40, 5));
}

constexpr void tex(Enc& e, const Tex& t) {
    e.op(t.type, t.opc);
    tex_common(e, t.handle);
    e.reg(26, 23);
    e.need(e.peek(51, 3) <= t.dims);
    e.move(51, 3, 38); // dim (tabtext)
    opt(e, 45, 1, t.dall);
    opt(e, 56, 1, t.shadow);
    opt(e, 54, 1, t.offs);
    opt(e, 55, 1, t.ms);
    const uint32_t lod = e.get(57, 2);
    if (t.lod) e.put(lod, t.lod, t.lod_n);
    else e.need(!lod);
    opt(e, 5, 2, t.gcomp);
}

// txq dims (Mesa emitTXQ, NAK OpTxq: query 1 in 25..30, handle 41); GK104 query 0 = dims, s1 = RZ
constexpr void txq(Enc& e) {
    e.op(2, 0x754);
    tex_common(e, 41);
    e.need(e.get(26, 6) == 63);
    e.put(1, 25, 6);
}

// fsetp: GK104 cc bit 3 and ftz are opcode bits 58 and 59
constexpr void fsetp(Enc& e, unsigned opc) {
    alu(e, kFsetp);
    e.put(opc >> 1 & 1, 50, 1);
}

// iadd: a and b negated would be "addpo" on GK110
constexpr void iadd(Enc& e) {
    e.need(!(e.peek(8, 1) && e.peek(9, 1)));
    alu(e, kIadd);
}

// atom g[] (tabm 0x680 / cas 0x778): result 43 -> 2, data 14 -> 23, sub-op 5 -> 55, s32 -> 52, address pair -> 51,
// offset (26..42, 55..57) -> 31..50; CAS takes the new value from data + 1 (tabcass) instead of GK104 49..54
constexpr void atom(Enc& e, unsigned opc) {
    const uint32_t sub = e.get(5, 4), sgn = e.get(9, 1), data = e.peek(14, 6), nw = e.get(49, 6);
    e.reg(43, 2);
    e.reg(20, 10);
    e.reg(14, 23);
    e.put(e.get(26, 17) | e.get(55, 3) << 17, 31, 20);
    e.put(opc & 1, 51, 1);
    e.need(sgn == (opc >> 1 & 1) && (!sgn || sub <= 2));
    if (sub == 9) {
        e.op(2, 0x778);
        e.need(!sgn && data < 62 && nw == data + 1);
    } else {
        e.op(2, 0x680);
        e.need(sub <= 8 && nw == 63);
        e.put(sub, 55, 4);
        e.put(sgn, 52, 3);
    }
}

// bar sync of barrier 0 for all threads (Mesa emitBAR: barrier and count immediate 0, bits 46 / 47, pt in 42)
constexpr void bar(Enc& e) {
    constexpr Insn kPred = Insn{0xf} << 10;
    e.need((e.word() & ~kPred) == (nvf::bar_sync() & ~kPred));
    e.consume_all();
    e.op(2, 0x854);
    e.put(3, 46, 2);
    e.put(7, 42, 3);
}

// ld p[]: GK104 16-bit signed vertex (fcmem_imm) to the 8-bit signed GK110 field (envydis vba_m)
constexpr void pfetch(Enc& e) {
    e.op(2, 0x7f8);
    e.reg(14, 2);
    e.reg(20, 10);
    const uint32_t v = e.get(26, 16);
    e.need(v < 0x80 || v >= 0xff80);
    e.put(v & 0xff, 23, 8);
}

constexpr unsigned key(unsigned unit, unsigned opc) { return unit << 6 | opc; }

constexpr void dispatch(Enc& e, unsigned unit, unsigned opc) {
    switch (key(unit, opc)) {
    case key(0, 0x02): return alu(e, kFmnmx);
    case key(0, 0x08): case key(0, 0x09): case key(0, 0x0a): case key(0, 0x0b): return fsetp(e, opc);
    case key(0, 0x0c): return alu(e, kFfma);
    case key(0, 0x12): return plain(e, kQuadop);
    case key(0, 0x14): return alu(e, kFadd);
    case key(0, 0x16): return alu(e, kFmul);
    case key(0, 0x18): return alu(e, kRro);
    case key(0, 0x30): return plain(e, kIpa);
    case key(0, 0x32): return plain(e, kMufu);
    case key(2, 0x02): return plain(e, kIadd32);
    case key(2, 0x04): return plain(e, kImul32);
    case key(2, 0x06): return plain(e, kMov32);
    case key(2, 0x0a): return plain(e, kFadd32);
    case key(2, 0x0c): return plain(e, kFmul32);
    case key(2, 0x0e): return plain(e, kLop32);
    case key(3, 0x02): return alu(e, kImnmx);
    case key(3, 0x06): return alu(e, kIsetp);
    case key(3, 0x12): return iadd(e);
    case key(3, 0x14): return alu(e, kImul);
    case key(3, 0x16): return alu(e, kShr);
    case key(3, 0x18): return alu(e, kShl);
    case key(3, 0x1a): return alu(e, kLop);
    case key(4, 0x04): return alu(e, kF2f);
    case key(4, 0x05): return alu(e, kF2i);
    case key(4, 0x06): return alu(e, kI2f);
    case key(4, 0x07): return alu(e, kI2i);
    case key(4, 0x08): return alu(e, kSelp);
    case key(4, 0x0a): return alu(e, kMov);
    case key(4, 0x0b): return plain(e, kS2r);
    case key(4, 0x10): return plain(e, kNop);
    case key(4, 0x14): return bar(e);
    case key(5, 0x14): case key(5, 0x15): case key(5, 0x16): case key(5, 0x17): return atom(e, opc);
    case key(5, 0x20): case key(5, 0x21): plain(e, kLdg); return e.put(opc & 1, 55, 1);
    case key(5, 0x24): case key(5, 0x25): plain(e, kStg); return e.put(opc & 1, 55, 1);
    case key(5, 0x2a): case key(5, 0x2b): plain(e, kLdLock); return e.put(e.get(8, 2) | (opc & 1) << 2, 48, 3);
    case key(5, 0x2e): case key(5, 0x2f): plain(e, kStUnlock); return e.put(e.get(8, 2) | (opc & 1) << 2, 48, 3);
    case key(5, 0x30): return plain(e, e.peek(56, 1) ? kLds : kLdl);
    case key(5, 0x32): return plain(e, e.peek(56, 1) ? kSts : kStl);
    case key(5, 0x38): return plain(e, kMembar);
    case key(6, 0x00): return pfetch(e);
    case key(6, 0x01): return plain(e, kAld);
    case key(6, 0x02): return plain(e, kAst);
    case key(6, 0x05): return plain(e, kLdc);
    case key(6, 0x07): return alu(e, kGsOut);
    case key(6, 0x20): case key(6, 0x21): return tex(e, kTex);
    case key(6, 0x24): case key(6, 0x25): return tex(e, kTld);
    case key(6, 0x28): case key(6, 0x29): return tex(e, kTld4);
    case key(6, 0x2c): case key(6, 0x2d): return tex(e, kTmml);
    case key(6, 0x30): return txq(e);
    case key(6, 0x38): case key(6, 0x39): return tex(e, kTxd);
    case key(6, 0x3c): return plain(e, kTexbar);
    case key(7, 0x10): return plain(e, flow(0x120, true));  // bra
    case key(7, 0x18): return plain(e, flow(0x148, true));  // ssy / joinat
    case key(7, 0x1a): return plain(e, flow(0x150, true));  // pbk / prebrk
    case key(7, 0x1c): return plain(e, flow(0x158, true));  // pcnt / precont
    case key(7, 0x20): return plain(e, flow(0x180, false)); // exit
    case key(7, 0x26): return plain(e, flow(0x198, false)); // kil / discard
    case key(7, 0x2a): return plain(e, flow(0x1a0, false)); // brk
    case key(7, 0x2c): return plain(e, flow(0x1a8, false)); // cont
    case key(7, 0x30): return plain(e, flow(0x1b8, false)); // quadon
    case key(7, 0x32): return plain(e, flow(0x1c0, false)); // quadpop
    default: return e.need(false);
    }
}

} // namespace

Insn sm35_encode(Insn w) {
    if (w == kBadInsn) return kBadInsn;
    Enc e(w);
    const unsigned unit = e.get(0, 3), opc = e.get(58, 6);
    e.move(10, 4, 18); // guard predicate and its not
    dispatch(e, unit, opc);
    return e.done();
}

} // namespace fb::kep::cg
