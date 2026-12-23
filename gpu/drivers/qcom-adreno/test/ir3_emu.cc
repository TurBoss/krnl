// Host emulator of ir3 compute, vertex and fragment waves for the code generator tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/test/ir3_emu.h"

#include <algorithm>
#include <bitset>
#include <cfenv>
#include <cmath>
#include <cstring>
#include <random>

namespace ir3emu {

namespace {

using namespace fb::adreno::ir3;

constexpr uint32_t kLanes = 64, kRegs = 256;
constexpr uint32_t kSharedLo = 48 * 4, kSharedHi = 56 * 4;
constexpr uint64_t kBudget = 20'000'000; // instructions per workgroup

// Timing model of Mesa ir3_compiler.c / ir3_legalize.c: (alu -> alu, alu -> other, mad src2 read)
struct Timing {
    uint32_t alu, non_alu, src2;
};
Timing timing(Gen g) { return g >= Gen::kA7xx ? Timing{2, 5, 1} : Timing{3, 6, 2}; }

uint32_t cat_of(Op op) {
    if (op <= Op::kBall) return 0;
    if (op <= Op::kMovmsk) return 1;
    if (op <= Op::kMsad) return 2;
    if (op <= Op::kWmmAccu) return 3;
    if (op <= Op::kHexp2) return 4;
    if (op <= Op::kQuadDiag) return 5;
    if (op <= Op::kRayIntersection) return 6;
    return 7;
}
bool is_alu(Op op) {
    const uint32_t c = cat_of(op);
    return c >= 1 && c <= 3;
}
// Mesa count_instruction(): branches and jumps take no counted cycle
bool counted(Op op) {
    const uint32_t c = cat_of(op);
    return (c >= 1 && c <= 3) || (c == 0 && op != Op::kJump && op != Op::kBr && op != Op::kBraa && op != Op::kBrao);
}

uint64_t mix(uint64_t x) {
    x ^= x >> 33, x *= 0xff51afd7ed558ccdull, x ^= x >> 33, x *= 0xc4ceb9fe1a85ec53ull, x ^= x >> 33;
    return x;
}
uint32_t poison(uint64_t seed, uint32_t v) { return 0xbad00000u | static_cast<uint32_t>(mix(seed ^ v) & 0xfffffu); }

float as_f(uint32_t u) { return std::bit_cast<float>(u); }
uint32_t as_u(float f) { return std::bit_cast<uint32_t>(f); }
// fp32 denormals are flushed (Mesa tu_device.cc: shaderDenormFlushToZeroFloat32)
float ftz(float f) { return std::fpclassify(f) == FP_SUBNORMAL ? std::copysign(0.0f, f) : f; }
float fsrc(uint32_t bits, const Reg& s) {
    if (s.abs) bits &= 0x7fffffffu;
    if (s.neg) bits ^= 0x80000000u;
    return ftz(as_f(bits));
}
uint32_t fdst(float f, bool sat) {
    f = ftz(f);
    if (sat) f = f > 0.0f ? (f < 1.0f ? f : 1.0f) : 0.0f; // NaN gives 0
    return as_u(f);
}
float fmin_num(float a, float b) { return std::isnan(a) ? b : std::isnan(b) ? a : (b < a ? b : a); }
float fmax_num(float a, float b) { return std::isnan(a) ? b : std::isnan(b) ? a : (b > a ? b : a); }

template <typename T> bool cmp(Cond c, T a, T b) {
    switch (c) {
    case Cond::kLt: return a < b;
    case Cond::kLe: return a <= b;
    case Cond::kGt: return a > b;
    case Cond::kGe: return a >= b;
    case Cond::kEq: return a == b;
    case Cond::kNe: return a != b;
    }
    return false;
}

// Integer to float with the cov rounding field: 0 toward zero, 1 to nearest even
float i2f(int64_t v, uint8_t round) {
    const float n = static_cast<float>(v);
    if (round == 1) return n;
    const int64_t back = static_cast<int64_t>(static_cast<double>(n));
    if (v >= 0 && back > v) return std::nextafter(n, 0.0f);
    if (v < 0 && back < v) return std::nextafter(n, 0.0f);
    return n;
}

struct Wave {
    std::vector<uint32_t> r = std::vector<uint32_t>(kRegs * kLanes);
    uint32_t shared[kSharedHi - kSharedLo] = {};
    uint32_t pc[kLanes] = {}, inv[kLanes] = {};
    bool live[kLanes] = {}, parked[kLanes] = {};
    uint64_t cycle = 0;
    uint64_t ready_alu[kRegs] = {}, ready_na[kRegs] = {};
    bool half_w[kRegs] = {};
    std::bitset<kRegs> ss, sy, war_ss, war_any;
    bool after_barrier = false, at_bar = false, done = false;
    bool released = false; // (ei) executed: the varyings are gone
    uint32_t& reg(uint32_t n, uint32_t l) { return r[n * kLanes + l]; }
};

struct Access {
    uint32_t reg;
    uint32_t delay; // extra cycles before the source is read
    bool half;
};

class Run {
public:
    Run(const std::vector<Instr>& code, Gen gen, const Group& g, Stats& st, std::string& err)
        : code_(code), gen_(gen), t_(timing(gen)), g_(g), st_(st), err_(err), rng_(g.seed) {}
    bool go();

private:
    const std::vector<Instr>& code_;
    Gen gen_;
    Timing t_;
    const Group& g_;
    Stats& st_;
    std::string& err_;
    std::mt19937_64 rng_;
    std::vector<Wave> waves_;
    std::vector<Access> rd_, wr_;
    uint32_t pc_ = 0;
    bool bad_ = false;

    bool fail(const std::string& e) {
        if (!bad_) err_ = "pc " + std::to_string(pc_) + ": " + e;
        bad_ = true;
        return false;
    }
    uint32_t a0(Wave& w, uint32_t l) { return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(w.reg(fb::adreno::ir3::kRegA0, l)))); }
    bool gpr_ok(uint32_t scalar) {
        if (scalar >= kSharedLo) return true;
        if (scalar >= g_.full_regs * 4) return fail("r" + std::to_string(scalar / 4) + " beyond the register footprint");
        return true;
    }
    uint32_t read(Wave& w, const Reg& s, uint32_t l, uint32_t delay = 0);
    void write(Wave& w, const Reg& d, uint32_t l, uint32_t v);
    bool hazards(Wave& w, const Instr& in);
    void retire(Wave& w, const Instr& in);
    bool step(Wave& w);
    bool exec(Wave& w, const Instr& in, const std::vector<uint32_t>& lanes);
    bool mem(Wave& w, const Instr& in, uint32_t l);
    bool tex(Wave& w, const Instr& in, uint32_t l);
    bool deriv(Wave& w, const Instr& in, uint32_t l);
    bool glued(const Instr& in) const;
    uint8_t* gptr(uint64_t addr, uint32_t bytes) {
        for (const Buffer& b : g_.buffers)
            if (addr >= b.iova && addr + bytes <= b.iova + b.data->size()) return b.data->data() + (addr - b.iova);
        return nullptr;
    }
};

uint32_t Run::read(Wave& w, const Reg& s, uint32_t l, uint32_t delay) {
    switch (s.kind) {
    case Kind::kGpr: {
        const uint32_t sc = s.half ? s.num / 2u : s.num;
        if (sc >= kSharedLo && sc < kSharedHi) return w.shared[sc - kSharedLo];
        if (!gpr_ok(sc)) return 0;
        rd_.push_back({sc, delay, s.half});
        const uint32_t v = w.reg(sc, l);
        return s.half ? (v >> (16 * (s.num & 1u))) & 0xffffu : v;
    }
    case Kind::kConst:
        if (s.num >= g_.constlen * 4) return fail("c" + std::to_string(s.num / 4) + " beyond constlen"), 0;
        return (*g_.consts)[s.num];
    case Kind::kImm: return static_cast<uint32_t>(s.val);
    case Kind::kRelGpr: {
        rd_.push_back({fb::adreno::ir3::kRegA0, 0, true});
        const int64_t i = static_cast<int32_t>(a0(w, l)) + int64_t{s.val};
        if (i < 0 || i >= int64_t{g_.full_regs} * 4) return fail("relative register out of range"), 0;
        rd_.push_back({static_cast<uint32_t>(i), delay, false});
        return w.reg(static_cast<uint32_t>(i), l);
    }
    case Kind::kRelConst: {
        rd_.push_back({fb::adreno::ir3::kRegA0, 0, true});
        const int64_t i = static_cast<int32_t>(a0(w, l)) + int64_t{s.val};
        if (i < 0 || i >= int64_t{g_.constlen} * 4) return fail("relative const out of range"), 0;
        return (*g_.consts)[static_cast<size_t>(i)];
    }
    default: return fail("unsupported source kind"), 0;
    }
}

void Run::write(Wave& w, const Reg& d, uint32_t l, uint32_t v) {
    if (d.kind == Kind::kRelGpr) {
        rd_.push_back({fb::adreno::ir3::kRegA0, 0, true});
        const int64_t i = static_cast<int32_t>(a0(w, l)) + int64_t{d.val};
        if (i < 0 || i >= int64_t{g_.full_regs} * 4) return void(fail("relative register out of range"));
        wr_.push_back({static_cast<uint32_t>(i), 0, false});
        w.reg(static_cast<uint32_t>(i), l) = v;
        return;
    }
    if (d.kind != Kind::kGpr) return void(fail("unsupported destination"));
    const uint32_t sc = d.half ? d.num / 2u : d.num;
    if (sc >= kSharedLo && sc < kSharedHi) return void(fail("write to a shared register"));
    if (!gpr_ok(sc)) return;
    wr_.push_back({sc, 0, d.half});
    if (d.half) {
        const uint32_t sh = 16 * (d.num & 1u);
        w.reg(sc, l) = (w.reg(sc, l) & ~(0xffffu << sh)) | (v & 0xffffu) << sh;
    } else {
        w.reg(sc, l) = v;
    }
}

// Checks one instruction against the pending state, before its effects (Mesa ir3_legalize.c rules)
bool Run::hazards(Wave& w, const Instr& in) {
    if (in.ss) w.ss.reset(), w.war_ss.reset(), w.war_any.reset();
    if (in.sy) w.sy.reset(), w.war_any.reset();
    if (w.after_barrier && !(in.ss && in.sy)) return fail("instruction after a barrier without (ss)(sy)");
    w.after_barrier = false;
    const bool alu = is_alu(in.op);
    const bool outputs_only = in.op == Op::kEnd || in.op == Op::kChmask;
    for (const Access& a : rd_) {
        if (w.ss.test(a.reg)) return fail("r" + std::to_string(a.reg / 4) + "." + "xyzw"[a.reg % 4] + " read before (ss)");
        if (w.sy.test(a.reg)) return fail("r" + std::to_string(a.reg / 4) + "." + "xyzw"[a.reg % 4] + " read before (sy)");
        if (outputs_only) continue;
        const bool special = a.reg == fb::adreno::ir3::kRegA0 || (a.reg >= fb::adreno::ir3::kRegP0 && a.reg < fb::adreno::ir3::kRegP0 + 4);
        const bool matching = special || a.half == w.half_w[a.reg];
        const uint64_t ready = alu && matching ? w.ready_alu[a.reg] : w.ready_na[a.reg];
        if (ready > w.cycle + a.delay)
            return fail("r" + std::to_string(a.reg / 4) + "." + "xyzw"[a.reg % 4] + " read " + std::to_string(ready - w.cycle - a.delay) +
                        " cycles early");
    }
    for (const Access& a : wr_) {
        if (w.ss.test(a.reg) || w.sy.test(a.reg)) return fail("write over a pending (ss)/(sy) result");
        if (w.war_ss.test(a.reg) || w.war_any.test(a.reg)) return fail("write over a source not yet consumed (needs (ss)/(sy))");
    }
    if (in.op == Op::kEnd)
        for (uint32_t r : g_.end_regs)
            if (w.ss.test(r) || w.sy.test(r)) return fail("output r" + std::to_string(r / 4) + "." + "xyzw"[r % 4] + " pending at end");
    return true;
}

void Run::retire(Wave& w, const Instr& in) {
    const uint32_t c = cat_of(in.op);
    const bool ssp = c == 4 || in.op == Op::kLdl || in.op == Op::kLdlw || in.op == Op::kLdlv || in.op == Op::kAtomicL ||
                     in.op == Op::kShfl || in.op == Op::kGetfiberid;
    const bool store = in.op == Op::kStg || in.op == Op::kStl || in.op == Op::kStp || in.op == Op::kStlw || in.op == Op::kStibB;
    const bool syp = c == 5 || (c == 6 && !store && !ssp);
    if (c == 5 || (c == 6 && in.op != Op::kGetfiberid) || ssp)
        for (const Access& a : rd_)
            if (a.reg != fb::adreno::ir3::kRegA0) (ssp || store ? w.war_ss : w.war_any).set(a.reg);
    if (counted(in.op)) w.cycle += 1;
    for (const Access& a : wr_) {
        if (ssp) w.ss.set(a.reg);
        if (syp) w.sy.set(a.reg);
        if (!is_alu(in.op)) {
            w.ready_alu[a.reg] = w.ready_na[a.reg] = 0;
            continue;
        }
        const bool special = a.reg == fb::adreno::ir3::kRegA0 || (a.reg >= fb::adreno::ir3::kRegP0 && a.reg < fb::adreno::ir3::kRegP0 + 4);
        w.ready_alu[a.reg] = std::max(w.ready_alu[a.reg], w.cycle + (special ? t_.non_alu : t_.alu));
        w.ready_na[a.reg] = std::max(w.ready_na[a.reg], w.cycle + t_.non_alu);
        w.half_w[a.reg] = a.half;
    }
    if (counted(in.op)) w.cycle += in.repeat + in.nop;
    w.after_barrier = c == 7 && in.op != Op::kAlias;
}

bool Run::mem(Wave& w, const Instr& in, uint32_t l) {
    const bool a7 = gen_ >= Gen::kA7xx;
    if (in.type != Type::kU32 && in.type != Type::kS32 && in.type != Type::kF32) return fail("memory type not emulated");
    const uint32_t n = in.size;
    if (in.op == Op::kLdg || in.op == Op::kStg) {
        const Reg& b = in.src[0];
        // 64-bit base in a const or GPR pair
        Reg hi = b;
        hi.num = static_cast<uint16_t>(b.num + 1);
        const uint64_t base = read(w, b, l) | uint64_t{read(w, hi, l)} << 32;
        uint64_t addr = base;
        if (in.src[1].kind != Kind::kNone) {
            const uint64_t off = read(w, in.src[1], l);
            addr += a7 ? off + static_cast<uint32_t>(in.imm) : ((off << in.shift) + static_cast<uint32_t>(in.imm)) << 2;
        } else {
            addr += static_cast<uint64_t>(static_cast<int64_t>(in.imm));
        }
        if (addr & 3) return fail("misaligned global access");
        uint8_t* p = gptr(addr, 4 * n);
        if (!p) return fail("global access outside of the buffers");
        for (uint32_t k = 0; k < n; ++k) {
            if (in.op == Op::kLdg) {
                uint32_t v;
                std::memcpy(&v, p + 4 * k, 4);
                Reg d = in.dst[0];
                d.num = static_cast<uint16_t>(d.num + k);
                write(w, d, l, v);
            } else {
                Reg s = in.src[2];
                s.num = static_cast<uint16_t>(s.num + k);
                const uint32_t v = read(w, s, l);
                std::memcpy(p + 4 * k, &v, 4);
            }
        }
        return !bad_;
    }
    const uint32_t addr = read(w, in.src[0], l) + static_cast<uint32_t>(in.imm);
    std::vector<uint8_t>& sh = *g_.shared;
    if (addr & 3) return fail("misaligned shared access");
    if (uint64_t{addr} + 4 * n > sh.size()) return fail("shared access out of range");
    for (uint32_t k = 0; k < n; ++k) {
        if (in.op == Op::kLdl) {
            uint32_t v;
            std::memcpy(&v, sh.data() + addr + 4 * k, 4);
            Reg d = in.dst[0];
            d.num = static_cast<uint16_t>(d.num + k);
            write(w, d, l, v);
        } else {
            Reg s = in.src[1];
            s.num = static_cast<uint16_t>(s.num + k);
            const uint32_t v = read(w, s, l);
            std::memcpy(sh.data() + addr + 4 * k, &v, 4);
        }
    }
    return !bad_;
}

// SFU results within two ulp of the correctly rounded value
uint32_t sfu_err(uint64_t seed, uint32_t in, float r) {
    if (!std::isnormal(r)) return as_u(r);
    const int32_t e = static_cast<int32_t>(mix(seed ^ (uint64_t{in} * 0x9e3779b97f4a7c15ull)) % 5) - 2;
    return as_u(r) + static_cast<uint32_t>(e);
}

bool Run::tex(Wave& w, const Instr& in, uint32_t l) {
    if (!g_.tex) return fail("texture instruction without a texture model");
    if (in.desc) return fail("bindless or s2en texture access not emulated");
    TexCall c;
    c.op = in.op, c.type = in.type, c.wrmask = in.wrmask, c.samp = in.samp, c.tex = in.tex;
    c.is3d = in.is3d, c.a = in.a, c.o = in.o, c.p = in.p;
    c.quad = g_.stage == Stage::kFragment, c.lane = l & 3;
    const uint32_t base = l & ~3u;
    bool bad = false;
    const TexRead rd = [&](uint32_t k, uint32_t i, uint32_t q) -> uint32_t {
        const Reg& sr = in.src[k];
        if (k > 1 || sr.kind != Kind::kGpr || sr.half) {
            bad = true;
            return 0;
        }
        Reg x = sr;
        x.num = static_cast<uint16_t>(sr.num + i);
        return read(w, x, c.quad ? base + (q & 3) : l);
    };
    uint32_t out[4] = {};
    std::string e;
    if (!g_.tex(c, rd, out, e)) return fail(std::string("texture model: ") + op_name(in.op) + ": " + e);
    if (bad) return fail(std::string(op_name(in.op)) + ": source is no full GPR");
    for (uint32_t k = 0; k < 4; ++k) {
        if (!(in.wrmask >> k & 1)) continue;
        Reg x = in.dst[0];
        x.num = static_cast<uint16_t>(x.num + k);
        write(w, x, l, out[k]);
    }
    return !bad_;
}

// Quad differences: fine ones (dsxpp.1 with its .p half) within the row or column, coarse ones of lane 0
bool Run::deriv(Wave& w, const Instr& in, uint32_t l) {
    if (g_.stage != Stage::kFragment) return fail("derivative outside of a fragment shader");
    const uint32_t base = l & ~3u, q = l & 3;
    float v[4];
    for (uint32_t k = 0; k < 4; ++k) v[k] = fsrc(read(w, in.src[0], base + k), in.src[0]);
    float r;
    switch (in.op) {
    case Op::kDsx: r = v[1] - v[0]; break;
    case Op::kDsy: r = v[2] - v[0]; break;
    case Op::kDsxpp1: r = q < 2 ? v[1] - v[0] : v[3] - v[2]; break;
    default: r = q & 1 ? v[3] - v[1] : v[2] - v[0]; break;
    }
    write(w, in.dst[0], l, fdst(r, false));
    return !bad_;
}

// The .p half of a fine derivative pair: same registers as the instruction before
bool Run::glued(const Instr& in) const {
    if ((in.op != Op::kDsxpp1 && in.op != Op::kDsypp1) || !in.p || pc_ == 0) return false;
    const Instr& a = code_[pc_ - 1];
    return a.op == in.op && !a.p && a.dst[0].num == in.dst[0].num && a.src[0].num == in.src[0].num;
}

bool Run::exec(Wave& w, const Instr& in, const std::vector<uint32_t>& lanes) {
    const Reg* s = in.src;
    if (in.repeat && in.op != Op::kNop) return fail("(rptN) not emulated");
    for (uint32_t l : lanes) {
        auto rs = [&](uint32_t k, uint32_t delay = 0) { return read(w, s[k], l, delay); };
        auto f = [&](uint32_t k, uint32_t delay = 0) { return fsrc(rs(k, delay), s[k]); };
        const Reg& d = in.dst[0];
        switch (in.op) {
        case Op::kNop: case Op::kFence: break;
        case Op::kEnd:
            w.live[l] = false;
            if (g_.out_regs)
                for (uint32_t r = 0; r < kScalars; ++r) (*g_.out_regs)[size_t{w.inv[l]} * kScalars + r] = w.reg(r, l);
            break;
        case Op::kKill:
            if (g_.stage != Stage::kFragment) return fail("kill outside of a fragment shader");
            // Killed fibers keep running as helpers here: the shader has to leave loops itself
            if (rs(0) != 0 && g_.killed) (*g_.killed)[w.inv[l]] = 1;
            break;
        case Op::kBaryF: case Op::kFlatB: {
            if (g_.stage != Stage::kFragment || !g_.varying) return fail("varying input outside of a fragment shader");
            if (w.released) return fail("varying read after (ei)");
            if (s[0].kind != Kind::kImm) return fail("bary.f/flat.b without an immediate location");
            uint32_t abc[3];
            g_.varying(w.inv[l], static_cast<uint32_t>(s[0].val), abc);
            uint32_t v = abc[0];
            if (in.op == Op::kBaryF) {
                Reg j = s[1];
                j.num = static_cast<uint16_t>(j.num + 1);
                const float fi = fsrc(rs(1), s[1]), fj = fsrc(read(w, j, l), j);
                v = fdst((as_f(abc[0]) + fi * as_f(abc[1])) + fj * as_f(abc[2]), in.sat);
            } else if (s[1].kind != Kind::kImm || s[1].val != s[0].val) {
                return fail("flat.b sources differ");
            }
            // r63.x takes the result of the bary.f that only carries (ei)
            if (!(d.kind == Kind::kGpr && !d.half && d.num == 63 * 4)) write(w, d, l, v);
            break;
        }
        case Op::kIsam: case Op::kIsaml: case Op::kIsamm: case Op::kSam: case Op::kSamb: case Op::kSaml:
        case Op::kSamgq: case Op::kGetlod: case Op::kGetsize: case Op::kGetbuf: case Op::kGetinfo:
        case Op::kGather4r: case Op::kGather4g: case Op::kGather4b: case Op::kGather4a:
            if (!tex(w, in, l)) return false;
            break;
        case Op::kDsx: case Op::kDsy: case Op::kDsxpp1: case Op::kDsypp1:
            if (!glued(in) && !deriv(w, in, l)) return false;
            break;
        case Op::kJump: w.pc[l] = pc_ + static_cast<uint32_t>(in.imm); continue;
        case Op::kBr: {
            const bool p = rs(0) != 0;
            if (p != s[0].neg) {
                w.pc[l] = pc_ + static_cast<uint32_t>(in.imm);
                continue;
            }
            break;
        }
        case Op::kBar: break;
        case Op::kMov: {
            if (s[0].neg || s[0].abs) return fail("mov with source modifiers");
            uint32_t v = rs(0);
            const Type st = in.src_type, dt = in.type;
            uint32_t o = v;
            auto sgn16 = [](uint32_t x) { return static_cast<int32_t>(static_cast<int16_t>(x)); };
            if (st == dt && (st == Type::kU32 || st == Type::kS32 || st == Type::kF32 || st == Type::kU16 || st == Type::kS16)) {
                o = v;
            } else if ((st == Type::kU32 || st == Type::kS32) && dt == Type::kF32) {
                o = as_u(i2f(st == Type::kU32 ? int64_t{v} : int64_t{static_cast<int32_t>(v)}, in.round));
                if (in.round > 1) return fail("cov rounding mode not emulated");
            } else if (st == Type::kF32 && (dt == Type::kS32 || dt == Type::kU32)) {
                const float x = ftz(as_f(v));
                const double t = std::trunc(static_cast<double>(x));
                const bool ok = !std::isnan(x) && (dt == Type::kS32 ? t >= -2147483648.0 && t < 2147483648.0 : t >= 0.0 && t < 4294967296.0);
                o = ok ? (dt == Type::kS32 ? static_cast<uint32_t>(static_cast<int32_t>(t)) : static_cast<uint32_t>(t)) : poison(g_.seed, v);
            } else if ((st == Type::kU32 || st == Type::kS32) && (dt == Type::kS16 || dt == Type::kU16)) {
                const int64_t x = st == Type::kU32 ? int64_t{v} : int64_t{static_cast<int32_t>(v)};
                const bool ok = dt == Type::kS16 ? x >= -32768 && x <= 32767 : x >= 0 && x <= 65535;
                o = ok ? static_cast<uint32_t>(x) & 0xffffu : poison(g_.seed, v) & 0xffffu;
            } else if (st == Type::kS16 && dt == Type::kS16) {
                o = static_cast<uint32_t>(sgn16(v));
            } else if ((st == Type::kS16 || st == Type::kU16) && (dt == Type::kS32 || dt == Type::kU32)) {
                if (!s[0].half) return fail("16-bit source type on a full register");
                o = st == Type::kS16 ? static_cast<uint32_t>(sgn16(v)) : v & 0xffffu;
            } else {
                return fail("cov types not emulated");
            }
            if (d.kind == Kind::kGpr && d.num == fb::adreno::ir3::kRegA0) {
                if (dt != Type::kS16) return fail("mova needs s16");
                wr_.push_back({fb::adreno::ir3::kRegA0, 0, true});
                w.reg(fb::adreno::ir3::kRegA0, l) = o & 0xffffu;
            } else {
                write(w, d, l, o);
            }
            break;
        }
        // cat2 float
        case Op::kAddF: write(w, d, l, fdst(f(0) + f(1), in.sat)); break;
        case Op::kMulF: write(w, d, l, fdst(f(0) * f(1), in.sat)); break;
        case Op::kMinF: write(w, d, l, fdst(fmin_num(f(0), f(1)), in.sat)); break;
        case Op::kMaxF: write(w, d, l, fdst(fmax_num(f(0), f(1)), in.sat)); break;
        case Op::kAbsnegF: write(w, d, l, fdst(f(0), in.sat)); break;
        case Op::kFloorF: write(w, d, l, fdst(std::floor(f(0)), in.sat)); break;
        case Op::kCeilF: write(w, d, l, fdst(std::ceil(f(0)), in.sat)); break;
        case Op::kTruncF: write(w, d, l, fdst(std::trunc(f(0)), in.sat)); break;
        case Op::kRndneF: write(w, d, l, fdst(std::nearbyint(f(0)), in.sat)); break;
        case Op::kCmpsF: write(w, d, l, cmp(in.cond, f(0), f(1)) ? 1 : 0); break;
        // cat2 integer: modifiers only on absneg.s
        case Op::kAddU: case Op::kAddS: write(w, d, l, rs(0) + rs(1)); break;
        case Op::kSubU: case Op::kSubS: write(w, d, l, rs(0) - rs(1)); break;
        case Op::kCmpsU: write(w, d, l, cmp(in.cond, rs(0), rs(1)) ? 1 : 0); break;
        case Op::kCmpsS: write(w, d, l, cmp(in.cond, static_cast<int32_t>(rs(0)), static_cast<int32_t>(rs(1))) ? 1 : 0); break;
        case Op::kMinU: write(w, d, l, std::min(rs(0), rs(1))); break;
        case Op::kMaxU: write(w, d, l, std::max(rs(0), rs(1))); break;
        case Op::kMinS: write(w, d, l, static_cast<uint32_t>(std::min(static_cast<int32_t>(rs(0)), static_cast<int32_t>(rs(1))))); break;
        case Op::kMaxS: write(w, d, l, static_cast<uint32_t>(std::max(static_cast<int32_t>(rs(0)), static_cast<int32_t>(rs(1))))); break;
        case Op::kAbsnegS: {
            uint32_t v = rs(0);
            if (s[0].abs && static_cast<int32_t>(v) < 0) v = 0u - v;
            if (s[0].neg) v = 0u - v;
            write(w, d, l, v);
            break;
        }
        case Op::kAndB: write(w, d, l, rs(0) & rs(1)); break;
        case Op::kOrB: write(w, d, l, rs(0) | rs(1)); break;
        case Op::kXorB: write(w, d, l, rs(0) ^ rs(1)); break;
        case Op::kNotB: write(w, d, l, ~rs(0)); break;
        case Op::kMullU: write(w, d, l, (rs(0) & 0xffffu) * (rs(1) & 0xffffu)); break;
        case Op::kShlB: case Op::kShrB: case Op::kAshrB: {
            const uint32_t a = rs(0), b = rs(1);
            uint32_t v;
            if (b >= 32) v = poison(g_.seed, a ^ b);
            else if (in.op == Op::kShlB) v = a << b;
            else if (in.op == Op::kShrB) v = a >> b;
            else v = static_cast<uint32_t>(static_cast<int32_t>(a) >> b);
            write(w, d, l, v);
            break;
        }
        // cat3: mad and madsh read src2 later (Mesa ir3_src_read_delay())
        case Op::kMadF32: {
            const float m = ftz(f(0) * f(1));
            write(w, d, l, fdst(m + f(2, t_.src2), in.sat));
            break;
        }
        case Op::kMadU24: write(w, d, l, (rs(0) & 0xffffffu) * (rs(1) & 0xffffffu) + rs(2, t_.src2)); break;
        case Op::kMadshM16: write(w, d, l, (((rs(0) & 0xffffu) * (rs(1) >> 16)) << 16) + rs(2, t_.src2)); break;
        case Op::kSelB32: {
            if (s[0].neg || s[1].neg || s[2].neg || s[0].abs || s[1].abs || s[2].abs) return fail("sel.b32 with modifiers");
            const uint32_t a = rs(0), c = rs(1), b = rs(2);
            write(w, d, l, c ? a : b);
            break;
        }
        // cat4
        case Op::kRcp: case Op::kRsq: case Op::kSqrt: case Op::kExp2: case Op::kLog2: case Op::kSin: case Op::kCos: {
            const uint32_t bits = rs(0);
            const float x = fsrc(bits, s[0]);
            float r = 0;
            switch (in.op) {
            case Op::kRcp: r = 1.0f / x; break;
            case Op::kRsq: r = static_cast<float>(1.0 / std::sqrt(static_cast<double>(x))); break;
            case Op::kSqrt: r = std::sqrt(x); break;
            case Op::kExp2: r = static_cast<float>(std::exp2(static_cast<double>(x))); break;
            case Op::kLog2: r = static_cast<float>(std::log2(static_cast<double>(x))); break;
            case Op::kSin: r = static_cast<float>(std::sin(static_cast<double>(x))); break;
            default: r = static_cast<float>(std::cos(static_cast<double>(x))); break;
            }
            write(w, d, l, fdst(as_f(sfu_err(g_.seed, bits, ftz(r))), in.sat));
            break;
        }
        case Op::kLdg: case Op::kStg: case Op::kLdl: case Op::kStl:
            if (!mem(w, in, l)) return false;
            break;
        default: return fail(std::string("instruction not emulated: ") + op_name(in.op));
        }
        if (bad_) return false;
        w.pc[l] = pc_ + 1;
    }
    return !bad_;
}

bool Run::step(Wave& w) {
    uint32_t pc = UINT32_MAX;
    for (uint32_t l = 0; l < kLanes; ++l)
        if (w.live[l]) pc = std::min(pc, w.pc[l]);
    if (pc == UINT32_MAX) {
        w.done = true;
        return true;
    }
    pc_ = pc;
    if (pc >= code_.size()) return fail("program counter beyond end");
    const Instr& in = code_[pc];
    std::vector<uint32_t> lanes;
    bool joins = false;
    uint32_t live = 0;
    for (uint32_t l = 0; l < kLanes; ++l) {
        if (!w.live[l]) continue;
        ++live;
        if (w.pc[l] == pc) {
            lanes.push_back(l);
            joins |= w.parked[l];
            w.parked[l] = false;
        }
    }
    if (joins && !in.jp) return fail("parked fibers rejoin without (jp)");
    if (lanes.size() != live) ++st_.divergent;
    if (in.op == Op::kBar && lanes.size() != live) return fail("barrier in divergent control flow");
    rd_.clear(), wr_.clear();
    if (in.op == Op::kDsxpp1 || in.op == Op::kDsypp1) {
        if (in.p && !glued(in)) return fail("dsxpp.1.p without its first half");
        if (!in.p && (pc + 1 >= code_.size() || code_[pc + 1].op != in.op || !code_[pc + 1].p))
            return fail("dsxpp.1 without its .p half");
    }
    if (!exec(w, in, lanes)) return false;
    if (glued(in)) rd_.clear(), wr_.clear();
    else if (!hazards(w, in)) return false;
    retire(w, in);
    if (in.ei) w.released = true;
    ++st_.instrs;
    uint32_t next = UINT32_MAX;
    for (uint32_t l = 0; l < kLanes; ++l)
        if (w.live[l]) next = std::min(next, w.pc[l]);
    std::vector<uint32_t> parked;
    for (uint32_t l : lanes)
        if (w.live[l]) w.parked[l] = w.pc[l] != next;
    for (uint32_t l = 0; l < kLanes; ++l)
        if (w.live[l] && w.parked[l]) parked.push_back(w.pc[l]);
    std::sort(parked.begin(), parked.end());
    const uint32_t distinct = static_cast<uint32_t>(std::unique(parked.begin(), parked.end()) - parked.begin());
    st_.max_parked = std::max(st_.max_parked, distinct);
    if (distinct > g_.branchstack) return fail("fibers parked at " + std::to_string(distinct) + " points, branchstack " + std::to_string(g_.branchstack));
    if (in.op == Op::kBar) w.at_bar = true;
    return true;
}

bool Run::go() {
    if (g_.stage != Stage::kCompute) {
        if (g_.stage == Stage::kFragment && g_.count % 4) return fail("fragment invocations not in quads");
        if ((g_.out_regs && g_.out_regs->size() < size_t{g_.count} * kScalars) || (g_.killed && g_.killed->size() < g_.count))
            return fail("result arrays too small");
        const uint32_t nw = (g_.count + kLanes - 1) / kLanes;
        waves_.resize(nw);
        std::vector<uint32_t> regs(kScalars);
        for (uint32_t i = 0; i < nw; ++i) {
            Wave& w = waves_[i];
            for (uint32_t& v : w.r) v = static_cast<uint32_t>(rng_());
            for (uint32_t& v : w.shared) v = static_cast<uint32_t>(rng_());
            for (uint32_t l = 0; l < kLanes && i * kLanes + l < g_.count; ++l) {
                w.live[l] = true, w.inv[l] = i * kLanes + l;
                for (uint32_t r = 0; r < kScalars; ++r) regs[r] = w.reg(r, l);
                if (g_.init) g_.init(w.inv[l], regs.data());
                for (uint32_t r = 0; r < kScalars; ++r) w.reg(r, l) = regs[r];
            }
        }
        st_.waves += nw, st_.fibers += g_.count;
        uint64_t budget = kBudget;
        for (Wave& w : waves_)
            while (!w.done) {
                if (!step(w)) return false;
                if (w.at_bar) return fail("barrier in a graphics shader");
                if (!budget--) return fail("instruction budget exceeded");
            }
        return true;
    }
    const uint32_t n = g_.local[0] * g_.local[1] * g_.local[2];
    const uint32_t nw = (n + kLanes - 1) / kLanes;
    waves_.resize(nw);
    std::vector<uint32_t> perm(n);
    for (uint32_t i = 0; i < n; ++i) perm[i] = i;
    std::shuffle(perm.begin(), perm.end(), rng_);
    for (uint32_t i = 0; i < nw; ++i) {
        Wave& w = waves_[i];
        for (uint32_t& v : w.r) v = static_cast<uint32_t>(rng_());
        for (uint32_t& v : w.shared) v = static_cast<uint32_t>(rng_());
        if (g_.wg_id_reg != 0xfc)
            for (uint32_t c = 0; c < 3; ++c) w.shared[g_.wg_id_reg + c - kSharedLo] = g_.id[c];
        for (uint32_t l = 0; l < kLanes; ++l) {
            const uint32_t slot = i * kLanes + l;
            if (slot >= n) continue;
            const uint32_t inv = perm[slot];
            w.live[l] = true, w.inv[l] = inv;
            const uint32_t lid[3] = {inv % g_.local[0], inv / g_.local[0] % g_.local[1], inv / (g_.local[0] * g_.local[1])};
            if (g_.local_id_reg != 0xfc)
                for (uint32_t c = 0; c < 3; ++c) w.reg(g_.local_id_reg + c, l) = lid[c];
        }
    }
    st_.waves += nw, st_.fibers += n;
    uint64_t budget = kBudget;
    for (;;) {
        bool any = false;
        for (Wave& w : waves_) {
            while (!w.done && !w.at_bar) {
                if (!step(w)) return false;
                if (!budget--) return fail("instruction budget exceeded");
            }
            any |= !w.done;
        }
        if (!any) return true;
        for (Wave& w : waves_)
            if (w.done) return fail("barrier not reached by every wave of the workgroup");
        for (Wave& w : waves_) w.at_bar = false;
    }
}

} // namespace

bool Emu::load(const uint32_t* words, size_t n, Gen gen, std::string& err) {
    gen_ = gen;
    code_.clear();
    bool end = false;
    for (size_t i = 0; i < n; ++i) {
        Instr in;
        if (fb::adreno::ir3::decode(words + 2 * i, gen, in) != fb::adreno::ir3::Status::kOk) {
            err = "word " + std::to_string(i) + " does not decode canonically";
            return false;
        }
        if (end && (in.op != Op::kNop || in.repeat || in.ss || in.sy || in.jp)) {
            err = "padding after end is not a plain nop";
            return false;
        }
        if (!end) code_.push_back(in);
        end |= in.op == Op::kEnd;
    }
    if (!end) {
        err = "no end instruction";
        return false;
    }
    return true;
}

bool Emu::run(const Group& g, Stats& st, std::string& err) {
    const int mode = std::fegetround();
    std::fesetround(FE_TONEAREST);
    Run r(code_, gen_, g, st, err);
    const bool ok = r.go();
    std::fesetround(mode);
    return ok;
}

} // namespace ir3emu
