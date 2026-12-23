// Shader assembler of AMD R600/R700 (TeraScale 1): CF program, VLIW5 ALU groups with legal read ports, TEX and VTX
// clauses
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include <stdint.h>


// Microcode formats after the R600 ISA (rev 0.37) chapter 8 and the R700-Family ISA chapter 10; read port rules after
// R600 ISA 4.7.9, unit assignment after 4.4. Instructions come in program order, the assembler packs them into groups.
namespace fb::r600::isa {

enum class Chip : uint8_t { kR600, kR700 };

// ALU source selects (ALU_DWORD0 SRC*_SEL)
constexpr uint16_t kSrc0 = 248, kSrc1 = 249, kSrc1Int = 250, kSrcM1Int = 251, kSrcHalf = 252, kSrcLiteral = 253,
                   kSrcPv = 254, kSrcPs = 255, kCfile = 256;
constexpr uint32_t kGprs = 128;

// OP2 instructions (ALU_DWORD1_OP2 ALU_INST)
enum : uint16_t {
    kAdd = 0, kMul = 1, kMulIeee = 2, kMax = 3, kMin = 4, kSetE = 8, kSetGt = 9, kSetGe = 10, kSetNe = 11,
    kFract = 16, kTrunc = 17, kCeil = 18, kRndne = 19, kFloor = 20, kMova = 21, kMovaFloor = 22, kMovaInt = 24,
    kMov = 25, kNop = 26, kPredSetE = 32, kPredSetGt = 33, kPredSetGe = 34, kPredSetNe = 35, kKillE = 44,
    kKillGt = 45, kKillGe = 46, kKillNe = 47, kAndInt = 48, kOrInt = 49, kXorInt = 50, kNotInt = 51, kAddInt = 52,
    kSubInt = 53, kMaxInt = 54, kMinInt = 55, kMaxUint = 56, kMinUint = 57, kSetEInt = 58, kSetGtInt = 59,
    kSetGeInt = 60, kSetNeInt = 61, kSetGtUint = 62, kSetGeUint = 63, kDot4 = 80, kDot4Ieee = 81, kCube = 82,
    kMax4 = 83, kMovaGprInt = 96, kExpIeee = 97, kLogClamped = 98, kLogIeee = 99, kRecipClamped = 100,
    kRecipFf = 101, kRecipIeee = 102, kRecipSqrtClamped = 103, kRecipSqrtFf = 104, kRecipSqrtIeee = 105,
    kSqrtIeee = 106, kFltToInt = 107, kIntToFlt = 108, kUintToFlt = 109, kSin = 110, kCos = 111, kAshrInt = 112,
    kLshrInt = 113, kLshlInt = 114, kMulloInt = 115, kMulhiInt = 116, kMulloUint = 117, kMulhiUint = 118,
    kRecipInt = 119, kRecipUint = 120, kFltToUint = 121,
};
// OP3 instructions (ALU_DWORD1_OP3 ALU_INST)
enum : uint16_t {
    kMulLit = 12, kMulLitM2 = 13, kMulLitM4 = 14, kMulLitD2 = 15, kMulAdd = 16, kMulAddM2 = 17, kMulAddM4 = 18,
    kMulAddD2 = 19, kMulAddIeee = 20, kCndE = 24, kCndGt = 25, kCndGe = 26, kCndEInt = 28, kCndGtInt = 29,
    kCndGeInt = 30,
};
// CF instructions (CF_DWORD1 and CF_ALLOC_EXPORT_DWORD1 CF_INST; CF_ALU_DWORD1 CF_INST)
enum : uint32_t { kCfNop = 0, kCfTex = 1, kCfVtx = 2, kCfVtxTc = 3, kCfCallFs = 19, kCfReturn = 20, kCfExport = 39,
                  kCfExportDone = 40 };
constexpr uint32_t kCfAlu = 8;
// TEX instructions (TEX_DWORD0 TEX_INST)
enum : uint8_t { kTexLd = 3, kTexSample = 16, kTexSampleL = 17, kTexSampleLb = 18, kTexSampleLz = 19,
                 kTexSampleG = 20 };
enum class Export : uint8_t { kPixel = 0, kPos = 1, kParam = 2 };

struct Src {
    uint16_t sel = kSrc0;
    uint8_t chan = 0;
    bool neg = false, abs = false;
    uint32_t value = 0; // of a literal
};
inline Src gpr(uint32_t r, uint32_t c) { return {static_cast<uint16_t>(r), static_cast<uint8_t>(c), false, false, 0}; }
inline Src cfile(uint32_t i, uint32_t c) {
    return {static_cast<uint16_t>(kCfile + i), static_cast<uint8_t>(c), false, false, 0};
}
inline Src lit(uint32_t bits) { return {kSrcLiteral, 0, false, false, bits}; }
inline Src litf(float f) {
    uint32_t u;
    __builtin_memcpy(&u, &f, 4);
    return lit(u);
}
inline Src zero() { return {}; }
inline Src one() { return {kSrc1, 0, false, false, 0}; }
inline Src half() { return {kSrcHalf, 0, false, false, 0}; }
inline Src neg(Src s) { return s.neg = !s.neg, s; }
inline Src absval(Src s) { return s.abs = true, s.neg = false, s; }

struct Alu {
    uint16_t inst = kNop;
    bool op3 = false;
    uint8_t dst = 0, chan = 0;
    bool write = true, clamp = false;
    uint8_t omod = 0; // OP2: 1 *2, 2 *4, 3 /2
    uint8_t nsrc = 0;
    Src src[3];
};

// One texture or vertex fetch (128 bits)
struct Fetch {
    uint8_t inst = kTexSample;
    uint8_t resource = 0, sampler = 0;
    uint8_t src = 0, dst = 0;
    uint8_t src_sel[4] = {0, 1, 2, 3};
    uint8_t dst_sel[4] = {0, 1, 2, 3};
    bool normalized[4] = {true, true, true, true}; // TEX COORD_TYPE
    uint8_t lod_bias = 0;                           // TEX LOD_BIAS field as is
    uint8_t format = 0, num_format = 0;             // VTX DATA_FORMAT, NUM_FORMAT_ALL
    bool signed_comp = false;                       // VTX FORMAT_COMP_ALL
    uint16_t offset = 0;                            // VTX bytes into the element
    uint8_t mega = 16;                              // VTX MEGA_FETCH_COUNT + 1
};

inline bool op_trans_only(const Alu& a) {
    if (a.op3) return a.inst >= kMulLit && a.inst <= kMulLitD2;
    switch (a.inst) {
    case kExpIeee: case kLogClamped: case kLogIeee: case kRecipClamped: case kRecipFf: case kRecipIeee:
    case kRecipSqrtClamped: case kRecipSqrtFf: case kRecipSqrtIeee: case kSqrtIeee: case kFltToInt: case kFltToUint:
    case kIntToFlt: case kUintToFlt: case kSin: case kCos: case kAshrInt: case kLshrInt: case kLshlInt:
    case kMulloInt: case kMulhiInt: case kMulloUint: case kMulhiUint: case kRecipInt: case kRecipUint:
        return true; // R600 ISA table 4.6, a superset of the R700's
    default:
        return false;
    }
}
inline bool op_vector_only(const Alu& a) {
    return !a.op3 && (a.inst == kDot4 || a.inst == kDot4Ieee || a.inst == kCube || a.inst == kMax4 ||
                      a.inst == kMova || a.inst == kMovaFloor || a.inst == kMovaInt || a.inst == kMovaGprInt);
}
inline bool op_kill(const Alu& a) { return !a.op3 && a.inst >= kKillE && a.inst <= kKillNe; }
inline bool op_pred(const Alu& a) { return !a.op3 && a.inst >= kPredSetE && a.inst <= 43; }
inline bool is_gpr(uint16_t sel) { return sel < kGprs; }
inline bool is_const(uint16_t sel) { return sel >= 128 && sel != kSrcPv && sel != kSrcPs; }

// Read port reservations of one instruction group (R600 ISA 4.7.9)
struct Ports {
    int16_t gpr[3][4];
    uint16_t cf_sel[4] = {};
    uint8_t cf_chan[4] = {}, ncf = 0;
    Ports() { __builtin_memset(gpr, 0xff, sizeof(gpr)); }
    bool reserve_gpr(uint16_t sel, uint8_t chan, uint32_t cycle) {
        int16_t& r = gpr[cycle][chan];
        if (r < 0) return r = static_cast<int16_t>(sel), true;
        return r == sel;
    }
    bool reserve_cfile(uint16_t sel, uint8_t chan) {
        for (uint32_t i = 0; i < ncf; ++i)
            if (cf_sel[i] == sel && cf_chan[i] == chan) return true;
        if (ncf == 4) return false;
        cf_sel[ncf] = sel, cf_chan[ncf++] = chan;
        return true;
    }
};

// Loading cycle of operand i (R600 ISA table 4.3): BANK_SWIZZLE 0-5 of ALU.[X,Y,Z,W], 0-3 of ALU.Trans
constexpr uint8_t kVecCycle[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 2, 0}, {1, 0, 2}, {2, 0, 1}, {2, 1, 0}};
constexpr uint8_t kSclCycle[4][3] = {{2, 1, 0}, {1, 2, 2}, {2, 1, 2}, {2, 2, 1}};

inline bool check_vector(const Alu& a, uint32_t swz, Ports& p) {
    for (uint32_t i = 0; i < a.nsrc; ++i) {
        const Src& s = a.src[i];
        if (is_gpr(s.sel)) {
            if (i == 1 && s.sel == a.src[0].sel && s.chan == a.src[0].chan) continue;
            if (!p.reserve_gpr(s.sel, s.chan, kVecCycle[swz][i])) return false;
        } else if (s.sel >= kCfile && !p.reserve_cfile(s.sel, s.chan)) {
            return false;
        }
    }
    return true;
}
inline bool check_scalar(const Alu& a, uint32_t swz, Ports& p) {
    uint32_t consts = 0;
    for (uint32_t i = 0; i < a.nsrc; ++i) {
        const Src& s = a.src[i];
        if (!is_const(s.sel)) continue;
        if (consts++ >= 2) return false;
        if (s.sel >= kCfile && !p.reserve_cfile(s.sel, s.chan)) return false;
    }
    for (uint32_t i = 0; i < a.nsrc; ++i) {
        const Src& s = a.src[i];
        if (!is_gpr(s.sel)) continue;
        const uint32_t c = kSclCycle[swz][i];
        if (c < consts || !p.reserve_gpr(s.sel, s.chan, c)) return false;
    }
    return true;
}

class Program {
public:
    explicit Program(Chip c) : chip_(c) {}

    void alu(const Alu& a) {
        if (cur_ != kAluClause) close(), cur_ = kAluClause;
        ops_.push(a);
        for (uint32_t i = 0; i < a.nsrc; ++i)
            if (is_gpr(a.src[i].sel)) use(a.src[i].sel);
            else if (a.src[i].sel == kSrcPv || a.src[i].sel == kSrcPs) error_ = true; // groups are the assembler's
        use(a.dst);
        if (op_kill(a)) close(); // R600 ISA 4.8.2: a KILL ends its clause
    }
    void op1(uint16_t inst, uint32_t dst, uint32_t chan, Src a, bool clamp = false) {
        Alu x;
        x.inst = inst, x.dst = static_cast<uint8_t>(dst), x.chan = static_cast<uint8_t>(chan), x.clamp = clamp;
        x.nsrc = 1, x.src[0] = a;
        alu(x);
    }
    void op2(uint16_t inst, uint32_t dst, uint32_t chan, Src a, Src b, bool clamp = false, bool write = true) {
        Alu x;
        x.inst = inst, x.dst = static_cast<uint8_t>(dst), x.chan = static_cast<uint8_t>(chan), x.clamp = clamp;
        x.write = write, x.nsrc = 2, x.src[0] = a, x.src[1] = b;
        alu(x);
    }
    void op3(uint16_t inst, uint32_t dst, uint32_t chan, Src a, Src b, Src c, bool clamp = false) {
        Alu x;
        x.inst = inst, x.op3 = true, x.dst = static_cast<uint8_t>(dst), x.chan = static_cast<uint8_t>(chan);
        x.clamp = clamp, x.nsrc = 3, x.src[0] = a, x.src[1] = b, x.src[2] = c;
        alu(x);
    }
    void mov(uint32_t dst, uint32_t chan, Src a, bool clamp = false) { op1(kMov, dst, chan, a, clamp); }
    // a . b over four channels into dst.chan; the vector units' other results are dropped
    void dot4(uint32_t dst, uint32_t chan, const Src a[4], const Src b[4], bool clamp = false) {
        if (cur_ != kAluClause) close(), cur_ = kAluClause;
        dot_.push(static_cast<uint32_t>(ops_.size()));
        for (uint32_t c = 0; c < 4; ++c) {
            Alu x;
            x.inst = kDot4, x.dst = static_cast<uint8_t>(dst), x.chan = static_cast<uint8_t>(c), x.write = c == chan;
            x.clamp = clamp, x.nsrc = 2, x.src[0] = a[c], x.src[1] = b[c];
            ops_.push(x);
            for (const Src& s : x.src)
                if (is_gpr(s.sel)) use(s.sel);
        }
        use(dst);
    }
    void fetch(const Fetch& f, bool vertex) {
        const uint8_t kind = vertex ? kVtxClause : kTexClause;
        if (cur_ != kind || fetches_ == (chip_ == Chip::kR700 ? 16u : 8u)) close(), cur_ = kind;
        if (!fetches_) fetch_at_ = static_cast<uint32_t>(store_.size());
        ++fetches_;
        uint32_t w[4] = {};
        if (vertex) {
            w[0] = uint32_t{f.resource} << 8 | (f.src & 0x7fu) << 16 | uint32_t{f.src_sel[0] & 3u} << 24 |
                   uint32_t((f.mega ? f.mega : 1) - 1u) << 26;
            w[1] = (f.dst & 0x7fu) | uint32_t{f.dst_sel[0]} << 9 | uint32_t{f.dst_sel[1]} << 12 |
                   uint32_t{f.dst_sel[2]} << 15 | uint32_t{f.dst_sel[3]} << 18 | uint32_t{f.format & 0x3fu} << 22 |
                   uint32_t{f.num_format & 3u} << 28 | uint32_t{f.signed_comp} << 30;
            w[2] = f.offset | 1u << 19; // MEGA_FETCH: each fetch reads its own bytes
        } else {
            w[0] = f.inst | uint32_t{f.resource} << 8 | (f.src & 0x7fu) << 16;
            w[1] = (f.dst & 0x7fu) | uint32_t{f.dst_sel[0]} << 9 | uint32_t{f.dst_sel[1]} << 12 |
                   uint32_t{f.dst_sel[2]} << 15 | uint32_t{f.dst_sel[3]} << 18 | uint32_t{f.lod_bias & 0x7fu} << 21;
            for (uint32_t c = 0; c < 4; ++c) w[1] |= uint32_t{f.normalized[c]} << (28 + c);
            w[2] = (f.sampler & 0x1fu) << 15 | uint32_t{f.src_sel[0]} << 20 | uint32_t{f.src_sel[1]} << 23 |
                   uint32_t{f.src_sel[2]} << 26 | uint32_t{f.src_sel[3]} << 29;
        }
        store_.append(w, 4);
        use(f.src), use(f.dst);
    }
    // Exports rw_gpr .. rw_gpr + burst - 1 to array_base on; sel per channel (reg::Sel)
    void exp(Export type, uint32_t base, uint32_t rw_gpr, uint32_t burst = 1, const uint8_t* sel = nullptr,
             bool done = true) {
        close();
        static constexpr uint8_t kXyzw[4] = {0, 1, 2, 3};
        if (!sel) sel = kXyzw;
        Cf c;
        c.w0 = (base & 0x1fffu) | uint32_t(type) << 13 | (rw_gpr & 0x7fu) << 15;
        c.w1 = uint32_t{sel[0]} | uint32_t{sel[1]} << 3 | uint32_t{sel[2]} << 6 | uint32_t{sel[3]} << 9 |
               ((burst - 1u) & 0xfu) << 17 | (done ? kCfExportDone : kCfExport) << 23 | 1u << 31;
        cf_.push(c);
        for (uint32_t i = 0; i < burst; ++i) use(rw_gpr + i);
    }
    void call_fs() {
        close();
        cf_.push({0, kCfCallFs << 23 | 1u << 31, -1});
    }
    void ret() {
        close();
        cf_.push({0, kCfReturn << 23 | 1u << 31, -1});
    }

    // The program: CF instructions, then the clauses (ALU at 8, fetches at 16 bytes). False on an error.
    bool finish(bool end_of_program = true) {
        close();
        if (cf_.empty() || error_) return false;
        if (end_of_program) cf_[cf_.size() - 1].w1 |= 1u << 21;
        words_.clear();
        uint32_t at = (static_cast<uint32_t>(cf_.size()) + 1u) & ~1u; // in qwords
        gpu::Vec<uint32_t> start;
        for (uint32_t k = 0; k < clauses_.size(); ++k) {
            if (clauses_[k].kind != kAluClause) at = (at + 1u) & ~1u;
            start.push(at);
            at += clauses_[k].words / 2;
        }
        words_.resize(size_t{at} * 2);
        if (words_.failed() || start.failed() || store_.failed() || cf_.failed() || clauses_.failed() || ops_.failed())
            return false;
        for (uint32_t i = 0; i < cf_.size(); ++i) {
            Cf c = cf_[i];
            if (c.clause >= 0) c.w0 = start[static_cast<uint32_t>(c.clause)];
            words_[i * 2] = c.w0, words_[i * 2 + 1] = c.w1;
        }
        for (uint32_t k = 0; k < clauses_.size(); ++k)
            __builtin_memcpy(&words_[size_t{start[k]} * 2], store_.data() + clauses_[k].at, size_t{clauses_[k].words} * 4);
        return !error_;
    }
    const uint32_t* data() const { return words_.data(); }
    uint32_t size() const { return static_cast<uint32_t>(words_.size()); } // words
    uint32_t gprs() const { return gprs_; }
    uint32_t groups() const { return groups_; }
    bool error() const { return error_; }

private:
    enum : uint8_t { kNone, kAluClause, kTexClause, kVtxClause };
    struct Cf {
        uint32_t w0 = 0, w1 = 0;
        int32_t clause = -1;
    };
    struct Clause {
        uint8_t kind = kNone;
        uint32_t at = 0, words = 0; // in store_
    };
    struct Group {
        int32_t slot[5] = {-1, -1, -1, -1, -1};
        uint8_t swz[5] = {};
        uint32_t lit[4] = {};
        uint32_t nlit = 0;
        bool kill = false, pred = false;
        uint32_t written[kGprs * 4 / 32] = {}; // (gpr, chan) bits
    };

    void use(uint32_t r) {
        if (r >= kGprs) error_ = true;
        else if (r + 1 > gprs_) gprs_ = r + 1;
    }
    static bool bit(const uint32_t* b, uint32_t r, uint32_t c) { return b[(r * 4 + c) / 32] >> ((r * 4 + c) % 32) & 1u; }
    static void set_bit(uint32_t* b, uint32_t r, uint32_t c) { b[(r * 4 + c) / 32] |= 1u << ((r * 4 + c) % 32); }
    static int literal(Group& g, uint32_t v) {
        for (uint32_t i = 0; i < g.nlit; ++i)
            if (g.lit[i] == v) return static_cast<int>(i);
        if (g.nlit == 4) return -1;
        g.lit[g.nlit] = v;
        return static_cast<int>(g.nlit++);
    }
    // Bank swizzles for all instructions of the group, slot by slot
    bool assign(Group& g) const {
        int32_t last = -1;
        for (int32_t s = 4; s >= 0 && last < 0; --s)
            if (g.slot[s] >= 0) last = s;
        // The last instruction of a group without ALU.Trans may go to either unit (ISA 4.4): legal for both
        const bool both = last >= 0 && last < 4 && !op_vector_only(ops_[static_cast<uint32_t>(g.slot[last])]);
        return search(g, 0, Ports{}, both ? last : -1);
    }
    bool search(Group& g, int32_t s, const Ports& p, int32_t both) const {
        while (s < 5 && g.slot[s] < 0) ++s;
        if (s == 5) return true;
        const Alu& a = ops_[static_cast<uint32_t>(g.slot[s])];
        const uint32_t n = s == 4 || s == both ? 4 : 6;
        for (uint32_t swz = 0; swz < n; ++swz) {
            Ports q = p;
            if (s == 4 ? !check_scalar(a, swz, q) : !check_vector(a, swz, q)) continue;
            if (s == both) {
                Ports t = p;
                if (!check_scalar(a, swz, t)) continue;
            }
            g.swz[s] = static_cast<uint8_t>(swz);
            if (search(g, s + 1, q, both)) return true;
        }
        return false;
    }
    bool fits(Group& g, uint32_t index) const {
        const Alu& a = ops_[index];
        for (uint32_t i = 0; i < a.nsrc; ++i)
            if (is_gpr(a.src[i].sel) && bit(g.written, a.src[i].sel, a.src[i].chan)) return false;
        if (a.write && bit(g.written, a.dst, a.chan)) return false;
        if ((op_kill(a) || op_pred(a)) && (g.kill || g.pred)) return false;
        int32_t slot;
        if (op_trans_only(a)) slot = 4;
        else if (op_vector_only(a) || g.slot[a.chan] < 0) slot = a.chan;
        else slot = 4;
        if (g.slot[slot] >= 0 || (slot == 4 && op_vector_only(a))) return false;
        Group t = g;
        t.slot[slot] = static_cast<int32_t>(index);
        for (uint32_t i = 0; i < a.nsrc; ++i)
            if (a.src[i].sel == kSrcLiteral && literal(t, a.src[i].value) < 0) return false;
        if (!assign(t)) return false;
        if (a.write) set_bit(t.written, a.dst, a.chan);
        t.kill |= op_kill(a), t.pred |= op_pred(a);
        g = t;
        return true;
    }
    static uint32_t group_slots(const Group& g) {
        uint32_t n = (g.nlit + 1) / 2;
        for (int32_t s = 0; s < 5; ++s) n += g.slot[s] >= 0;
        return n;
    }
    void emit(const Group& g) {
        int32_t last = -1;
        for (int32_t s = 0; s < 5; ++s)
            if (g.slot[s] >= 0) last = s;
        for (int32_t s = 0; s <= last; ++s) {
            if (g.slot[s] < 0) continue;
            const Alu& a = ops_[static_cast<uint32_t>(g.slot[s])];
            uint32_t sel[3], chan[3];
            for (uint32_t i = 0; i < 3; ++i) {
                const Src& x = a.src[i];
                sel[i] = i < a.nsrc ? x.sel : kSrc0, chan[i] = i < a.nsrc ? x.chan : 0;
                if (i < a.nsrc && x.sel == kSrcLiteral)
                    for (uint32_t k = 0; k < g.nlit; ++k)
                        if (g.lit[k] == x.value) chan[i] = k;
            }
            const uint32_t w0 = (sel[0] & 0x1ffu) | (chan[0] & 3u) << 10 | uint32_t{a.src[0].neg} << 12 |
                                (sel[1] & 0x1ffu) << 13 | (chan[1] & 3u) << 23 | uint32_t{a.src[1].neg} << 25 |
                                uint32_t{s == last} << 31;
            uint32_t w1 = uint32_t{g.swz[s]} << 18 | uint32_t{a.dst & 0x7fu} << 21 | uint32_t{a.chan & 3u} << 29 |
                          uint32_t{a.clamp} << 31;
            if (a.op3) {
                w1 |= (sel[2] & 0x1ffu) | (chan[2] & 3u) << 10 | uint32_t{a.src[2].neg} << 12 |
                      uint32_t{a.inst & 0x1fu} << 13;
            } else {
                w1 |= uint32_t{a.src[0].abs} | uint32_t{a.src[1].abs} << 1 | uint32_t{a.write} << 4;
                // ALU_INST: bits 17:8 with OMOD 7:6 on the R600 (ISA 8 ALU_DWORD1_OP2), 17:7 with OMOD 6:5 on the R700
                if (chip_ == Chip::kR700) w1 |= uint32_t{a.omod & 3u} << 5 | uint32_t{a.inst & 0x7ffu} << 7;
                else w1 |= uint32_t{a.omod & 3u} << 6 | uint32_t{a.inst & 0x3ffu} << 8;
            }
            store_.push(w0), store_.push(w1);
        }
        for (uint32_t i = 0; i < g.nlit; ++i) store_.push(g.lit[i]);
        if (g.nlit & 1) store_.push(0);
        ++groups_;
    }
    void close_alu() {
        uint32_t at = static_cast<uint32_t>(store_.size()), dot = 0;
        Group g;
        auto flush = [&] {
            const uint32_t n = group_slots(g);
            if (!n) return;
            if ((static_cast<uint32_t>(store_.size()) - at) / 2 + n > 128) end_alu(at); // COUNT has 7 bits
            emit(g);
            g = Group{};
        };
        for (uint32_t i = 0; i < ops_.size(); ++i) {
            if (dot < dot_.size() && dot_[dot] == i) { // the four parts of a DOT4 share one group
                flush();
                for (uint32_t k = 0; k < 4; ++k)
                    if (!fits(g, i + k)) error_ = true;
                i += 3, ++dot;
                continue;
            }
            if (!fits(g, i)) {
                flush();
                if (!fits(g, i)) error_ = true;
            }
        }
        flush();
        end_alu(at);
        ops_.clear(), dot_.clear();
    }
    void end_alu(uint32_t& at) {
        const uint32_t words = static_cast<uint32_t>(store_.size()) - at;
        if (!words) return;
        Cf c;
        c.w1 = (words / 2 - 1u) << 18 | kCfAlu << 26 | 1u << 31;
        c.clause = static_cast<int32_t>(clauses_.size());
        cf_.push(c);
        clauses_.push({kAluClause, at, words});
        at = static_cast<uint32_t>(store_.size());
    }
    void close() {
        if (cur_ == kAluClause) {
            close_alu();
        } else if (cur_ != kNone && fetches_) {
            const uint32_t n = fetches_ - 1u;
            Cf c;
            c.w1 = (n & 7u) << 10 | (cur_ == kTexClause ? kCfTex : kCfVtx) << 23 | 1u << 31;
            if (chip_ == Chip::kR700) c.w1 |= (n >> 3 & 1u) << 19; // COUNT_3
            c.clause = static_cast<int32_t>(clauses_.size());
            cf_.push(c);
            clauses_.push({cur_, fetch_at_, static_cast<uint32_t>(store_.size()) - fetch_at_});
        }
        cur_ = kNone, fetches_ = 0;
    }

    Chip chip_;
    uint8_t cur_ = kNone;
    uint32_t fetches_ = 0, fetch_at_ = 0;
    uint32_t gprs_ = 0, groups_ = 0;
    bool error_ = false;
    gpu::Vec<Alu> ops_;
    gpu::Vec<uint32_t> dot_; // first op of each DOT4
    gpu::Vec<uint32_t> store_; // words of all clauses
    gpu::Vec<Cf> cf_;
    gpu::Vec<Clause> clauses_;
    gpu::Vec<uint32_t> words_;
};

} // namespace fb::r600::isa
