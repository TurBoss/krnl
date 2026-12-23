// Adreno a6xx/a7xx ir3 shader instruction encoder, decoder and disassembler
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Field positions from Mesa src/freedreno/isa/ir3-common.xml and ir3-cat0..7.xml. A decoded word
// is re-encoded: differences only in open bits (dontcare()) give kReserved, others kInvalid.
#include "drivers/qcom-adreno/ir3_isa.h"

namespace fb::adreno::ir3 {
namespace {

using gpu::Vec;

enum Cls : uint8_t {
    k0None, k0Src1, k0Imm, k0Getlast, k0Br1, k0Br2, k0Brac,
    k1Mov, k1Movs, k1Multi, k1Movmsk,
    k2One, k2Two, k2Cond, k2Input,
    k3Fixed, k3Alt, k3Dp, k3Wmm,
    k4Sfu,
    k5Tex, k5Isam, k5Img, k5Brcst, k5Quad, k5Tcinv,
    k6Mem,
    k7Barrier, k7Data, k7Plain, k7Sleep, k7Fixed, k7Alias,
};

// OpInfo::flags: (not) instead of (neg) per cat2 source, full cat3 sources, cat5 operands
constexpr uint8_t kBnot1 = 1u, kBnot2 = 2u, kFullSrc = 4u, kHasSamp = 8u, kHasTex = 16u, kHasType = 32u;
constexpr uint8_t kSTY = kHasSamp | kHasTex | kHasType, kTY = kHasTex | kHasType;

// var: cat0 branch type, cat1 sub-opcode, cat2 bit 50, cat3 bit 13 | bit 46/42 << 1,
// cat5 variant, cat6 a6xx 6-bit opcode, cat7 fixed bits 45..54
struct OpInfo {
    const char* name;
    uint8_t cat, cls, opc;
    uint16_t var;
    uint8_t nsrc, flags;
    uint16_t gen;
};

constexpr OpInfo kOps[] = {
    {"nop", 0, k0None, 0x00, 0, 0, 0, 0},
    {"end", 0, k0None, 0x06, 0, 0, 0, 0},
    {"ret", 0, k0None, 0x04, 0, 0, 0, 0},
    {"emit", 0, k0None, 0x07, 0, 0, 0, 0},
    {"cut", 0, k0None, 0x08, 0, 0, 0, 0},
    {"chmask", 0, k0None, 0x09, 0, 0, 0, 0},
    {"chsh", 0, k0None, 0x0a, 0, 0, 0, 0},
    {"flow_rev", 0, k0None, 0x0b, 0, 0, 0, 0},
    {"shpe", 0, k0None, 0x18, 0, 0, 0, 0},
    {"predt", 0, k0None, 0x1d, 0, 0, 0, 0},
    {"predf", 0, k0None, 0x1e, 0, 0, 0, 0},
    {"prede", 0, k0None, 0x1f, 0, 0, 0, 0},
    {"kill", 0, k0Src1, 0x05, 0, 0, 0, 0},
    {"jump", 0, k0Imm, 0x02, 0, 0, 0, 0},
    {"call", 0, k0Imm, 0x03, 0, 0, 0, 0},
    {"bkt", 0, k0Imm, 0x10, 0, 0, 0, 0},
    {"getone", 0, k0Imm, 0x15, 0, 0, 0, 0},
    {"shps", 0, k0Imm, 0x17, 0, 0, 0, 0},
    {"getlast", 0, k0Getlast, 0x14, 0, 0, 0, 0},
    {"br", 0, k0Br1, 0x01, 0, 0, 0, 0},
    {"brao", 0, k0Br2, 0x01, 1, 0, 0, 0},
    {"braa", 0, k0Br2, 0x01, 2, 0, 0, 0},
    {"brac", 0, k0Brac, 0x01, 3, 0, 0, 0},
    {"bany", 0, k0Br1, 0x01, 4, 0, 0, 0},
    {"ball", 0, k0Br1, 0x01, 5, 0, 0, 0},

    {"mov", 1, k1Mov, 0, 0, 0, 0, 0},
    {"movs", 1, k1Movs, 0, 0, 0, 0, 0},
    {"swz", 1, k1Multi, 2, 0, 0, 0, 0},
    {"gat", 1, k1Multi, 2, 1, 0, 0, 0},
    {"sct", 1, k1Multi, 2, 2, 0, 0, 0},
    {"movmsk", 1, k1Movmsk, 3, 0, 0, 0, 0},

    {"add.f", 2, k2Two, 0, 0, 0, 0, 0},
    {"min.f", 2, k2Two, 1, 0, 0, 0, 0},
    {"max.f", 2, k2Two, 2, 0, 0, 0, 0},
    {"mul.f", 2, k2Two, 3, 0, 0, 0, 0},
    {"sign.f", 2, k2One, 4, 0, 0, 0, 0},
    {"cmps.f", 2, k2Cond, 5, 0, 0, 0, 0},
    {"absneg.f", 2, k2One, 6, 0, 0, 0, 0},
    {"cmpv.f", 2, k2Cond, 7, 0, 0, 0, 0},
    {"floor.f", 2, k2One, 9, 0, 0, 0, 0},
    {"ceil.f", 2, k2One, 10, 0, 0, 0, 0},
    {"rndne.f", 2, k2One, 11, 0, 0, 0, 0},
    {"rndaz.f", 2, k2One, 12, 0, 0, 0, 0},
    {"trunc.f", 2, k2One, 13, 0, 0, 0, 0},
    {"add.u", 2, k2Two, 16, 0, 0, 0, 0},
    {"add.s", 2, k2Two, 17, 0, 0, 0, 0},
    {"sub.u", 2, k2Two, 18, 0, 0, 0, 0},
    {"sub.s", 2, k2Two, 19, 0, 0, 0, 0},
    {"cmps.u", 2, k2Cond, 20, 0, 0, 0, 0},
    {"cmps.s", 2, k2Cond, 21, 0, 0, 0, 0},
    {"min.u", 2, k2Two, 22, 0, 0, 0, 0},
    {"min.s", 2, k2Two, 23, 0, 0, 0, 0},
    {"max.u", 2, k2Two, 24, 0, 0, 0, 0},
    {"max.s", 2, k2Two, 25, 0, 0, 0, 0},
    {"absneg.s", 2, k2One, 26, 0, 0, 0, 0},
    {"and.b", 2, k2Two, 28, 0, 0, kBnot1 | kBnot2, 0},
    {"or.b", 2, k2Two, 29, 0, 0, kBnot1 | kBnot2, 0},
    {"not.b", 2, k2One, 30, 0, 0, 0, 0},
    {"xor.b", 2, k2Two, 31, 0, 0, kBnot1 | kBnot2, 0},
    {"cmpv.u", 2, k2Cond, 33, 0, 0, 0, 0},
    {"cmpv.s", 2, k2Cond, 34, 0, 0, 0, 0},
    {"mul.f.mul2", 2, k2Cond, 35, 0, 0, 0, 700},
    {"add.f.mul2", 2, k2Cond, 36, 0, 0, 0, 700},
    {"mul.f.div2", 2, k2Cond, 37, 0, 0, 0, 700},
    {"add.f.div2", 2, k2Cond, 38, 0, 0, 0, 700},
    {"mul.u24", 2, k2Two, 48, 0, 0, 0, 0},
    {"mul.s24", 2, k2Two, 49, 0, 0, 0, 0},
    {"mull.u", 2, k2Two, 50, 0, 0, 0, 0},
    {"bfrev.b", 2, k2One, 51, 0, 0, kBnot1, 0},
    {"clz.s", 2, k2One, 52, 0, 0, kBnot1, 0},
    {"clz.b", 2, k2One, 53, 0, 0, kBnot1, 0},
    {"shl.b", 2, k2Two, 54, 0, 0, kBnot1, 0},
    {"shr.b", 2, k2Two, 55, 0, 0, kBnot1, 0},
    {"ashr.b", 2, k2Two, 56, 0, 0, 0, 0},
    {"bary.f", 2, k2Input, 57, 0, 0, 0, 0},
    {"flat.b", 2, k2Input, 57, 1, 0, 0, 0},
    {"mgen.b", 2, k2Two, 58, 0, 0, 0, 0},
    {"getbit.b", 2, k2Two, 59, 0, 0, kBnot1, 0},
    {"setrm", 2, k2One, 60, 0, 0, 0, 0},
    {"cbits.b", 2, k2One, 61, 0, 0, kBnot1, 0},
    {"shb", 2, k2Two, 62, 0, 0, 0, 0},
    {"msad", 2, k2Two, 63, 0, 0, 0, 0},

    {"mad.u16", 3, k3Fixed, 0, 0, 0, 0, 0},
    {"madsh.u16", 3, k3Fixed, 1, 0, 0, kFullSrc, 0},
    {"mad.s16", 3, k3Fixed, 2, 0, 0, 0, 0},
    {"madsh.m16", 3, k3Fixed, 3, 0, 0, kFullSrc, 0},
    {"mad.u24", 3, k3Fixed, 4, 0, 0, kFullSrc, 0},
    {"mad.s24", 3, k3Fixed, 5, 0, 0, kFullSrc, 0},
    {"mad.f16", 3, k3Fixed, 6, 0, 0, 0, 0},
    {"mad.f32", 3, k3Fixed, 7, 0, 0, kFullSrc, 0},
    {"sel.b16", 3, k3Fixed, 8, 0, 0, 0, 0},
    {"sel.b32", 3, k3Fixed, 9, 0, 0, kFullSrc, 0},
    {"sel.s16", 3, k3Fixed, 10, 0, 0, 0, 0},
    {"sel.s32", 3, k3Fixed, 11, 0, 0, kFullSrc, 0},
    {"sel.f16", 3, k3Fixed, 12, 0, 0, 0, 0},
    {"sel.f32", 3, k3Fixed, 13, 0, 0, kFullSrc, 0},
    {"sad.s16", 3, k3Fixed, 14, 0, 0, 0, 0},
    {"sad.s32", 3, k3Fixed, 15, 0, 0, kFullSrc, 0},
    {"mad.f16.mul2", 3, k3Fixed, 4, 1, 0, 0, 700},
    {"mad.f32.mul2", 3, k3Fixed, 5, 1, 0, kFullSrc, 700},
    {"mad.f16.div2", 3, k3Fixed, 6, 1, 0, 0, 700},
    {"mad.f32.div2", 3, k3Fixed, 7, 1, 0, kFullSrc, 700},
    {"shrm", 3, k3Alt, 8, 1, 0, 0, 0},
    {"shlm", 3, k3Alt, 9, 1, 0, 0, 0},
    {"shrg", 3, k3Alt, 10, 1, 0, 0, 0},
    {"shlg", 3, k3Alt, 11, 1, 0, 0, 0},
    {"andg", 3, k3Alt, 12, 1, 0, 0, 0},
    {"dp2acc", 3, k3Dp, 13, 1, 0, 0, 0},
    {"dp4acc", 3, k3Dp, 13, 3, 0, 0, 0},
    {"wmm", 3, k3Wmm, 14, 1, 0, 0, 0},
    {"wmm.accu", 3, k3Wmm, 14, 3, 0, 0, 0},

    {"rcp", 4, k4Sfu, 0, 0, 0, 0, 0},
    {"rsq", 4, k4Sfu, 1, 0, 0, 0, 0},
    {"log2", 4, k4Sfu, 2, 0, 0, 0, 0},
    {"exp2", 4, k4Sfu, 3, 0, 0, 0, 0},
    {"sin", 4, k4Sfu, 4, 0, 0, 0, 0},
    {"cos", 4, k4Sfu, 5, 0, 0, 0, 0},
    {"sqrt", 4, k4Sfu, 6, 0, 0, 0, 0},
    {"hrsq", 4, k4Sfu, 9, 0, 0, 0, 0},
    {"hlog2", 4, k4Sfu, 10, 0, 0, 0, 0},
    {"hexp2", 4, k4Sfu, 11, 0, 0, 0, 0},

    {"isam", 5, k5Isam, 0, 0, 1, kSTY, 0},
    {"isaml", 5, k5Tex, 1, 0, 2, kSTY, 0},
    {"isamm", 5, k5Tex, 2, 0, 1, kSTY, 0},
    {"sam", 5, k5Tex, 3, 0, 1, kSTY, 0},
    {"samb", 5, k5Tex, 4, 0, 2, kSTY, 0},
    {"saml", 5, k5Tex, 5, 0, 2, kSTY, 0},
    {"samgq", 5, k5Tex, 6, 0, 1, kSTY, 0},
    {"getlod", 5, k5Tex, 7, 0, 1, kSTY, 0},
    {"conv", 5, k5Tex, 8, 0, 2, kSTY, 0},
    {"convm", 5, k5Tex, 9, 0, 2, kSTY, 0},
    {"getsize", 5, k5Tex, 10, 0, 1, kTY, 0},
    {"getbuf", 5, k5Tex, 11, 0, 0, kTY, 0},
    {"getpos", 5, k5Tex, 12, 0, 1, kTY, 0},
    {"getinfo", 5, k5Tex, 13, 0, 0, kTY, 0},
    {"dsx", 5, k5Tex, 14, 0, 1, kHasType, 0},
    {"dsy", 5, k5Tex, 15, 0, 1, kHasType, 0},
    {"gather4r", 5, k5Tex, 16, 0, 1, kSTY, 0},
    {"gather4g", 5, k5Tex, 17, 0, 1, kSTY, 0},
    {"gather4b", 5, k5Tex, 18, 0, 1, kSTY, 0},
    {"gather4a", 5, k5Tex, 19, 0, 1, kSTY, 0},
    {"samgp0", 5, k5Tex, 20, 0, 1, kSTY, 0},
    {"samgp1", 5, k5Tex, 21, 0, 1, kSTY, 0},
    {"samgp2", 5, k5Tex, 22, 0, 1, kSTY, 0},
    {"samgp3", 5, k5Tex, 23, 0, 1, kSTY, 0},
    {"dsxpp.1", 5, k5Tex, 24, 0, 1, 0, 0},
    {"dsypp.1", 5, k5Tex, 25, 0, 1, 0, 0},
    {"rgetpos", 5, k5Tex, 26, 0, 1, kHasType, 0},
    {"rgetinfo", 5, k5Tex, 27, 0, 0, kHasType, 0},
    {"tcinv", 5, k5Tcinv, 28, 0, 0, 0, 0},
    {"img_bindless.hof", 5, k5Img, 29, 0, 1, kSTY, 0},
    {"img_bindless.pcmn", 5, k5Img, 29, 1, 2, kSTY, 0},
    {"img_bindless", 5, k5Img, 29, 2, 2, kTY, 0},
    {"brcst.active", 5, k5Brcst, 31, 4, 1, kHasType, 0},
    {"quad_shuffle.brcst", 5, k5Quad, 31, 0, 2, kHasType, 0},
    {"quad_shuffle.horiz", 5, k5Quad, 31, 1, 1, kHasType, 0},
    {"quad_shuffle.vert", 5, k5Quad, 31, 2, 1, kHasType, 0},
    {"quad_shuffle.diag", 5, k5Quad, 31, 3, 1, kHasType, 0},

    {"ldg", 6, k6Mem, 0, 0, 0, 0, 0},
    {"ldg.k", 6, k6Mem, 0, 0, 0, 0, 0},
    {"stg", 6, k6Mem, 3, 0, 0, 0, 0},
    {"ldl", 6, k6Mem, 1, 0, 0, 0, 0},
    {"ldp", 6, k6Mem, 2, 0, 0, 0, 0},
    {"ldlw", 6, k6Mem, 10, 0, 0, 0, 0},
    {"stl", 6, k6Mem, 4, 0, 0, 0, 0},
    {"stp", 6, k6Mem, 5, 0, 0, 0, 0},
    {"stlw", 6, k6Mem, 11, 0, 0, 0, 0},
    {"ldlv", 6, k6Mem, 31, 0, 0, 0, 0},
    {"stc", 6, k6Mem, 28, 0, 0, 0, 0},
    {"stsc", 6, k6Mem, 29, 0, 0, 0, 700},
    {"ldc", 6, k6Mem, 0, 0x1e, 0, 0, 0},
    {"ldc.k", 6, k6Mem, 0, 0x1e, 0, 0, 0},
    {"getspid", 6, k6Mem, 0, 0x24, 0, 0, 0},
    {"getwid", 6, k6Mem, 0, 0x25, 0, 0, 0},
    {"getfiberid", 6, k6Mem, 0, 0x26, 0, 0, 0},
    {"resinfo.b", 6, k6Mem, 0, 0x0f, 0, 0, 0},
    {"resbase", 6, k6Mem, 0, 0x0c, 0, 0, 0},
    {"ldib.b", 6, k6Mem, 0, 0x06, 0, 0, 0},
    {"stib.b", 6, k6Mem, 0, 0x1d, 0, 0, 0},
    {"atomic", 6, k6Mem, 16, 0, 0, 0, 0},
    {"atomic.g", 6, k6Mem, 16, 0, 0, 0, 0},
    {"atomic.b", 6, k6Mem, 0, 0x10, 0, 0, 0},
    {"shfl", 6, k6Mem, 27, 0, 0, 0, 0},
    {"ray_intersection", 6, k6Mem, 14, 0, 0, 0, 700},

    {"bar", 7, k7Barrier, 0, 0, 0, 0, 0},
    {"fence", 7, k7Barrier, 1, 0, 0, 0, 0},
    {"sleep", 7, k7Sleep, 2, 0, 0, 0, 0},
    {"icinv", 7, k7Plain, 3, 0, 0, 0, 0},
    {"dccln", 7, k7Data, 4, 0, 0, 0, 0},
    {"dcinv", 7, k7Data, 5, 0, 0, 0, 0},
    {"dcflu", 7, k7Data, 6, 0, 0, 0, 0},
    {"ccinv", 7, k7Fixed, 5, 0x290, 0, 0, 700},
    {"lock", 7, k7Fixed, 7, 0x210, 0, 0, 700},
    {"unlock", 7, k7Fixed, 7, 0x250, 0, 0, 700},
    {"alias", 7, k7Alias, 8, 0, 0, 0, 700},
};
static_assert(sizeof(kOps) / sizeof(kOps[0]) == static_cast<size_t>(Op::kCount));

constexpr char kSwz[] = "xyzw";
constexpr const char* kTypeName[8] = {"f16", "f32", "u16", "u32", "s16", "s32", "u8", "u8_32"};
constexpr const char* kCondName[6] = {"lt", "le", "gt", "ge", "eq", "ne"};
constexpr const char* kWrmask[16] = {"", "x", "y", "xy", "z", "xz", "yz", "xyz",
                                     "w", "xw", "yw", "xyw", "zw", "xzw", "yzw", "xyzw"};
constexpr const char* kFlut[12] = {"(0.0)", "(0.5)", "(1.0)", "(2.0)", "(e)", "(pi)", "(1/pi)",
                                   "(1/log2(e))", "(log2(e))", "(1/log2(10))", "(log2(10))", "(4.0)"};
constexpr const char* kRound[4] = {"", "(even)", "(pos_infinity)", "(neg_infinity)"};
constexpr const char* kAbsneg[4] = {"", "(neg)", "(abs)", "(absneg)"};
constexpr const char* kAtomic[11] = {"add", "sub", "xchg", "inc", "dec", "cmpxchg", "min", "max", "and", "or", "xor"};
constexpr const char* kMode[3] = {"imm", "uniform", "nonuniform"};
constexpr const char* kShfl[8] = {nullptr, "xor", "up", "down", nullptr, nullptr, "rup", "rdown"};
constexpr const char* kScope[4] = {"tex", "rt", "mem", "mem"};

const OpInfo& info(Op op) { return kOps[static_cast<size_t>(op)]; }
bool is_op(const Instr& in, Op op) { return in.op == op; }
bool type_half(Type t) { return t == Type::kF16 || t == Type::kU16 || t == Type::kS16 || t == Type::kU8; }
// cat1 additionally treats type 7 as a half (s8) type
bool c1_half(Type t) { return type_half(t) || t == Type::kU8_32; }
bool special(uint16_t num) { return (num >> 2) >= 61u; }
bool is_p0(uint16_t num) { return (num >> 2) == 62u; }
// cat5 descriptor modes 1, 2, 3, 5, 6 and 7 are bindless
bool bindless_mode(uint8_t m) { return m != 0u && m != 4u; }

struct Enc {
    uint64_t w = 0;
    const char* err = nullptr;

    bool fail(const char* what) {
        if (!err) err = what;
        return false;
    }
    void bit(unsigned pos, bool b) { w |= static_cast<uint64_t>(b) << pos; }
    bool u(unsigned lo, unsigned n, int64_t v, const char* what) {
        if (v < 0 || v >= (int64_t{1} << n)) return fail(what);
        w |= static_cast<uint64_t>(v) << lo;
        return true;
    }
    bool s(unsigned lo, unsigned n, int64_t v, const char* what) {
        const int64_t h = int64_t{1} << (n - 1);
        if (v < -h || v >= h) return fail(what);
        w |= (static_cast<uint64_t>(v) & ((uint64_t{1} << n) - 1u)) << lo;
        return true;
    }
    bool gpr(unsigned lo, const Reg& r, const char* what) {
        if (r.kind != Kind::kGpr) return fail(what);
        return u(lo, 8, r.num, what);
    }
    bool none(const Reg& r, const char* what) { return r.kind == Kind::kNone || fail(what); }
};

struct Dec {
    uint64_t w;
    uint32_t u(unsigned lo, unsigned n) const { return static_cast<uint32_t>((w >> lo) & ((uint64_t{1} << n) - 1u)); }
    int32_t s(unsigned lo, unsigned n) const {
        const uint32_t m = 1u << (n - 1);
        return static_cast<int32_t>((u(lo, n) ^ m) - m);
    }
    bool b(unsigned pos) const { return (w >> pos) & 1u; }
};

Reg dgpr(uint32_t num, bool half = false)
{
    Reg r = gpr(0);
    r.num = static_cast<uint16_t>(num);
    r.half = half;
    return r;
}

Reg dconst(uint32_t num, bool half = false)
{
    Reg r = cnst(0, 0, half);
    r.num = static_cast<uint16_t>(num);
    return r;
}

const OpInfo* find(uint8_t cat, uint32_t opc, uint32_t var, Gen gen, Op& op)
{
    for (size_t i = 0; i < static_cast<size_t>(Op::kCount); ++i) {
        const OpInfo& oi = kOps[i];
        if (oi.cat == cat && oi.opc == opc && oi.var == var && oi.gen <= static_cast<uint16_t>(gen)) {
            op = static_cast<Op>(i);
            return &oi;
        }
    }
    return nullptr;
}

// cat0 ----------------------------------------------------------------------------------

bool enc_pred(Enc& e, const Reg& s, unsigned inv, unsigned comp)
{
    if (s.kind != Kind::kGpr || !is_p0(s.num)) return e.fail("cat0: source must be p0.c");
    e.bit(inv, s.neg);
    e.w |= static_cast<uint64_t>(s.num & 3u) << comp;
    return true;
}

bool enc_cat0(Enc& e, const Instr& in, const OpInfo& oi)
{
    e.w |= static_cast<uint32_t>(in.imm);
    if (!e.u(40, 3, in.repeat, "cat0: repeat out of range")) return false;
    e.bit(48, in.eq);
    e.w |= static_cast<uint64_t>(oi.opc & 15u) << 55;
    e.bit(49, oi.opc >> 4);
    e.w |= static_cast<uint64_t>(oi.var) << 37;
    switch (oi.cls) {
    case k0None:
        e.bit(32, in.eolm), e.bit(33, in.eogm), e.bit(34, in.eostsc);
        return true;
    case k0Src1:
    case k0Br1:
        return enc_pred(e, in.src[0], 52, 53);
    case k0Br2:
        return enc_pred(e, in.src[0], 52, 53) && enc_pred(e, in.src[1], 45, 46);
    case k0Getlast:
        return e.u(52, 3, in.size, "getlast: cluster code out of range");
    case k0Brac:
        return e.u(32, 5, in.index, "brac: index out of range");
    default:
        return true;
    }
}

void dec_cat0(const Dec& d, const OpInfo& oi, Instr& in)
{
    in.imm = d.s(0, 32);
    in.repeat = static_cast<uint8_t>(d.u(40, 3));
    in.eq = d.b(48);
    switch (oi.cls) {
    case k0None:
        in.eolm = d.b(32), in.eogm = d.b(33), in.eostsc = d.b(34);
        break;
    case k0Br2:
        in.src[1] = p0(static_cast<uint8_t>(d.u(46, 2)), d.b(45));
        [[fallthrough]];
    case k0Src1:
    case k0Br1:
        in.src[0] = p0(static_cast<uint8_t>(d.u(53, 2)), d.b(52));
        break;
    case k0Getlast:
        in.size = d.u(52, 3);
        break;
    case k0Brac:
        in.index = static_cast<uint8_t>(d.u(32, 5));
        break;
    default:
        break;
    }
}

// cat1 ----------------------------------------------------------------------------------

bool enc_c1dst(Enc& e, const Reg& d, Type t)
{
    if (d.kind == Kind::kRelGpr) {
        if (d.half != c1_half(t)) return e.fail("cat1: destination precision differs from type");
        e.bit(49, true);
        return e.u(32, 8, d.val, "cat1: relative destination offset out of range");
    }
    if (d.kind != Kind::kGpr) return e.fail("cat1: destination must be a GPR");
    if (d.half != c1_half(t) && !special(d.num)) return e.fail("cat1: destination precision differs from type");
    return e.u(32, 8, d.num, "cat1: destination out of range");
}

bool enc_c1src(Enc& e, const Reg& s, Type t)
{
    const bool h = c1_half(t);
    if (s.neg || s.abs) return e.fail("cat1: no source modifiers");
    if (s.last && s.kind != Kind::kGpr) return e.fail("(last) only on GPR sources");
    if (s.kind != Kind::kImm && s.kind != Kind::kGpr && s.half != h) return e.fail("cat1: source precision differs from type");
    e.bit(43, s.r);
    switch (s.kind) {
    case Kind::kImm:
        e.w |= static_cast<uint32_t>(s.val);
        e.bit(54, true);
        return true;
    case Kind::kConst:
        e.bit(53, true);
        return e.u(0, 11, s.num, "cat1: const out of range");
    case Kind::kGpr:
        if (s.half != h && !special(s.num)) return e.fail("cat1: source precision differs from type");
        e.bit(10, s.last);
        return e.u(0, 8, s.num, "cat1: source out of range");
    case Kind::kRelGpr:
    case Kind::kRelConst:
        e.bit(10, s.kind == Kind::kRelConst), e.bit(11, true);
        return e.s(0, 10, s.val, "cat1: relative offset out of range");
    default:
        return e.fail("cat1: invalid source");
    }
}

bool enc_multi(Enc& e, unsigned lo, const Reg& r, bool half)
{
    if (r.kind != Kind::kGpr || r.half != half || r.r || r.last || r.neg || r.abs)
        return e.fail("swz/gat/sct: operand must be a plain GPR of the type's precision");
    return e.u(lo, 8, r.num, "swz/gat/sct: register out of range");
}

bool enc_cat1(Enc& e, const Instr& in, const OpInfo& oi)
{
    e.bit(42, in.sat);
    e.w |= static_cast<uint64_t>(oi.opc) << 57;
    if (!e.u(55, 2, in.round, "cat1: round mode out of range")) return false;
    if (oi.cls == k1Movmsk) {
        e.w |= 3ull << 46 | 3ull << 50;
        return e.u(40, 2, in.repeat, "movmsk: repeat out of range") && enc_c1dst(e, in.dst[0], Type::kU32);
    }
    e.w |= static_cast<uint64_t>(in.type) << 46 | static_cast<uint64_t>(in.src_type) << 50;
    if (oi.cls == k1Multi) {
        if (in.repeat) return e.fail("swz/gat/sct: no repeat");
        e.w |= static_cast<uint64_t>(oi.var) << 40;
        const bool sh = c1_half(in.src_type), dh = c1_half(in.type);
        bool ok = enc_multi(e, 32, in.dst[0], dh) && enc_multi(e, 0, in.src[0], sh);
        if (is_op(in, Op::kSwz))
            return ok && enc_multi(e, 8, in.src[1], sh) && enc_multi(e, 16, in.dst[1], dh);
        for (unsigned i = 1; i < 4; ++i)
            ok = ok && (is_op(in, Op::kGat) ? enc_multi(e, 8 * i, in.src[i], sh) : enc_multi(e, 8 * i, in.dst[i], dh));
        return ok;
    }
    if (!e.u(40, 2, in.repeat, "cat1: repeat out of range") || !enc_c1dst(e, in.dst[0], in.type)) return false;
    if (oi.cls == k1Mov) return enc_c1src(e, in.src[0], in.src_type) && e.none(in.src[1], "mov: one source");
    const Reg& s = in.src[0];
    if (s.kind != Kind::kGpr || s.neg || s.abs) return e.fail("movs: source must be a GPR");
    if (s.half != c1_half(in.src_type) && !special(s.num)) return e.fail("cat1: source precision differs from type");
    e.bit(10, s.last), e.bit(43, s.r), e.bit(31, true);
    if (!e.u(0, 8, s.num, "movs: source out of range")) return false;
    if (in.src[1].kind == Kind::kGpr && in.src[1].num == kRegA0) {
        e.bit(30, true);
        return true;
    }
    if (in.src[1].kind != Kind::kImm) return e.fail("movs: invocation must be an immediate or a0.x");
    return e.u(23, 7, in.src[1].val, "movs: invocation out of range");
}

Reg dec_c1dst(const Dec& d, Type t)
{
    if (d.b(49)) {
        Reg r = rel_gpr(static_cast<int32_t>(d.u(32, 8)), c1_half(t));
        return r;
    }
    return dgpr(d.u(32, 8), c1_half(t));
}

bool dec_cat1(const Dec& d, Gen gen, Instr& in)
{
    const uint32_t opc = d.u(57, 2);
    in.sat = d.b(42);
    in.round = static_cast<uint8_t>(d.u(55, 2));
    in.type = static_cast<Type>(d.u(46, 3));
    in.src_type = static_cast<Type>(d.u(50, 3));
    const bool sh = c1_half(in.src_type), dh = c1_half(in.type);
    if (opc == 3) {
        in.op = Op::kMovmsk;
        in.type = in.src_type = Type::kU32;
        in.repeat = static_cast<uint8_t>(d.u(40, 2));
        in.dst[0] = dec_c1dst(d, Type::kU32);
        return true;
    }
    if (opc == 2) {
        const uint32_t sub = d.u(40, 2);
        if (!find(1, 2, sub, gen, in.op)) return false;
        in.dst[0] = dgpr(d.u(32, 8), dh);
        in.src[0] = dgpr(d.u(0, 8), sh);
        for (unsigned i = 1; i < 4; ++i) {
            const uint32_t v = d.u(8 * i, 8);
            if (is_op(in, Op::kGat))
                in.src[i] = dgpr(v, sh);
            else if (is_op(in, Op::kSct))
                in.dst[i] = dgpr(v, dh);
            else if (i == 1)
                in.src[1] = dgpr(v, sh);
            else if (i == 2)
                in.dst[1] = dgpr(v, dh);
        }
        return true;
    }
    if (opc != 0) return false;
    in.repeat = static_cast<uint8_t>(d.u(40, 2));
    in.dst[0] = dec_c1dst(d, in.type);
    Reg& s = in.src[0];
    const uint32_t mode = d.u(53, 2);
    if (mode == 0 && d.b(31)) {
        in.op = Op::kMovs;
        s = dgpr(d.u(0, 8), sh);
        s.last = d.b(10);
        in.src[1] = d.b(30) ? a0x() : imm(static_cast<int32_t>(d.u(23, 7)));
    } else {
        in.op = Op::kMov;
        if (mode == 2) {
            s = imm(static_cast<int32_t>(d.u(0, 32)));
        } else if (mode == 1) {
            s = dconst(d.u(0, 11), sh);
        } else if (mode == 3) {
            return false;
        } else if (d.b(11)) {
            s = d.b(10) ? rel_const(d.s(0, 10), sh) : rel_gpr(d.s(0, 10), sh);
        } else {
            s = dgpr(d.u(0, 8), sh);
            s.last = d.b(10);
        }
    }
    s.r = d.b(43);
    return true;
}

// cat2 / cat4 sources -------------------------------------------------------------------

bool enc_msrc(Enc& e, unsigned lo, const Reg& s)
{
    uint32_t v = 0;
    switch (s.kind) {
    case Kind::kGpr:
        if (s.num > 255u) return e.fail("source register out of range");
        v = s.num | static_cast<uint32_t>(s.last) << 10;
        break;
    case Kind::kConst:
        if (s.num > 2047u) return e.fail("const out of range");
        v = s.num | 1u << 12;
        break;
    case Kind::kImm:
        if (s.val < -1024 || s.val > 1023) return e.fail("immediate out of range (11-bit signed)");
        v = (static_cast<uint32_t>(s.val) & 0x7ffu) | 1u << 13;
        break;
    case Kind::kFlut:
        if (s.val < 0 || s.val > 1023) return e.fail("float table index out of range");
        v = static_cast<uint32_t>(s.val) | static_cast<uint32_t>(s.half) << 10 | 0x2800u;
        break;
    case Kind::kRelGpr:
    case Kind::kRelConst:
        if (s.val < -512 || s.val > 511) return e.fail("relative offset out of range");
        v = (static_cast<uint32_t>(s.val) & 0x3ffu) | static_cast<uint32_t>(s.kind == Kind::kRelConst) << 10 | 1u << 11;
        break;
    default:
        return e.fail("missing source");
    }
    if (s.last && s.kind != Kind::kGpr) return e.fail("(last) only on GPR sources");
    v |= static_cast<uint32_t>(s.neg) << 14 | static_cast<uint32_t>(s.abs) << 15;
    e.w |= static_cast<uint64_t>(v) << lo;
    return true;
}

bool dec_msrc(uint32_t v, bool half, Reg& s)
{
    const uint32_t mode = (v >> 11) & 7u;
    if (mode == 0) {
        s = dgpr(v & 0xffu, half);
        s.last = (v >> 10) & 1u;
    } else if ((mode & 3u) == 2u) {
        s = dconst(v & 0x7ffu, half);
    } else if (mode == 4) {
        s = imm(static_cast<int32_t>((v & 0x7ffu) ^ 0x400u) - 0x400, half);
    } else if (mode == 5) {
        s = flut(static_cast<int32_t>(v & 0x3ffu), (v >> 10) & 1u);
    } else if (mode == 1) {
        const int32_t off = static_cast<int32_t>((v & 0x3ffu) ^ 0x200u) - 0x200;
        s = (v >> 10) & 1u ? rel_const(off, half) : rel_gpr(off, half);
    } else {
        return false;
    }
    s.neg = (v >> 14) & 1u;
    s.abs = (v >> 15) & 1u;
    return true;
}

// Destination precision for cat2-cat4: DST_CONV flips it; p0 is never half. The disassembly
// shows no h on r62/r63 (Mesa DST_HALF needs DST <= 0xf7), but r63 keeps DST_CONV.
bool enc_dst_conv(Enc& e, const Reg& d, bool src_half)
{
    if (d.kind != Kind::kGpr) return e.fail("destination must be a GPR");
    if (is_p0(d.num) && d.half) return e.fail("p0 destination cannot be half");
    e.bit(46, !is_p0(d.num) && d.half != src_half);
    return e.u(32, 8, d.num, "destination out of range");
}

Reg dec_dst_conv(const Dec& d, bool full)
{
    const uint32_t num = d.u(32, 8);
    return dgpr(num, !is_p0(static_cast<uint16_t>(num)) && full == d.b(46));
}

bool enc_cat2(Enc& e, const Instr& in, const OpInfo& oi)
{
    const Reg* s = in.src;
    const bool two = oi.cls != k2One;
    if (!two && !e.none(s[1], "cat2: one source")) return false;
    bool half = s[0].half;
    for (unsigned i = 0; i < (two ? 2u : 1u); ++i) {
        if (s[i].kind != Kind::kFlut) {
            half = s[i].half;
            break;
        }
    }
    for (unsigned i = 0; i < (two ? 2u : 1u); ++i)
        if (s[i].kind != Kind::kFlut && s[i].half != half) return e.fail("cat2: mixed source precision");
    if (!enc_msrc(e, 0, s[0]) || (two && !enc_msrc(e, 16, s[1]))) return false;
    if (!enc_dst_conv(e, in.dst[0], half) || !e.u(40, 2, in.repeat, "cat2: repeat out of range")) return false;
    e.bit(52, !half), e.bit(47, in.ei), e.bit(42, in.sat);
    if (in.nop) {
        if (in.repeat || s[0].r || s[1].r) return e.fail("(nopN) excludes (rptN) and (r)");
        if (in.nop > 3) return e.fail("(nopN) out of range");
        e.bit(43, in.nop & 1u), e.bit(51, in.nop & 2u);
    } else {
        if (!in.repeat && (s[0].r || s[1].r)) return e.fail("(r) needs (rptN)");
        e.bit(43, s[0].r), e.bit(51, s[1].r);
    }
    if (oi.cls == k2Cond && !e.u(48, 3, in.cond <= Cond::kNe ? static_cast<uint32_t>(in.cond) : 8u, "cat2: condition out of range"))
        return false;
    e.bit(50, oi.var);
    e.w |= static_cast<uint64_t>(oi.opc) << 53;
    return true;
}

void dec_nop(const Dec& d, Instr& in, unsigned r2)
{
    const bool r1 = d.b(43), r2b = d.b(r2);
    if (!in.repeat && (r1 || r2b)) {
        in.nop = static_cast<uint8_t>(r1 | r2b << 1);
    } else {
        in.src[0].r = r1;
        in.src[1].r = r2b && in.src[1].kind != Kind::kNone;
    }
}

bool dec_cat2(const Dec& d, const OpInfo& oi, Instr& in)
{
    const bool full = d.b(52);
    if (!dec_msrc(d.u(0, 16), !full, in.src[0])) return false;
    if (oi.cls != k2One && !dec_msrc(d.u(16, 16), !full, in.src[1])) return false;
    in.dst[0] = dec_dst_conv(d, full);
    in.repeat = static_cast<uint8_t>(d.u(40, 2));
    in.ei = d.b(47), in.sat = d.b(42);
    if (oi.cls == k2Cond) {
        if (d.u(48, 3) > 5u) return false;
        in.cond = static_cast<Cond>(d.u(48, 3));
    }
    dec_nop(d, in, 51);
    return true;
}

bool enc_cat4(Enc& e, const Instr& in, const OpInfo& oi)
{
    const Reg& s = in.src[0];
    if (!enc_msrc(e, 0, s) || !e.none(in.src[1], "cat4: one source")) return false;
    if (!enc_dst_conv(e, in.dst[0], s.half) || !e.u(40, 2, in.repeat, "cat4: repeat out of range")) return false;
    e.bit(52, !s.half), e.bit(43, s.r), e.bit(42, in.sat);
    e.w |= static_cast<uint64_t>(oi.opc) << 53;
    return true;
}

bool dec_cat4(const Dec& d, Instr& in)
{
    const bool full = d.b(52);
    if (!dec_msrc(d.u(0, 16), !full, in.src[0])) return false;
    in.src[0].r = d.b(43);
    in.dst[0] = dec_dst_conv(d, full);
    in.repeat = static_cast<uint8_t>(d.u(40, 2));
    in.sat = d.b(42);
    return true;
}

// cat3 ----------------------------------------------------------------------------------

enum SrcMode : uint8_t { kWithConst, kWithImm, kRegOnly };

// Mesa ir3-cat3.xml gives wmm src1 and the dp2acc/dp4acc sources no IMMED_ENCODING, so their
// bit 12 forms (const or immediate) are undefined there: open question, rejected here.
SrcMode c3_mode(const OpInfo& oi, unsigned src)
{
    if (oi.cls == k3Fixed) return kWithConst;
    if (oi.cls == k3Dp || (oi.cls == k3Wmm && src == 0)) return kRegOnly;
    return kWithImm;
}

bool enc_c3src(Enc& e, unsigned lo, const Reg& s, SrcMode m)
{
    uint32_t v = 0;
    if (s.abs) return e.fail("cat3: no (abs)");
    if (s.last && s.kind != Kind::kGpr) return e.fail("(last) only on GPR sources");
    switch (s.kind) {
    case Kind::kGpr:
        if (s.num > 255u) return e.fail("cat3: source out of range");
        v = s.num | static_cast<uint32_t>(s.last) << 10;
        break;
    case Kind::kConst:
        if (m != kWithConst) return e.fail("cat3: no const source on this opcode");
        if (s.num > 2047u) return e.fail("cat3: const out of range");
        v = s.num | 1u << 12;
        break;
    case Kind::kImm:
        if (m != kWithImm) return e.fail("cat3: no immediate source on this opcode");
        if (s.val < 0 || s.val > 4095) return e.fail("cat3: immediate out of range (12-bit)");
        v = static_cast<uint32_t>(s.val) | 1u << 12;
        break;
    case Kind::kRelGpr:
    case Kind::kRelConst:
        if (s.val < -512 || s.val > 511) return e.fail("cat3: relative offset out of range");
        v = (static_cast<uint32_t>(s.val) & 0x3ffu) | static_cast<uint32_t>(s.kind == Kind::kRelConst) << 10 | 1u << 11;
        break;
    default:
        return e.fail("cat3: invalid source");
    }
    e.w |= static_cast<uint64_t>(v) << lo;
    return true;
}

bool dec_c3src(uint32_t v, bool half, SrcMode m, Reg& s)
{
    if ((v >> 12) & 1u) {
        if (m == kRegOnly) return false;
        s = m == kWithImm ? imm(static_cast<int32_t>(v & 0xfffu)) : dconst(v & 0x7ffu, half);
    } else if ((v >> 11) & 1u) {
        const int32_t off = static_cast<int32_t>((v & 0x3ffu) ^ 0x200u) - 0x200;
        s = (v >> 10) & 1u ? rel_const(off, half) : rel_gpr(off, half);
    } else {
        s = dgpr(v & 0xffu, half);
        s.last = (v >> 10) & 1u;
    }
    return true;
}

bool src_half_ok(const Reg& s, bool half) { return s.kind == Kind::kImm || s.half == half; }

bool enc_cat3(Enc& e, const Instr& in, const OpInfo& oi)
{
    const Reg* s = in.src;
    const Reg& d = in.dst[0];
    bool half = !(oi.flags & kFullSrc);
    if (oi.cls == k3Alt) half = s[1].half;
    if (oi.cls == k3Wmm) half = s[0].half;
    if (oi.cls == k3Dp) half = false;
    for (unsigned i = 0; i < 3; ++i)
        if (!src_half_ok(s[i], half)) return e.fail("cat3: source precision differs from opcode");
    if (s[1].kind != Kind::kGpr || s[1].last || s[1].abs) return e.fail("cat3: src2 must be a GPR");
    if (!enc_c3src(e, 0, s[0], c3_mode(oi, 0)) || !enc_c3src(e, 16, s[2], c3_mode(oi, 2)) ||
        !e.u(47, 8, s[1].num, "cat3: src2 out of range"))
        return false;
    if (d.kind != Kind::kGpr || !e.u(32, 8, d.num, "cat3: destination out of range")) return false;
    if (!e.u(40, 2, in.repeat, "cat3: repeat out of range") || !e.none(s[3], "cat3: three sources")) return false;
    if (in.nop) {
        if (in.repeat || s[0].r || s[1].r) return e.fail("(nopN) excludes (rptN) and (r)");
        if (in.nop > 3) return e.fail("(nopN) out of range");
        e.bit(43, in.nop & 1u), e.bit(15, in.nop & 2u);
    } else {
        if (!in.repeat && (s[0].r || s[1].r)) return e.fail("(r) needs (rptN)");
        e.bit(43, s[0].r), e.bit(15, s[1].r);
    }
    e.bit(29, s[2].r), e.bit(13, oi.var & 1u);
    e.w |= static_cast<uint64_t>(oi.opc) << 55;
    switch (oi.cls) {
    case k3Fixed:
    case k3Alt:
        if (is_p0(d.num) && d.half) return e.fail("p0 destination cannot be half");
        if (oi.cls == k3Alt && in.sat) return e.fail("cat3: no (sat) on this opcode");
        e.bit(14, s[0].neg), e.bit(30, s[1].neg), e.bit(31, s[2].neg);
        e.bit(42, oi.cls == k3Alt ? !half : in.sat);
        e.bit(46, !is_p0(d.num) && d.half != half);
        return true;
    case k3Dp:
        if (s[0].neg || s[1].neg || d.half) return e.fail("dp2acc/dp4acc: no (neg) on src1/src2, full destination");
        e.bit(14, in.mixed), e.bit(30, in.high), e.bit(31, s[2].neg), e.bit(42, in.sat), e.bit(46, oi.var >> 1);
        return true;
    default:
        if (s[2].neg || in.sat) return e.fail("wmm: no (neg) on src3, no (sat)");
        e.bit(14, s[0].neg), e.bit(30, s[1].neg), e.bit(31, !half), e.bit(42, oi.var >> 1);
        e.bit(46, !d.half);
        return true;
    }
}

bool dec_cat3(const Dec& d, const OpInfo& oi, Instr& in)
{
    bool half = !(oi.flags & kFullSrc);
    if (oi.cls == k3Alt) half = !d.b(42);
    if (oi.cls == k3Wmm) half = !d.b(31);
    if (oi.cls == k3Dp) half = false;
    if (!dec_c3src(d.u(0, 13), half, c3_mode(oi, 0), in.src[0]) || !dec_c3src(d.u(16, 13), half, c3_mode(oi, 2), in.src[2]))
        return false;
    in.src[1] = dgpr(d.u(47, 8), half);
    in.repeat = static_cast<uint8_t>(d.u(40, 2));
    dec_nop(d, in, 15);
    in.src[2].r = d.b(29);
    const uint32_t num = d.u(32, 8);
    switch (oi.cls) {
    case k3Fixed:
    case k3Alt:
        in.src[0].neg = d.b(14), in.src[1].neg = d.b(30), in.src[2].neg = d.b(31);
        if (oi.cls == k3Fixed) in.sat = d.b(42);
        in.dst[0] = dgpr(num, !is_p0(static_cast<uint16_t>(num)) && !half == d.b(46));
        break;
    case k3Dp:
        in.mixed = d.b(14), in.high = d.b(30), in.src[2].neg = d.b(31), in.sat = d.b(42);
        in.dst[0] = dgpr(num);
        break;
    default:
        in.src[0].neg = d.b(14), in.src[1].neg = d.b(30);
        in.dst[0] = dgpr(num, !d.b(46));
        break;
    }
    return true;
}

// cat5 ----------------------------------------------------------------------------------

bool enc_cat5(Enc& e, const Instr& in, const OpInfo& oi, Gen gen)
{
    e.w |= static_cast<uint64_t>(oi.opc) << 54;
    if (oi.cls == k5Tcinv) return true;
    const Reg* s = in.src;
    const bool samp = oi.flags & kHasSamp, tex = oi.flags & kHasTex;
    if (in.dst[0].kind != Kind::kGpr || in.dst[0].half != type_half(in.type)) return e.fail("cat5: destination must be a GPR of the type's precision");
    if (!e.u(32, 8, in.dst[0].num, "cat5: destination out of range") || !e.u(40, 4, in.wrmask, "cat5: write mask out of range")) return false;
    e.w |= static_cast<uint64_t>(in.type) << 44;
    e.bit(48, in.is3d), e.bit(49, in.a), e.bit(52, in.o);
    const bool src2_reg = in.o || in.clp || oi.nsrc > 1;
    // FULL (bit 0) gives the precision of src1 and src2
    if (oi.nsrc > 0) {
        if (s[0].kind != Kind::kGpr || !e.u(1, 8, s[0].num, "cat5: src1 must be a GPR")) return false;
        e.bit(0, !s[0].half);
    } else if (!e.none(s[0], "cat5: no source")) {
        return false;
    }
    if (src2_reg) {
        if (s[1].kind != Kind::kGpr || (oi.nsrc > 0 && s[1].half != s[0].half)) return e.fail("cat5: src2 must be a GPR of src1's precision");
        if (!e.u(9, 8, s[1].num, "cat5: src2 out of range")) return false;
        e.bit(0, !s[1].half);
    } else if (oi.cls == k5Isam && s[1].kind == Kind::kImm) {
        e.bit(53, true);
        if (!e.u(9, 8, s[1].val, "isam: offset out of range")) return false;
    } else if (!e.none(s[1], "cat5: src2 not available")) {
        return false;
    }
    switch (oi.cls) {
    case k5Brcst:
    case k5Quad:
        if (in.desc || in.clp || in.sv || in.p) return e.fail("brcst/quad_shuffle: no s2en/bindless or texture flags");
        e.bit(53, oi.cls == k5Quad);
        return oi.cls == k5Quad ? (e.w |= static_cast<uint64_t>(oi.var) << 19, true)
                                : e.u(19, 2, in.size, "brcst: cluster code out of range");
    case k5Tex:
        e.bit(18, in.clp), e.bit(50, in.sv), e.bit(53, in.p);
        break;
    case k5Isam:
        if (in.clp || in.p) return e.fail("isam: no .clp/.p");
        e.bit(18, !in.one_d), e.bit(50, in.sv);
        break;
    default:
        if (in.o || in.clp || in.sv || in.p) return e.fail("img_bindless: no texture flags");
        e.bit(52, is_op(in, Op::kImgBindless)), e.bit(50, is_op(in, Op::kImgPcmn) || (is_op(in, Op::kImgBindless) && in.ssd));
        break;
    }
    if (!in.desc) {
        if ((!samp && in.samp) || (!tex && in.tex)) return e.fail("cat5: sampler/texture not used by this opcode");
        return e.u(21, 4, in.samp, "cat5: sampler out of range") && e.u(25, 7, in.tex, "cat5: texture out of range") &&
               e.none(s[2], "cat5: src3 needs s2en");
    }
    e.bit(51, true);
    if (!e.u(29, 3, in.desc_mode, "cat5: descriptor mode out of range") || in.base > 7u) return e.fail("cat5: base out of range");
    e.w |= static_cast<uint64_t>(in.base >> 1) << 19, e.bit(47, in.base & 1u);
    const uint8_t mode = in.desc_mode;
    if (mode < 6) {
        if (in.samp || in.tex) return e.fail("cat5: s2en takes sampler/texture from src3");
        if (s[2].kind != Kind::kGpr || s[2].half == bindless_mode(mode)) return e.fail("cat5: s2en src3 must be a GPR (half unless bindless)");
        return e.u(21, 8, s[2].num, "cat5: src3 out of range");
    }
    if (!e.none(s[2], "cat5: no src3 in immediate descriptor modes")) return false;
    if ((!samp && in.samp) || (!tex && in.tex)) return e.fail("cat5: sampler/texture not used by this opcode");
    if (mode == 6)
        return e.u(21, 4, in.samp, "cat5: bindless sampler out of range") && e.u(25, 4, in.tex, "cat5: bindless texture out of range");
    // mode 7: a1.x holds the texture on a6xx and the sampler on a7xx (ir3-cat5.xml #cat5-src3)
    if (gen < Gen::kA7xx) return in.tex ? e.fail("cat5: a6xx a1.x mode takes the texture from a1.x") : e.u(21, 8, in.samp, "cat5: sampler out of range");
    return in.samp ? e.fail("cat5: a7xx a1.x mode takes the sampler from a1.x") : e.u(21, 8, in.tex, "cat5: texture out of range");
}

bool dec_cat5(const Dec& d, const OpInfo& oi, Gen gen, Instr& in)
{
    if (oi.cls == k5Tcinv) return true;
    const bool samp = oi.flags & kHasSamp, tex = oi.flags & kHasTex, half = !d.b(0);
    in.type = static_cast<Type>(d.u(44, 3));
    in.dst[0] = dgpr(d.u(32, 8), type_half(in.type));
    in.wrmask = static_cast<uint8_t>(d.u(40, 4));
    in.is3d = d.b(48), in.a = d.b(49), in.o = d.b(52);
    if (oi.nsrc > 0) in.src[0] = dgpr(d.u(1, 8), half);
    switch (oi.cls) {
    case k5Brcst:
        in.size = d.u(19, 2);
        break;
    case k5Tex:
        in.clp = d.b(18), in.sv = d.b(50), in.p = d.b(53);
        break;
    case k5Isam:
        in.one_d = !d.b(18), in.sv = d.b(50);
        if (d.b(53) && !in.o) in.src[1] = imm(static_cast<int32_t>(d.u(9, 8)));
        break;
    case k5Img:
        in.o = false;
        in.ssd = is_op(in, Op::kImgBindless) && d.b(50);
        break;
    default:
        break;
    }
    if (in.o || in.clp || oi.nsrc > 1) in.src[1] = dgpr(d.u(9, 8), half);
    if (oi.cls == k5Brcst || oi.cls == k5Quad) return true;
    in.desc = d.b(51);
    if (!in.desc) {
        in.samp = samp ? static_cast<uint8_t>(d.u(21, 4)) : 0;
        in.tex = tex ? static_cast<uint8_t>(d.u(25, 7)) : 0;
        return true;
    }
    in.desc_mode = static_cast<uint8_t>(d.u(29, 3));
    in.base = static_cast<uint8_t>(d.u(19, 2) << 1 | d.u(47, 1));
    const uint32_t s3 = d.u(21, 8);
    if (in.desc_mode < 6) {
        in.src[2] = dgpr(s3, !bindless_mode(in.desc_mode));
    } else if (in.desc_mode == 6) {
        in.samp = samp ? static_cast<uint8_t>(s3 & 15u) : 0;
        in.tex = tex ? static_cast<uint8_t>(s3 >> 4) : 0;
    } else if (gen < Gen::kA7xx) {
        in.samp = samp ? static_cast<uint8_t>(s3) : 0;
    } else {
        in.tex = tex ? static_cast<uint8_t>(s3) : 0;
    }
    return true;
}

// cat6 ----------------------------------------------------------------------------------

// 8-bit source that is an immediate when the matching *_IM bit is set
bool enc_c6src(Enc& e, unsigned lo, unsigned im_bit, const Reg& s, const char* what)
{
    if (s.kind == Kind::kImm) {
        e.bit(im_bit, true);
        return e.u(lo, 8, s.val, what);
    }
    return e.gpr(lo, s, what);
}

Reg dec_c6src(const Dec& d, unsigned lo, bool im)
{
    return im ? imm(static_cast<int32_t>(d.u(lo, 8))) : dgpr(d.u(lo, 8));
}

// a6xx descriptor fields shared by ldc, ldib.b, stib.b, atomic.b, resinfo.b and the id queries
bool enc_a6base(Enc& e, const Instr& in)
{
    e.bit(8, in.bindless), e.bit(53, true);
    return e.u(1, 3, in.base, "cat6: base out of range") && e.u(6, 2, in.mode, "cat6: mode out of range") &&
           e.u(12, 2, in.comps - 1, "cat6: component count out of range");
}

void dec_a6base(const Dec& d, Instr& in)
{
    in.base = static_cast<uint8_t>(d.u(1, 3));
    in.mode = static_cast<uint8_t>(d.u(6, 2));
    in.bindless = d.b(8);
    in.comps = static_cast<uint8_t>(d.u(12, 2) + 1);
}

bool enc_res(Enc& e, const Instr& in)
{
    if ((in.res.kind == Kind::kImm) != (in.mode == 0)) return e.fail("cat6: descriptor index is an immediate exactly in mode imm");
    return in.res.kind == Kind::kImm ? e.u(41, 8, in.res.val, "cat6: descriptor index out of range") : e.gpr(41, in.res, "cat6: descriptor register");
}

bool enc_dim(Enc& e, const Instr& in)
{
    e.bit(11, in.typed);
    return e.u(9, 2, in.dim - 1, "cat6: dimension out of range");
}

// 13-bit signed offset split into bits 9..13 (high) and 32..39 (low)
bool enc_split_off(Enc& e, int32_t off)
{
    if (off < -4096 || off > 4095) return e.fail("cat6: offset out of range");
    e.w |= static_cast<uint64_t>((static_cast<uint32_t>(off) >> 8) & 0x1fu) << 9;
    e.w |= static_cast<uint64_t>(static_cast<uint32_t>(off) & 0xffu) << 32;
    return true;
}

int32_t dec_split_off(const Dec& d) { return d.s(9, 5) * 256 + static_cast<int32_t>(d.u(32, 8)); }

// global address: SRC1 may be a const on the a7xx register offset forms
bool enc_gaddr(Enc& e, unsigned lo, const Reg& s, bool const_ok)
{
    if (s.kind == Kind::kConst && const_ok) {
        e.bit(13, true);
        return e.u(lo, 8, s.num, "cat6: address const out of range");
    }
    return e.gpr(lo, s, "cat6: address must be a GPR");
}

bool enc_cat6(Enc& e, const Instr& in, const OpInfo& oi, Gen gen)
{
    const Reg* s = in.src;
    const Reg& d = in.dst[0];
    const bool a7 = gen >= Gen::kA7xx;
    if (oi.var == 0) e.w |= static_cast<uint64_t>(oi.opc) << 54;
    e.w |= static_cast<uint64_t>(oi.var) << 14;
    if (!is_op(in, Op::kRayIntersection)) e.w |= static_cast<uint64_t>(in.type) << 49;
    switch (in.op) {
    case Op::kLdg:
        e.bit(0, true), e.bit(23, true);
        if (!e.gpr(32, d, "ldg: destination") || !e.u(24, 3, in.size, "ldg: size out of range")) return false;
        if (s[1].kind == Kind::kNone)
            return e.gpr(14, s[0], "ldg: address must be a GPR") && e.s(1, 13, in.imm, "ldg: offset out of range");
        e.bit(22, true);
        if (!e.gpr(1, s[1], "ldg.a: offset must be a GPR") || !enc_gaddr(e, 14, s[0], a7)) return false;
        if (a7) return !in.shift ? e.u(41, 8, in.imm, "ldg.a: offset out of range") : e.fail("ldg.a: no shift on a7xx");
        return e.u(9, 2, in.imm, "ldg.a: offset out of range") && e.u(12, 2, in.shift, "ldg.a: shift out of range");
    case Op::kStg:
        e.bit(23, true), e.bit(40, true);
        if (!e.gpr(1, s[2], "stg: value must be a GPR") || !e.u(24, 3, in.size, "stg: size out of range")) return false;
        if (s[1].kind == Kind::kNone) return e.gpr(41, s[0], "stg: address must be a GPR") && enc_split_off(e, in.imm);
        e.bit(52, true);
        if (!e.gpr(32, s[1], "stg.a: offset must be a GPR") || !enc_gaddr(e, 41, s[0], a7)) return false;
        if (a7) return !in.shift ? e.u(14, 8, in.imm, "stg.a: offset out of range") : e.fail("stg.a: no shift on a7xx");
        return e.u(9, 2, in.imm, "stg.a: offset out of range") && e.u(12, 2, in.shift, "stg.a: shift out of range");
    case Op::kLdgK:
        e.bit(0, true), e.bit(52, true), e.bit(40, in.cdst_a1);
        if (!e.gpr(14, s[0], "ldg.k: address must be a GPR") || !e.s(1, 13, in.imm, "ldg.k: offset out of range")) return false;
        if (!e.u(32, 8, in.cdst, "ldg.k: const destination out of range")) return false;
        if (s[1].kind == Kind::kImm) {
            e.bit(23, true);
            return e.u(24, 8, s[1].val - 1, "ldg.k: load size out of range (1..256)");
        }
        return e.gpr(24, s[1], "ldg.k: load size must be an immediate or GPR");
    case Op::kLdl:
    case Op::kLdp:
    case Op::kLdlw:
        e.bit(0, true), e.bit(23, true);
        return e.gpr(32, d, "ld: destination") && e.gpr(14, s[0], "ld: address must be a GPR") &&
               e.s(1, 13, in.imm, "ld: offset out of range") && e.u(24, 8, in.size, "ld: size out of range");
    case Op::kStl:
    case Op::kStp:
    case Op::kStlw:
        e.bit(23, true), e.bit(40, true);
        return e.gpr(41, s[0], "st: address must be a GPR") && e.gpr(1, s[1], "st: value must be a GPR") &&
               enc_split_off(e, in.imm) && e.u(24, 8, in.size, "st: size out of range");
    case Op::kLdlv:
        e.bit(22, true), e.bit(23, true);
        return e.gpr(32, d, "ldlv: destination") && e.u(1, 13, in.imm, "ldlv: offset out of range") &&
               e.u(24, 8, in.size, "ldlv: size out of range");
    case Op::kStc:
        e.bit(23, true), e.bit(40, in.cdst_a1);
        return e.gpr(1, s[0], "stc: value must be a GPR") && e.u(24, 3, in.size, "stc: size out of range") &&
               e.u(32, 8, in.cdst, "stc: const destination out of range");
    case Op::kStsc:
        e.bit(22, true), e.bit(23, true);
        if (in.cdst_a1 || s[0].kind != Kind::kImm) return e.fail("stsc: immediate source, no a1.x");
        return e.u(1, 8, s[0].val, "stsc: source out of range") && e.u(24, 8, in.size, "stsc: size out of range") &&
               e.u(32, 8, in.cdst & 0xffu, "") && e.u(9, 5, in.cdst >> 8, "stsc: const destination out of range");
    case Op::kLdc:
    case Op::kLdcK:
        e.w &= ~(7ull << 49);
        e.w |= 3ull << 49 | 1ull << 22;
        e.bit(52, is_op(in, Op::kLdcK));
        if (!enc_a6base(e, in) || !enc_res(e, in) || !enc_c6src(e, 24, 23, s[0], "ldc: offset must be an immediate or GPR")) return false;
        if (is_op(in, Op::kLdcK)) return e.u(32, 8, int64_t{in.size} - 1, "ldc.k: load size out of range (1..256)");
        e.bit(11, in.u);
        return e.gpr(32, d, "ldc: destination") && e.u(9, 2, in.imm, "ldc: component offset out of range");
    case Op::kGetspid:
    case Op::kGetwid:
    case Op::kGetfiberid:
        e.bit(22, true), e.bit(23, is_op(in, Op::kGetfiberid));
        return enc_a6base(e, in) && e.gpr(32, d, "cat6: destination");
    case Op::kResinfoB:
    case Op::kResbase:
        e.bit(21, true), e.bit(22, true);
        return enc_a6base(e, in) && enc_dim(e, in) && enc_res(e, in) && e.gpr(32, d, "resinfo: destination");
    case Op::kLdibB:
    case Op::kStibB:
    case Op::kAtomicB: {
        const bool atomic = is_op(in, Op::kAtomicB);
        e.bit(21, true), e.bit(22, true), e.bit(40, in.rck);
        if (atomic) {
            if (in.aop == AtomicOp::kInc || in.aop == AtomicOp::kDec || in.has_off) return e.fail("atomic.b: no inc/dec, no offset");
            e.w |= static_cast<uint64_t>(in.aop) << 14;
            e.bit(52, true);
        } else if (in.has_off) {
            // with RCK the word also matches stl/stp/stlw (bits 23 and 40 set, opcode = OFFSET_LO)
            const int lo = in.imm & 31;
            if (in.rck && (lo == 4 || lo == 5 || lo == 11)) return e.fail("ldib/stib: .rck with this offset aliases stl/stp/stlw");
            e.bit(23, true);
            if (!e.u(54, 5, in.imm & 31, "") || !e.u(4, 2, in.imm >> 5, "ldib/stib: offset out of range (0..127)")) return false;
        } else if (in.imm) {
            return e.fail("ldib/stib: offset needs has_off");
        }
        const Reg& data = is_op(in, Op::kStibB) ? s[0] : d;
        return enc_a6base(e, in) && enc_dim(e, in) && enc_res(e, in) && e.gpr(32, data, "ibo: data must be a GPR") &&
               e.gpr(24, s[1], "ibo: coordinate must be a GPR");
    }
    case Op::kAtomicL:
    case Op::kAtomicG:
        e.w |= static_cast<uint64_t>(in.aop) << 54;
        e.bit(0, true), e.bit(52, is_op(in, Op::kAtomicG));
        return enc_dim(e, in) && e.u(12, 2, in.comps - 1, "atomic: component count out of range") &&
               enc_c6src(e, 14, 22, s[0], "atomic: src1 must be an immediate or GPR") &&
               enc_c6src(e, 24, 23, s[1], "atomic: src2 must be an immediate or GPR") && e.gpr(32, d, "atomic: destination");
    case Op::kShfl:
        e.bit(53, true);
        if (in.index > 7u || !kShfl[in.index]) return e.fail("shfl: invalid mode");
        e.w |= static_cast<uint64_t>(in.index) << 45;
        return e.gpr(1, s[0], "shfl: src1 must be a GPR") && enc_c6src(e, 24, 23, s[1], "shfl: src2 must be an immediate or GPR") &&
               e.gpr(32, d, "shfl: destination");
    case Op::kRayIntersection:
        e.bit(0, true);
        return enc_gaddr(e, 14, s[0], true) && e.gpr(1, s[1], "ray_intersection: src2") && e.gpr(24, s[2], "ray_intersection: src3") &&
               e.gpr(41, s[3], "ray_intersection: src4") && e.gpr(32, d, "ray_intersection: destination");
    default:
        return e.fail("cat6: unknown opcode");
    }
}

Reg dec_gaddr(const Dec& d, unsigned lo, bool const_ok)
{
    return const_ok && d.b(13) ? dconst(d.u(lo, 8)) : dgpr(d.u(lo, 8));
}

bool dec_cat6(const Dec& d, Gen gen, Instr& in)
{
    const uint32_t opc = d.u(54, 5), opc6 = d.u(14, 6);
    const bool a7 = gen >= Gen::kA7xx;
    Op op = Op::kNop;
    if (d.b(53) && d.u(20, 3) == 6u && (opc6 == 0x06u || opc6 == 0x1du)) {
        op = opc6 == 0x06u ? Op::kLdibB : Op::kStibB;
    } else if (d.b(53) && opc == 0) {
        if (opc6 >= 0x10u && opc6 <= 0x1au && opc6 != 0x13u && opc6 != 0x14u) {
            op = Op::kAtomicB;
            in.aop = static_cast<AtomicOp>(opc6 - 0x10u);
        } else if (opc6 == 0x1eu) {
            op = d.b(52) ? Op::kLdcK : Op::kLdc;
        } else if (!find(6, 0, opc6, gen, op)) {
            return false;
        }
    } else if (opc == 0) {
        op = d.b(52) ? Op::kLdgK : Op::kLdg;
    } else if (opc == 3) {
        op = Op::kStg;
    } else if (opc >= 16 && opc <= 26) {
        op = d.b(52) ? Op::kAtomicG : Op::kAtomicL;
        in.aop = static_cast<AtomicOp>(opc - 16u);
    } else {
        bool found = false;
        constexpr Op kLegacy[] = {Op::kLdl, Op::kLdp, Op::kLdlw, Op::kStl, Op::kStp, Op::kStlw,
                                  Op::kLdlv, Op::kStc, Op::kStsc, Op::kShfl, Op::kRayIntersection};
        for (Op o : kLegacy) {
            if (info(o).opc == opc && info(o).gen <= static_cast<uint16_t>(gen)) op = o, found = true;
        }
        if (!found) return false;
    }
    in.op = op;
    if (info(op).gen > static_cast<uint16_t>(gen)) return false;
    in.type = static_cast<Type>(d.u(49, 3));
    const bool th = type_half(in.type);
    Reg* s = in.src;
    Reg& dst = in.dst[0];
    switch (op) {
    case Op::kLdg:
        dst = dgpr(d.u(32, 8), th);
        in.size = d.u(24, 3);
        if (!d.b(22)) {
            s[0] = dgpr(d.u(14, 8));
            in.imm = d.s(1, 13);
        } else {
            s[1] = dgpr(d.u(1, 8));
            s[0] = dec_gaddr(d, 14, a7);
            in.imm = static_cast<int32_t>(a7 ? d.u(41, 8) : d.u(9, 2));
            in.shift = a7 ? 0 : static_cast<uint8_t>(d.u(12, 2));
        }
        break;
    case Op::kStg:
        s[2] = dgpr(d.u(1, 8), th);
        in.size = d.u(24, 3);
        if (!d.b(52)) {
            s[0] = dgpr(d.u(41, 8));
            in.imm = dec_split_off(d);
        } else {
            s[1] = dgpr(d.u(32, 8));
            s[0] = dec_gaddr(d, 41, a7);
            in.imm = static_cast<int32_t>(a7 ? d.u(14, 8) : d.u(9, 2));
            in.shift = a7 ? 0 : static_cast<uint8_t>(d.u(12, 2));
        }
        break;
    case Op::kLdgK:
        s[0] = dgpr(d.u(14, 8));
        in.imm = d.s(1, 13);
        s[1] = d.b(23) ? imm(static_cast<int32_t>(d.u(24, 8)) + 1) : dgpr(d.u(24, 8));
        in.cdst = static_cast<uint16_t>(d.u(32, 8)), in.cdst_a1 = d.b(40);
        break;
    case Op::kLdl:
    case Op::kLdp:
    case Op::kLdlw:
        dst = dgpr(d.u(32, 8), th);
        s[0] = dgpr(d.u(14, 8));
        in.imm = d.s(1, 13), in.size = d.u(24, 8);
        break;
    case Op::kStl:
    case Op::kStp:
    case Op::kStlw:
        s[0] = dgpr(d.u(41, 8));
        s[1] = dgpr(d.u(1, 8), th);
        in.imm = dec_split_off(d), in.size = d.u(24, 8);
        break;
    case Op::kLdlv:
        dst = dgpr(d.u(32, 8), th);
        in.imm = static_cast<int32_t>(d.u(1, 13)), in.size = d.u(24, 8);
        break;
    case Op::kStc:
        s[0] = dgpr(d.u(1, 8));
        in.size = d.u(24, 3), in.cdst = static_cast<uint16_t>(d.u(32, 8)), in.cdst_a1 = d.b(40);
        break;
    case Op::kStsc:
        s[0] = imm(static_cast<int32_t>(d.u(1, 8)));
        in.size = d.u(24, 8), in.cdst = static_cast<uint16_t>(d.u(9, 5) << 8 | d.u(32, 8));
        break;
    case Op::kLdc:
    case Op::kLdcK:
        dec_a6base(d, in);
        in.type = Type::kU32;
        s[0] = dec_c6src(d, 24, d.b(23));
        in.res = dec_c6src(d, 41, in.mode == 0);
        if (op == Op::kLdcK) {
            in.size = d.u(32, 8) + 1;
        } else {
            dst = dgpr(d.u(32, 8));
            in.u = d.b(11), in.imm = static_cast<int32_t>(d.u(9, 2));
        }
        break;
    case Op::kGetspid:
    case Op::kGetwid:
    case Op::kGetfiberid:
        dec_a6base(d, in);
        dst = dgpr(d.u(32, 8));
        break;
    case Op::kResinfoB:
    case Op::kResbase:
        dec_a6base(d, in);
        in.dim = static_cast<uint8_t>(d.u(9, 2) + 1), in.typed = d.b(11);
        dst = dgpr(d.u(32, 8));
        in.res = dec_c6src(d, 41, in.mode == 0);
        break;
    case Op::kLdibB:
    case Op::kStibB:
    case Op::kAtomicB:
        dec_a6base(d, in);
        in.dim = static_cast<uint8_t>(d.u(9, 2) + 1), in.typed = d.b(11), in.rck = d.b(40);
        in.res = dec_c6src(d, 41, in.mode == 0);
        s[1] = dgpr(d.u(24, 8));
        if (op == Op::kStibB)
            s[0] = dgpr(d.u(32, 8), th);
        else
            dst = dgpr(d.u(32, 8), op == Op::kLdibB && th);
        if (op != Op::kAtomicB && d.b(23)) {
            in.has_off = true;
            in.imm = static_cast<int32_t>(d.u(4, 2) << 5 | d.u(54, 5));
        }
        break;
    case Op::kAtomicL:
    case Op::kAtomicG:
        in.dim = static_cast<uint8_t>(d.u(9, 2) + 1), in.typed = d.b(11), in.comps = static_cast<uint8_t>(d.u(12, 2) + 1);
        s[0] = dec_c6src(d, 14, d.b(22));
        s[1] = dec_c6src(d, 24, d.b(23));
        dst = dgpr(d.u(32, 8));
        break;
    case Op::kShfl:
        dst = dgpr(d.u(32, 8), th);
        s[0] = dgpr(d.u(1, 8), th);
        s[1] = dec_c6src(d, 24, d.b(23));
        in.index = static_cast<uint8_t>(d.u(45, 3));
        if (!kShfl[in.index]) return false;
        break;
    default:
        in.type = Type::kU32;
        s[0] = dec_gaddr(d, 14, true);
        s[1] = dgpr(d.u(1, 8)), s[2] = dgpr(d.u(24, 8)), s[3] = dgpr(d.u(41, 8));
        dst = dgpr(d.u(32, 8));
        break;
    }
    return true;
}

// cat7 ----------------------------------------------------------------------------------

bool enc_cat7(Enc& e, const Instr& in, const OpInfo& oi)
{
    e.w |= static_cast<uint64_t>(oi.opc) << 55;
    switch (oi.cls) {
    case k7Barrier:
        e.bit(49, true), e.bit(51, in.wr), e.bit(52, in.rd), e.bit(53, in.l), e.bit(54, in.g);
        return true;
    case k7Sleep:
        e.bit(51, in.sleep_long);
        return true;
    case k7Data:
        e.bit(51, in.all);
        return true;
    case k7Fixed:
        e.w |= static_cast<uint64_t>(oi.var) << 45;
        return true;
    case k7Alias: {
        const Reg& s = in.src[0];
        const Reg& d = in.dst[0];
        e.bit(47, in.scope & 1u), e.bit(49, in.scope >> 1), e.bit(48, in.alias_b), e.bit(50, !s.half);
        if (in.scope > 3u || !e.u(40, 4, in.index, "alias: table size out of range")) return e.fail("alias: invalid scope or table size");
        if (d.kind != Kind::kGpr) return e.fail("alias: destination must be a register");
        if (in.scope == 1) {
            if (!e.u(32, 5, d.num, "alias: render target component out of range")) return false;
        } else if (d.half != s.half || !e.u(32, 8, d.num, "alias: destination out of range")) {
            return e.fail("alias: destination precision differs from source");
        }
        if (s.kind == Kind::kGpr) return e.u(0, 8, s.num, "alias: source out of range");
        if (s.kind == Kind::kConst) {
            e.bit(51, true);
            return e.u(0, 11, s.num, "alias: const out of range");
        }
        if (s.kind != Kind::kImm) return e.fail("alias: source must be a GPR, const or immediate");
        e.bit(52, true);
        e.w |= static_cast<uint32_t>(s.val);
        return true;
    }
    default:
        return true;
    }
}

bool dec_cat7(const Dec& d, Gen gen, Instr& in)
{
    const uint32_t opc = d.u(55, 4);
    Op op = Op::kNop;
    switch (opc) {
    case 0:
    case 1:
        op = opc ? Op::kFence : Op::kBar;
        in.wr = d.b(51), in.rd = d.b(52), in.l = d.b(53), in.g = d.b(54);
        break;
    case 2:
        op = Op::kSleep;
        in.sleep_long = d.b(51);
        break;
    case 3:
        op = Op::kIcinv;
        break;
    case 4:
    case 6:
        op = opc == 4 ? Op::kDccln : Op::kDcflu;
        in.all = d.b(51);
        break;
    case 5:
        op = d.b(52) ? Op::kCcinv : Op::kDcinv;
        in.all = !d.b(52) && d.b(51);
        break;
    case 7:
        op = d.b(51) ? Op::kUnlock : Op::kLock;
        break;
    case 8: {
        op = Op::kAlias;
        const bool half = !d.b(50);
        in.index = static_cast<uint8_t>(d.u(40, 4));
        in.scope = static_cast<uint8_t>(d.u(49, 1) << 1 | d.u(47, 1));
        in.alias_b = d.b(48);
        in.dst[0] = in.scope == 1 ? dgpr(d.u(32, 5)) : dgpr(d.u(32, 8), half);
        const uint32_t rt = d.u(51, 2);
        if (rt == 3) return false;
        in.src[0] = rt == 0 ? dgpr(d.u(0, 8), half) : rt == 1 ? dconst(d.u(0, 11), half) : imm(static_cast<int32_t>(d.u(0, 32)), half);
        break;
    }
    default:
        return false;
    }
    in.op = op;
    return info(op).gen <= static_cast<uint16_t>(gen);
}

// encode / decode dispatch --------------------------------------------------------------

bool enc_any(Enc& e, const Instr& in, Gen gen)
{
    if (in.op >= Op::kCount) return e.fail("unknown opcode");
    const OpInfo& oi = info(in.op);
    const uint8_t cat = oi.cat;
    if (oi.gen > static_cast<uint16_t>(gen)) return e.fail("opcode not available on this generation");
    if (in.ss && (cat == 5 || cat == 6)) return e.fail("(ss) not encodable on cat5/cat6");
    if (in.ul && (cat < 1 || cat > 4)) return e.fail("(ul) only on cat1-cat4");
    if (in.repeat && cat >= 5) return e.fail("(rptN) not encodable on cat5-cat7");
    if (in.nop && cat != 2 && cat != 3) return e.fail("(nopN) only on cat2/cat3");
    if (in.sat && (cat == 0 || cat >= 5)) return e.fail("(sat) not encodable on this category");
    if ((in.eq && cat != 0) || (in.ei && cat != 2)) return e.fail("(eq)/(ei) not encodable on this category");
    e.bit(44, in.ss), e.bit(45, in.ul), e.bit(59, in.jp), e.bit(60, in.sy);
    e.w |= static_cast<uint64_t>(cat) << 61;
    switch (cat) {
    case 0: return enc_cat0(e, in, oi);
    case 1: return enc_cat1(e, in, oi);
    case 2: return enc_cat2(e, in, oi);
    case 3: return enc_cat3(e, in, oi);
    case 4: return enc_cat4(e, in, oi);
    case 5: return enc_cat5(e, in, oi, gen);
    case 6: return enc_cat6(e, in, oi, gen);
    default: return enc_cat7(e, in, oi);
    }
}

bool dec_any(const Dec& d, Gen gen, Instr& in)
{
    const uint32_t cat = d.u(61, 3);
    in.jp = d.b(59), in.sy = d.b(60);
    if (cat != 5 && cat != 6) in.ss = d.b(44);
    if (cat >= 1 && cat <= 4) in.ul = d.b(45);
    const OpInfo* oi = nullptr;
    switch (cat) {
    case 0: {
        const uint32_t opc = d.u(55, 4) | d.u(49, 1) << 4;
        if (!(oi = find(0, opc, opc == 1 ? d.u(37, 3) : 0, gen, in.op))) return false;
        dec_cat0(d, *oi, in);
        return true;
    }
    case 1:
        return dec_cat1(d, gen, in);
    case 2: {
        const uint32_t opc = d.u(53, 6);
        if (!(oi = find(2, opc, opc == 57 ? d.u(50, 1) : 0, gen, in.op))) return false;
        return dec_cat2(d, *oi, in);
    }
    case 3: {
        const uint32_t opc = d.u(55, 4), alt = d.u(13, 1);
        const uint32_t extra = !alt ? 0 : opc == 13 ? d.u(46, 1) : opc == 14 ? d.u(42, 1) : 0;
        if (!(oi = find(3, opc, alt | extra << 1, gen, in.op))) return false;
        return dec_cat3(d, *oi, in);
    }
    case 4:
        if (!(oi = find(4, d.u(53, 6), 0, gen, in.op))) return false;
        return dec_cat4(d, in);
    case 5: {
        const uint32_t opc = d.u(54, 5);
        uint32_t var = 0;
        if (opc == 29) var = d.b(52) ? 2u : d.u(50, 1);
        if (opc == 31) var = d.b(53) ? d.u(19, 2) : 4u;
        if (!(oi = find(5, opc, var, gen, in.op))) return false;
        return dec_cat5(d, *oi, gen, in);
    }
    case 6:
        return dec_cat6(d, gen, in);
    default:
        return dec_cat7(d, gen, in);
    }
}

// text ----------------------------------------------------------------------------------

struct Out {
    Vec<char>& v;
    void s(const char* t) { v.fmt("%s", t); }
    void c(char ch) { v.push(ch); }
    void flag(bool b, const char* t) {
        if (b) s(t);
    }
};

void put_gpr(Out& o, uint16_t num)
{
    const unsigned n = num >> 2;
    const char c = kSwz[num & 3u];
    if (n == 61)
        o.v.fmt("a0.%c", c);
    else if (n == 62)
        o.v.fmt("p0.%c", c);
    else
        o.v.fmt("r%u.%c", n, c);
}

void put_raw(Out& o, char file, uint16_t num) { o.v.fmt("%c%u.%c", file, num >> 2, kSwz[num & 3u]); }

void put_rel(Out& o, const Reg& s, bool short_zero)
{
    const char f = s.kind == Kind::kRelConst ? 'c' : 'r';
    if (short_zero && !s.val)
        o.v.fmt("%c<a0.x>", f);
    else
        o.v.fmt("%c<a0.x + %d>", f, s.val);
}

// Appends m * 2^e like printf: integral values as "%.1f", others as "%.<prec>g" (round half even).
void put_real(Out& o, bool neg, uint32_t m, int e, unsigned prec)
{
    // m * 5^149 (binary32 subnormals) has at most 112 decimal digits
    constexpr unsigned kDigits = 120;
    uint8_t d[kDigits];
    unsigned n = 0, frac = 0;
    for (uint32_t v = m; v; v /= 10) d[n++] = static_cast<uint8_t>(v % 10u);
    if (neg) o.c('-');
    if (!n) {
        o.s("0.0");
        return;
    }
    auto mul = [&](unsigned k) {
        unsigned carry = 0;
        for (unsigned i = 0; i < n; ++i) {
            const unsigned t = d[i] * k + carry;
            d[i] = static_cast<uint8_t>(t % 10u), carry = t / 10u;
        }
        for (; carry; carry /= 10u) d[n++] = static_cast<uint8_t>(carry % 10u);
    };
    for (; e > 0; --e) mul(2);
    for (; e < 0; ++e, ++frac) mul(5);
    bool integral = true;
    for (unsigned i = 0; i < frac && i < n; ++i) integral = integral && !d[i];
    if (integral) {
        if (n <= frac) o.c('0');
        for (unsigned i = n; i-- > frac;) o.c(static_cast<char>('0' + d[i]));
        o.s(".0");
        return;
    }
    int x = static_cast<int>(n) - static_cast<int>(frac) - 1;
    uint8_t sig[kDigits];
    unsigned ns = n < prec ? n : prec;
    for (unsigned i = 0; i < ns; ++i) sig[i] = d[n - 1 - i];
    if (n > prec) {
        const unsigned next = d[n - 1 - prec];
        bool rest = false;
        for (unsigned i = 0; i + 1 + prec < n; ++i) rest = rest || d[i];
        if (next > 5 || (next == 5 && (rest || (sig[ns - 1] & 1u)))) {
            unsigned i = ns;
            while (i > 0 && sig[i - 1] == 9) sig[--i] = 0;
            if (i == 0) {
                sig[0] = 1, ++x;
            } else {
                ++sig[i - 1];
            }
        }
    }
    while (ns > 1 && !sig[ns - 1]) --ns;
    if (x < -4 || x >= static_cast<int>(prec)) {
        o.c(static_cast<char>('0' + sig[0]));
        if (ns > 1) o.c('.');
        for (unsigned i = 1; i < ns; ++i) o.c(static_cast<char>('0' + sig[i]));
        o.v.fmt("e%c%02d", x < 0 ? '-' : '+', x < 0 ? -x : x);
    } else if (x >= 0) {
        for (int i = 0; i <= x; ++i) o.c(static_cast<unsigned>(i) < ns ? static_cast<char>('0' + sig[i]) : '0');
        if (ns > static_cast<unsigned>(x) + 1u) o.c('.');
        for (unsigned i = static_cast<unsigned>(x) + 1u; i < ns; ++i) o.c(static_cast<char>('0' + sig[i]));
    } else {
        o.s("0.");
        for (int i = 0; i < -x - 1; ++i) o.c('0');
        for (unsigned i = 0; i < ns; ++i) o.c(static_cast<char>('0' + sig[i]));
    }
}

void put_special(Out& o, bool neg, bool nan)
{
    if (neg) o.c('-');
    o.s(nan ? "nan" : "inf");
}

void put_f32(Out& o, uint32_t b)
{
    const uint32_t ex = (b >> 23) & 0xffu, fr = b & 0x7fffffu;
    if (ex == 0xffu)
        put_special(o, b >> 31, fr);
    else
        put_real(o, b >> 31, ex ? fr | 0x800000u : fr, ex ? static_cast<int>(ex) - 150 : -149, 9);
}

void put_f16(Out& o, uint32_t b)
{
    const uint32_t ex = (b >> 10) & 0x1fu, fr = b & 0x3ffu;
    if (ex == 0x1fu)
        put_special(o, (b >> 15) & 1u, fr);
    else
        put_real(o, (b >> 15) & 1u, ex ? fr | 0x400u : fr, ex ? static_cast<int>(ex) - 25 : -24, 5);
}

void put_head(Out& o, const Instr& in, bool eq)
{
    o.flag(in.sy, "(sy)"), o.flag(in.ss, "(ss)"), o.flag(eq && in.eq, "(eq)"), o.flag(in.jp, "(jp)");
}

void put_rpt(Out& o, const Instr& in)
{
    if (in.nop)
        o.v.fmt("(nop%u) ", in.nop);
    else if (in.repeat)
        o.v.fmt("(rpt%u)", in.repeat);
}

void dis_cat0(Out& o, const Instr& in, const OpInfo& oi)
{
    const bool eq = oi.cls != k0Imm && oi.cls != k0Getlast;
    put_head(o, in, eq);
    if (oi.cls == k0None) {
        o.flag(in.eolm, "(eolm)"), o.flag(in.eogm, "(eogm)"), o.flag(in.eostsc, "(eostsc)");
        put_rpt(o, in);
    }
    o.s(oi.name);
    auto pred = [&](const Reg& r) { o.v.fmt("%sp0.%c", r.neg ? "!" : "", kSwz[r.num & 3u]); };
    switch (oi.cls) {
    case k0Src1:
        o.c(' '), pred(in.src[0]);
        return;
    case k0Imm:
        o.v.fmt(" #%d", in.imm);
        return;
    case k0Getlast:
        o.v.fmt(".w%u #%d", 2u << in.size, in.imm);
        return;
    case k0Brac:
        o.v.fmt(".%u #%d", in.index, in.imm);
        return;
    case k0Br1:
    case k0Br2:
        o.c(' '), pred(in.src[0]);
        if (oi.cls == k0Br2) o.s(", "), pred(in.src[1]);
        o.v.fmt(", #%d", in.imm);
        return;
    default:
        return;
    }
}

void put_c1src(Out& o, const Reg& s, Type t)
{
    const char* h = c1_half(t) ? "h" : "";
    switch (s.kind) {
    case Kind::kImm: {
        const uint32_t v = static_cast<uint32_t>(s.val);
        if (t == Type::kF16) {
            o.s("h("), put_f16(o, v & 0xffffu), o.c(')');
        } else if (t == Type::kF32) {
            o.c('('), put_f32(o, v), o.c(')');
        } else if (t == Type::kU32 && v > 0x1000u) {
            o.v.fmt("0x%x", v);
        } else if (t == Type::kS16) {
            o.v.fmt("%d", static_cast<int32_t>((v & 0xffffu) ^ 0x8000u) - 0x8000);
        } else if (t == Type::kS32) {
            o.v.fmt("%d", s.val);
        } else {
            o.v.fmt("%u", v);
        }
        return;
    }
    case Kind::kConst:
        o.flag(s.r, "(r)"), o.s(h), put_raw(o, 'c', s.num);
        return;
    case Kind::kGpr:
        o.flag(s.last, "(last)"), o.flag(s.r, "(r)"), o.s(h), put_gpr(o, s.num);
        return;
    default:
        o.flag(s.r, "(r)"), o.s(h), put_rel(o, s, true);
        return;
    }
}

void put_c1dst(Out& o, const Reg& d)
{
    if (d.kind == Kind::kRelGpr) {
        if (d.val)
            o.v.fmt("r<a0.x + %d>", d.val);
        else
            o.s("r<a0.x>");
    } else {
        put_gpr(o, d.num);
    }
}

void dis_cat1(Out& o, const Instr& in, const OpInfo& oi)
{
    put_head(o, in, false);
    const char* dh = c1_half(in.type) ? "h" : "";
    if (oi.cls == k1Multi) {
        o.flag(in.ul, "(ul)");
        o.v.fmt("%s.%s%s %s", oi.name, kTypeName[static_cast<unsigned>(in.src_type)], kTypeName[static_cast<unsigned>(in.type)], kRound[in.round]);
        o.flag(in.sat, "(sat)");
        const char* sh = c1_half(in.src_type) ? "h" : "";
        auto reg = [&](const Reg& r, const char* h, bool comma) {
            if (comma) o.s(", ");
            o.s(h), put_gpr(o, r.num);
        };
        reg(in.dst[0], dh, false);
        if (is_op(in, Op::kSwz)) {
            reg(in.dst[1], dh, true), reg(in.src[0], sh, true), reg(in.src[1], sh, true);
        } else if (is_op(in, Op::kGat)) {
            for (unsigned i = 0; i < 4; ++i) reg(in.src[i], sh, true);
        } else {
            for (unsigned i = 1; i < 4; ++i) reg(in.dst[i], dh, true);
            reg(in.src[0], sh, true);
        }
        return;
    }
    if (oi.cls == k1Movmsk) {
        o.v.fmt("%smovmsk.w%u ", in.ul ? "(ul)" : "", (in.repeat + 1u) * 32u);
        put_c1dst(o, in.dst[0]);
        return;
    }
    put_rpt(o, in);
    o.flag(in.ul, "(ul)");
    const Reg& d = in.dst[0];
    const uint32_t raw = d.kind == Kind::kRelGpr ? static_cast<uint32_t>(d.val) : d.num;
    const char* name = oi.name;
    bool mova = false;
    if (oi.cls == k1Mov) {
        if (raw == 0xf4u && in.src_type == Type::kS16 && in.type == Type::kS16)
            name = "mova", mova = true;
        else if (raw == 0xf5u && in.src_type == Type::kU16 && in.type == Type::kU16)
            name = "mova1", mova = true;
        else if (in.src_type != in.type)
            name = "cov";
    }
    if (mova)
        o.v.fmt("%s%s %s", name, in.src[0].r ? ".u" : "", kRound[in.round]);
    else
        o.v.fmt("%s.%s%s %s", name, kTypeName[static_cast<unsigned>(in.src_type)], kTypeName[static_cast<unsigned>(in.type)], kRound[in.round]);
    o.flag(in.sat, "(sat)");
    if (mova) {
        o.s(raw == 0xf4u ? "a0.x" : "a1.x");
    } else {
        o.s(dh);
        put_c1dst(o, d);
    }
    o.s(", ");
    put_c1src(o, in.src[0], in.src_type);
    if (oi.cls == k1Movs) {
        if (in.src[1].kind == Kind::kImm)
            o.v.fmt(", %d", in.src[1].val);
        else
            o.s(", a0.x");
    }
}

void put_msrc(Out& o, const Reg& s, bool bnot, bool show_r)
{
    if (s.kind == Kind::kGpr) o.flag(s.last, "(last)");
    if (bnot) {
        o.flag(s.abs, "(abs)"), o.flag(s.neg, "(not)");
    } else {
        o.s(kAbsneg[s.neg | s.abs << 1]);
    }
    o.flag(show_r && s.r, "(r)");
    switch (s.kind) {
    case Kind::kImm:
        o.v.fmt(s.half ? "h(%d)" : "%d", s.val);
        return;
    case Kind::kFlut:
        o.flag(s.half, "h");
        if (s.val < 12)
            o.s(kFlut[s.val]);
        else
            o.v.fmt("%d", s.val);
        return;
    default:
        break;
    }
    o.flag(s.half, "h");
    if (s.kind == Kind::kGpr)
        put_gpr(o, s.num);
    else if (s.kind == Kind::kConst)
        put_raw(o, 'c', s.num);
    else
        put_rel(o, s, true);
}

void put_dst_cat2(Out& o, const Reg& d)
{
    o.flag(d.half && d.num <= 0xf7u, "h");
    if ((d.num >> 2) == 61)
        o.v.fmt("up0.%c", kSwz[d.num & 3u]);
    else
        put_gpr(o, d.num);
}

void dis_cat2(Out& o, const Instr& in, const OpInfo& oi)
{
    put_head(o, in, false);
    const bool pre_sat = oi.cls == k2Cond || oi.cls == k2Input;
    o.flag(pre_sat && in.sat, "(sat)");
    put_rpt(o, in);
    o.flag(in.ul, "(ul)");
    o.s(oi.name);
    if (oi.cls == k2Cond) o.v.fmt(".%s", kCondName[static_cast<unsigned>(in.cond)]);
    o.c(' ');
    o.flag(!pre_sat && in.sat, "(sat)"), o.flag(in.ei, "(ei)");
    put_dst_cat2(o, in.dst[0]);
    o.s(", ");
    put_msrc(o, in.src[0], oi.flags & kBnot1, true);
    if (oi.cls != k2One) {
        o.s(", ");
        put_msrc(o, in.src[1], oi.flags & kBnot2, true);
    }
}

void put_c3src(Out& o, const Reg& s)
{
    switch (s.kind) {
    case Kind::kGpr:
        o.flag(s.last, "(last)"), o.flag(s.half, "h"), put_gpr(o, s.num);
        return;
    case Kind::kConst:
        o.flag(s.half, "h"), put_raw(o, 'c', s.num);
        return;
    case Kind::kImm:
        o.v.fmt("%d", s.val);
        return;
    default:
        o.flag(s.half, "h"), put_rel(o, s, false);
        return;
    }
}

void dis_cat3(Out& o, const Instr& in, const OpInfo& oi)
{
    const Reg* s = in.src;
    const bool nop = in.nop, dp = oi.cls == k3Dp;
    put_head(o, in, false);
    if (nop || !dp) put_rpt(o, in);
    o.flag(in.ul, "(ul)");
    o.s(oi.name);
    if (dp) o.s(in.mixed ? ".mixed" : ".unsigned"), o.s(in.high ? ".high" : ".low");
    o.c(' ');
    o.flag((oi.cls == k3Fixed || dp) && in.sat, "(sat)");
    if (!dp) o.flag(in.dst[0].half && (oi.cls == k3Wmm || in.dst[0].num <= 0xf7u), "h");
    put_gpr(o, in.dst[0].num);
    o.s(", ");
    if (!dp) o.flag(s[0].neg, "(neg)");
    o.flag(!nop && s[0].r, "(r)");
    put_c3src(o, s[0]);
    o.s(", ");
    if (!dp) o.flag(s[1].neg, "(neg)");
    o.flag(!nop && s[1].r, "(r)");
    if (!dp) o.flag(s[1].half, "h");
    put_gpr(o, s[1].num);
    o.s(", ");
    o.flag(s[2].neg, "(neg)");
    o.flag((!nop || dp) && s[2].r, "(r)");
    put_c3src(o, s[2]);
}

void dis_cat4(Out& o, const Instr& in, const OpInfo& oi)
{
    put_head(o, in, false);
    o.flag(in.sat, "(sat)");
    put_rpt(o, in);
    o.flag(in.ul, "(ul)");
    o.v.fmt("%s ", oi.name);
    o.flag(in.dst[0].half && in.dst[0].num <= 0xf7u, "h");
    put_gpr(o, in.dst[0].num);
    o.s(", ");
    put_msrc(o, in.src[0], false, true);
}

void dis_cat5(Out& o, const Instr& in, const OpInfo& oi, Gen gen)
{
    put_head(o, in, false);
    o.s(oi.name);
    if (oi.cls == k5Tcinv) return;
    const bool samp = oi.flags & kHasSamp, tex = oi.flags & kHasTex;
    const bool tex_cls = oi.cls == k5Tex, isam = oi.cls == k5Isam;
    const uint8_t mode = in.desc_mode;
    if (oi.cls == k5Brcst) o.v.fmt(".w%u", 2u << in.size);
    if (oi.cls != k5Brcst && oi.cls != k5Quad) {
        o.flag(in.is3d, ".3d"), o.flag(in.a, ".a"), o.flag((tex_cls || isam) && in.o, ".o"), o.flag(tex_cls && in.p, ".p");
        o.flag(in.sv, isam ? ".v" : ".s");
        if (in.desc) {
            if (is_op(in, Op::kImgBindless)) o.s(in.ssd ? ".ssd" : ".sad");
            o.flag(mode < 6, ".s2en");
            o.flag(mode == 0 || mode == 1 || mode == 5, ".uniform");
            o.flag(mode >= 2 && mode <= 4, ".nonuniform");
            if (bindless_mode(mode)) o.v.fmt(".base%u", in.base);
        }
        o.flag(isam && in.one_d, ".1d"), o.flag(tex_cls && in.clp, ".clp");
        o.flag(in.type == Type::kU8_32, ".rck");
    }
    o.c(' ');
    if ((oi.flags & kHasType) && in.type != Type::kU8_32) o.v.fmt("(%s)", kTypeName[static_cast<unsigned>(in.type)]);
    o.v.fmt("(%s)", kWrmask[in.wrmask & 15u]);
    o.flag(type_half(in.type), "h");
    put_gpr(o, in.dst[0].num);
    const char* h = (oi.nsrc > 0 ? in.src[0] : in.src[1]).half ? "h" : "";
    if (oi.nsrc > 0) o.v.fmt(", %s", h), put_gpr(o, in.src[0].num);
    if (oi.cls == k5Brcst) return;
    if (in.src[1].kind == Kind::kGpr)
        o.v.fmt(", %s", h), put_gpr(o, in.src[1].num);
    else if (in.src[1].kind == Kind::kImm && in.src[1].val)
        o.v.fmt("+%d", in.src[1].val);
    if (oi.cls == k5Quad) return;
    if (!in.desc) {
        if (samp) o.v.fmt(", s#%u", in.samp);
        if (tex) o.v.fmt(", t#%u", in.tex);
        return;
    }
    if (mode < 6) {
        o.v.fmt(", %s", bindless_mode(mode) ? "" : "h"), put_gpr(o, in.src[2].num);
    } else if (mode == 6 || gen < Gen::kA7xx) {
        if (samp) o.v.fmt(", s#%u", in.samp);
        if (tex && mode == 6) o.v.fmt(", t#%u", in.tex);
    } else if (tex) {
        o.v.fmt(", t#%u", in.tex);
    }
    o.flag(mode == 1 || mode == 3 || mode == 7, ", a1.x");
}

void put_c6src(Out& o, const Reg& s)
{
    if (s.kind == Kind::kImm)
        o.v.fmt("%d", s.val);
    else
        put_raw(o, s.kind == Kind::kConst ? 'c' : 'r', s.num);
}

void put_off(Out& o, int32_t v)
{
    if (v) o.v.fmt("%s%d", v > 0 ? "+" : "", v);
}

void put_desc(Out& o, const Instr& in)
{
    if (in.mode < 3)
        o.v.fmt(".%s", kMode[in.mode]);
    else
        o.v.fmt(".%u", in.mode);
    if (in.bindless) o.v.fmt(".base%u", in.base);
}

// ldg.a/stg.a address: a6xx g[src1+(((src2<<shift)+off)<<type_shift)], a7xx g[src1+src2+off]
void put_gaddr(Out& o, const Instr& in, Gen gen)
{
    const Reg* s = in.src;
    o.s("g[");
    put_c6src(o, s[0]);
    if (s[1].kind == Kind::kNone) {
        put_off(o, in.imm);
        o.c(']');
        return;
    }
    o.c('+');
    if (gen >= Gen::kA7xx) {
        put_gpr(o, s[1].num);
        o.v.fmt("+%d]", in.imm);
        return;
    }
    const unsigned ts = static_cast<unsigned>(in.type) >= 6 ? 0u : type_half(in.type) ? 1u : 2u;
    auto off = [&]() {
        if (in.imm) o.v.fmt("+%d", in.imm);
    };
    if (ts == 0) {
        put_gpr(o, s[1].num), off();
    } else if (!in.imm) {
        o.c('('), put_gpr(o, s[1].num), o.v.fmt("<<%u)", in.shift + ts);
    } else if (!in.shift) {
        o.s("(("), put_gpr(o, s[1].num), off(), o.v.fmt(")<<%u)", ts);
    } else {
        o.s("((("), put_gpr(o, s[1].num), o.v.fmt("<<%u)", in.shift), off(), o.v.fmt(")<<%u)", ts);
    }
    o.c(']');
}

void put_cdst(Out& o, const Instr& in)
{
    if (in.cdst_a1) {
        o.s("a1.x");
        if (in.cdst) o.v.fmt("+%u", in.cdst);
    } else {
        o.v.fmt("%u", in.cdst);
    }
}

void dis_cat6(Out& o, const Instr& in, const OpInfo& oi, Gen gen)
{
    const Reg* s = in.src;
    const Reg& d = in.dst[0];
    const char* tn = kTypeName[static_cast<unsigned>(in.type)];
    const char* th = type_half(in.type) ? "h" : "";
    put_head(o, in, false);
    switch (in.op) {
    case Op::kLdg:
        o.v.fmt("ldg%s.%s %s", s[1].kind != Kind::kNone ? ".a" : "", tn, th), put_gpr(o, d.num), o.s(", ");
        put_gaddr(o, in, gen);
        o.v.fmt(", %u", in.size);
        return;
    case Op::kStg:
        o.v.fmt("stg%s.%s ", s[1].kind != Kind::kNone ? ".a" : "", tn);
        put_gaddr(o, in, gen);
        o.v.fmt(", %s", th), put_gpr(o, s[2].num), o.v.fmt(", %u", in.size);
        return;
    case Op::kLdgK:
        o.v.fmt("ldg.k.%s c[", tn), put_cdst(o, in), o.s("], g["), put_c6src(o, s[0]), put_off(o, in.imm), o.s("], ");
        put_c6src(o, s[1]);
        return;
    case Op::kLdl:
    case Op::kLdp:
    case Op::kLdlw:
        o.v.fmt("%s.%s %s", oi.name, tn, th), put_gpr(o, d.num);
        o.v.fmt(", %c[", is_op(in, Op::kLdp) ? 'p' : 'l'), put_gpr(o, s[0].num), put_off(o, in.imm);
        o.v.fmt("], %u", in.size);
        return;
    case Op::kStl:
    case Op::kStp:
    case Op::kStlw:
        o.v.fmt("%s.%s %c[", oi.name, tn, is_op(in, Op::kStp) ? 'p' : 'l'), put_gpr(o, s[0].num), put_off(o, in.imm);
        o.v.fmt("], %s", th), put_gpr(o, s[1].num), o.v.fmt(", %u", in.size);
        return;
    case Op::kLdlv:
        o.v.fmt("ldlv.%s %s", tn, th), put_gpr(o, d.num), o.v.fmt(", l[%d], %u", in.imm, in.size);
        return;
    case Op::kStc:
    case Op::kStsc:
        o.v.fmt("%s.%s c[", oi.name, tn), put_cdst(o, in), o.s("], ");
        if (s[0].kind == Kind::kImm)
            o.v.fmt("%d", s[0].val);
        else
            put_gpr(o, s[0].num);
        o.v.fmt(", %u", in.size);
        return;
    case Op::kLdc:
        o.v.fmt("ldc%s.offset%d.%u", in.u ? ".u" : "", in.imm, in.comps), put_desc(o, in), o.c(' '), put_gpr(o, d.num), o.s(", ");
        put_c6src(o, s[0]), o.s(", "), put_c6src(o, in.res);
        return;
    case Op::kLdcK:
        o.v.fmt("ldc.%u.k", in.size), put_desc(o, in), o.s(" c[a1.x], "), put_c6src(o, s[0]), o.s(", "), put_c6src(o, in.res);
        return;
    case Op::kGetspid:
    case Op::kGetwid:
    case Op::kGetfiberid:
        o.v.fmt("%s.%s ", oi.name, tn), put_gpr(o, d.num);
        return;
    default:
        break;
    }
    const char* typed = in.typed ? "typed" : "untyped";
    switch (in.op) {
    case Op::kResinfoB:
    case Op::kResbase:
        o.v.fmt("%s.%s.%ud.%s.%u", oi.name, typed, in.dim, tn, in.comps), put_desc(o, in), o.c(' '), put_gpr(o, d.num);
        o.s(", "), put_c6src(o, in.res);
        return;
    case Op::kLdibB:
    case Op::kStibB:
        o.v.fmt("%s.%s.%ud.%s%s.%u", oi.name, typed, in.dim, tn, in.rck ? ".rck" : "", in.comps), put_desc(o, in);
        o.v.fmt(" %s", th), put_gpr(o, is_op(in, Op::kStibB) ? s[0].num : d.num), o.s(", "), put_gpr(o, s[1].num);
        if (in.imm) o.v.fmt("+%d", in.imm);
        o.s(", "), put_c6src(o, in.res);
        return;
    case Op::kAtomicB:
        o.v.fmt("atomic.b.%s.%s.%ud.%s.%u", kAtomic[static_cast<unsigned>(in.aop)], typed, in.dim,
                in.type == Type::kU8 ? "u64" : tn, in.comps);
        put_desc(o, in), o.c(' '), put_gpr(o, d.num), o.s(", "), put_gpr(o, s[1].num), o.s(", "), put_c6src(o, in.res);
        return;
    case Op::kAtomicL:
    case Op::kAtomicG: {
        const bool g = is_op(in, Op::kAtomicG);
        o.v.fmt("atomic%s.%s.%s.%ud.%s.%u.%c ", g ? ".g" : "", kAtomic[static_cast<unsigned>(in.aop)], typed, in.dim,
                g && in.type == Type::kU8 ? "u64" : tn, in.comps, g ? 'g' : 'l');
        put_gpr(o, d.num), o.s(g ? ", " : ", l["), put_c6src(o, s[0]), o.s(g ? ", " : "], "), put_c6src(o, s[1]);
        return;
    }
    case Op::kShfl:
        o.v.fmt("shfl.%s.%s %s", kShfl[in.index], tn, th), put_gpr(o, d.num), o.v.fmt(", %s", th), put_gpr(o, s[0].num);
        o.s(", "), put_c6src(o, s[1]);
        return;
    default:
        o.s("ray_intersection "), put_gpr(o, d.num), o.s(", ["), put_c6src(o, s[0]), o.s("], ");
        put_gpr(o, s[1].num), o.s(", "), put_gpr(o, s[2].num), o.s(", "), put_gpr(o, s[3].num);
        return;
    }
}

void dis_cat7(Out& o, const Instr& in, const OpInfo& oi)
{
    put_head(o, in, false);
    o.s(oi.name);
    switch (oi.cls) {
    case k7Barrier:
        o.flag(in.g, ".g"), o.flag(in.l, ".l"), o.flag(in.rd, ".r"), o.flag(in.wr, ".w");
        return;
    case k7Sleep:
        o.s(in.sleep_long ? ".l" : ".s");
        return;
    case k7Data:
        o.s(in.all ? ".all" : ".shr");
        return;
    case k7Alias: {
        const Reg& s = in.src[0];
        const bool h = s.half;
        o.v.fmt(".%s.%c%u.%u ", kScope[in.scope], in.alias_b ? 'b' : 'f', h ? 16u : 32u, in.index);
        if (in.scope == 1) {
            o.v.fmt("rt%u.%c", in.dst[0].num >> 2, kSwz[in.dst[0].num & 3u]);
        } else {
            o.flag(h, "h"), put_gpr(o, in.dst[0].num);
        }
        o.s(", ");
        const uint32_t v = static_cast<uint32_t>(s.val);
        if (s.kind == Kind::kGpr) {
            o.flag(h, "h"), put_gpr(o, s.num);
        } else if (s.kind == Kind::kConst) {
            o.flag(h, "h"), put_raw(o, 'c', s.num);
        } else if (!in.alias_b) {
            o.s(h ? "h(" : "(");
            if (h)
                put_f16(o, v & 0xffffu);
            else
                put_f32(o, v);
            o.c(')');
        } else {
            o.v.fmt(h ? "h(0x%x)" : "(0x%x)", h ? v & 0xffffu : v);
        }
        return;
    }
    default:
        return;
    }
}

constexpr uint64_t bits(unsigned lo, unsigned hi) { return (~uint64_t{0} >> (63 - hi)) & (~uint64_t{0} << lo); }

// Bits the ISA description leaves open ('x' patterns and asserted-zero bits) for a decoded
// instruction: a difference there makes a word kReserved, anywhere else kInvalid.
uint64_t dontcare(const Instr& in, Gen gen)
{
    const OpInfo& oi = info(in.op);
    const bool a7 = gen >= Gen::kA7xx;
    switch (oi.cat) {
    case 0:
        switch (oi.cls) {
        case k0Imm: return bits(32, 39) | bits(43, 43) | bits(45, 47) | bits(50, 51) | bits(52, 54);
        case k0Getlast: return bits(32, 39) | bits(43, 43) | bits(45, 47) | bits(50, 51);
        case k0Brac: return bits(43, 43) | bits(45, 47) | bits(50, 51) | bits(52, 54);
        case k0Br1: return bits(32, 36) | bits(43, 43) | bits(45, 47) | bits(50, 51);
        case k0Br2: return bits(32, 36) | bits(43, 43) | bits(50, 51);
        default: return bits(43, 43) | bits(50, 51);
        }
    case 2: {
        uint64_t m = oi.cls == k2One ? bits(16, 31) | bits(48, 50) : oi.cls == k2Two ? bits(48, 50) : oi.cls == k2Input ? bits(48, 49) : 0;
        if (in.src[0].kind == Kind::kConst) m |= bits(13, 13);
        if (oi.cls != k2One && in.src[1].kind == Kind::kConst) m |= bits(29, 29);
        // float table sources carry their own precision, FULL is then left open
        if (in.src[0].kind == Kind::kFlut && (oi.cls == k2One || in.src[1].kind == Kind::kFlut)) m |= bits(46, 46) | bits(52, 52);
        return m | (is_p0(in.dst[0].num) ? bits(46, 46) : 0);
    }
    case 3:
        return (in.src[0].kind == Kind::kConst ? bits(11, 11) : 0) | (in.src[2].kind == Kind::kConst ? bits(27, 27) : 0) |
               (oi.cls != k3Dp && oi.cls != k3Wmm && is_p0(in.dst[0].num) ? bits(46, 46) : 0);
    case 4:
        return bits(16, 31) | bits(47, 51) | (in.src[0].kind == Kind::kConst ? bits(13, 13) : 0) |
               (in.src[0].kind == Kind::kFlut ? bits(46, 46) | bits(52, 52) : 0) | (is_p0(in.dst[0].num) ? bits(46, 46) : 0);
    case 5: {
        if (oi.cls == k5Tcinv) return bits(0, 53);
        uint64_t m = bits(17, 17);
        if (oi.nsrc == 0) m |= bits(1, 8);
        if (in.src[1].kind == Kind::kNone) m |= bits(9, 16);
        if (oi.nsrc == 0 && in.src[1].kind == Kind::kNone) m |= bits(0, 0);
        // brcst/quad_shuffle show no sampler, texture or descriptor (Mesa ir3-cat5.xml #instruction-cat5-brcst)
        if (oi.cls == k5Brcst || oi.cls == k5Quad) return m | bits(21, 31) | bits(47, 47) | bits(51, 51);
        if (oi.cls == k5Isam && in.o) m |= bits(53, 53);
        const bool samp = oi.flags & kHasSamp, tex = oi.flags & kHasTex;
        if (!in.desc) return m | bits(19, 20) | bits(47, 47) | (samp ? 0 : bits(21, 24)) | (tex ? 0 : bits(25, 31));
        if (in.desc_mode == 6) return m | (samp ? 0 : bits(21, 24)) | (tex ? 0 : bits(25, 28));
        if (in.desc_mode == 7 && !(a7 ? tex : samp)) m |= bits(21, 28);
        return m;
    }
    case 6:
        switch (in.op) {
        case Op::kLdg:
            if (in.src[1].kind == Kind::kNone) return bits(27, 29) | bits(40, 48);
            return bits(27, 29) | bits(40, 40) | (a7 ? bits(9, 12) : bits(11, 11) | bits(41, 48));
        case Op::kLdgK: return bits(41, 48);
        // stg DST_OFF (bit 40) has no known function, Mesa's encoder always sets it
        case Op::kStg:
            if (in.src[1].kind == Kind::kNone) return bits(0, 0) | bits(14, 22) | bits(27, 29) | bits(40, 40);
            return bits(0, 0) | bits(27, 29) | bits(40, 40) | (a7 ? bits(9, 12) : bits(11, 11) | bits(14, 22));
        case Op::kLdl:
        case Op::kLdp:
        case Op::kLdlw: return bits(22, 22) | bits(40, 48) | bits(52, 53);
        case Op::kLdlv: return bits(40, 48) | bits(52, 53);
        case Op::kStl:
        case Op::kStlw: return bits(0, 0) | bits(14, 22) | bits(52, 53);
        case Op::kStp: return bits(14, 22) | bits(52, 53);
        case Op::kStc: return bits(0, 0) | bits(9, 13) | bits(27, 31) | bits(41, 48) | bits(52, 53);
        case Op::kStsc: return bits(0, 0) | bits(14, 21) | bits(40, 40) | bits(41, 48);
        case Op::kRayIntersection: return bits(9, 12) | bits(22, 23) | bits(40, 40) | bits(49, 53);
        // bit 21 (SP) only changes the a8xx disassembly
        case Op::kLdc: return bits(0, 0) | bits(20, 21) | bits(51, 51);
        case Op::kLdcK: return bits(0, 0) | bits(20, 21) | bits(51, 51) | bits(9, 11);
        case Op::kGetspid:
        case Op::kGetwid: return bits(9, 11) | bits(20, 21) | bits(23, 23) | bits(24, 31) | bits(41, 48) | bits(52, 52);
        case Op::kGetfiberid: return bits(9, 11) | bits(20, 21) | bits(24, 31) | bits(41, 48) | bits(52, 52);
        case Op::kLdibB:
        case Op::kStibB: {
            // ldib.b bit 0 is open, except where it makes the word an ldl/ldp/ldlw or a7xx
            // ray_intersection too (OFFSET_LO doubles as their opcode)
            const int lo = in.imm & 31;
            const bool alias = in.has_off && (lo == 1 || lo == 2 || lo == 10 || (a7 && lo == 14));
            return (in.op == Op::kLdibB && !alias ? bits(0, 0) : 0) | (in.has_off ? 0 : bits(4, 5) | bits(54, 58));
        }
        case Op::kAtomicB: return bits(0, 0);
        case Op::kShfl: return bits(40, 44) | bits(48, 48);
        default: return 0;
        }
    case 7:
        switch (oi.cls) {
        case k7Barrier: return bits(0, 43) | bits(45, 48) | bits(50, 50);
        case k7Data: return bits(0, 43) | bits(45, 50) | bits(53, 54);
        case k7Sleep: return bits(0, 43) | bits(45, 50) | bits(52, 54);
        case k7Plain: return bits(0, 43) | bits(45, 54);
        case k7Fixed: return bits(0, 43) | (in.op == Op::kCcinv ? bits(45, 48) | bits(50, 50) : 0);
        default: return bits(45, 46) | bits(53, 54);
        }
    default:
        return 0;
    }
}

} // namespace

bool encode(const Instr& in, Gen gen, uint32_t w[2], const char** err)
{
    Enc e;
    if (!enc_any(e, in, gen)) {
        if (err) *err = e.err;
        return false;
    }
    w[0] = static_cast<uint32_t>(e.w);
    w[1] = static_cast<uint32_t>(e.w >> 32);
    return true;
}

Status decode(const uint32_t w[2], Gen gen, Instr& out)
{
    out = Instr{};
    const Dec d{static_cast<uint64_t>(w[1]) << 32 | w[0]};
    uint32_t again[2];
    if (!dec_any(d, gen, out) || !encode(out, gen, again)) return Status::kInvalid;
    const uint64_t diff = d.w ^ (static_cast<uint64_t>(again[1]) << 32 | again[0]);
    if (diff & ~dontcare(out, gen)) return Status::kInvalid;
    return diff ? Status::kReserved : Status::kOk;
}

bool disasm(const Instr& in, Gen gen, Vec<char>& out)
{
    uint32_t w[2];
    if (!encode(in, gen, w)) return false;
    Out o{out};
    const OpInfo& oi = info(in.op);
    switch (oi.cat) {
    case 0: dis_cat0(o, in, oi); break;
    case 1: dis_cat1(o, in, oi); break;
    case 2: dis_cat2(o, in, oi); break;
    case 3: dis_cat3(o, in, oi); break;
    case 4: dis_cat4(o, in, oi); break;
    case 5: dis_cat5(o, in, oi, gen); break;
    case 6: dis_cat6(o, in, oi, gen); break;
    default: dis_cat7(o, in, oi); break;
    }
    return !out.failed();
}

void disasm_words(const uint32_t* w, size_t n, Gen gen, Vec<char>& out)
{
    for (size_t i = 0; i < n; ++i, w += 2) {
        Instr in;
        const Status st = decode(w, gen, in);
        if (st == Status::kInvalid || !disasm(in, gen, out)) out.fmt("raw 0x%08X%08X", w[1], w[0]);
        if (st == Status::kReserved) out.fmt("\t; reserved bits set");
        out.push('\n');
    }
}

const char* op_name(Op op) { return op < Op::kCount ? info(op).name : "?"; }

bool Emitter::emit(const Instr& in)
{
    uint32_t w[2];
    if (err_ || !encode(in, gen_, w, &err_)) return false;
    if (!words_.push(w[0]) || !words_.push(w[1])) err_ = "out of memory";
    return !err_;
}

} // namespace fb::adreno::ir3
