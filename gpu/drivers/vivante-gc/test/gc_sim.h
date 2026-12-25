// Vivante GC shader instruction simulator, the host reference for the shader compiler tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Written only from Mesa's etnaviv ISA description (src/etnaviv/isa/etnaviv.xml), the older
// opcode list (hw/isa.xml.h) and Mesa's documented usage; no driver encoder code is used.
// Choices that the documentation does not pin down are marked UNVERIFIED.

#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

namespace gcsim {

constexpr uint32_t kLanes = 4; // one 2x2 quad, lane = x + 2 * y

struct Config {
    int halti = 0;                    // -1: below HALTI0. Integer ops (types s32/u32 and the integer opcodes) are an error below 2
    bool fast_transcendentals = false;
    bool sign_floor_ceil = true;      // SIGN, FLOOR, CEIL exist
    bool sqrt_trig = true;            // SQRT, SIN, COS exist
    bool one_const_limit = true;
    uint32_t temps = 64;              // t0..temps-1; an access beyond is an error
    uint32_t uniforms = 256;          // vec4 uniforms
    double rcp_error = 0;             // RCP results times 1 + rcp_error: tests of code that has to stand the unit's error
};

struct TexReq {                       // one texture instruction for the lanes in `lanes`
    uint32_t opcode;                  // 7-bit opcode
    uint32_t sampler;                 // TEX_ID
    uint32_t lanes;
    bool use[3];
    uint32_t src[3][4][kLanes];       // sources after swizzle and modifiers
};

// fills out[component][lane] before TEX_SWIZ, which the simulator applies
using TexFn = std::function<void(const TexReq&, uint32_t out[4][kLanes])>;
// LOAD: the dword at a GPU address, false where nothing is mapped
using MemFn = std::function<bool(uint32_t addr, uint32_t& out)>;
// STORE and atomics: write the dword at a GPU address, false where nothing is mapped
using StoreFn = std::function<bool(uint32_t addr, uint32_t v)>;

inline bool g_trace = false; // print every write of lane 0
namespace detail {

using u128 = unsigned __int128;

inline u128 pack(const uint32_t w[4]) {
    return u128(w[0]) | u128(w[1]) << 32 | u128(w[2]) << 64 | u128(w[3]) << 96;
}
inline uint32_t field(u128 v, unsigned lo, unsigned hi) {
    return uint32_t((v >> lo) & ((u128(1) << (hi - lo + 1)) - 1));
}
inline float f32(uint32_t u) { return std::bit_cast<float>(u); }
inline uint32_t u32(float f) { return std::bit_cast<uint32_t>(f); }

// etnaviv.xml #type
enum : uint32_t { T_F32 = 0, T_S32 = 1, T_S8 = 2, T_U16 = 3, T_F16 = 4, T_S16 = 5, T_U32 = 6, T_U8 = 7 };
// etnaviv.xml #reg_group
enum : uint32_t { RG_TEMP = 0, RG_INTERNAL = 1, RG_UNIFORM0 = 2, RG_UNIFORM1 = 3, RG_IMMED = 7 };
// etnaviv.xml #cond
enum : uint32_t {
    C_TRUE = 0, C_GT, C_LT, C_GE, C_LE, C_EQ, C_NE, C_AND, C_OR, C_XOR,
    C_NOT, C_NZ, C_GEZ, C_GZ, C_LEZ, C_LZ, C_SELMSB = 22
};

inline const char* cond_name(uint32_t c) {
    static const char* const n[16] = {"", ".gt", ".lt", ".ge", ".le", ".eq", ".ne", ".and",
                                      ".or", ".xor", ".not", ".nz", ".gez", ".gz", ".lez", ".lz"};
    return c < 16 ? n[c] : c == C_SELMSB ? ".selmsb" : nullptr;
}
inline bool cond_unary(uint32_t c) { return (c >= C_NOT && c <= C_LZ) || c == C_SELMSB; }
inline bool cond_binary(uint32_t c) { return c >= C_GT && c <= C_XOR; }

inline const char* type_name(uint32_t t) {
    static const char* const n[8] = {"", ".s32", ".s8", ".u16", ".f16", ".s16", ".u32", ".u8"};
    return n[t & 7];
}

// Source usage per instruction form, from the bitset patterns in etnaviv.xml
enum class Form : uint8_t {
    None, NoSrc, Src0, Src2, Src0Src1, Src0Src2, Src1Src2, Src0Src1Src2,
    CondSrc0Src1, CondSrc0Src1Src2, Call, Branch, Kill, TexSrc0MaybeSrc2, TexMaybe, TexAll
};

enum Cls : uint8_t {
    NOP, ADD, MAD, MUL, DP2, DP3, DP4, DSX, DSY, MOV, MOVAR, RCP, RSQ, SELECT, SET, EXP, LOG, FRC,
    CALL, RET, BRANCH, KILL, TEX, SQRT, SIN, COS, FLOOR, CEIL, SIGN, I2F, F2I, CMP, IMULLO0, MOVAI,
    IABS, LEADZERO, LSHIFT, RSHIFT, OR, AND, XOR, NOT, POPCOUNT, DIV, BITREV, LOAD, STORE, ATOMIC, UNSIM
};

enum : uint16_t {
    F_INT = 1,        // integer opcode: HALTI2, type s32/u32
    F_FLT = 2,        // type f32 only
    F_ANY = 4,        // type f32, s32 or u32
    F_SCALAR = 8,     // reads swizzled .x, replicates
    F_TRANSC = 16,    // split result with fast transcendentals
    F_SFC = 32,       // needs SIGN/FLOOR/CEIL
    F_SQRTTRIG = 64,  // needs SQRT/SIN/COS
    F_FAST = 128,     // needs fast transcendentals
    F_HALTI2 = 256,   // needs HALTI2
    F_F2I = 512,      // type is any integer destination type
    F_DST = 1024,     // writes a temp
};

struct OpInfo {
    const char* name = nullptr;
    Form form = Form::None;
    Cls cls = UNSIM;
    uint16_t flags = 0;
};

// Opcode table from etnaviv.xml (bits 5:0 plus OPCODE_BIT6 at bit 80)
inline const OpInfo* op_table() {
    static const auto table = [] {
        std::vector<OpInfo> t(128);
        auto d = [&](uint32_t op, const char* name, Form form, Cls cls, uint16_t flags) { t[op] = {name, form, cls, flags}; };
        d(0x00, "nop", Form::NoSrc, NOP, 0);
        d(0x01, "add", Form::Src0Src2, ADD, F_ANY | F_DST);
        d(0x02, "mad", Form::Src0Src1Src2, MAD, F_ANY | F_DST);
        d(0x03, "mul", Form::Src0Src1, MUL, F_ANY | F_DST);
        d(0x05, "dp3", Form::Src0Src1, DP3, F_FLT | F_DST);
        d(0x06, "dp4", Form::Src0Src1, DP4, F_FLT | F_DST);
        d(0x07, "dsx", Form::Src0Src2, DSX, F_FLT | F_DST);
        d(0x08, "dsy", Form::Src0Src2, DSY, F_FLT | F_DST);
        d(0x09, "mov", Form::Src2, MOV, F_ANY | F_DST);
        d(0x0a, "movar", Form::Src2, MOVAR, F_FLT);
        d(0x0c, "rcp", Form::Src2, RCP, F_FLT | F_SCALAR | F_DST);
        d(0x0d, "rsq", Form::Src2, RSQ, F_FLT | F_SCALAR | F_DST);
        d(0x0f, "select", Form::CondSrc0Src1Src2, SELECT, F_ANY | F_DST);
        d(0x10, "set", Form::CondSrc0Src1, SET, F_ANY | F_DST);
        d(0x11, "exp", Form::Src2, EXP, F_FLT | F_SCALAR | F_DST);
        d(0x12, "log", Form::Src2, LOG, F_FLT | F_SCALAR | F_TRANSC | F_DST);
        d(0x13, "frc", Form::Src2, FRC, F_FLT | F_DST);
        d(0x14, "call", Form::Call, CALL, 0);
        d(0x15, "ret", Form::NoSrc, RET, 0);
        d(0x16, "branch", Form::Branch, BRANCH, F_ANY);
        d(0x17, "texkill", Form::Kill, KILL, F_ANY);
        d(0x18, "texld", Form::TexSrc0MaybeSrc2, TEX, F_ANY | F_DST);
        d(0x19, "texldb", Form::TexMaybe, TEX, F_ANY | F_DST);
        d(0x1a, "texldd", Form::TexAll, TEX, F_ANY | F_DST);
        d(0x1b, "texldl", Form::TexMaybe, TEX, F_ANY | F_DST);
        d(0x21, "sqrt", Form::Src2, SQRT, F_FLT | F_SCALAR | F_SQRTTRIG | F_DST);
        d(0x22, "sin", Form::Src2, SIN, F_FLT | F_SCALAR | F_TRANSC | F_SQRTTRIG | F_DST);
        d(0x23, "cos", Form::Src2, COS, F_FLT | F_SCALAR | F_TRANSC | F_SQRTTRIG | F_DST);
        d(0x25, "floor", Form::Src2, FLOOR, F_FLT | F_SFC | F_DST);
        d(0x26, "ceil", Form::Src2, CEIL, F_FLT | F_SFC | F_DST);
        d(0x27, "sign", Form::Src2, SIGN, F_ANY | F_SFC | F_DST);
        d(0x2a, "barrier", Form::NoSrc, NOP, 0);
        d(0x2d, "i2f", Form::Src0, I2F, F_INT | F_DST);
        d(0x2e, "f2i", Form::Src0, F2I, F_INT | F_F2I | F_DST);
        d(0x31, "cmp", Form::CondSrc0Src1Src2, CMP, F_ANY | F_DST);
        d(0x32, "load", Form::Src0Src1, LOAD, F_INT | F_DST);
        d(0x33, "store", Form::Src0Src1Src2, STORE, F_INT);
        d(0x3c, "imullo0", Form::Src0Src1, IMULLO0, F_INT | F_SCALAR | F_DST);
        d(0x49, "txf", Form::TexAll, TEX, F_ANY | F_DST);
        d(0x56, "movai", Form::Src2, MOVAI, F_INT);
        d(0x57, "iabs", Form::Src2, IABS, F_INT | F_DST);
        d(0x58, "leadzero", Form::Src2, LEADZERO, F_INT | F_DST);
        d(0x59, "lshift", Form::Src0Src2, LSHIFT, F_INT | F_DST);
        d(0x5a, "rshift", Form::Src0Src2, RSHIFT, F_INT | F_DST);
        d(0x5c, "or", Form::Src0Src2, OR, F_INT | F_DST);
        d(0x65, "atomic_add", Form::Src0Src1Src2, ATOMIC, F_INT | F_DST);
        d(0x66, "atomic_xchg", Form::Src0Src1Src2, ATOMIC, F_INT | F_DST);
        d(0x67, "atomic_cmp_xchg", Form::Src0Src1Src2, ATOMIC, F_INT | F_DST);
        d(0x68, "atomic_min", Form::Src0Src1Src2, ATOMIC, F_INT | F_DST);
        d(0x69, "atomic_max", Form::Src0Src1Src2, ATOMIC, F_INT | F_DST);
        d(0x6a, "atomic_or", Form::Src0Src1Src2, ATOMIC, F_INT | F_DST);
        d(0x6b, "atomic_and", Form::Src0Src1Src2, ATOMIC, F_INT | F_DST);
        d(0x6c, "atomic_xor", Form::Src0Src1Src2, ATOMIC, F_INT | F_DST);
        d(0x5d, "and", Form::Src0Src2, AND, F_INT | F_DST);
        d(0x5e, "xor", Form::Src0Src2, XOR, F_INT | F_DST);
        d(0x5f, "not", Form::Src2, NOT, F_INT | F_DST);
        d(0x61, "popcount", Form::Src2, POPCOUNT, F_INT | F_DST);
        d(0x64, "div", Form::Src1Src2, DIV, F_FLT | F_SCALAR | F_TRANSC | F_FAST | F_DST);
        d(0x6d, "bit_rev", Form::Src0, BITREV, F_INT | F_DST);
        d(0x6f, "texldlpcf", Form::TexAll, TEX, F_ANY | F_DST);
        d(0x70, "texldgpcf", Form::TexAll, TEX, F_ANY | F_DST);
        d(0x73, "dp2", Form::Src0Src1, DP2, F_FLT | F_HALTI2 | F_DST);
        // in etnaviv.xml, not simulated
        const std::pair<uint32_t, const char*> unsim[] = {
            {0x24, "branch_any"}, {0x2b, "swizzle"}, {0x2c, "i2i"}, {0x2f, "f2irnd"},
            {0x34, "img_load_3d"}, {0x35, "img_store_3d"}, {0x36, "clamp0_max"},
            {0x37, "img_addr"}, {0x38, "img_addr_3d"}, {0x3b, "iaddsat"}, {0x40, "imulhi0"},
            {0x44, "idiv0"}, {0x48, "imod"}, {0x4c, "imadlo0"}, {0x4e, "imadlosat0"},
            {0x55, "bit_insert"}, {0x5b, "rotate"}, {0x60, "bit_extract"}, {0x72, "conv"},
            {0x74, "norm_dp2"}, {0x75, "norm_dp3"}, {0x76, "norm_dp4"}, {0x77, "norm_mul"},
            {0x79, "img_load"}, {0x7a, "img_store"}, {0x7d, "tg4"}, {0x7f, "extended"}};
        for (auto& [op, name] : unsim) t[op] = {name, Form::None, UNSIM, 0};
        return t;
    }();
    return table.data();
}

// SRCn field positions: USE, REG(9), SWIZ(8), NEG, ABS, AMODE(3), RGROUP(3)
struct SrcPos { unsigned use, reg, swiz, neg, abs, amode, rgroup; };
constexpr SrcPos kSrcPos[3] = {
    {43, 44, 54, 62, 63, 64, 67}, {70, 71, 81, 89, 90, 91, 96}, {99, 100, 110, 118, 119, 121, 124}};

struct Src {
    bool use = false, neg = false, abs = false;
    uint32_t reg = 0, swiz = 0, amode = 0, rgroup = 0;
    uint32_t imm = 0; // value of an immediate (rgroup 7)
};

struct Inst {
    uint32_t op = 0;
    const OpInfo* info = nullptr;
    uint32_t cond = 0, type = 0, rmode = 0;
    bool sat = false, dst_use = false;
    uint32_t dst_amode = 0, dst_reg = 0, mask = 0;
    uint32_t tex_id = 0, tex_amode = 0, tex_swiz = 0;
    uint32_t target = 0;
    uint32_t nsrc = 0; // BRANCH/TEXKILL variant: number of condition sources
    Src src[3];
};

inline Src read_src(u128 v, unsigned k) {
    const SrcPos& p = kSrcPos[k];
    Src s;
    s.use = field(v, p.use, p.use);
    s.reg = field(v, p.reg, p.reg + 8);
    s.swiz = field(v, p.swiz, p.swiz + 7);
    s.neg = field(v, p.neg, p.neg);
    s.abs = field(v, p.abs, p.abs);
    s.amode = field(v, p.amode, p.amode + 2);
    s.rgroup = field(v, p.rgroup, p.rgroup + 2);
    return s;
}

// 20-bit immediate payload of a rgroup 7 source; AMODE bits 2:1 select the encoding
inline uint32_t imm_raw(const Src& s) {
    return (s.amode & 1) << 19 | uint32_t(s.abs) << 18 | uint32_t(s.neg) << 17 | s.swiz << 9 | s.reg;
}

inline float half_to_float(uint32_t h) {
    uint32_t sign = (h >> 15) & 1, e = (h >> 10) & 0x1f, m = h & 0x3ff;
    float v;
    if (e == 0)
        v = std::ldexp(float(m), -24);
    else if (e == 31)
        v = m ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
    else
        v = std::ldexp(float(m | 0x400), int(e) - 25);
    return sign ? -v : v;
}

// f20: float bits 31:12, s20: sign extended, u20: zero extended, f16: half float
inline uint32_t imm_value(const Src& s) {
    uint32_t raw = imm_raw(s);
    switch (s.amode >> 1) {
    case 0: return raw << 12;
    case 1: return raw & 0x80000 ? raw | 0xfff00000u : raw;
    case 2: return raw;
    default: return u32(half_to_float(raw & 0xffff));
    }
}

struct Decoder {
    u128 v;
    const Config& cfg;
    uint32_t n;
    std::vector<std::string>& msgs;

    void fail(const std::string& m) { msgs.push_back(m); }
    void need0(const char* name, unsigned lo, unsigned hi) {
        uint32_t x = field(v, lo, hi);
        if (x) {
            char b[96];
            std::snprintf(b, sizeof(b), "%s (bits %u..%u) must be 0, is 0x%x", name, lo, hi, x);
            fail(b);
        }
    }
    void src_unused(unsigned k) {
        const SrcPos& p = kSrcPos[k];
        const struct { const char* name; unsigned lo, hi; } f[] = {
            {"USE", p.use, p.use}, {"REG", p.reg, p.reg + 8}, {"SWIZ", p.swiz, p.swiz + 7},
            {"NEG", p.neg, p.neg}, {"ABS", p.abs, p.abs}, {"AMODE", p.amode, p.amode + 2},
            {"RGROUP", p.rgroup, p.rgroup + 2}};
        std::string bad;
        for (auto& x : f)
            if (field(v, x.lo, x.hi)) bad += std::string(bad.empty() ? "" : ",") + x.name;
        if (!bad.empty()) fail("SRC" + std::to_string(k) + " is unused in this form but has " + bad + " set");
    }
    void src_used(unsigned k) {
        if (!field(v, kSrcPos[k].use, kSrcPos[k].use))
            fail("SRC" + std::to_string(k) + "_USE must be 1 in this form");
    }

    void check_src(const Src& s, unsigned k) {
        std::string pre = "SRC" + std::to_string(k) + ": ";
        switch (s.rgroup) {
        case RG_TEMP:
            if (s.amode > 4) fail(pre + "invalid AMODE " + std::to_string(s.amode));
            if (!s.amode && s.reg >= cfg.temps) fail(pre + "temp t" + std::to_string(s.reg) + " beyond the temp count");
            break;
        case RG_INTERNAL:
            if (s.reg || s.amode) fail(pre + "only internal register 0 without relative addressing is known");
            break;
        case RG_UNIFORM0:
        case RG_UNIFORM1: {
            if (s.amode > 4) fail(pre + "invalid AMODE " + std::to_string(s.amode));
            uint32_t idx = s.reg + (s.rgroup == RG_UNIFORM1 ? 128 : 0);
            if (!s.amode && idx >= cfg.uniforms) fail(pre + "uniform u" + std::to_string(idx) + " beyond the uniform count");
            break;
        }
        case RG_IMMED:
            // UNVERIFIED: Mesa only emits inline immediates from HALTI2 on
            if (cfg.halti < 2) fail(pre + "inline immediates need HALTI2");
            if ((s.amode >> 1) == 3 && (imm_raw(s) & 0xf0000)) fail(pre + "f16 immediate with bits 19..16 set");
            break;
        default:
            fail(pre + "unsupported register group " + std::to_string(s.rgroup));
        }
    }

    bool type_ok(uint16_t flags, uint32_t t) const {
        if (flags & F_F2I) return t != T_F32 && t != T_F16;
        if (flags & F_INT) return t == T_S32 || t == T_U32;
        if (flags & F_FLT) return t == T_F32;
        if (flags & F_ANY) return t == T_F32 || t == T_S32 || t == T_U32;
        return true;
    }

    bool run(Inst& in) {
        size_t before = msgs.size();
        in.op = field(v, 0, 5) | field(v, 80, 80) << 6;
        in.info = &op_table()[in.op];
        const OpInfo& oi = *in.info;
        char b[96];
        if (!oi.name) {
            std::snprintf(b, sizeof(b), "unknown opcode 0x%02x", in.op);
            fail(b);
            return false;
        }
        if (oi.cls == UNSIM) {
            std::snprintf(b, sizeof(b), "opcode 0x%02x (%s) is not simulated", in.op, oi.name);
            fail(b);
            return false;
        }
        in.cond = field(v, 6, 10);
        in.sat = field(v, 11, 11);
        in.type = field(v, 53, 53) << 2 | field(v, 94, 95);
        in.dst_use = field(v, 12, 12);
        in.dst_amode = field(v, 13, 15);
        in.dst_reg = field(v, 16, 22);
        in.mask = field(v, 23, 26);
        in.tex_id = field(v, 27, 31);
        in.rmode = field(v, 32, 33);
        in.tex_amode = field(v, 32, 34);
        in.tex_swiz = field(v, 35, 42);
        in.target = field(v, 103, 117);
        for (unsigned k = 0; k < 3; ++k) in.src[k] = read_src(v, k);

        enum { U, X, M } use[3] = {U, U, U};
        bool cf = false, tex = false, has_cond = false;
        Form form = oi.form;
        if (form == Form::Branch || form == Form::Kill) {
            // the variant follows SRC0_USE/SRC1_USE: no source, unary or binary
            in.nsrc = in.src[1].use ? 2 : in.src[0].use ? 1 : 0;
            if (in.nsrc >= 1) use[0] = X;
            if (in.nsrc == 2) use[1] = X;
            has_cond = in.nsrc > 0;
            cf = form == Form::Branch;
        }
        switch (form) {
        case Form::NoSrc: break;
        case Form::Src0: use[0] = X; break;
        case Form::Src2: use[2] = X; break;
        case Form::Src0Src1: use[0] = use[1] = X; break;
        case Form::Src0Src2: use[0] = use[2] = X; break;
        case Form::Src1Src2: use[1] = use[2] = X; break;
        case Form::Src0Src1Src2: use[0] = use[1] = use[2] = X; break;
        case Form::CondSrc0Src1: use[0] = use[1] = X; has_cond = true; break;
        case Form::CondSrc0Src1Src2: use[0] = use[1] = use[2] = X; has_cond = true; break;
        case Form::Call: cf = true; break;
        case Form::TexSrc0MaybeSrc2: use[0] = X; use[2] = M; tex = true; break;
        case Form::TexMaybe: use[0] = use[1] = use[2] = M; tex = true; break;
        case Form::TexAll: use[0] = use[1] = use[2] = X; tex = true; break;
        default: break;
        }

        // patterns shared by a form class
        if (cf) {
            need0("reserved", 12, 31);
            need0("RMODE", 32, 33);
            need0("TEX_SWIZ", 35, 42);
            need0("reserved", 99, 102);
            need0("reserved", 118, 127);
        } else if (tex) {
            need0("DST_FULL", 127, 127);
        } else {
            need0("reserved", 28, 31);
            need0("reserved", 35, 38);
            need0("reserved", 40, 41);
        }
        if (!has_cond) need0("COND", 6, 10);
        // UNVERIFIED: dual-16 thread selection (LOW_HALF/HIGH_HALF) is not simulated
        if (!cf && (field(v, 109, 109) || field(v, 120, 120))) fail("LOW_HALF/HIGH_HALF thread select is not simulated");
        unsigned nsrcs = cf ? 2 : 3; // CF forms keep TARGET where SRC2 is
        for (unsigned k = 0; k < nsrcs; ++k) {
            if (use[k] == U) src_unused(k);
            else if (use[k] == X) src_used(k);
        }
        for (unsigned k = 0; k < nsrcs; ++k)
            if (use[k] != U && in.src[k].use) {
                if (in.src[k].rgroup == RG_IMMED) in.src[k].imm = imm_value(in.src[k]);
                check_src(in.src[k], k);
            } else if (use[k] == U || !in.src[k].use) {
                in.src[k].use = false;
            }
        if (tex && !in.src[0].use) fail("texture instruction without a coordinate in SRC0");

        // type and feature checks
        if (!type_ok(oi.flags, in.type)) {
            std::snprintf(b, sizeof(b), "type %s is invalid for %s", in.type ? type_name(in.type) + 1 : "f32", oi.name);
            fail(b);
        }
        // Mesa emits BRANCH .not with type u32 on all cores (etnaviv_compiler_nir_emit.c:298)
        if (in.type != T_F32 && cfg.halti < 2 && oi.cls != BRANCH && (oi.flags & (F_ANY | F_INT | F_FLT)))
            fail(std::string("integer type ") + (type_name(in.type) + 1) + " needs HALTI2");
        if ((oi.flags & F_INT) && cfg.halti < 2) fail(std::string("integer opcode ") + oi.name + " needs HALTI2");
        if ((oi.flags & F_HALTI2) && cfg.halti < 2) fail(std::string(oi.name) + " needs HALTI2");
        if ((oi.flags & F_SFC) && !cfg.sign_floor_ceil) fail(std::string(oi.name) + " needs the SIGN_FLOOR_CEIL feature");
        if ((oi.flags & F_SQRTTRIG) && !cfg.sqrt_trig) fail(std::string(oi.name) + " needs the SQRT_TRIG feature");
        if ((oi.flags & F_FAST) && !cfg.fast_transcendentals) fail(std::string(oi.name) + " needs fast transcendentals");
        if (in.sat && in.type != T_F32 && (oi.flags & F_DST)) fail("SAT on a non-f32 type");
        if (oi.cls == LOAD) {
            // Mesa loads with type u32 and a write mask without holes from x (etnaviv_compiler_nir_ra.c:169-177)
            if (in.type != T_U32) fail("load with a type other than u32");
            if (in.mask != 1 && in.mask != 3 && in.mask != 7 && in.mask != 15) fail("load write mask not contiguous from x");
            need0("SKPHP, LOCAL, DENORM", 39, 42);
        }
        if (oi.cls == STORE) {
            // the blob's and Mesa's stores: u32, DST_USE clear, the dwords in COMPS, DENORM set (disasm.cpp, xfb)
            if (in.type != T_U32) fail("store with a type other than u32");
            if (in.dst_use || in.dst_amode || in.dst_reg) fail("store with a destination register");
            if (!in.mask) fail("store with empty COMPS");
            if (!field(v, 42, 42)) fail("store without DENORM");
        }
        if (oi.cls == ATOMIC) {
            // UNVERIFIED: one destination component receives the old value (the blob's atomics write one)
            if (in.mask & (in.mask - 1)) fail("atomic writing more than one component");
            need0("DENORM", 42, 42);
        }

        if (has_cond) {
            if (!cond_name(in.cond)) {
                fail("invalid condition " + std::to_string(in.cond));
            } else if (form == Form::Branch || form == Form::Kill) {
                if (in.nsrc == 1 && cond_binary(in.cond)) fail(std::string("binary condition ") + cond_name(in.cond) + " with one source");
                // UNVERIFIED: a unary condition in the binary form is treated as an encoder error
                if (in.nsrc == 2 && !cond_binary(in.cond)) fail(std::string("condition ") + (in.cond ? cond_name(in.cond) : ".true") + " with two sources");
                // UNVERIFIED: Mesa broadcasts the condition swizzle (etnaviv_compiler_nir_emit.c:299,327)
                for (unsigned k = 0; k < in.nsrc; ++k) {
                    const Src& s = in.src[k];
                    uint32_t c = s.swiz & 3;
                    if (s.rgroup != RG_IMMED && s.swiz != (c | c << 2 | c << 4 | c << 6))
                        fail("condition SRC" + std::to_string(k) + " swizzle is not a broadcast");
                }
            }
        }

        if (oi.flags & F_DST) {
            if (!in.dst_use) fail("DST_USE is 0 on an instruction with a destination");
            if (!in.mask) fail("empty write mask");
            if (in.dst_amode > 4) fail("invalid DST AMODE " + std::to_string(in.dst_amode));
            if (!in.dst_amode && in.dst_reg >= cfg.temps) fail("destination t" + std::to_string(in.dst_reg) + " beyond the temp count");
        }
        if ((oi.cls == MOVAR || oi.cls == MOVAI) && !in.mask) fail("empty write mask");
        if (tex && in.tex_amode > 4) fail("invalid TEX AMODE " + std::to_string(in.tex_amode));
        if ((oi.flags & F_TRANSC) && cfg.fast_transcendentals) {
            if (in.mask != 3) fail(std::string(oi.name) + " with fast transcendentals must write .xy");
            // UNVERIFIED: Mesa sets RTZ on these ops with fast transcendentals (etnaviv_compiler_nir_emit.c:182)
            if (in.rmode != 1) fail(std::string(oi.name) + " with fast transcendentals needs RMODE rtz");
            if (in.sat) fail(std::string(oi.name) + " with fast transcendentals cannot saturate the factors");
        }
        if (oi.cls == DSX || oi.cls == DSY) {
            // UNVERIFIED: Mesa passes the same operand in SRC0 and SRC2 (etnaviv_compiler_nir.c:701-731)
            const Src &a = in.src[0], &c = in.src[2];
            if (a.reg != c.reg || a.swiz != c.swiz || a.neg != c.neg || a.abs != c.abs || a.amode != c.amode || a.rgroup != c.rgroup)
                fail(std::string(oi.name) + " SRC2 differs from SRC0");
        }
        if (cf && in.target > n) fail("branch target " + std::to_string(in.target) + " beyond the program end " + std::to_string(n));

        // etnaviv_asm.c:30-75: one distinct uniform per instruction
        if (cfg.one_const_limit) {
            int64_t key = -1;
            for (unsigned k = 0; k < nsrcs; ++k) {
                const Src& s = in.src[k];
                if (!s.use || (s.rgroup != RG_UNIFORM0 && s.rgroup != RG_UNIFORM1)) continue;
                int64_t kk = int64_t(s.reg + (s.rgroup == RG_UNIFORM1 ? 128 : 0)) << 3 | s.amode;
                if (key < 0) key = kk;
                else if (key != kk) {
                    fail("reads two different uniforms (one-const limit)");
                    break;
                }
            }
        }
        return msgs.size() == before;
    }
};

inline bool decode(const uint32_t w[4], const Config& cfg, uint32_t n, Inst& in, std::vector<std::string>& msgs) {
    Decoder d{pack(w), cfg, n, msgs};
    return d.run(in);
}

inline uint32_t sat_f(uint32_t v) {
    float x = f32(v);
    if (!(x > 0.0f)) return 0; // NaN and negative zero give +0
    return x > 1.0f ? u32(1.0f) : v;
}

inline int32_t f2i_sat(float x, int64_t lo, int64_t hi) {
    if (std::isnan(x)) return 0;
    double t = std::trunc(double(x));
    if (t < double(lo)) return int32_t(lo);
    if (t > double(hi)) return int32_t(uint32_t(hi));
    return int32_t(uint32_t(int64_t(t)));
}

// result = A * B with A != v; both factors exact
inline void split(float v, uint32_t& a, uint32_t& b) {
    if (std::fabs(v) > 1.0f) {
        a = u32(v * 0.5f);
        b = u32(2.0f);
    } else {
        a = u32(v * 2.0f);
        b = u32(0.5f);
    }
}

inline bool eval_cond(uint32_t cond, uint32_t type, uint32_t a, uint32_t b) {
    bool flt = type == T_F32, sgn = type == T_S32;
    auto nz = [&](uint32_t x) { return flt ? f32(x) != 0.0f : x != 0; };
    auto cmp = [&](int c) -> bool {
        if (flt) {
            float x = f32(a), y = f32(b);
            switch (c) {
            case C_GT: return x > y;
            case C_LT: return x < y;
            case C_GE: return x >= y;
            case C_LE: return x <= y;
            case C_EQ: return x == y;
            default: return x != y;
            }
        }
        if (sgn) {
            int32_t x = int32_t(a), y = int32_t(b);
            switch (c) {
            case C_GT: return x > y;
            case C_LT: return x < y;
            case C_GE: return x >= y;
            case C_LE: return x <= y;
            case C_EQ: return x == y;
            default: return x != y;
            }
        }
        switch (c) {
        case C_GT: return a > b;
        case C_LT: return a < b;
        case C_GE: return a >= b;
        case C_LE: return a <= b;
        case C_EQ: return a == b;
        default: return a != b;
        }
    };
    // unary comparisons against zero of the operand type
    auto cmp0 = [&](int c) -> bool {
        if (flt) {
            float x = f32(a);
            switch (c) {
            case C_GEZ: return x >= 0.0f;
            case C_GZ: return x > 0.0f;
            case C_LEZ: return x <= 0.0f;
            default: return x < 0.0f;
            }
        }
        if (sgn) {
            int32_t x = int32_t(a);
            switch (c) {
            case C_GEZ: return x >= 0;
            case C_GZ: return x > 0;
            case C_LEZ: return x <= 0;
            default: return x < 0;
            }
        }
        switch (c) {
        case C_GEZ: return true;
        case C_GZ: return a != 0;
        case C_LEZ: return a == 0;
        default: return false;
        }
    };
    switch (cond) {
    case C_TRUE: return true;
    case C_GT: case C_LT: case C_GE: case C_LE: case C_EQ: case C_NE: return cmp(int(cond));
    // UNVERIFIED: and/or/xor as logical operations on "nonzero"
    case C_AND: return nz(a) && nz(b);
    case C_OR: return nz(a) || nz(b);
    case C_XOR: return nz(a) != nz(b);
    case C_NOT: return !nz(a);
    case C_NZ: return nz(a);
    case C_GEZ: case C_GZ: case C_LEZ: case C_LZ: return cmp0(int(cond));
    // UNVERIFIED: selmsb tests the most significant bit of src0
    case C_SELMSB: return a >> 31;
    default: return false;
    }
}

inline std::string fmt_src(const Src& s) {
    static const char sw[] = "xyzw";
    char b[64];
    if (s.rgroup == RG_IMMED) {
        uint32_t raw = imm_raw(s);
        switch (s.amode >> 1) {
        case 0: std::snprintf(b, sizeof(b), "%g:f20", double(f32(raw << 12))); break;
        case 1: std::snprintf(b, sizeof(b), "%d:s20", int32_t(imm_value(s))); break;
        case 2: std::snprintf(b, sizeof(b), "0x%x:u20", raw); break;
        default: std::snprintf(b, sizeof(b), "%g:f16", double(half_to_float(raw & 0xffff))); break;
        }
        return b;
    }
    static const char* const groups[8] = {"t", "i", "u", "u", "th", "g5?", "g6?", "imm"};
    std::string r = s.neg ? "-" : "";
    if (s.abs) r += "|";
    uint32_t reg = s.reg + (s.rgroup == RG_UNIFORM1 ? 128 : 0);
    r += groups[s.rgroup] + std::to_string(reg);
    if (s.amode) {
        if (s.amode <= 4) r += std::string("[a.") + sw[s.amode - 1] + "]";
        else r += "[amode" + std::to_string(s.amode) + "]";
    }
    r += '.';
    for (int c = 0; c < 4; ++c) r += sw[(s.swiz >> (2 * c)) & 3];
    if (s.abs) r += "|";
    return r;
}

} // namespace detail

inline std::string disasm(const uint32_t inst[4]) {
    using namespace detail;
    static const char sw[] = "xyzw";
    u128 v = pack(inst);
    uint32_t op = field(v, 0, 5) | field(v, 80, 80) << 6;
    const OpInfo& oi = op_table()[op];
    char b[64];
    std::string r;
    if (oi.name) r = oi.name;
    else {
        std::snprintf(b, sizeof(b), "op0x%02x", op);
        r = b;
    }
    uint32_t cond = field(v, 6, 10), type = field(v, 53, 53) << 2 | field(v, 94, 95);
    const char* cn = cond_name(cond);
    r += cn ? cn : (".cond" + std::to_string(cond)).c_str();
    r += type_name(type);
    if (field(v, 11, 11)) r += ".sat";
    bool cf = oi.form == Form::Call || oi.form == Form::Branch;
    bool tex = oi.form == Form::TexSrc0MaybeSrc2 || oi.form == Form::TexMaybe || oi.form == Form::TexAll;
    static const char* const rmodes[4] = {"", ".rtz", ".rtne", ".rmode3"};
    if (!cf && !tex) r += rmodes[field(v, 32, 33)];
    r += ' ';
    if (cf) {
        r += "void";
    } else if (field(v, 12, 12) || oi.cls == MOVAR || oi.cls == MOVAI) {
        r += (oi.cls == MOVAR || oi.cls == MOVAI) ? "a" : "t" + std::to_string(field(v, 16, 22));
        uint32_t am = field(v, 13, 15);
        if (am) r += am <= 4 ? std::string("[a.") + sw[am - 1] + "]" : "[amode" + std::to_string(am) + "]";
        uint32_t m = field(v, 23, 26);
        if (m != 15) {
            r += '.';
            for (int c = 0; c < 4; ++c) r += (m >> c) & 1 ? sw[c] : '_';
        }
    } else {
        r += "void";
    }
    if (tex) {
        uint32_t s = field(v, 35, 42);
        r += ", tex" + std::to_string(field(v, 27, 31)) + ".";
        for (int c = 0; c < 4; ++c) r += sw[(s >> (2 * c)) & 3];
    }
    for (unsigned k = 0; k < (cf ? 2u : 3u); ++k) {
        Src s = read_src(v, k);
        r += ", ";
        r += s.use ? fmt_src(s) : "void";
    }
    if (cf) r += ", " + std::to_string(field(v, 103, 117));
    return r;
}

struct Machine {
    Config cfg;
    std::vector<uint32_t> uniforms;   // 4 words per vec4
    TexFn tex;
    MemFn mem;
    StoreFn store;
    uint32_t internal[4][kLanes] = {}; // register group 1 (internal), reg 0, e.g. the front face
    uint32_t killed = 0;              // lanes killed by TEXKILL
    uint64_t executed = 0;            // instructions executed, summed over lanes
    std::vector<std::string> errors;  // encoding or semantic errors, at most ~32 kept

    std::vector<uint32_t> temps;      // [temp][component][lane]
    int32_t addr[4][kLanes] = {};     // address register a.xyzw per lane
    uint8_t addr_set[kLanes] = {};    // components of a written per lane; reading another is an error
    static constexpr uint32_t kMaxErrors = 32;
    static constexpr size_t kCallDepth = 4; // UNVERIFIED: hardware call stack depth unknown

    void reset() {
        temps.assign(size_t(cfg.temps) * 4 * kLanes, 0);
        std::memset(addr, 0, sizeof(addr));
        std::memset(addr_set, 0, sizeof(addr_set));
        killed = 0;
    }

    uint32_t& reg(uint32_t t, uint32_t comp, uint32_t lane) {
        ensure();
        return temps.at((size_t(t) * 4 + comp) * kLanes + lane);
    }

    // Runs code (4 words per instruction, little-endian words as uint32_t) of n instructions from pc 0.
    // A lane ends when its pc reaches n or it is killed. false on errors or when the budget runs out.
    bool run(const uint32_t* code, uint32_t n, uint32_t lanes, uint64_t budget = 1u << 20) {
        ensure();
        failed_ = false;
        std::vector<detail::Inst> prog(n);
        std::vector<std::string> msgs;
        for (uint32_t i = 0; i < n; ++i) {
            msgs.clear();
            if (!detail::decode(code + 4 * i, cfg, n, prog[i], msgs))
                for (auto& m : msgs) error(i, m + " [" + disasm(code + 4 * i) + "]");
        }
        if (failed_) return false;

        uint32_t pc[kLanes] = {};
        std::vector<uint32_t> stack[kLanes];
        uint32_t live = lanes & ((1u << kLanes) - 1) & ~killed;
        uint64_t count = 0;
        for (;;) {
            uint32_t minpc = UINT32_MAX;
            for (uint32_t l = 0; l < kLanes; ++l)
                if ((live >> l & 1) && pc[l] < n) minpc = std::min(minpc, pc[l]);
            if (minpc == UINT32_MAX) break;
            uint32_t ex = 0;
            for (uint32_t l = 0; l < kLanes; ++l)
                if ((live >> l & 1) && pc[l] == minpc) ex |= 1u << l;
            uint32_t cnt = uint32_t(std::popcount(ex));
            count += cnt;
            executed += cnt;
            if (count > budget) {
                error(minpc, "instruction budget exhausted");
                return false;
            }
            if (!step(prog[minpc], minpc, ex, pc, stack, live) || failed_) return false;
        }
        return !failed_;
    }

private:
    bool failed_ = false;

    void ensure() {
        if (temps.size() != size_t(cfg.temps) * 4 * kLanes) temps.assign(size_t(cfg.temps) * 4 * kLanes, 0);
    }

    void error(uint32_t pc, const std::string& m) {
        failed_ = true;
        if (errors.size() < kMaxErrors) errors.push_back("pc " + std::to_string(pc) + ": " + m);
        else if (errors.size() == kMaxErrors) errors.push_back("further errors suppressed");
    }

    // source operand component c (destination order) with swizzle, abs and neg
    bool fetch(const detail::Inst& in, unsigned k, uint32_t lane, uint32_t c, bool flt, uint32_t pc, uint32_t& out) {
        using namespace detail;
        const Src& s = in.src[k];
        if (s.rgroup == RG_IMMED) {
            out = s.imm; // the modifier bits are immediate payload
            return true;
        }
        uint32_t sc = (s.swiz >> (2 * c)) & 3;
        if (s.amode && !addr_ok(s.amode, lane, pc)) return false;
        int64_t idx = int64_t(s.reg) + (s.amode ? addr[s.amode - 1][lane] : 0);
        uint32_t val;
        if (s.rgroup == RG_TEMP) {
            if (idx < 0 || idx >= int64_t(cfg.temps)) {
                error(pc, "SRC" + std::to_string(k) + " temp index " + std::to_string(idx) + " out of range");
                return false;
            }
            val = temps[(size_t(idx) * 4 + sc) * kLanes + lane];
        } else if (s.rgroup == RG_INTERNAL) {
            val = internal[sc][lane];
        } else {
            idx += s.rgroup == RG_UNIFORM1 ? 128 : 0;
            int64_t lim = std::min<int64_t>(cfg.uniforms, int64_t(uniforms.size() / 4));
            if (idx < 0 || idx >= lim) {
                error(pc, "SRC" + std::to_string(k) + " uniform index " + std::to_string(idx) + " out of range");
                return false;
            }
            val = uniforms[size_t(idx) * 4 + sc];
        }
        if (flt) {
            if (s.abs) val &= 0x7fffffffu;
            if (s.neg) val ^= 0x80000000u;
        } else {
            // UNVERIFIED: integer abs and two's complement negation on integer types
            if (s.abs && int32_t(val) < 0) val = 0u - val;
            if (s.neg) val = 0u - val;
        }
        out = val;
        return true;
    }

    // UNVERIFIED: what a component of a holds before MOVAR or MOVAI writes it; reading it then is an error
    bool addr_ok(uint32_t amode, uint32_t lane, uint32_t pc) {
        if (addr_set[lane] >> (amode - 1) & 1) return true;
        error(pc, std::string("address register a.") + "xyzw"[amode - 1] + " read before it was written");
        return false;
    }

    bool write(const detail::Inst& in, uint32_t lane, const uint32_t res[4], uint32_t pc) {
        if (in.dst_amode && !addr_ok(in.dst_amode, lane, pc)) return false;
        int64_t idx = int64_t(in.dst_reg) + (in.dst_amode ? addr[in.dst_amode - 1][lane] : 0);
        if (idx < 0 || idx >= int64_t(cfg.temps)) {
            error(pc, "destination temp index " + std::to_string(idx) + " out of range");
            return false;
        }
        if (lane == 0 && g_trace)
            std::fprintf(stderr, "TRACE %u t%d %g %g %g %g a=%d,%d,%d,%d\n", pc, int(idx), detail::f32(res[0]), detail::f32(res[1]),
                         detail::f32(res[2]), detail::f32(res[3]), addr[0][0], addr[1][0], addr[2][0], addr[3][0]);
        for (uint32_t c = 0; c < 4; ++c)
            if (in.mask >> c & 1)
                temps[(size_t(idx) * 4 + c) * kLanes + lane] = in.sat && in.type == detail::T_F32 ? detail::sat_f(res[c]) : res[c];
        return true;
    }

    bool step(const detail::Inst& in, uint32_t pc, uint32_t ex, uint32_t* lpc, std::vector<uint32_t>* stack, uint32_t& live) {
        using namespace detail;
        const Cls cls = in.info->cls;
        const bool tflt = in.type == T_F32;
        auto lanes_of = [&](auto fn) -> bool {
            for (uint32_t l = 0; l < kLanes; ++l)
                if ((ex >> l & 1) && !fn(l)) return false;
            return true;
        };
        auto advance = [&] {
            for (uint32_t l = 0; l < kLanes; ++l)
                if (ex >> l & 1) lpc[l] = pc + 1;
        };

        switch (cls) {
        case NOP:
            advance();
            return true;
        case CALL:
            return lanes_of([&](uint32_t l) {
                if (stack[l].size() >= kCallDepth) {
                    error(pc, "call stack overflow");
                    return false;
                }
                stack[l].push_back(pc + 1);
                lpc[l] = in.target;
                return true;
            });
        case RET:
            return lanes_of([&](uint32_t l) {
                if (stack[l].empty()) {
                    error(pc, "ret with an empty call stack");
                    return false;
                }
                lpc[l] = stack[l].back();
                stack[l].pop_back();
                return true;
            });
        case BRANCH:
        case KILL: {
            uint32_t taken = 0;
            bool ok = lanes_of([&](uint32_t l) {
                uint32_t a = 0, b = 0;
                if (in.nsrc >= 1 && !fetch(in, 0, l, 0, tflt, pc, a)) return false;
                if (in.nsrc == 2 && !fetch(in, 1, l, 0, tflt, pc, b)) return false;
                if (!in.nsrc || eval_cond(in.cond, in.type, a, b)) taken |= 1u << l;
                return true;
            });
            if (!ok) return false;
            for (uint32_t l = 0; l < kLanes; ++l) {
                if (!(ex >> l & 1)) continue;
                if (cls == BRANCH) lpc[l] = taken >> l & 1 ? in.target : pc + 1;
                else lpc[l] = pc + 1;
            }
            if (cls == KILL) {
                killed |= taken;
                live &= ~taken;
            }
            return true;
        }
        case MOVAR:
        case MOVAI: {
            int32_t res[kLanes][4] = {};
            bool ok = lanes_of([&](uint32_t l) {
                for (uint32_t c = 0; c < 4; ++c) {
                    if (!(in.mask >> c & 1)) continue;
                    uint32_t v;
                    if (!fetch(in, 2, l, c, cls == MOVAR, pc, v)) return false;
                    // UNVERIFIED: MOVAR truncates toward zero and saturates to int32
                    res[l][c] = cls == MOVAR ? f2i_sat(f32(v), INT32_MIN, INT32_MAX) : int32_t(v);
                }
                return true;
            });
            if (!ok) return false;
            for (uint32_t l = 0; l < kLanes; ++l)
                if (ex >> l & 1)
                    for (uint32_t c = 0; c < 4; ++c)
                        if (in.mask >> c & 1) addr[c][l] = res[l][c], addr_set[l] |= uint8_t(1u << c);
            advance();
            return true;
        }
        case TEX: return step_tex(in, pc, ex, lpc);
        case LOAD: {
            // UNVERIFIED: address SRC1.x + SRC0.x, dword c at address + 4c, aligned to 4 bytes
            uint32_t res[kLanes][4] = {};
            bool ok = lanes_of([&](uint32_t l) {
                uint32_t off, base;
                if (!fetch(in, 0, l, 0, false, pc, off) || !fetch(in, 1, l, 0, false, pc, base)) return false;
                const uint32_t a = base + off;
                if (a & 3) return error(pc, "unaligned load address " + std::to_string(a)), false;
                if (!mem) return error(pc, "load without a MemFn"), false;
                for (uint32_t c = 0; c < 4; ++c)
                    if ((in.mask >> c & 1) && !mem(a + 4 * c, res[l][c]))
                        return error(pc, "load from unmapped address " + std::to_string(a + 4 * c)), false;
                return true;
            });
            if (!ok) return false;
            ok = lanes_of([&](uint32_t l) { return write(in, l, res[l], pc); });
            if (!ok) return false;
            advance();
            return true;
        }
        case STORE: {
            // UNVERIFIED: address SRC0.x + SRC1.x (Mesa's xfb stores: SRC0 the base), component c of SRC2 at + 4c for
            // each COMPS bit, the lanes in order
            return lanes_of([&](uint32_t l) {
                uint32_t base, off;
                if (!fetch(in, 0, l, 0, false, pc, base) || !fetch(in, 1, l, 0, false, pc, off)) return false;
                const uint32_t a = base + off;
                if (a & 3) return error(pc, "unaligned store address " + std::to_string(a)), false;
                if (!store) return error(pc, "store without a StoreFn"), false;
                for (uint32_t c = 0; c < 4; ++c) {
                    uint32_t v;
                    if (!(in.mask >> c & 1)) continue;
                    if (!fetch(in, 2, l, c, false, pc, v)) return false;
                    if (!store(a + 4 * c, v)) return error(pc, "store to unmapped address " + std::to_string(a + 4 * c)), false;
                }
                return true;
            }) && (advance(), true);
        }
        case ATOMIC: {
            // UNVERIFIED: address SRC0.x + SRC1.x, operand SRC2.x, compare-exchange's new value in SRC2.y; the old dword
            // to the destination, lanes in order
            uint32_t res[kLanes][4] = {};
            bool ok = lanes_of([&](uint32_t l) {
                uint32_t base, off, v, nv = 0, old;
                if (!fetch(in, 0, l, 0, false, pc, base) || !fetch(in, 1, l, 0, false, pc, off) || !fetch(in, 2, l, 0, false, pc, v))
                    return false;
                if (in.op == 0x67 && !fetch(in, 2, l, 1, false, pc, nv)) return false;
                const uint32_t a = base + off;
                if (a & 3) return error(pc, "unaligned atomic address " + std::to_string(a)), false;
                if (!mem || !store) return error(pc, "atomic without MemFn and StoreFn"), false;
                if (!mem(a, old)) return error(pc, "atomic on unmapped address " + std::to_string(a)), false;
                const bool sg = in.type == T_S32;
                uint32_t r = old;
                switch (in.op) {
                case 0x65: r = old + v; break;
                case 0x66: r = v; break;
                case 0x67: r = old == v ? nv : old; break;
                case 0x68: r = (sg ? int32_t(v) < int32_t(old) : v < old) ? v : old; break;
                case 0x69: r = (sg ? int32_t(v) > int32_t(old) : v > old) ? v : old; break;
                case 0x6a: r = old | v; break;
                case 0x6b: r = old & v; break;
                default: r = old ^ v; break;
                }
                store(a, r);
                for (uint32_t c = 0; c < 4; ++c) res[l][c] = old;
                return true;
            });
            if (!ok) return false;
            ok = lanes_of([&](uint32_t l) { return write(in, l, res[l], pc); });
            if (!ok) return false;
            advance();
            return true;
        }
        default: break;
        }

        // ALU with a temp destination: compute all lanes, then commit
        uint32_t res[kLanes][4] = {};
        bool ok = lanes_of([&](uint32_t l) { return alu(in, pc, l, res[l]); });
        if (!ok) return false;
        ok = lanes_of([&](uint32_t l) { return write(in, l, res[l], pc); });
        if (!ok) return false;
        advance();
        return true;
    }

    bool alu(const detail::Inst& in, uint32_t pc, uint32_t l, uint32_t r[4]) {
        using namespace detail;
        const Cls cls = in.info->cls;
        const bool tflt = in.type == T_F32;
        const bool sgn = in.type == T_S32;
        uint32_t a = 0, b = 0, c2 = 0;
        auto F = [&](uint32_t k, uint32_t c, bool flt, uint32_t& o) { return fetch(in, k, l, c, flt, pc, o); };

        if (in.info->flags & F_SCALAR) {
            float v = 0, res = 0;
            uint32_t ir = 0;
            bool split_ok = false;
            switch (cls) {
            case IMULLO0:
                if (!F(0, 0, false, a) || !F(1, 0, false, b)) return false;
                ir = a * b;
                break;
            case DIV:
                if (!F(1, 0, true, a) || !F(2, 0, true, b)) return false;
                res = f32(a) / f32(b);
                split_ok = true;
                break;
            default:
                if (!F(2, 0, true, a)) return false;
                v = f32(a);
                switch (cls) {
                case RCP: res = cfg.rcp_error ? float(1.0 / double(v) * (1.0 + cfg.rcp_error)) : 1.0f / v; break;
                case RSQ: res = 1.0f / std::sqrt(v); break;
                case EXP: res = std::exp2(v); break;
                case LOG: res = std::log2(v); split_ok = true; break;
                case SQRT: res = std::sqrt(v); break;
                // etnaviv_nir.c:84-140: SIN/COS take x*2/pi, or x/pi with fast transcendentals
                case SIN: res = float(std::sin(double(v) * (cfg.fast_transcendentals ? std::numbers::pi : std::numbers::pi / 2))); split_ok = true; break;
                case COS: res = float(std::cos(double(v) * (cfg.fast_transcendentals ? std::numbers::pi : std::numbers::pi / 2))); split_ok = true; break;
                default: return false;
                }
            }
            if (cls != IMULLO0) ir = u32(res);
            if (split_ok && cfg.fast_transcendentals) {
                split(res, r[0], r[1]);
                return true;
            }
            for (uint32_t c = 0; c < 4; ++c) r[c] = ir;
            return true;
        }

        if (cls == DP2 || cls == DP3 || cls == DP4) {
            uint32_t nc = cls == DP2 ? 2 : cls == DP3 ? 3 : 4;
            float sum = 0;
            for (uint32_t c = 0; c < nc; ++c) {
                if (!F(0, c, true, a) || !F(1, c, true, b)) return false;
                float p = f32(a) * f32(b);
                sum = c ? sum + p : p;
            }
            for (uint32_t c = 0; c < 4; ++c) r[c] = u32(sum);
            return true;
        }

        for (uint32_t c = 0; c < 4; ++c) {
            if (!(in.mask >> c & 1)) continue;
            uint32_t& o = r[c];
            switch (cls) {
            case ADD:
                if (!F(0, c, tflt, a) || !F(2, c, tflt, c2)) return false;
                o = tflt ? u32(f32(a) + f32(c2)) : a + c2;
                break;
            case MUL:
                if (!F(0, c, tflt, a) || !F(1, c, tflt, b)) return false;
                o = tflt ? u32(f32(a) * f32(b)) : a * b;
                break;
            case MAD:
                if (!F(0, c, tflt, a) || !F(1, c, tflt, b) || !F(2, c, tflt, c2)) return false;
                // UNVERIFIED: unfused multiply-add (two roundings)
                if (tflt) {
                    float p = f32(a) * f32(b);
                    o = u32(p + f32(c2));
                } else {
                    o = a * b + c2;
                }
                break;
            case DSX:
            case DSY: {
                // UNVERIFIED: fine derivative inside the quad
                uint32_t bitm = cls == DSX ? 1 : 2;
                uint32_t lo = l & ~bitm, hi = l | bitm, vlo, vhi;
                if (!fetch(in, 0, lo, c, true, pc, vlo) || !fetch(in, 0, hi, c, true, pc, vhi)) return false;
                o = u32(f32(vhi) - f32(vlo));
                break;
            }
            case MOV:
                if (!F(2, c, tflt, o)) return false;
                break;
            case SELECT:
                if (!F(0, c, tflt, a) || !F(1, c, tflt, b) || !F(2, c, tflt, c2)) return false;
                o = eval_cond(in.cond, in.type, a, b) ? b : c2;
                break;
            case SET:
                if (!F(0, c, tflt, a) || !F(1, c, tflt, b)) return false;
                o = eval_cond(in.cond, in.type, a, b) ? u32(1.0f) : 0;
                break;
            case CMP:
                if (!F(0, c, tflt, a) || !F(1, c, tflt, b) || !F(2, c, tflt, c2)) return false;
                o = eval_cond(in.cond, in.type, a, b) ? c2 : 0;
                break;
            case FRC:
                if (!F(2, c, true, a)) return false;
                o = u32(f32(a) - std::floor(f32(a)));
                break;
            case FLOOR:
                if (!F(2, c, true, a)) return false;
                o = u32(std::floor(f32(a)));
                break;
            case CEIL:
                if (!F(2, c, true, a)) return false;
                o = u32(std::ceil(f32(a)));
                break;
            case SIGN:
                if (!F(2, c, tflt, a)) return false;
                if (tflt) {
                    float x = f32(a);
                    o = u32(x > 0.0f ? 1.0f : x < 0.0f ? -1.0f : 0.0f);
                } else if (sgn) {
                    int32_t x = int32_t(a);
                    o = uint32_t(x > 0 ? 1 : x < 0 ? -1 : 0);
                } else {
                    o = a != 0;
                }
                break;
            case I2F:
                if (!F(0, c, false, a)) return false;
                o = u32(sgn ? float(int32_t(a)) : float(a));
                break;
            case F2I: {
                if (!F(0, c, true, a)) return false;
                float x = f32(a);
                switch (in.type) {
                case T_S32: o = uint32_t(f2i_sat(x, INT32_MIN, INT32_MAX)); break;
                case T_U32: o = uint32_t(f2i_sat(x, 0, UINT32_MAX)); break;
                case T_S16: o = uint32_t(f2i_sat(x, INT16_MIN, INT16_MAX)); break;
                case T_U16: o = uint32_t(f2i_sat(x, 0, UINT16_MAX)); break;
                case T_S8: o = uint32_t(f2i_sat(x, INT8_MIN, INT8_MAX)); break;
                default: o = uint32_t(f2i_sat(x, 0, UINT8_MAX)); break;
                }
                break;
            }
            case IABS:
                if (!F(2, c, false, a)) return false;
                o = int32_t(a) < 0 ? 0u - a : a;
                break;
            case LEADZERO:
                if (!F(2, c, false, a)) return false;
                o = uint32_t(std::countl_zero(a));
                break;
            case NOT:
                if (!F(2, c, false, a)) return false;
                o = ~a;
                break;
            case POPCOUNT:
                if (!F(2, c, false, a)) return false;
                o = uint32_t(std::popcount(a));
                break;
            case BITREV:
                if (!F(0, c, false, a)) return false;
                o = 0;
                for (int i = 0; i < 32; ++i) o |= ((a >> i) & 1) << (31 - i);
                break;
            case LSHIFT:
            case RSHIFT:
            case AND:
            case OR:
            case XOR:
                if (!F(0, c, false, a) || !F(2, c, false, c2)) return false;
                switch (cls) {
                case LSHIFT: o = a << (c2 & 31); break;
                case RSHIFT: o = sgn ? uint32_t(int32_t(a) >> (c2 & 31)) : a >> (c2 & 31); break;
                case AND: o = a & c2; break;
                case OR: o = a | c2; break;
                default: o = a ^ c2; break;
                }
                break;
            default:
                error(pc, std::string("no semantics for ") + in.info->name);
                return false;
            }
        }
        return true;
    }

    bool step_tex(const detail::Inst& in, uint32_t pc, uint32_t ex, uint32_t* lpc) {
        using namespace detail;
        if (!tex) {
            error(pc, "texture instruction without a TexFn");
            return false;
        }
        const bool flt = in.type == T_F32;
        int64_t sampler[kLanes] = {};
        for (uint32_t l = 0; l < kLanes; ++l) {
            if (!(ex >> l & 1)) continue;
            if (in.tex_amode && !addr_ok(in.tex_amode, l, pc)) return false;
            sampler[l] = int64_t(in.tex_id) + (in.tex_amode ? addr[in.tex_amode - 1][l] : 0);
            if (sampler[l] < 0) {
                error(pc, "negative sampler index");
                return false;
            }
        }
        uint32_t res[kLanes][4] = {};
        uint32_t todo = ex;
        while (todo) {
            uint32_t first = uint32_t(std::countr_zero(todo)), group = 0;
            for (uint32_t l = first; l < kLanes; ++l)
                if ((todo >> l & 1) && sampler[l] == sampler[first]) group |= 1u << l;
            todo &= ~group;
            TexReq req{};
            req.opcode = in.op;
            req.sampler = uint32_t(sampler[first]);
            req.lanes = group;
            for (unsigned k = 0; k < 3; ++k) {
                req.use[k] = in.src[k].use;
                if (!req.use[k]) continue;
                for (uint32_t l = 0; l < kLanes; ++l)
                    if (group >> l & 1)
                        for (uint32_t c = 0; c < 4; ++c)
                            if (!fetch(in, k, l, c, flt, pc, req.src[k][c][l])) return false;
            }
            uint32_t out[4][kLanes] = {};
            tex(req, out);
            for (uint32_t l = 0; l < kLanes; ++l)
                if (group >> l & 1)
                    for (uint32_t c = 0; c < 4; ++c) res[l][c] = out[(in.tex_swiz >> (2 * c)) & 3][l];
        }
        for (uint32_t l = 0; l < kLanes; ++l) {
            if (!(ex >> l & 1)) continue;
            if (!write(in, l, res[l], pc)) return false;
            lpc[l] = pc + 1;
        }
        return true;
    }
};

} // namespace gcsim
