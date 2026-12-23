// Host test of the Adreno ir3 encoder, decoder and disassembler
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Without arguments: golden words, round trips, range and invalid encoding checks; --emit F,
// --compare F M (Mesa cross-check, see run_ir3_isa.sh) and --decode GPU HEX for one word.
#include "drivers/qcom-adreno/ir3_isa.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace usr { // the allocator of gpu::Vec
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

using namespace fb::adreno::ir3;

namespace {

constexpr Gen A6 = Gen::kA6xx, A7 = Gen::kA7xx;

int fails = 0, checks = 0;

bool type_is_half(Type t) { return t == Type::kF16 || t == Type::kU16 || t == Type::kS16 || t == Type::kU8; }

void check(bool ok, const std::string& what)
{
    ++checks;
    if (!ok) {
        ++fails;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

std::string hex(uint64_t w)
{
    char b[24];
    std::snprintf(b, sizeof(b), "%08" PRIx32 "_%08" PRIx32, static_cast<uint32_t>(w >> 32), static_cast<uint32_t>(w));
    return b;
}

std::string text(const Instr& in, Gen g)
{
    gpu::Vec<char> v;
    if (!disasm(in, g, v)) return "<disasm failed>";
    return std::string(v.data(), v.size());
}

bool enc64(const Instr& in, Gen g, uint64_t& w, const char** err = nullptr)
{
    uint32_t p[2];
    if (!encode(in, g, p, err)) return false;
    w = static_cast<uint64_t>(p[1]) << 32 | p[0];
    return true;
}

Status dec64(uint64_t w, Gen g, Instr& in)
{
    const uint32_t p[2] = {static_cast<uint32_t>(w), static_cast<uint32_t>(w >> 32)};
    return decode(p, g, in);
}

// Golden words of Mesa's src/freedreno/ir3/tests/disasm.c, read at run time from a local Mesa tree (not kept here):
// lines INSTR_6XX(hhhhhhhh_llllllll, "text") for gpu 630 and INSTR_7XX for a730. Words that set don't-care bits decode
// as reserved and are not expected to re-encode identically.
struct Golden {
    Gen gen;
    uint64_t w;
    std::string text;
};

std::vector<Golden> golden;

bool load_golden(const char* path)
{
    std::ifstream f(path);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        size_t p = line.find_first_not_of(" \t");
        if (p == std::string::npos || line.compare(p, 6, "INSTR_") != 0) continue;
        Gen g;
        if (line.compare(p, 10, "INSTR_6XX(") == 0) g = A6;
        else if (line.compare(p, 10, "INSTR_7XX(") == 0) g = A7;
        else continue;
        p += 10;
        if (line.size() < p + 17 || line[p + 8] != '_') continue;
        const std::string hi = line.substr(p, 8), lo = line.substr(p + 9, 8);
        if (hi.find_first_not_of("0123456789abcdef") != std::string::npos ||
            lo.find_first_not_of("0123456789abcdef") != std::string::npos)
            continue;
        const size_t q0 = line.find('"', p + 17);
        const size_t q1 = q0 == std::string::npos ? q0 : line.find('"', q0 + 1);
        if (q1 == std::string::npos) continue;
        golden.push_back({g, std::strtoull(hi.c_str(), nullptr, 16) << 32 | std::strtoull(lo.c_str(), nullptr, 16),
                          line.substr(q0 + 1, q1 - q0 - 1)});
    }
    return !golden.empty();
}

Instr mk(Op op)
{
    Instr in;
    in.op = op;
    return in;
}

struct Form {
    Gen gen;
    Instr in;
};

struct Forms {
    std::vector<Form>& f;
    void add(Gen g, const Instr& in) { f.push_back({g, in}); }
    void both(const Instr& in) { add(A6, in), add(A7, in); }
};

void forms_cat0(Forms& fs)
{
    auto both = [&](const Instr& in) { fs.both(in); };
    for (Op op : {Op::kNop, Op::kEnd, Op::kRet, Op::kEmit, Op::kCut, Op::kChmask, Op::kChsh, Op::kFlowRev, Op::kShpe,
                  Op::kPredt, Op::kPredf, Op::kPrede})
        both(mk(op));
    {
        Instr in = mk(Op::kNop);
        in.repeat = 7, in.sy = in.ss = in.jp = in.eq = true, in.eolm = in.eogm = in.eostsc = true;
        both(in);
        in = mk(Op::kKill), in.src[0] = p0(1, true), both(in);
        in = mk(Op::kJump), in.imm = -8, both(in);
        in = mk(Op::kCall), in.imm = 0x7fffffff, both(in);
        in = mk(Op::kBkt), in.imm = 3, both(in);
        in = mk(Op::kGetone), in.imm = 20, in.jp = true, both(in);
        in = mk(Op::kShps), in.imm = 21, both(in);
        in = mk(Op::kGetlast), in.size = 7, in.imm = -4, both(in);
        for (Op op : {Op::kBr, Op::kBany, Op::kBall}) {
            in = mk(op), in.src[0] = p0(3, op == Op::kBany), in.imm = -3, in.eq = true, both(in);
        }
        in = mk(Op::kBrao), in.src[0] = p0(0, true), in.src[1] = p0(2), in.imm = 7, both(in);
        in = mk(Op::kBraa), in.src[0] = p0(1), in.src[1] = p0(3, true), in.imm = 3, both(in);
        in = mk(Op::kBrac), in.index = 31, in.imm = 30, both(in);
    }
}

void forms_cat1(Forms& fs)
{
    auto both = [&](const Instr& in) { fs.both(in); };
    {
        auto mov = [&](Type st, Type dt, Reg d, Reg s) {
            Instr in = mk(Op::kMov);
            in.src_type = st, in.type = dt, in.dst[0] = d, in.src[0] = s;
            return in;
        };
        both(mov(Type::kF32, Type::kF32, gpr(0), cnst(8)));
        both(mov(Type::kF16, Type::kF16, hgpr(0), cnst(511, 3, true)));
        both(mov(Type::kS32, Type::kS16, hgpr(0), gpr(0)));
        both(mov(Type::kU8, Type::kU8_32, hgpr(3, 2), hgpr(1, 1)));
        both(mov(Type::kF32, Type::kU32, gpr(47, 3), gpr(5)));
        Instr in = mov(Type::kS32, Type::kS32, gpr(1), rel_const(17));
        in.ul = true, both(in);
        both(mov(Type::kS32, Type::kS32, gpr(1), rel_const(-512)));
        both(mov(Type::kF16, Type::kF16, hgpr(1), rel_gpr(0, true)));
        both(mov(Type::kF32, Type::kF32, gpr(1), rel_gpr(511)));
        both(mov(Type::kS32, Type::kS32, rel_gpr(4), gpr(2)));
        both(mov(Type::kS16, Type::kS16, rel_gpr(0, true), hgpr(1, 1)));
        both(mov(Type::kS32, Type::kS32, rel_gpr(255), gpr(2)));
        both(mov(Type::kS16, Type::kS16, a0x(), hgpr(0)));
        in = mov(Type::kS16, Type::kS16, a0x(), hgpr(0)), in.src[0].r = true, both(in);
        both(mov(Type::kU16, Type::kU16, gpr(61, 1), imm(0)));
        both(mov(Type::kU16, Type::kU16, gpr(61, 1), imm(17)));
        both(mov(Type::kU32, Type::kU32, p0(0), gpr(3)));
        both(mov(Type::kF32, Type::kF32, gpr(0), immf(0.5f)));
        both(mov(Type::kF32, Type::kF32, gpr(0), immf(-1.45676303f)));
        both(mov(Type::kF32, Type::kF32, gpr(0), immf(1e-30f)));
        both(mov(Type::kF32, Type::kF32, gpr(0), immf(123456789.0f)));
        both(mov(Type::kF32, Type::kF32, gpr(0), imm(0x7f800000)));
        both(mov(Type::kF32, Type::kF32, gpr(0), imm(static_cast<int32_t>(0xffc00000u))));
        both(mov(Type::kF32, Type::kF32, gpr(0), imm(1)));
        both(mov(Type::kF16, Type::kF16, hgpr(1, 1), imm(0x3900)));
        both(mov(Type::kF16, Type::kF16, hgpr(1, 1), imm(0x0001)));
        both(mov(Type::kF16, Type::kF16, hgpr(1, 1), imm(0x7bff)));
        both(mov(Type::kF16, Type::kF16, hgpr(1, 1), imm(0x2e66)));
        both(mov(Type::kS16, Type::kS16, hgpr(1, 1), imm(0xffff)));
        both(mov(Type::kU32, Type::kU32, gpr(1), imm(0x12345)));
        both(mov(Type::kU32, Type::kU32, gpr(1), imm(0x1000)));
        both(mov(Type::kS32, Type::kS32, gpr(1), imm(-7)));
        both(mov(Type::kU16, Type::kU16, hgpr(1), imm(65535)));
        in = mov(Type::kF32, Type::kF32, gpr(1, 1), cnst(260)), in.repeat = 1, in.src[0].r = true, both(in);
        for (uint8_t r = 0; r < 4; ++r) {
            in = mov(Type::kF32, Type::kS32, gpr(2), gpr(3)), in.round = r, in.sat = r == 2, both(in);
        }
        in = mov(Type::kF32, Type::kU32, gpr(1, 1), gpr(1, 1)), in.src[0].last = true, in.sy = in.ss = in.jp = true, both(in);
        in = mk(Op::kMovs), in.src_type = in.type = Type::kF32, in.dst[0] = gpr(48), in.src[0] = gpr(1), in.src[1] = imm(93), both(in);
        in = mk(Op::kMovs), in.src_type = in.type = Type::kS16, in.dst[0] = hgpr(48), in.src[0] = hgpr(2, 3);
        in.src[0].last = true, in.src[1] = a0x(), both(in);
        in = mk(Op::kSwz), in.src_type = in.type = Type::kU32;
        in.dst[0] = gpr(1), in.dst[1] = gpr(0, 3), in.src[0] = gpr(0, 1), in.src[1] = gpr(0, 2), both(in);
        in = mk(Op::kGat), in.src_type = Type::kF16, in.type = Type::kU32, in.dst[0] = gpr(1, 1);
        for (int i = 0; i < 4; ++i) in.src[i] = hgpr(static_cast<uint16_t>(i), 1);
        both(in);
        in = mk(Op::kSct), in.src_type = Type::kU32, in.type = Type::kF16, in.src[0] = gpr(0, 1);
        for (int i = 0; i < 4; ++i) in.dst[i] = hgpr(static_cast<uint16_t>(i + 1), 2);
        in.ul = true, both(in);
        for (uint8_t r = 0; r < 4; ++r) {
            in = mk(Op::kMovmsk), in.dst[0] = gpr(48), in.repeat = r, both(in);
        }
    }
}

void forms_cat2(Forms& fs)
{
    auto add = [&](Gen g, const Instr& in) { fs.add(g, in); };
    auto both = [&](const Instr& in) { fs.both(in); };
    {
        auto alu = [&](Op op, Reg d, Reg a, Reg b = Reg{}) {
            Instr in = mk(op);
            in.dst[0] = d, in.src[0] = a, in.src[1] = b;
            return in;
        };
        for (int op = static_cast<int>(Op::kAddF); op <= static_cast<int>(Op::kMsad); ++op) {
            const Op o = static_cast<Op>(op);
            const bool one = o == Op::kSignF || o == Op::kAbsnegF || (o >= Op::kFloorF && o <= Op::kTruncF) ||
                             o == Op::kAbsnegS || o == Op::kNotB || o == Op::kBfrevB || o == Op::kClzS ||
                             o == Op::kClzB || o == Op::kSetrm || o == Op::kCbitsB;
            const bool a7only = o >= Op::kMulFMul2 && o <= Op::kAddFDiv2;
            Instr in = one ? alu(o, gpr(2, 1), gpr(2, 1)) : alu(o, gpr(2, 1), gpr(2, 1), gpr(1, 2));
            if (o == Op::kBaryF || o == Op::kFlatB) in.src[0] = imm(0), in.ei = true;
            const bool cond = (o == Op::kCmpsF || o == Op::kCmpvF || o == Op::kCmpsU || o == Op::kCmpsS ||
                               o == Op::kCmpvU || o == Op::kCmpvS || a7only);
            if (cond) {
                for (int c = 0; c < 6; ++c) {
                    in.cond = static_cast<Cond>(c);
                    add(A7, in);
                    if (!a7only) add(A6, in);
                }
                continue;
            }
            add(A7, in);
            if (!a7only) add(A6, in);
            in.src[0].neg = true, in.src[0].abs = op & 1, in.dst[0] = hgpr(3), in.src[0].half = true;
            if (!one) in.src[1] = cnst(33, 2, true);
            add(A6, in);
        }
        Instr in = alu(Op::kAddF, hgpr(0, 2), gpr(0, 1), rel_const(33));
        both(in);
        in = alu(Op::kCmpsF, gpr(1), gpr(1), cnst(16)), in.src[0].abs = true, in.nop = 3, both(in);
        in = alu(Op::kBaryF, gpr(0, 2), imm(0), gpr(0)), in.ei = true, in.repeat = 2, in.src[0].r = true, both(in);
        in = alu(Op::kFlatB, gpr(0), imm(0), gpr(0)), in.ei = true, in.nop = 2, both(in);
        in = alu(Op::kAbsnegS, hgpr(0, 1), hgpr(0, 1)), in.src[0].abs = true, in.nop = 3, both(in);
        in = alu(Op::kAddS, hgpr(1, 3), hgpr(0), imm(-1, true)), in.nop = 3, both(in);
        in = alu(Op::kAddS, gpr(1, 3), gpr(0), imm(-1024)), both(in);
        in = alu(Op::kAddS, gpr(1, 3), gpr(0), imm(1023)), both(in);
        in = alu(Op::kCmpsF, p0(0), hgpr(1), flut(0, true)), in.cond = Cond::kNe, both(in);
        in = alu(Op::kAndB, p0(1), hgpr(0, 1), hgpr(0, 2)), both(in);
        in = alu(Op::kAndB, gpr(2, 1), gpr(2, 1), gpr(1, 2)), in.src[0].neg = true, in.src[1].abs = true, both(in);
        in = alu(Op::kAddF, hgpr(0, 2), hgpr(1, 2), cnst(8, 0, true)), in.repeat = 1, in.src[0].r = true;
        in.src[1].r = true, in.src[1].neg = true, both(in);
        in = alu(Op::kAddS, gpr(0, 1), gpr(0, 1), gpr(1)), in.sat = true, in.nop = 3, both(in);
        in = alu(Op::kSubU, hgpr(0), cnst(33, 2, true), rel_gpr(128, true)), in.src[1].neg = true, in.nop = 2, both(in);
        in = alu(Op::kSubU, gpr(0), rel_gpr(-512), rel_const(511)), both(in);
        in = alu(Op::kAddS, gpr(0), gpr(0), gpr(0, 1)), in.src[0].last = in.src[1].last = true, in.nop = 3, both(in);
        in = alu(Op::kCmpsU, gpr(61, 1), gpr(48, 1), cnst(1, 2)), both(in);
        in = alu(Op::kAddFMul2, gpr(3), gpr(1, 3), cnst(20, 3)), in.src[0].neg = true, add(A7, in);
        for (int i = 0; i < 16; ++i) {
            in = alu(Op::kAddF, gpr(1, 3), gpr(2), flut(i)), in.src[1].neg = i & 1, both(in);
            in = alu(Op::kMulF, hgpr(1), hgpr(1), flut(i, true)), in.sy = true, both(in);
        }
        in = alu(Op::kAddF, gpr(1, 3), flut(1023), gpr(2)), both(in);
        in = alu(Op::kMulF, gpr(1), gpr(2), gpr(3)), in.repeat = 3, in.sat = in.ul = in.ss = in.ei = true;
        in.src[0].r = in.src[1].r = true, both(in);
        in = alu(Op::kMaxF, gpr(63, 3), gpr(63, 3), cnst(511, 3)), both(in);
        in = alu(Op::kMinF, gpr(1), gpr(2), gpr(3)), in.nop = 1, both(in);
    }
}

void forms_cat3(Forms& fs)
{
    auto add = [&](Gen g, const Instr& in) { fs.add(g, in); };
    auto both = [&](const Instr& in) { fs.both(in); };
    {
        auto c3 = [&](Op op, Reg d, Reg a, Reg b, Reg c) {
            Instr in = mk(op);
            in.dst[0] = d, in.src[0] = a, in.src[1] = b, in.src[2] = c;
            return in;
        };
        for (int op = static_cast<int>(Op::kMadU16); op <= static_cast<int>(Op::kMadF32Div2); ++op) {
            const Op o = static_cast<Op>(op);
            const bool full = o == Op::kMadshU16 || o == Op::kMadshM16 || o == Op::kMadU24 || o == Op::kMadS24 ||
                              o == Op::kMadF32 || o == Op::kSelB32 || o == Op::kSelS32 || o == Op::kSelF32 ||
                              o == Op::kSadS32 || o == Op::kMadF32Mul2 || o == Op::kMadF32Div2;
            const bool a7only = o >= Op::kMadF16Mul2;
            const auto r = full ? gpr : hgpr;
            Instr in = c3(o, r(1, 1), cnst(12, 0, !full), r(1, 0), cnst(12, 1, !full));
            in.src[0].neg = true;
            add(A7, in);
            if (!a7only) add(A6, in);
            in = c3(o, full ? hgpr(2) : gpr(2), r(3, 1), r(4, 2), r(5, 3));
            in.src[1].neg = in.src[2].neg = true, in.sat = true, in.repeat = 2, in.src[0].r = in.src[1].r = in.src[2].r = true;
            add(A7, in);
            if (!a7only) add(A6, in);
        }
        Instr in = c3(Op::kSelB32, gpr(2, 1), cnst(38, 1), gpr(2, 1), cnst(38, 2));
        in.repeat = 1, in.src[1].r = true, both(in);
        in = c3(Op::kSelB32, gpr(1), rel_gpr(-3), gpr(0, 2), rel_const(511)), both(in);
        in = c3(Op::kMadshM16, gpr(0), gpr(0), gpr(0, 1), gpr(0, 2)), in.src[0].last = in.src[2].last = true, both(in);
        in = c3(Op::kSelB32, gpr(1, 2), gpr(1, 2), gpr(1, 3), gpr(2)), in.nop = 3, in.src[2].r = true, both(in);
        in = c3(Op::kMadF32, gpr(1), cnst(511, 3), gpr(63, 3), cnst(0)), in.ul = true, in.ss = true, both(in);
        in = c3(Op::kMadF32, p0(0), gpr(1), gpr(2), gpr(3)), both(in);
        for (Op o : {Op::kShrm, Op::kShlm, Op::kShrg, Op::kShlg, Op::kAndg}) {
            in = c3(o, hgpr(8), imm(8), hgpr(8), imm(12)), in.nop = 3, both(in);
            in = c3(o, gpr(23), gpr(0, 1), gpr(23), gpr(0, 2)), in.src[0].neg = true, both(in);
            in = c3(o, gpr(48, 3), imm(10), gpr(48, 1), imm(4095)), both(in);
            in = c3(o, hgpr(8), rel_const(5, true), hgpr(8), rel_const(10, true)), in.nop = 3, both(in);
            in = c3(o, gpr(8), rel_gpr(-5), gpr(8), gpr(9)), in.repeat = 3, in.src[1].r = in.src[2].r = true, both(in);
        }
        for (Op o : {Op::kDp2acc, Op::kDp4acc}) {
            in = c3(o, gpr(0, 2), gpr(0, 3), gpr(0, 3), gpr(0, 2)), in.nop = 3, in.mixed = true, in.sat = true, both(in);
            in = c3(o, gpr(0, 2), gpr(0, 3), gpr(0, 3), gpr(0, 2)), in.high = true, in.src[2].neg = true, both(in);
            in = c3(o, gpr(0, 2), gpr(0, 2), gpr(0, 3), rel_gpr(3)), in.sy = true, in.src[2].r = true, both(in);
        }
        for (Op o : {Op::kWmm, Op::kWmmAccu}) {
            in = c3(o, hgpr(0, 2), hgpr(0, 3), hgpr(0, 3), imm(2)), in.src[0].neg = true, in.nop = 3, both(in);
            in = c3(o, gpr(0, 2), gpr(0, 3), gpr(0, 3), imm(4095)), in.src[1].neg = true, both(in);
            in = c3(o, hgpr(0, 2), gpr(0, 3), gpr(0, 3), imm(2)), both(in);
            in = c3(o, p0(1), rel_gpr(-7), gpr(9), rel_const(3)), in.repeat = 1, in.src[0].r = true, both(in);
        }
    }
}

void forms_cat4(Forms& fs)
{
    auto both = [&](const Instr& in) { fs.both(in); };
    for (int op = static_cast<int>(Op::kRcp); op <= static_cast<int>(Op::kHexp2); ++op) {
        Instr in = mk(static_cast<Op>(op));
        in.dst[0] = gpr(2, 2), in.src[0] = gpr(0, 3);
        both(in);
        in.dst[0] = hgpr(2, 2), in.src[0] = hgpr(0, 3), in.src[0].abs = true, in.sat = true, in.ul = true;
        both(in);
        in.dst[0] = gpr(5), in.src[0] = cnst(100, 1, true), in.src[0].neg = true, in.repeat = 3, in.src[0].r = true;
        both(in);
        in = mk(static_cast<Op>(op)), in.dst[0] = gpr(5), in.src[0] = imm(-5), both(in);
        in = mk(static_cast<Op>(op)), in.dst[0] = gpr(5), in.src[0] = flut(5), both(in);
        in = mk(static_cast<Op>(op)), in.dst[0] = hgpr(5), in.src[0] = rel_const(-17), both(in);
    }
}

void forms_cat5(Forms& fs)
{
    auto add = [&](Gen g, const Instr& in) { fs.add(g, in); };
    auto both = [&](const Instr& in) { fs.both(in); };
    {
        auto tex = [&](Op op, Type t, uint8_t mask, Reg d, Reg a, Reg b = Reg{}) {
            Instr in = mk(op);
            in.type = t, in.wrmask = mask, in.dst[0] = d, in.src[0] = a, in.src[1] = b;
            return in;
        };
        for (int op = static_cast<int>(Op::kIsam); op <= static_cast<int>(Op::kRgetinfo); ++op) {
            const Op o = static_cast<Op>(op);
            const bool two = o == Op::kIsaml || o == Op::kSamb || o == Op::kSaml || o == Op::kConv || o == Op::kConvm;
            const bool none = o == Op::kGetbuf || o == Op::kGetinfo || o == Op::kRgetinfo;
            const bool samp = !(o == Op::kGetsize || o == Op::kGetbuf || o == Op::kGetpos || o == Op::kGetinfo ||
                                o == Op::kDsx || o == Op::kDsy || o == Op::kDsxpp1 || o == Op::kDsypp1 ||
                                o == Op::kRgetpos || o == Op::kRgetinfo);
            const bool texid = samp || o == Op::kGetsize || o == Op::kGetbuf || o == Op::kGetpos || o == Op::kGetinfo;
            Instr in = tex(o, Type::kF32, 15, gpr(1), none ? Reg{} : gpr(0, 2), two ? gpr(0, 3) : Reg{});
            in.samp = samp ? 3 : 0, in.tex = texid ? 2 : 0;
            both(in);
            in.type = Type::kF16, in.dst[0] = hgpr(1), in.wrmask = 9, in.sy = in.jp = true;
            if (!none) in.src[0] = hgpr(0, 2);
            if (two) in.src[1] = hgpr(0, 3);
            in.samp = samp ? 15 : 0, in.tex = texid ? 127 : 0;
            in.is3d = in.a = true;
            both(in);
            // descriptor modes: 0..5 take sampler/texture from src3, 6 and 7 are immediate
            for (uint8_t m = 0; m < 8; ++m) {
                Instr d = tex(o, Type::kU32, 1, gpr(3, 1), none ? Reg{} : gpr(5, 2), two ? gpr(6) : Reg{});
                d.desc = true, d.desc_mode = m, d.base = static_cast<uint8_t>(m == 4 || m == 0 ? 0 : (m + 3) & 7);
                if (m < 6)
                    d.src[2] = m == 0 || m == 4 ? hgpr(2) : gpr(2, 1);
                else if (m == 6)
                    d.samp = samp ? 9 : 0, d.tex = texid ? 7 : 0;
                Instr d6 = d, d7 = d;
                if (m == 7) d6.samp = samp ? 200 : 0, d7.tex = texid ? 201 : 0;
                add(A6, d6), add(A7, d7);
            }
        }
        Instr in;
        in = tex(Op::kSam, Type::kU8_32, 15, gpr(1), gpr(0, 2)), in.samp = in.tex = 6, both(in);
        in = tex(Op::kSam, Type::kF32, 15, gpr(1), gpr(0, 2), gpr(0)), in.clp = true, in.samp = in.tex = 6, both(in);
        in = tex(Op::kSam, Type::kF32, 15, gpr(1), gpr(0, 2), gpr(0)), in.o = true, in.p = true, in.sv = true, both(in);
        in = tex(Op::kSamb, Type::kU32, 15, gpr(1, 2), gpr(0, 2), gpr(1)), in.clp = true, in.desc = true;
        in.desc_mode = 6, in.samp = 1, both(in);
        in = tex(Op::kDsxpp1, Type::kU32, 1, gpr(1, 1), gpr(0)), in.p = true, both(in);
        in = tex(Op::kIsam, Type::kF32, 15, gpr(0, 2), gpr(0)), in.one_d = true, in.tex = 16, in.samp = 2, both(in);
        in = tex(Op::kIsam, Type::kU32, 15, gpr(1, 2), gpr(0, 1), imm(8)), in.sv = true, in.desc = true;
        in.desc_mode = 6, in.tex = 1, add(A7, in), add(A6, in);
        in = tex(Op::kIsam, Type::kU32, 15, gpr(1, 1), gpr(0), imm(255)), in.sv = true, in.desc = true, in.desc_mode = 5;
        in.src[2] = gpr(2, 1), both(in);
        in = tex(Op::kIsam, Type::kU32, 15, gpr(1, 1), gpr(0), gpr(3)), in.o = true, in.samp = 1, both(in);
        for (Op o : {Op::kImgHof, Op::kImgPcmn, Op::kImgBindless}) {
            const bool two = o != Op::kImgHof;
            in = tex(o, Type::kF32, 15, gpr(0), gpr(40), two ? gpr(40, 2) : Reg{});
            in.desc = true, in.desc_mode = 7;
            both(in);
            in.desc_mode = 6, in.tex = 10, in.samp = o == Op::kImgBindless ? 0 : 1, both(in);
            in.desc_mode = 1, in.tex = in.samp = 0, in.src[2] = gpr(0), in.ssd = o == Op::kImgBindless, both(in);
            in.desc = false, in.desc_mode = 0, in.src[2] = Reg{}, in.ssd = false, in.tex = 3, in.samp = o == Op::kImgBindless ? 0 : 4;
            both(in);
        }
        for (uint32_t w = 0; w < 4; ++w) {
            in = tex(Op::kBrcstActive, Type::kU32, 1, gpr(0, 2), gpr(0, 1)), in.size = w, both(in);
            in.type = Type::kF16, in.dst[0] = hgpr(1), in.src[0] = hgpr(2), in.is3d = true, both(in);
        }
        for (Op o : {Op::kQuadBrcst, Op::kQuadHoriz, Op::kQuadVert, Op::kQuadDiag}) {
            in = tex(o, Type::kU32, 1, gpr(1, 3), gpr(0), o == Op::kQuadBrcst ? gpr(0, 2) : Reg{}), in.sy = true, both(in);
        }
        both(mk(Op::kTcinv));
        in = mk(Op::kTcinv), in.sy = in.jp = true, both(in);
    }
}

void forms_cat6(Forms& fs)
{
    auto add = [&](Gen g, const Instr& in) { fs.add(g, in); };
    auto both = [&](const Instr& in) { fs.both(in); };
    {
        Instr in = mk(Op::kLdg);
        in.type = Type::kU32, in.dst[0] = gpr(1, 2), in.src[0] = gpr(1, 2), in.imm = 7, in.size = 1, both(in);
        in.imm = -4096, in.size = 7, both(in);
        in.imm = 4095, in.type = Type::kU16, in.dst[0] = hgpr(0, 3), both(in);
        in.imm = 0, in.type = Type::kU8, in.dst[0] = hgpr(0, 3), both(in);
        for (uint8_t sh = 0; sh < 4; ++sh)
            for (int32_t off = 0; off < 4; ++off)
                for (Type t : {Type::kF32, Type::kF16, Type::kU8}) {
                    in = mk(Op::kLdg), in.type = t, in.dst[0] = type_is_half(t) ? hgpr(4, 1) : gpr(4, 1);
                    in.src[0] = gpr(0, 2), in.src[1] = gpr(4, 1), in.imm = off, in.shift = sh, in.size = 4;
                    add(A6, in);
                    in.shift = 0, in.imm = off * 85;
                    add(A7, in);
                }
        in = mk(Op::kLdg), in.type = Type::kF16, in.dst[0] = hgpr(1, 2), in.src[0] = cnst(1, 2), in.src[1] = gpr(2, 3);
        in.imm = 32, in.size = 1, add(A7, in);

        in = mk(Op::kStg), in.type = Type::kS32, in.src[0] = gpr(0, 2), in.src[2] = gpr(8, 1), in.size = 3;
        for (int32_t off : {0, 5, 305, -1, -4096, 4095}) in.imm = off, both(in);
        for (uint8_t sh = 0; sh < 4; ++sh)
            for (int32_t off = 0; off < 4; ++off)
                for (Type t : {Type::kU32, Type::kU16, Type::kU8}) {
                    in = mk(Op::kStg), in.type = t, in.src[0] = gpr(2), in.src[1] = gpr(1), in.imm = off, in.shift = sh;
                    in.src[2] = type_is_half(t) ? hgpr(5) : gpr(5), in.size = 1;
                    add(A6, in);
                    in.shift = 0, in.imm = off * 85;
                    add(A7, in);
                }
        in = mk(Op::kStg), in.type = Type::kF32, in.src[0] = cnst(0, 2), in.src[1] = gpr(1, 3), in.src[2] = gpr(0, 3);
        in.imm = 4, in.size = 4, add(A7, in);

        in = mk(Op::kLdgK), in.cdst = 16, in.src[0] = gpr(48), in.imm = 208, in.src[1] = imm(1), both(in);
        in.cdst_a1 = true, in.cdst = 136, in.imm = -2352, in.src[1] = imm(256), both(in);
        in.cdst_a1 = false, in.cdst = 255, in.src[1] = gpr(15, 1), both(in);
        for (Op o : {Op::kLdl, Op::kLdp, Op::kLdlw}) {
            in = mk(o), in.type = Type::kU32, in.dst[0] = gpr(0, 1), in.src[0] = gpr(0, 1), in.size = 1, both(in);
            in.type = Type::kF16, in.dst[0] = hgpr(0, 2), in.imm = -12, in.size = 255, both(in);
            in.imm = 4095, both(in);
        }
        for (Op o : {Op::kStl, Op::kStp, Op::kStlw}) {
            in = mk(o), in.type = Type::kU32, in.src[0] = gpr(0, 2), in.src[1] = gpr(1), in.size = 1, both(in);
            in.type = Type::kU16, in.src[1] = hgpr(5, 1), in.imm = -176, in.size = 255, both(in);
            in.imm = 256, both(in);
            in.imm = 4095, both(in);
            in.imm = -4096, both(in);
        }
        in = mk(Op::kLdlv), in.type = Type::kU32, in.dst[0] = gpr(4, 1), in.size = 3, both(in);
        in.imm = 8191, in.type = Type::kF16, in.dst[0] = hgpr(1), in.sy = true, both(in);
        in = mk(Op::kStc), in.type = Type::kF32, in.cdst = 32, in.src[0] = gpr(0), in.size = 1, both(in);
        in.cdst_a1 = true, in.cdst = 255, in.size = 7, both(in);
        in = mk(Op::kStsc), in.type = Type::kF32, in.cdst = 366, in.src[0] = imm(16), in.size = 8, add(A7, in);
        in.cdst = 8191, in.src[0] = imm(255), in.size = 255, add(A7, in);

        for (uint8_t mode = 0; mode < 3; ++mode)
            for (bool bl : {false, true}) {
                in = mk(Op::kLdc), in.dst[0] = gpr(0, 1), in.src[0] = mode ? imm(255) : gpr(0);
                in.res = mode ? gpr(0, 1) : imm(mode * 7), in.mode = mode, in.bindless = bl, in.base = bl ? 5 : 0;
                in.comps = static_cast<uint8_t>(mode + 2), in.imm = mode, in.u = bl;
                both(in);
                in.imm = 0, in.op = Op::kLdcK, in.dst[0] = Reg{}, in.size = bl ? 256 : 4, in.u = false, both(in);
            }
        for (Op o : {Op::kGetspid, Op::kGetwid, Op::kGetfiberid}) {
            in = mk(o), in.dst[0] = gpr(1), both(in);
        }
        for (Op o : {Op::kResinfoB, Op::kResbase}) {
            in = mk(o), in.dst[0] = gpr(0), in.res = imm(0), in.dim = 2, both(in);
            in.mode = 2, in.res = gpr(0), in.bindless = true, in.base = 1, in.typed = true, in.dim = 4, in.comps = 4, both(in);
        }
        for (Op o : {Op::kLdibB, Op::kStibB}) {
            const bool st = o == Op::kStibB;
            for (Type t : {Type::kU32, Type::kF16, Type::kS32}) {
                in = mk(o), in.type = t;
                (st ? in.src[0] : in.dst[0]) = type_is_half(t) ? hgpr(0, 2) : gpr(0, 2);
                in.src[1] = gpr(0, 3), in.res = imm(1), in.comps = 3, in.bindless = true, both(in);
                in.has_off = true, in.imm = 29, in.res = gpr(3), in.mode = 1, in.base = 2, both(in);
                in.imm = 127, in.rck = true, in.mode = 2, in.typed = true, in.dim = 3, both(in);
                in.imm = 0, both(in);
            }
            for (int32_t off = 1; off < 128; ++off) {
                in = mk(o), in.type = Type::kU32, in.comps = 4, in.bindless = true, in.has_off = true, in.imm = off;
                (st ? in.src[0] : in.dst[0]) = gpr(2, 1), in.src[1] = gpr(5, 2), in.res = imm(4);
                both(in);
                const int lo = off & 31;
                if (lo == 4 || lo == 5 || lo == 11) continue;
                in.rck = true, in.mode = 2, in.res = gpr(1), both(in);
            }
        }
        for (int a = 0; a < 11; ++a) {
            const AtomicOp aop = static_cast<AtomicOp>(a);
            in = mk(Op::kAtomicL), in.aop = aop, in.dst[0] = gpr(0, 3), in.src[0] = gpr(0, 2), in.src[1] = gpr(0, 3);
            both(in);
            in.src[0] = imm(17), in.src[1] = imm(255), in.type = Type::kS32, in.typed = true, in.dim = 2, in.comps = 4, both(in);
            in.op = Op::kAtomicG, in.type = Type::kU8, both(in);
            in.src[0] = gpr(0), in.src[1] = gpr(0, 2), in.type = Type::kU32, both(in);
            if (aop == AtomicOp::kInc || aop == AtomicOp::kDec) continue;
            in = mk(Op::kAtomicB), in.aop = aop, in.type = Type::kS32, in.dst[0] = gpr(0, 3), in.src[1] = gpr(0, 1);
            in.res = imm(0), both(in);
            in.typed = true, in.dim = 2, in.mode = 2, in.res = gpr(1, 2), in.bindless = true, in.type = Type::kU8, both(in);
        }
        for (uint8_t m : {1, 2, 3, 6, 7}) {
            in = mk(Op::kShfl), in.index = m, in.type = Type::kU16, in.dst[0] = hgpr(3, 1), in.src[0] = hgpr(0, 1);
            in.src[1] = imm(5), both(in);
            in.type = Type::kU32, in.dst[0] = gpr(1, 2), in.src[0] = gpr(0), in.src[1] = gpr(48), both(in);
        }
        in = mk(Op::kRayIntersection), in.dst[0] = gpr(7, 2), in.src[0] = gpr(3, 3), in.src[1] = gpr(15);
        in.src[2] = gpr(1, 3), in.src[3] = gpr(18, 2), add(A7, in);
        in.src[0] = cnst(63, 3), add(A7, in);
    }
}

void forms_cat7(Forms& fs)
{
    auto add = [&](Gen g, const Instr& in) { fs.add(g, in); };
    auto both = [&](const Instr& in) { fs.both(in); };
    {
        for (int m = 0; m < 16; ++m) {
            for (Op o : {Op::kBar, Op::kFence}) {
                Instr in = mk(o);
                in.g = m & 1, in.l = m & 2, in.rd = m & 4, in.wr = m & 8, both(in);
            }
        }
        Instr in = mk(Op::kSleep);
        both(in), in.sleep_long = true, both(in);
        both(mk(Op::kIcinv));
        for (Op o : {Op::kDccln, Op::kDcinv, Op::kDcflu}) {
            in = mk(o), both(in), in.all = true, both(in);
        }
        add(A7, mk(Op::kCcinv)), add(A7, mk(Op::kLock)), add(A7, mk(Op::kUnlock));
        in = mk(Op::kLock), in.sy = in.ss = in.jp = true, add(A7, in);
        for (uint8_t scope = 0; scope < 4; ++scope) {
            for (int k = 0; k < 6; ++k) {
                const bool half = k & 1;
                in = mk(Op::kAlias), in.scope = scope, in.index = static_cast<uint8_t>(k * 3);
                in.dst[0] = scope == 1 ? gpr(7, 3) : half ? hgpr(40) : gpr(40);
                if (k < 2) in.src[0] = half ? hgpr(2, 1) : gpr(2, 1);
                else if (k < 4) in.src[0] = cnst(511, 3, half);
                else in.src[0] = imm(half ? 0x3c00 : static_cast<int32_t>(0xbfba7736u), half);
                add(A7, in);
                if (k >= 4) in.alias_b = true, add(A7, in);
            }
        }
    }
}

// Every opcode in one or more operand forms; each must encode, decode canonically and re-encode.
std::vector<Form> forms()
{
    std::vector<Form> f;
    Forms fs{f};
    forms_cat0(fs);
    forms_cat1(fs);
    forms_cat2(fs);
    forms_cat3(fs);
    forms_cat4(fs);
    forms_cat5(fs);
    forms_cat6(fs);
    forms_cat7(fs);
    return f;
}

// Words that must be rejected by the encoder: out of range values and forms the opcode cannot take.
struct Reject {
    Gen gen;
    Instr in;
    const char* why;
};

std::vector<Reject> rejects()
{
    std::vector<Reject> r;
    auto add = [&](Gen g, const Instr& in, const char* why) { r.push_back({g, in, why}); };
    auto alu = [](Op op, Reg d, Reg a, Reg b) {
        Instr in = mk(op);
        in.dst[0] = d, in.src[0] = a, in.src[1] = b;
        return in;
    };
    Instr in = alu(Op::kAddF, gpr(64), gpr(0), gpr(1));
    add(A6, in, "cat2 dst r64");
    add(A6, alu(Op::kAddF, gpr(0), cnst(512), gpr(1)), "cat2 c512");
    add(A6, alu(Op::kAddS, gpr(0), gpr(0), imm(1024)), "cat2 imm 1024");
    add(A6, alu(Op::kAddS, gpr(0), gpr(0), imm(-1025)), "cat2 imm -1025");
    add(A6, alu(Op::kAddS, gpr(0), rel_gpr(512), gpr(0)), "cat2 rel 512");
    add(A6, alu(Op::kAddF, gpr(0), hgpr(0), gpr(1)), "cat2 mixed precision");
    add(A6, alu(Op::kAddF, hgpr(62), gpr(0), gpr(1)), "half p0 destination");
    add(A6, alu(Op::kAddF, gpr(0), gpr(0), flut(1024)), "flut index 1024");
    in = alu(Op::kAddF, gpr(0), gpr(0), gpr(1)), in.repeat = 4, add(A6, in, "cat2 repeat 4");
    in = alu(Op::kAddF, gpr(0), gpr(0), gpr(1)), in.nop = 4, add(A6, in, "nop4");
    in = alu(Op::kAddF, gpr(0), gpr(0), gpr(1)), in.nop = 1, in.repeat = 1, add(A6, in, "nop with repeat");
    in = alu(Op::kAddF, gpr(0), gpr(0), gpr(1)), in.src[0].r = true, add(A6, in, "(r) without repeat");
    in = alu(Op::kAddF, gpr(0), gpr(0), gpr(1)), in.eq = true, add(A6, in, "(eq) on cat2");
    in = alu(Op::kSignF, gpr(0), gpr(0), gpr(1)), add(A6, in, "one source op with two");
    in = alu(Op::kAddF, gpr(0), gpr(0), Reg{}), add(A6, in, "missing source");
    in = alu(Op::kAddF, gpr(0), cnst(1), gpr(1)), in.src[0].last = true, add(A6, in, "(last) on const");
    in = alu(Op::kAddFMul2, gpr(0), gpr(0), gpr(1)), add(A6, in, "a7xx opcode on a6xx");
    in = alu(Op::kCmpsF, gpr(0), gpr(0), gpr(1)), in.cond = static_cast<Cond>(6), add(A6, in, "condition 6");

    in = mk(Op::kNop), in.repeat = 8, add(A6, in, "cat0 repeat 8");
    in = mk(Op::kNop), in.ul = true, add(A6, in, "(ul) on cat0");
    in = mk(Op::kBrac), in.index = 32, add(A6, in, "brac index 32");
    in = mk(Op::kGetlast), in.size = 8, add(A6, in, "getlast cluster 8");
    in = mk(Op::kKill), in.src[0] = gpr(0), add(A6, in, "kill on r0.x");
    in = mk(Op::kBr), add(A6, in, "br without predicate");

    in = mk(Op::kMov), in.dst[0] = gpr(0), in.src[0] = cnst(512), in.type = in.src_type = Type::kF32;
    add(A6, in, "mov c512");
    in.src[0] = gpr(0), in.src[0].neg = true, add(A6, in, "mov (neg)");
    in.src[0] = hgpr(0), add(A6, in, "mov precision");
    in.src[0] = rel_gpr(512), add(A6, in, "mov rel 512");
    in.src[0] = gpr(0), in.dst[0] = rel_gpr(256), add(A6, in, "mov rel dst 256");
    in.dst[0] = gpr(0), in.round = 4, add(A6, in, "round mode 4");
    in = mk(Op::kMovs), in.dst[0] = gpr(48), in.src[0] = gpr(1), in.src[1] = imm(128), in.type = in.src_type = Type::kF32;
    add(A7, in, "movs invocation 128");
    in = mk(Op::kSwz), in.dst[0] = gpr(0), in.dst[1] = gpr(1), in.src[0] = gpr(2), in.src[1] = hgpr(3);
    add(A6, in, "swz precision");
    in = mk(Op::kMovmsk), in.dst[0] = gpr(0), in.repeat = 4, add(A6, in, "movmsk w160");

    auto c3 = [](Op op, Reg d, Reg a, Reg b, Reg c) {
        Instr in = mk(op);
        in.dst[0] = d, in.src[0] = a, in.src[1] = b, in.src[2] = c;
        return in;
    };
    add(A6, c3(Op::kMadF32, gpr(0), gpr(0), cnst(1), gpr(1)), "cat3 src2 const");
    add(A6, c3(Op::kMadF32, gpr(0), hgpr(0), gpr(0), gpr(1)), "cat3 precision");
    add(A6, c3(Op::kMadF32, gpr(0), imm(1), gpr(0), gpr(1)), "mad immediate");
    add(A6, c3(Op::kShlg, gpr(0), imm(4096), gpr(0), gpr(1)), "shlg immediate 4096");
    add(A6, c3(Op::kShlg, gpr(0), cnst(1), gpr(0), gpr(1)), "shlg const");
    add(A6, c3(Op::kDp4acc, gpr(0), cnst(1), gpr(0), gpr(1)), "dp4acc const");
    in = c3(Op::kWmm, gpr(0), gpr(0), gpr(0), imm(1)), in.src[2].neg = true, add(A6, in, "wmm (neg) src3");
    add(A6, c3(Op::kWmm, gpr(0), imm(1), gpr(0), imm(1)), "wmm immediate src1");
    in = c3(Op::kMadF32, gpr(0), gpr(0), gpr(0), gpr(1)), in.src[0].abs = true, add(A6, in, "cat3 (abs)");
    add(A6, c3(Op::kMadF16Mul2, hgpr(0), hgpr(0), hgpr(0), hgpr(1)), "mad.f16.mul2 on a6xx");

    in = mk(Op::kRcp), in.dst[0] = gpr(0), in.src[0] = gpr(0), in.src[1] = gpr(1), add(A6, in, "rcp two sources");

    in = mk(Op::kSam), in.type = Type::kF32, in.wrmask = 15, in.dst[0] = gpr(0), in.src[0] = gpr(0), in.samp = 16;
    add(A6, in, "sampler 16");
    in.samp = 0, in.tex = 128, add(A6, in, "texture 128");
    in.tex = 0, in.wrmask = 16, add(A6, in, "write mask 16");
    in.wrmask = 15, in.dst[0] = hgpr(0), add(A6, in, "f32 result into half register");
    in.dst[0] = gpr(0), in.sat = true, add(A6, in, "(sat) on cat5");
    in.sat = false, in.ss = true, add(A6, in, "(ss) on cat5");
    in.ss = false, in.desc = true, in.desc_mode = 0, add(A6, in, "s2en without src3");
    in.src[2] = gpr(2), add(A6, in, "s2en uniform src3 full");
    in.desc_mode = 7, in.src[2] = Reg{}, in.tex = 3, add(A6, in, "a6xx a1.x mode with texture");
    in.tex = 0, in.samp = 3, add(A7, in, "a7xx a1.x mode with sampler");
    in.desc_mode = 6, in.samp = 16, add(A6, in, "bindless sampler 16");
    in = mk(Op::kGetsize), in.type = Type::kU32, in.wrmask = 1, in.dst[0] = gpr(0), in.src[0] = gpr(0), in.samp = 1;
    add(A6, in, "getsize with sampler");
    in = mk(Op::kIsam), in.type = Type::kU32, in.wrmask = 1, in.dst[0] = gpr(0), in.src[0] = gpr(0), in.src[1] = imm(256);
    add(A6, in, "isam offset 256");
    in = mk(Op::kBrcstActive), in.type = Type::kU32, in.wrmask = 1, in.dst[0] = gpr(0), in.src[0] = gpr(0), in.size = 4;
    add(A6, in, "brcst cluster code 4");

    in = mk(Op::kLdg), in.dst[0] = gpr(0), in.src[0] = gpr(0), in.imm = 4096, in.size = 1, add(A6, in, "ldg offset 4096");
    in.imm = 0, in.size = 8, add(A6, in, "ldg size 8");
    in.size = 1, in.src[1] = gpr(1), in.imm = 4, add(A6, in, "ldg.a offset 4 on a6xx");
    in.imm = 256, add(A7, in, "ldg.a offset 256 on a7xx");
    in.imm = 0, in.shift = 1, add(A7, in, "ldg.a shift on a7xx");
    in.shift = 4, add(A6, in, "ldg.a shift 4");
    in.shift = 0, in.src[0] = cnst(0), add(A6, in, "ldg.a const address on a6xx");
    in = mk(Op::kStl), in.src[0] = gpr(0), in.src[1] = gpr(1), in.imm = -4097, in.size = 1, add(A6, in, "stl offset -4097");
    in.imm = 0, in.size = 256, add(A6, in, "stl size 256");
    in.size = 1, in.ss = true, add(A6, in, "(ss) on cat6");
    in = mk(Op::kLdgK), in.src[0] = gpr(0), in.src[1] = imm(257), add(A6, in, "ldg.k load size 257");
    in.src[1] = imm(0), add(A6, in, "ldg.k load size 0");
    in = mk(Op::kStsc), in.src[0] = imm(1), in.cdst = 8192, add(A7, in, "stsc c[8192]");
    in.cdst = 0, add(A6, in, "stsc on a6xx");
    in = mk(Op::kStc), in.src[0] = gpr(0), in.cdst = 256, add(A6, in, "stc c[256]");
    in = mk(Op::kLdcK), in.src[0] = gpr(0), in.res = imm(0), in.size = 0, add(A6, in, "ldc.k size 0");
    in.size = 257, add(A6, in, "ldc.k size 257");
    in = mk(Op::kLdc), in.dst[0] = gpr(0), in.src[0] = gpr(0), in.res = imm(0), in.imm = 4, add(A6, in, "ldc offset 4");
    in.imm = 0, in.res = gpr(0), add(A6, in, "ldc imm mode with register index");
    in.res = imm(256), add(A6, in, "ldc index 256");
    in.res = imm(0), in.comps = 5, add(A6, in, "ldc 5 components");
    in = mk(Op::kLdibB), in.dst[0] = gpr(0), in.src[1] = gpr(1), in.res = imm(0), in.has_off = true, in.imm = 128;
    add(A6, in, "ldib offset 128");
    in.has_off = false, in.imm = 5, add(A6, in, "ldib offset without has_off");
    in.has_off = true, in.imm = 11, in.rck = true, add(A6, in, "ldib.rck offset 11 aliases stlw");
    in = mk(Op::kAtomicB), in.aop = AtomicOp::kInc, in.dst[0] = gpr(0), in.src[1] = gpr(1), in.res = imm(0);
    add(A6, in, "atomic.b.inc");
    in = mk(Op::kShfl), in.index = 4, in.dst[0] = gpr(0), in.src[0] = gpr(0), in.src[1] = imm(1), add(A6, in, "shfl mode 4");
    in = mk(Op::kRayIntersection), in.dst[0] = gpr(0), add(A6, in, "ray_intersection on a6xx");

    in = mk(Op::kAlias), in.dst[0] = gpr(0), in.src[0] = gpr(1), add(A6, in, "alias on a6xx");
    in.index = 16, add(A7, in, "alias table 16");
    in.index = 0, in.src[0] = rel_gpr(1), add(A7, in, "alias relative source");
    in.src[0] = hgpr(1), add(A7, in, "alias precision");
    in = mk(Op::kCcinv), add(A6, in, "ccinv on a6xx");
    in = mk(Op::kBar), in.repeat = 1, add(A6, in, "(rpt) on cat7");
    in = mk(Op::kCount), add(A6, in, "Op::kCount");
    return r;
}

// Words the decoder must reject (kInvalid) or flag (kReserved).
struct BadWord {
    Gen gen;
    uint64_t w;
    Status st;
    const char* why;
};

const BadWord kBad[] = {
    {A6, 0xffffffff'ffffffff, Status::kInvalid, "all ones"},
    {A6, 0x00820000'00000000, Status::kInvalid, "cat0 opcode 0x11"},
    {A6, 0x008000e0'00000000, Status::kInvalid, "cat0 branch type 7"},
    {A6, 0x06000000'00000000, Status::kInvalid, "cat0 opcode 12"},
    {A6, 0x00000800'00000000, Status::kReserved, "cat0 bit 43"},
    {A6, 0x00000018'00000000, Status::kInvalid, "nop bits 35..36"},
    {A6, 0x000c0000'00000000, Status::kReserved, "nop bits 50..51"},
    {A6, 0x22000000'00000000, Status::kInvalid, "cat1 opcode 1 (a8xx mov.r)"},
    {A6, 0x20644000'00000020, Status::kInvalid, "cat1 source mode 3"},
    {A6, 0x20244000'00100020, Status::kInvalid, "cat1 const with bits 11..31"},
    {A6, 0x20044000'00000120, Status::kInvalid, "cat1 GPR source bits 8..9"},
    {A6, 0x41000000'00000000, Status::kInvalid, "cat2 opcode 8"},
    {A6, 0x40a60000'00000000, Status::kInvalid, "cat2 cmps.f condition 6"},
    {A6, 0x40100000'00001800, Status::kInvalid, "cat2 source mode 3"},
    {A6, 0x40100000'00003800, Status::kInvalid, "cat2 source mode 7"},
    {A6, 0x40100000'00003000, Status::kReserved, "cat2 const with bit 13"},
    {A6, 0x46700009'00010009, Status::kReserved, "cat2 one source op with src2 bits"},
    {A6, 0x67800000'00002000, Status::kInvalid, "cat3 opcode 15 alt"},
    {A6, 0x62800000'00002000, Status::kInvalid, "cat3 mad.f16.mul2 on a6xx"},
    {A6, 0x81000000'00000000, Status::kInvalid, "cat4 opcode 8"},
    {A6, 0xa7800000'00000000, Status::kInvalid, "cat5 opcode 30"},
    {A6, 0xc1800000'00000000, Status::kInvalid, "cat6 opcode 6 (a3xx only)"},
    {A6, 0xc7420000'0cc00000, Status::kInvalid, "stsc on a6xx"},
    {A6, 0xc380941e'0703c079, Status::kInvalid, "ray_intersection on a6xx"},
    {A6, 0xc6e08000'00000000, Status::kInvalid, "shfl mode 4"},
    {A6, 0xe41401a0'bfba7736, Status::kInvalid, "alias on a6xx"},
    {A7, 0xe4180000'00000000, Status::kInvalid, "alias source type 3"},
    {A6, 0xe4800000'00000000, Status::kInvalid, "cat7 opcode 9"},
    {A6, 0xe0000000'00000000, Status::kInvalid, "bar without bit 49"},
    {A6, 0xf0420000'12345678, Status::kReserved, "bar with low bits"},
    {A6, 0x8010000a'00050003, Status::kReserved, "cat4 bits 16..31"},
    {A6, 0x8010000a'00000103, Status::kInvalid, "cat4 GPR source bits 8..9"},
    {A6, 0xc0060106'01818001, Status::kReserved, "ldg bit 40"},
    {A6, 0xa0c01f04'0cc20005, Status::kReserved, "cat5 bit 17"},
    {A6, 0xc0220200'0361b801, Status::kReserved, "ldib.b bit 0"},
};

uint64_t rng_state = 0x9e3779b97f4a7c15ull;
uint64_t rnd()
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

constexpr int kFuzzPerGen = 40000;

// Every word used by the checks above plus canonical re-encodings of random words.
struct Item {
    Gen gen;
    uint64_t w;
};

std::vector<Item> all_words()
{
    std::vector<Item> v;
    for (const Golden& g : golden) v.push_back({g.gen, g.w});
    rng_state = 0x2545f4914f6cdd1dull;
    for (const Form& f : forms()) {
        uint64_t w;
        if (!enc64(f.in, f.gen, w)) continue;
        v.push_back({f.gen, w});
        // near-valid words: one or two flipped bits
        for (int i = 0; i < 8; ++i) {
            const uint64_t r = rnd();
            v.push_back({f.gen, w ^ (uint64_t{1} << (r & 63)) ^ (i & 1 ? uint64_t{1} << ((r >> 8) & 63) : 0)});
        }
    }
    rng_state = 0x9e3779b97f4a7c15ull;
    for (Gen g : {A6, A7}) {
        for (int i = 0; i < kFuzzPerGen; ++i) {
            const uint64_t w = rnd();
            Instr in;
            v.push_back({g, w});
            if (dec64(w, g, in) == Status::kInvalid) continue;
            uint64_t c;
            if (enc64(in, g, c) && c != w) v.push_back({g, c});
        }
    }
    return v;
}

int gpu_id(Gen g) { return g == A6 ? 630 : 700; }

void run_golden()
{
    for (const Golden& g : golden) {
        Instr in;
        const Status st = dec64(g.w, g.gen, in);
        const std::string tag = hex(g.w) + " \"" + g.text + "\"";
        // Mesa prints words it cannot decode as "raw 0x..."
        if (g.text.compare(0, 6, "raw 0x") == 0) {
            check(st == Status::kInvalid, "golden invalid " + tag);
            continue;
        }
        check(st != Status::kInvalid, "golden status " + tag);
        if (st == Status::kInvalid) continue;
        const std::string t = text(in, g.gen);
        check(t == g.text, "golden text " + tag + " got \"" + t + "\"");
        uint64_t w = 0;
        check(enc64(in, g.gen, w) && (st == Status::kReserved || w == g.w), "golden re-encode " + tag + " got " + hex(w));
    }
    // disasm.c add_generated_tests: ldib.b/stib.b offsets alias the opcode field of other forms
    for (unsigned off = 1; off < 0x1f; ++off) {
        char st[96], ld[96];
        std::snprintf(st, sizeof(st), "stib.b.untyped.1d.u32.4.imm.base0 r2.y, r5.z+%u, 4", off);
        std::snprintf(ld, sizeof(ld), "ldib.b.untyped.1d.u32.4.imm.base0 r0.z, r0.y+%u, 0", off);
        const uint64_t ws = 0xc026080916e77100ull + (uint64_t{off} << 54), wl = 0xc026000201e1b100ull + (uint64_t{off} << 54);
        Instr a, b;
        check(dec64(ws, A6, a) == Status::kOk && text(a, A6) == st, std::string("generated ") + st);
        check(dec64(wl, A6, b) == Status::kOk && text(b, A6) == ld, std::string("generated ") + ld);
    }
}

void run_forms()
{
    size_t n = 0;
    bool seen[static_cast<size_t>(Op::kCount)] = {};
    for (const Form& f : forms()) {
        uint64_t w = 0;
        const char* err = nullptr;
        const std::string name = op_name(f.in.op);
        if (!enc64(f.in, f.gen, w, &err)) {
            check(false, "form " + name + " encode: " + (err ? err : "?"));
            continue;
        }
        seen[static_cast<size_t>(f.in.op)] = true;
        Instr d;
        const Status st = dec64(w, f.gen, d);
        const std::string want = text(f.in, f.gen), got = st == Status::kInvalid ? "<invalid>" : text(d, f.gen);
        check(st == Status::kOk, "form " + name + " " + hex(w) + " decode status");
        check(d.op == f.in.op, "form " + name + " " + hex(w) + " decoded as " + op_name(d.op));
        check(want == got, "form " + hex(w) + " text \"" + want + "\" vs decoded \"" + got + "\"");
        uint64_t w2 = 0;
        check(enc64(d, f.gen, w2) && w2 == w, "form " + want + " re-encode " + hex(w2) + " vs " + hex(w));
        ++n;
    }
    for (size_t i = 0; i < static_cast<size_t>(Op::kCount); ++i)
        check(seen[i], std::string("opcode without round trip form: ") + op_name(static_cast<Op>(i)));
    std::printf("round trip forms: %zu\n", n);
}

void run_rejects()
{
    for (const Reject& r : rejects()) {
        uint32_t w[2] = {0xdeadbeef, 0xdeadbeef};
        const char* err = nullptr;
        const bool ok = encode(r.in, r.gen, w, &err);
        check(!ok && err && *err, std::string("encoder accepted: ") + r.why);
        check(w[0] == 0xdeadbeef && w[1] == 0xdeadbeef, std::string("encoder wrote output on error: ") + r.why);
    }
    Emitter e(A7);
    Instr ok = mk(Op::kNop), bad = mk(Op::kNop);
    bad.repeat = 9;
    check(e.emit(ok) && e.count() == 1, "emitter first word");
    check(!e.emit(bad) && e.error() && e.count() == 1, "emitter stops on error");
    check(!e.emit(ok) && e.count() == 1, "emitter error is sticky");
    check(e.words()[0] == 0 && e.words()[1] == 0, "emitter word order");
}

void run_bad()
{
    for (const BadWord& b : kBad) {
        Instr in;
        const Status st = dec64(b.w, b.gen, in);
        check(st == b.st, std::string("decode status: ") + b.why + " " + hex(b.w));
    }
    // disasm_words: one line per instruction, raw for undecodable ones
    const uint32_t words[] = {0x00000004, 0x00800000, 0xffffffff, 0xffffffff, 0x0cc20005, 0xa0c01f04};
    gpu::Vec<char> v;
    disasm_words(words, 3, A6, v);
    const std::string s(v.data(), v.size());
    check(s == "br p0.x, #4\nraw 0xFFFFFFFFFFFFFFFF\nsam (f32)(xyzw)r1.x, r0.z, s#6, t#6\t; reserved bits set\n",
          "disasm_words output \"" + s + "\"");
}

// Every random word that decodes must re-encode to a canonical word that decodes to the same text.
void run_fuzz()
{
    rng_state = 0x9e3779b97f4a7c15ull;
    size_t ok = 0, reserved = 0;
    for (Gen g : {A6, A7}) {
        for (int i = 0; i < kFuzzPerGen; ++i) {
            const uint64_t w = rnd();
            Instr in, again;
            const Status st = dec64(w, g, in);
            if (st == Status::kInvalid) continue;
            (st == Status::kOk ? ok : reserved)++;
            uint64_t c = 0;
            if (!enc64(in, g, c)) {
                check(false, "fuzz re-encode " + hex(w));
                continue;
            }
            check(dec64(c, g, again) == Status::kOk && text(again, g) == text(in, g), "fuzz canonical " + hex(w) + " -> " + hex(c) + " \"" + text(in, g) + "\" vs \"" + text(again, g) + "\"");
        }
    }
    std::printf("fuzz: %zu canonical, %zu reserved of %d random words\n", ok, reserved, 2 * kFuzzPerGen);
}

int emit(const char* path)
{
    std::ofstream out(path);
    for (const Item& it : all_words()) out << gpu_id(it.gen) << " " << std::hex << it.w << std::dec << "\n";
    return out.good() ? 0 : 1;
}

// Compares with Mesa's isaspec decoder output (one line per word of the emit file).
int compare(const char* words, const char* mesa)
{
    std::ifstream wf(words), mf(mesa);
    std::string line, m;
    size_t same = 0, same_reserved = 0, differ = 0, differ_reserved = 0, reserved_raw = 0, invalid = 0, invalid_clean = 0, invalid_cond = 0, invalid_alias = 0;
    while (std::getline(wf, line) && std::getline(mf, m)) {
        unsigned id = 0;
        unsigned long long w = 0;
        if (std::sscanf(line.c_str(), "%u %llx", &id, &w) != 2) return 2;
        const Gen g = id >= 700 ? A7 : A6;
        Instr in;
        const Status st = dec64(w, g, in);
        if (st == Status::kInvalid) {
            ++invalid;
            if (m.rfind("raw ", 0) == 0 || m.find("\t;") != std::string::npos) continue;
            // cat2 conditions 6 and 7 are not in Mesa's #cond enum, which then prints the number
            const bool cond67 = (w >> 61) == 2 && (m.find(".6 ") != std::string::npos || m.find(".7 ") != std::string::npos);
            // alias: isaspec does not check the patterns inside <override> (SRC bits 8..31 / 11..31,
            // rt DST bits 37..39) and shows SRC_REG_TYPE 3 as immediate; both are rejected here
            const bool alias = (w >> 61) == 7 && ((w >> 55) & 15) == 8;
            if (cond67 || alias) {
                ++(cond67 ? invalid_cond : invalid_alias);
            } else if (++invalid_clean <= 40) {
                std::printf("INVALID %u %016llx\n  mesa: %s\n", id, w, m.c_str());
            }
            continue;
        }
        const std::string t = text(in, g), plain = m.substr(0, m.find("\t;"));
        if (st == Status::kOk && t == m) {
            ++same;
        } else if (st == Status::kReserved && m.rfind("raw ", 0) == 0) {
            if (++reserved_raw <= 40) std::printf("RAW %u %016llx\n  ir3:  %s\n", id, w, t.c_str());
        } else if (st == Status::kReserved && t == plain) {
            ++same_reserved;
        } else {
            size_t& n = st == Status::kOk ? differ : differ_reserved;
            if (++n <= 40) std::printf("DIFF %u %016llx %s\n  ir3:  %s\n  mesa: %s\n", id, w, st == Status::kOk ? "ok" : "reserved", t.c_str(), m.c_str());
        }
    }
    std::printf("mesa compare: %zu canonical identical, %zu differ; with reserved bits: %zu identical, %zu differ, "
                "%zu Mesa matches no encoding; %zu invalid here, %zu of them clean in Mesa (besides %zu cat2 conditions 6/7, %zu alias)\n",
                same, differ, same_reserved, differ_reserved, reserved_raw, invalid, invalid_clean, invalid_cond, invalid_alias);
    return differ || invalid_clean ? 1 : 0;
}

// Prints status, text and canonical re-encoding of one word
int decode_one(Gen g, uint64_t w)
{
    Instr in;
    const Status st = dec64(w, g, in);
    uint64_t c = 0;
    const char* err = nullptr;
    const bool ok = st != Status::kInvalid || in.op != Op::kNop ? enc64(in, g, c, &err) : false;
    std::printf("%s %s \"%s\" canonical %s%s%s\n", hex(w).c_str(), st == Status::kOk ? "ok" : st == Status::kReserved ? "reserved" : "invalid",
                text(in, g).c_str(), ok ? hex(c).c_str() : "-", err ? " error: " : "", err ? err : "");
    return st == Status::kInvalid;
}

} // namespace

int main(int argc, char** argv)
{
    // IR3_GOLDEN: Mesa's tests/disasm.c; without it only the own forms run
    if (const char* g = std::getenv("IR3_GOLDEN"); g && *g && !load_golden(g)) {
        std::printf("no golden words in %s\n", g);
        return 1;
    }
    if (argc == 3 && !std::strcmp(argv[1], "--emit")) return emit(argv[2]);
    if (argc == 4 && !std::strcmp(argv[1], "--compare")) return compare(argv[2], argv[3]);
    if (argc == 4 && !std::strcmp(argv[1], "--decode")) return decode_one(std::atoi(argv[2]) >= 700 ? A7 : A6, std::strtoull(argv[3], nullptr, 16));
    run_golden();
    run_forms();
    run_rejects();
    run_bad();
    run_fuzz();
    std::printf("%d of %d checks passed (%zu golden words + 60 generated)\n", checks - fails, checks, golden.size());
    return fails ? 1 : 0;
}
