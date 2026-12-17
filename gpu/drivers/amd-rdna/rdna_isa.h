// AMD RDNA instruction encodings, wave32
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/amd-rdna/rdna_cg.h"

namespace fb::rdna::isa {

// AMD RDNA 1/2/3 Shader ISA, instruction formats and opcode tables. ALU operands
// in SRC0 use the hardware selector space, VGPR-only fields take register numbers.
constexpr uint32_t v(uint32_t reg) { return 256u + reg; }
constexpr uint32_t kVcc = 106, kExec = 126, kZero = 128, kOne = 129, kMinusOne = 193, kLit = 255;

enum Vop1 : uint32_t {
    Mov = 1, I2F = 5, U2F = 6, F2U = 7, F2I = 8, Trunc = 33, Ceil = 34, Round = 35, Floor = 36,
    Exp = 37, Log = 39, Rcp = 42, Rsq = 46, Sqrt = 51, Sin = 53, Cos = 54, Not = 55,
};
enum Vop2 : uint32_t {
    Select = 1, Add = 3, Sub = 4, Mul = 8, Min = 15, Max = 16, IMin = 17, IMax = 18, UMin = 19, UMax = 20,
    UShr = 22, IShr = 24, Shl = 26, And = 27, Or = 28, Xor = 29, IAdd = 37, ISub = 38,
};
enum Cmp : uint32_t {
    FLt = 1, FEq = 2, FLe = 3, FGt = 4, FGe = 6, FNe = 13, // unordered or not equal
    ILt = 129, IEq = 130, IGt = 132, INe = 133, IGe = 134, ULt = 193, UGt = 196, UGe = 198,
};

struct Encoder {
    Isa target;
    gpu::Vec<uint32_t>& code;
    bool ok = true;

    bool gfx11() const { return target == Isa::kGfx11; }

    void word(uint32_t w) {
        if (ok) ok = code.size() < gpu::shader::kMaxCode && code.push(w);
    }

    void v1(Vop1 op, uint32_t dst, uint32_t a) {
        word(0x7e000000u | dst << 17 | op << 9 | a);
        // GFX11 VALUTransUseHazard: the next VALU may immediately consume
        // this result. Wait for VA_VDST before any such consumer.
        if (gfx11() && op >= Exp && op <= Cos) word(0xbf880fffu);
    }
    void v2(Vop2 op, uint32_t dst, uint32_t a, uint32_t b) {
        uint32_t n = op;
        if (gfx11() && (op == UShr || op == IShr || op == Shl)) n = op == Shl ? 24 : op == UShr ? 25 : 26;
        word(n << 25 | dst << 17 | b << 9 | a);
    }
    void cmp(Cmp op, uint32_t a, uint32_t b) {
        uint32_t n = op;
        if (gfx11()) n = (op < ILt ? 16u : op < ULt ? 64u : 72u) + (op & 15u);
        word(0x7c000000u | n << 17 | b << 9 | a);
    }
    void mul_lo(uint32_t dst, uint32_t a, uint32_t b) {
        word((gfx11() ? 0xd72c0000u : 0xd5690000u) | dst);
        word(v(b) << 9 | a);
    }
    void scale(uint32_t dst, uint32_t mask_dst, uint32_t value, uint32_t den, uint32_t num) {
        word((gfx11() ? 0xd6fc0000u : 0xd56d0000u) | mask_dst << 8 | dst); // V_DIV_SCALE_F32
        word(v(value) | v(den) << 9 | v(num) << 18);
    }
    void fma(uint32_t dst, uint32_t a, uint32_t b, uint32_t c, bool neg_a = false) {
        word((gfx11() ? 0xd6130000u : 0xd54b0000u) | dst);
        word(v(a) | v(b) << 9 | c << 18 | (neg_a ? 1u << 29 : 0u));
    }
    void finish_div(uint32_t dst, uint32_t rem, uint32_t recip, uint32_t q, uint32_t den, uint32_t num) {
        word((gfx11() ? 0xd6370000u : 0xd56f0000u) | rem); // V_DIV_FMAS_F32
        word(v(rem) | v(recip) << 9 | v(q) << 18);
        word((gfx11() ? 0xd6270000u : 0xd55f0000u) | dst); // V_DIV_FIXUP_F32
        word(v(rem) | v(den) << 9 | v(num) << 18);
    }
    void copy(uint32_t dst, uint32_t src) {
        if (dst != src) v1(Mov, dst, v(src));
    }
    static uint32_t selector(uint32_t bits) {
        if (bits <= 64) return kZero + bits;
        if (bits >= 0xfffffff0u) return 192u - bits;
        switch (bits & 0x7fffffffu) {
        case 0x3f000000u: return 240 + (bits >> 31);
        case 0x3f800000u: return 242 + (bits >> 31);
        case 0x40000000u: return 244 + (bits >> 31);
        case 0x40800000u: return 246 + (bits >> 31);
        default: return bits == 0x3e22f983u ? 248 : kLit; // 1 / (2*pi)
        }
    }
    void imm(uint32_t dst, uint32_t bits) {
        const uint32_t a = selector(bits);
        v1(Mov, dst, a);
        if (a == kLit) word(bits);
    }
    void cmp_imm(Cmp op, uint32_t bits, uint32_t b) {
        const uint32_t a = selector(bits);
        cmp(op, a, b);
        if (a == kLit) word(bits);
    }
    void v2_imm(Vop2 op, uint32_t dst, uint32_t bits, uint32_t b) {
        const uint32_t a = selector(bits);
        v2(op, dst, a, b);
        if (a == kLit) word(bits);
    }

    void smov(uint32_t dst, uint32_t src) { word((gfx11() ? 0xbe800000u : 0xbe800300u) | dst << 16 | src); }
    void and_not(uint32_t dst, uint32_t a, uint32_t b) {
        word((gfx11() ? 0x91000000u : 0x8a000000u) | dst << 16 | b << 8 | a);
    }
    void mask(uint32_t save) { // S_AND_SAVEEXEC_B32
        word((gfx11() ? 0xbe802000u : 0xbe803c00u) | save << 16 | kVcc);
    }
    void narrow() { word(gfx11() ? 0x8b7e6a7eu : 0x877e6a7eu); } // EXEC &= VCC
    void before_branch() {
        // GFX10.1 LdsBranchVmemWARHazard. A branch between DS and VMEM
        // (either order) needs VS_CNT = 0 even when both accesses are reads.
        if (target == Isa::kGfx101) word(0xbbfd0000u);
    }
    void repeat(size_t start, bool scc = false) {
        before_branch();
        const size_t back = code.size() + 1 - start;
        if (back > 32768u) ok = false;
        // S_CBRANCH_SCC1 or S_CBRANCH_EXECNZ
        const uint32_t op = scc ? (gfx11() ? 0xbfa20000u : 0xbf850000u) : (gfx11() ? 0xbfa60000u : 0xbf890000u);
        word(op | static_cast<uint16_t>(0u - back));
    }
    void count_down(size_t start) {
        word(0x808b810bu); // S_SUB_U32 s11, s11, 1
        word(0xbf07800bu); // S_CMP_LG_U32 s11, 0
        repeat(start, true);
    }
    void vote_any(uint32_t dst) {
        word(gfx11() ? 0x8b0b6a7eu : 0x870b6a7eu); // S_AND_B32 s11, exec_lo, vcc_lo
        word(gfx11() ? 0x980b80c1u : 0x850b80c1u); // S_CSELECT_B32 s11, -1, 0
        v1(Mov, dst, 11);
    }
    void barrier() {
        before_branch();
        // Uniform workgroup control flow can pass through an inactive branch.
        word(gfx11() ? 0xbfa50001u : 0xbf880001u); // S_CBRANCH_EXECZ +1
        word(gfx11() ? 0xbfbd0000u : 0xbf8a0000u);
    }
    void end() { word(gfx11() ? 0xbfb00000u : 0xbf810000u); }

    // GFX10 legacy position, parameter and colour exports. DONE only on
    // the last position and colour, with a valid pixel mask for the latter.
    void export4(uint32_t target, uint32_t first) {
        const uint32_t flags = target == 0 ? 0x1800u : target == 12 ? 0x800u : 0;
        word(0xf800000fu | target << 4 | flags);
        word(first | (first + 1) << 8 | (first + 2) << 16 | (first + 3) << 24);
    }

    // Every memory instruction completes before the next use of its address,
    // descriptor or data. Stores have a separate VSCNT since RDNA 1.
    void wait_lgkm() { word(gfx11() ? 0xbf89fc07u : 0xbf8cc07fu); }
    void descriptor(bool uniform, uint32_t binding) {
        word(0xf4080300u | (uniform ? 1u : 0u)); // S_LOAD_DWORDX4 s[12:15], s[2:3] or s[0:1]
        word((gfx11() ? 0xf8000000u : 0xfa000000u) | binding * 16u);
        wait_lgkm();
    }
    void buffer(gpu::shader::Op op, gpu::shader::AtomOp atom, uint32_t addr, uint32_t data) {
        using gpu::shader::Op;
        // MUBUF OFFEN, V# s[12:15], SOFFSET = 0. GLC+DLC bypasses the per-CU
        // and per-array caches on loads. GLC on atomics requests the old value.
        constexpr uint32_t offsets[] = {2, 5, 7, 6, 8, 9, 10, 11, 0, 1};
        const bool store = op == Op::kStG;
        if (op == Op::kLdG) word(gfx11() ? 0xe0506000u : 0xe030d000u);
        else if (store) word(gfx11() ? 0xe0680000u : 0xe0701000u);
        else word((gfx11() ? 0xe0cc4000u : 0xe0c05000u) + (offsets[static_cast<unsigned>(atom)] << 18));
        word((gfx11() ? 0x80430000u : 0x80030000u) | data << 8 | addr);
        if (store) word(gfx11() ? 0xbc7c0000u : 0xbbfd0000u);
        else word(gfx11() ? 0xbf8903f7u : 0xbf8c3f70u);
    }
    void ds(gpu::shader::Op op, gpu::shader::AtomOp atom, uint32_t addr, uint32_t dst, uint32_t data, uint32_t cmpval) {
        using gpu::shader::Op;
        constexpr uint32_t ops[] = {32, 37, 38, 39, 40, 41, 42, 43, 45, 48};
        const uint32_t n = op == Op::kLdS ? 54 : op == Op::kStS ? 13 : ops[static_cast<unsigned>(atom)];
        word(0xd8000000u | n << 18);
        // DS_CMPST takes the comparison first, BUFFER_ATOMIC_CMPSWAP takes it second.
        const bool cas = op == Op::kAtomS && atom == gpu::shader::AtomOp::kCmpXchg;
        word(dst << 24 | (cas ? data << 16 | cmpval << 8 : data << 8) | addr);
        wait_lgkm();
    }
};

} // namespace fb::rdna::isa
