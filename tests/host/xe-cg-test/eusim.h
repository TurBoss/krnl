// Functional SIMD8 / SIMD16 simulator of the Gen12 EU subset the intel-xe shader compiler emits (host test only)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Executes fb::xe::eu::Inst lists (after register allocation and SWSB) with channel masks, regions, source
// modifiers, flags and structured flow control. SEND messages are decoded as the compiler builds them:
// URB SIMD8 writes, render target writes, sampler messages and untyped surface reads.

#pragma once

#include "drivers/intel-xe/eu/cg.h"
#include "drivers/intel-xe/eu/eu.h"
#include "drivers/intel-xe/eu/msg.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace eusim {

using namespace fb::xe::eu;

inline float F(uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}
inline uint32_t U(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

// Sampler request: one parameter vector per lane (raw dwords) plus the message type.
struct TexMsg {
    uint32_t bti = 0, sampler = 0, type = 0, n = 0;
    uint32_t param[11][16] = {};
    uint32_t simd = 8;
    uint32_t lanes = 0;
    uint32_t dw2 = 0; // of the message header
};

// Memory of a dispatch as its threads see it
struct Compute {
    struct Buf {
        uint8_t* p = nullptr;
        uint64_t size = 0;
    };
    struct Typed { // buffer surface: texels of the given size, converted by the callbacks
        uint8_t* p = nullptr;
        uint64_t texels = 0;
        uint32_t bytes = 0, channels = 0;
        // a 2D surface instead: coordinates of a message (2 or 3), size, texels from a row to the next
        uint32_t coords = 1, w = 0, h = 0, d = 0, row = 0;
        std::function<void(const uint8_t*, uint32_t out[4])> load;
        std::function<void(const uint32_t in[4], uint8_t*)> store;
    };
    std::vector<uint8_t> slm;
    Buf raw[32];        // by BTI - kBtBuf
    Typed typed[256];   // by BTI
    uint32_t atomics = 0, reads = 0, writes = 0;
};

struct Machine {
    uint8_t g[128 * 32] = {};
    Compute* cs = nullptr;
    bool at_barrier = false;           // the gateway knows that the thread waits
    uint32_t fences[2] = {}, barriers = 0; // buffers, shared memory

    uint16_t flag[4] = {}; // f0.0 f0.1 f1.0 f1.1
    uint32_t dispatch = 0xff, simd = 8;
    std::string error;
    // outputs
    uint32_t vue[8][64][4] = {};       // VS: per lane VUE slots
    uint32_t vue_written[64] = {};     // slot -> lanes written
    // geometry shaders: VUEs of the input vertices [vertex][lane][slot * 4 + c], URB entries written per lane
    bool gs = false, gs_inst = false; // gs_inst: the lanes are invocations of one primitive
    uint32_t hs_threads = 0;          // control shaders: invocations of a patch; entry[] is the memory of the patches
    std::vector<uint32_t> ds_patch;   // evaluation shaders: entry of the patch, with handle 0x300
    uint32_t urb_reads = 0, urb_writes = 0;
    std::vector<uint32_t> vin[32][8], entry[8];
    std::vector<bool> entry_set[8];
    uint32_t rt[8][16][10] = {};        // FS: rt, lane, RGBA + depth + second source RGBA + sample mask
    bool omask = false;                 // render target writes carry sample masks
    // barycentrics of a lane at an offset from the pixel centre in sixteenths
    std::function<void(bool np, uint32_t lane, int dx, int dy, float out[2])> bary;
    uint32_t interps = 0;
    uint32_t rt_lanes[8] = {};
    std::function<void(const TexMsg&, uint32_t out[4][16])> tex;
    std::vector<uint8_t> buf[32];      // untyped read surfaces by BTI - kBtCbuf
    std::vector<uint8_t> scratch;      // this thread's scratch space, at kScratchAt behind the stateless surface
    static constexpr uint32_t kScratchAt = 0x12340000u;
    uint32_t steps = 0, budget = 200000;
    static inline uint64_t executed = 0; // of all threads
    // Integer division results for the cases the IR leaves to the backend (deliberately garbage)
    static constexpr uint32_t kDivGarbage = 0xdeadbeefu;

    uint32_t rd32(uint32_t byte) const {
        uint32_t v;
        std::memcpy(&v, g + byte, 4);
        return v;
    }
    void wr32(uint32_t byte, uint32_t v) { std::memcpy(g + byte, &v, 4); }
    uint32_t reg(uint32_t nr, uint32_t lane) const { return rd32(nr * 32 + lane * 4); }
    void set(uint32_t nr, uint32_t lane, uint32_t v) { wr32(nr * 32 + lane * 4, v); }

    // element value of a source; returns raw bits sign / zero extended to 64 bits, or float bits
    struct Val {
        bool fl = false;
        double f = 0;
        int64_t i = 0;
    };

    static bool is_float(Type t) { return t == Type::kF || t == Type::kHF || t == Type::kVF; }
    static uint32_t tsize(Type t) { return type_size(t); }

    Val read(const Reg& r, uint32_t i, uint32_t& addr_ok) {
        Val v;
        addr_ok = 1;
        if (r.file == File::kImm) {
            switch (r.type) {
            case Type::kV: {
                int32_t n = (r.imm >> (4 * (i % 8))) & 0xf;
                v.i = n >= 8 ? n - 16 : n;
                return v;
            }
            case Type::kUV: v.i = (r.imm >> (4 * (i % 8))) & 0xf; return v;
            case Type::kVF: {
                const uint32_t b = (r.imm >> (8 * (i % 4))) & 0xff;
                // restricted float: sign, 3-bit exponent (bias 3), 4-bit mantissa
                const uint32_t e = (b >> 4) & 7, m = b & 0xf;
                double x = e == 0 && m == 0 ? 0.0 : std::ldexp(1.0 + m / 16.0, int(e) - 3);
                v.fl = true, v.f = (b & 0x80) ? -x : x;
                return v;
            }
            case Type::kF: v.fl = true, v.f = F(r.imm); return v;
            case Type::kD: v.i = int32_t(r.imm); return v;
            case Type::kUD: v.i = r.imm; return v;
            case Type::kW: v.i = int16_t(r.imm); return v;
            case Type::kUW: v.i = uint16_t(r.imm); return v;
            default: error = "bad immediate type"; return v;
            }
        }
        if (r.file == File::kArf) {
            if (r.nr == kArfNull) return v;
            if ((r.nr & 0xf0) == kArfFlag && r.type == Type::kUW) {
                v.i = flag[((r.nr & 1) * 2 + r.subnr / 2) & 3];
                return v;
            }
            error = "ARF source not modelled";
            return v;
        }
        if (r.indirect) {
            error = "indirect source not modelled";
            return v;
        }
        const uint32_t ts = tsize(r.type);
        const uint32_t w = r.width ? r.width : 1;
        const uint32_t byte = r.nr * 32 + r.subnr + ((i / w) * r.vstride + (i % w) * r.hstride) * ts;
        if (byte + ts > sizeof(g)) {
            addr_ok = 0;
            error = "source outside the register file";
            return v;
        }
        switch (r.type) {
        case Type::kF: v.fl = true, v.f = F(rd32(byte)); break;
        case Type::kD: v.i = int32_t(rd32(byte)); break;
        case Type::kUD: v.i = rd32(byte); break;
        case Type::kW: {
            int16_t x;
            std::memcpy(&x, g + byte, 2);
            v.i = x;
            break;
        }
        case Type::kUW: {
            uint16_t x;
            std::memcpy(&x, g + byte, 2);
            v.i = x;
            break;
        }
        case Type::kB: v.i = int8_t(g[byte]); break;
        case Type::kUB: v.i = g[byte]; break;
        default: error = "unsupported source type"; break;
        }
        return v;
    }

    static Val mods(Val v, const Reg& r) {
        if (v.fl) {
            if (r.abs) v.f = std::fabs(v.f);
            if (r.neg) v.f = -v.f;
        } else {
            if (r.abs) v.i = v.i < 0 ? -v.i : v.i;
            if (r.neg) v.i = -v.i;
        }
        return v;
    }

    static float tof(const Val& v) { return v.fl ? float(v.f) : float(v.i); }

    void write(const Reg& d, uint32_t i, Val v, bool sat) {
        if (d.file == File::kArf) {
            if (d.nr == kArfNull) return;
            if ((d.nr & 0xf0) == kArfFlag) {
                const uint32_t idx = (d.nr & 1) * 2 + d.subnr / 2;
                flag[idx & 3] = uint16_t(v.i);
                return;
            }
            error = "ARF destination not modelled";
            return;
        }
        const uint32_t ts = tsize(d.type);
        const uint32_t byte = d.nr * 32 + d.subnr + i * d.hstride * ts;
        if (byte + ts > sizeof(g)) {
            error = "destination outside the register file";
            return;
        }
        if (d.type == Type::kF) {
            float f = v.fl ? float(v.f) : float(v.i);
            if (sat) f = f > 0.0f ? (f < 1.0f ? f : 1.0f) : 0.0f;
            wr32(byte, U(f));
            return;
        }
        int64_t x = v.i;
        if (v.fl) { // float to integer: truncate, saturate (modelled; unverified on hardware), NaN -> 0
            const double f = v.f;
            const bool sgn = d.type == Type::kD || d.type == Type::kW || d.type == Type::kB;
            const double lo = sgn ? -std::ldexp(1.0, int(ts * 8 - 1)) : 0, hi = sgn ? std::ldexp(1.0, int(ts * 8 - 1)) - 1 : std::ldexp(1.0, int(ts * 8)) - 1;
            x = std::isnan(f) ? 0 : f <= lo ? int64_t(lo) : f >= hi ? int64_t(hi) : int64_t(std::trunc(f));
        }
        switch (ts) {
        case 4: wr32(byte, uint32_t(x)); break;
        case 2: {
            const uint16_t y = uint16_t(x);
            std::memcpy(g + byte, &y, 2);
            break;
        }
        case 1: g[byte] = uint8_t(x); break;
        default: error = "bad destination type";
        }
    }

    bool cond(uint8_t cm, const Val& a, const Val& b) {
        if (a.fl || b.fl) {
            const double x = a.fl ? a.f : double(a.i), y = b.fl ? b.f : double(b.i);
            switch (cm) {
            case kCmZ: return x == y;
            case kCmNz: return x != y;
            case kCmG: return x > y;
            case kCmGe: return x >= y;
            case kCmL: return x < y;
            case kCmLe: return x <= y;
            default: error = "bad cmod"; return false;
            }
        }
        switch (cm) {
        case kCmZ: return a.i == b.i;
        case kCmNz: return a.i != b.i;
        case kCmG: return a.i > b.i;
        case kCmGe: return a.i >= b.i;
        case kCmL: return a.i < b.i;
        case kCmLe: return a.i <= b.i;
        default: error = "bad cmod"; return false;
        }
    }

    // structured flow
    struct Frame {
        bool loop;
        uint32_t saved, alt, brk, cont, pc;
    };

    std::vector<Frame> fs;
    uint32_t exec = 0, halted = 0; // halted: off until the last HALT
    size_t pc = 0, last_halt = ~size_t{0};

    void run(const std::vector<Inst>& p) {
        start(p);
        if (!resume(p)) error = "barrier";
    }
    void start(const std::vector<Inst>& p) {
        fs.clear(), exec = dispatch, halted = 0, pc = 0, last_halt = ~size_t{0};
        for (size_t k = 0; k < p.size(); ++k)
            if (p[k].op == Op::kHalt) last_halt = k;
    }
    // Runs up to the end of the thread, or returns false at a barrier
    bool resume(const std::vector<Inst>& p) {
        while (pc < p.size() && error.empty()) {
            if (++executed, ++steps > budget) {
                error = "step budget exceeded";
                return true;
            }
            const Inst& in = p[pc];
            switch (in.op) {
            case Op::kSync:
                ++pc;
                if (in.cmod != kSyncBar) continue;
                if (!at_barrier) error = "SYNC.BAR without a barrier message";
                at_barrier = false, ++barriers;
                return false;
            case Op::kNop: ++pc; continue;
            case Op::kIf: {
                const uint32_t t = pred_mask(in, simd) & exec;
                fs.push_back({false, exec, exec & ~t, 0, 0, 0});
                exec = t;
                ++pc;
                continue;
            }
            case Op::kHalt:
                if (pc == last_halt) {
                    if (!fs.empty()) error = "last HALT inside control flow";
                    exec = dispatch;
                } else {
                    const uint32_t t = pred_mask(in, simd) & exec;
                    halted |= t, exec &= ~t;
                }
                ++pc;
                continue;
            case Op::kElse: exec = fs.back().alt & ~halted; ++pc; continue;
            case Op::kEndif: {
                exec = fs.back().saved & ~halted;
                fs.pop_back();
                exec &= ~loop_off(fs);
                ++pc;
                continue;
            }
            case Op::kDo: fs.push_back({true, exec, 0, 0, 0, uint32_t(pc)}); ++pc; continue;
            case Op::kBreak:
            case Op::kCont: {
                Frame* l = innermost_loop(fs);
                if (!l) {
                    error = "BREAK outside a loop";
                    return true;
                }
                const uint32_t t = (in.pred ? pred_mask(in, simd) : 0xffffu) & exec;
                (in.op == Op::kBreak ? l->brk : l->cont) |= t;
                exec &= ~t;
                ++pc;
                continue;
            }
            case Op::kWhile: {
                Frame& f = fs.back();
                exec = (exec | f.cont);
                f.cont = 0;
                if (in.pred) exec &= pred_mask(in, simd);
                if (exec) {
                    pc = f.pc + 1;
                    continue;
                }
                exec = f.saved & ~halted;
                fs.pop_back();
                exec &= ~loop_off(fs);
                ++pc;
                continue;
            }
            default: break;
            }
            if (is_send(in.op)) {
                if (send(in, exec)) return true; // EOT
                ++pc;
                continue;
            }
            alu(in, exec);
            ++pc;
        }
        if (error.empty()) error = "program ended without EOT";
        return true;
    }

    static Frame* innermost_loop(std::vector<Frame>& fs) {
        for (size_t k = fs.size(); k-- > 0;)
            if (fs[k].loop) return &fs[k];
        return nullptr;
    }
    // lanes that left the innermost loop through BREAK / CONT stay off until the loop resumes them
    static uint32_t loop_off(std::vector<Frame>& fs) {
        Frame* l = innermost_loop(fs);
        return l ? (l->brk | l->cont) : 0;
    }

    uint32_t pred_mask(const Inst& in, uint32_t n) {
        if (!in.pred) return 0xffffffffu;
        if (in.pred != kPredNormal) {
            error = "predicate mode not modelled";
            return 0;
        }
        uint32_t m = flag[in.flag & 3] >> in.group;
        if (in.pred_inv) m = ~m;
        return m & ((1u << n) - 1);
    }

    void alu(const Inst& in, uint32_t exec) {
        const uint32_t n = in.exec;
        const uint32_t emask = in.nomask ? 0xffffffffu : (exec >> in.group);
        const uint32_t pm = in.op == Op::kSel ? 0xffffffffu : pred_mask(in, n);
        const uint32_t selp = in.op == Op::kSel && in.pred ? pred_mask(in, n) : 0;
        uint16_t newflag = flag[in.flag & 3];
        std::vector<std::pair<uint32_t, Val>> out;
        auto commit = [&] {
            for (auto& [i, r] : out) {
                Reg d = in.dst; // CMP writes the mask bits whatever the destination type
                if (in.op == Op::kCmp && d.type == Type::kF) d.type = Type::kD;
                write(d, i, r, in.sat);
            }
            out.clear();
        };
        const bool halves = n * (in.dst.hstride ? in.dst.hstride : 1) * tsize(in.dst.type) > 32;
        if (in.op == Op::kMath && (in.cmod == kMathIdivQ || in.cmod == kMathIdivR) && n > 8) error = "INT DIV wider than 8";
        for (uint32_t i = 0; i < n; ++i) {
            if (halves && i == n / 2) commit(); // a wide instruction runs as two halves
            if (!((emask >> i) & 1) || !((pm >> i) & 1)) continue;
            uint32_t ok;
            Val a = mods(read(in.src[0], i, ok), in.src[0]);
            Val b, c;
            const bool two = in.op != Op::kMov && in.op != Op::kNot && in.op != Op::kRndd && in.op != Op::kRndz &&
                             in.op != Op::kRnde && in.op != Op::kFrc;
            if (two) b = mods(read(in.src[1], i, ok), in.src[1]);
            if (is_3src(in.op)) c = mods(read(in.src[2], i, ok), in.src[2]);
            Val r;
            const bool fl = a.fl || b.fl || c.fl;
            switch (in.op) {
            case Op::kMov: r = a; break;
            case Op::kAdd: r = fl ? fv(tof(a) + tof(b)) : iv(a.i + b.i); break;
            case Op::kMul: r = fl ? fv(tof(a) * tof(b)) : iv(a.i * b.i); break;
            case Op::kMad: r = fl ? fv(mad(tof(a), tof(b), tof(c))) : iv(a.i + b.i * c.i); break;
            case Op::kAnd: r = iv(a.i & b.i); break;
            case Op::kOr: r = iv(a.i | b.i); break;
            case Op::kXor: r = iv(a.i ^ b.i); break;
            case Op::kNot: r = iv(~a.i); break;
            case Op::kShl: r = iv(int64_t(uint32_t(a.i) << (b.i & 31))); break;
            case Op::kShr: r = iv(int64_t(uint32_t(a.i) >> (b.i & 31))); break;
            case Op::kAsr: r = iv(int64_t(int32_t(a.i) >> (b.i & 31))); break;
            case Op::kRndd: r = fv(std::floor(tof(a))); break;
            case Op::kRndz: r = fv(std::trunc(tof(a))); break;
            case Op::kRnde: r = fv(std::nearbyint(tof(a))); break;
            case Op::kFrc: r = fv(tof(a) - std::floor(tof(a))); break;
            case Op::kSel:
                if (in.pred) {
                    r = (selp >> i) & 1 ? a : b;
                } else {
                    const bool an = a.fl && std::isnan(a.f), bn = b.fl && std::isnan(b.f);
                    r = an ? b : bn ? a : cond(in.cmod, a, b) ? a : b;
                }
                break;
            case Op::kCmp: {
                const bool t = cond(in.cmod, a, b);
                newflag = uint16_t((newflag & ~(1u << (i + in.group))) | (t ? 1u << (i + in.group) : 0));
                r = iv(t ? -1 : 0);
                break;
            }
            case Op::kCsel: r = cond(in.cmod, c, c.fl ? fv(0) : iv(0)) ? a : b; break;
            case Op::kBfe: {
                const uint32_t w = a.i & 31, o = b.i & 31, x = uint32_t(c.i) << (32 - w - o < 32 ? 32 - w - o : 0);
                if (!w || w + o > 32) error = "BFE field";
                else r = in.dst.type == Type::kD ? iv(int32_t(x) >> (32 - w)) : iv(x >> (32 - w));
                break;
            }
            case Op::kBfi2: r = iv(uint32_t((a.i & b.i) | (~a.i & c.i))); break;
            case Op::kMath: r = math(in.cmod, a, b); break;
            default: error = "opcode not modelled"; return;
            }
            out.push_back({i, r});
        }
        if (in.cmod && in.op == Op::kCmp) flag[in.flag & 3] = newflag;
        commit();
    }

    static Val fv(float f) {
        Val v;
        v.fl = true, v.f = f;
        return v;
    }
    static Val iv(int64_t i) {
        Val v;
        v.i = i;
        return v;
    }
    static float mad(float a, float b, float c) { return a + b * c; } // src0 + src1 * src2

    Val math(uint8_t fn, const Val& a, const Val& b) {
        switch (fn) {
        case kMathInv: return fv(1.0f / tof(a));
        case kMathLog: return fv(std::log2(tof(a)));
        case kMathExp: return fv(std::exp2(tof(a)));
        case kMathSqrt: return fv(std::sqrt(tof(a)));
        case kMathRsq: return fv(1.0f / std::sqrt(tof(a)));
        case kMathSin: return fv(std::sin(tof(a)));
        case kMathCos: return fv(std::cos(tof(a)));
        case kMathIdivQ:
        case kMathIdivR: {
            if (a.fl || b.fl) {
                error = "float operands to INT DIV";
                return iv(0);
            }
            const bool q = fn == kMathIdivQ;
            const int64_t x = a.i, y = b.i;
            if (y == 0) return iv(kDivGarbage);
            if (x == INT32_MIN && y == -1) return iv(kDivGarbage);
            return iv(q ? x / y : x % y);
        }
        default: error = "math function not modelled"; return iv(0);
        }
    }

    // ---------------------------------------------------------------- messages
    void gs_urb(const Inst& in, uint32_t lanes, uint32_t src) {
        const uint32_t op = in.desc & 0xf, off = in.desc >> 4 & 0x7ff, mlen = in.mlen();
        const bool mask = in.desc >> 15 & 1, slot = in.desc >> 17 & 1;
        (op == 8 ? urb_reads : urb_writes) += 1;
        if (!(in.desc >> 19 & 1) || in.exec != 8 || (op != 7 && op != 8)) error = "unexpected URB message";
        if (in.eot && lanes != dispatch) error = "EOT without all channels";
        for (uint32_t l = 0; l < 8 && error.empty(); ++l) {
            if (!(lanes >> l & 1)) continue;
            uint32_t at = src, h = reg(at++, l), dw = (off + (slot ? reg(at++, l) : 0)) * 4;
            const bool patch = !ds_patch.empty();
            if (op == 8 && (patch ? h == 0x300 : hs_threads && h < 0x200)) {
                const std::vector<uint32_t>& e = patch ? ds_patch : entry[l];
                if (!patch && h != 0x100 + l) error = "patch handle";
                else if (mlen != 1u + slot || dw + in.rlen() > e.size()) error = "URB read of a patch";
                else
                    for (uint32_t c = 0; c < in.rlen(); ++c) set(in.dst.nr + c, l, e[dw + c]);
                continue;
            }
            if (op == 8) {
                h -= 0x200;
                if (h >= 256 || h % 8 != (gs_inst ? 0 : l) || vin[h / 8][l].empty()) error = "input vertex handle";
                else if (mlen != 1u + slot || dw + in.rlen() > vin[h / 8][l].size()) error = "URB read";
                else
                    for (uint32_t c = 0; c < in.rlen(); ++c) set(in.dst.nr + c, l, vin[h / 8][l][dw + c]);
                continue;
            }
            if (h != 0x100 + l) error = "URB handles";
            const uint32_t m = mask ? reg(at++, l) : 0xff0000u;
            if (m & ~0xff0000u) error = "URB channel mask";
            for (uint32_t c = 0; at + c < src + mlen && error.empty(); ++c) {
                if (!(m >> (16 + c % 8) & 1)) continue;
                if (dw + c >= entry[l].size()) error = "URB write beyond the entry";
                else entry[l][dw + c] = reg(at + c, l), entry_set[l][dw + c] = true;
            }
        }
    }
    static uint32_t atomic(uint32_t op, uint32_t old, uint32_t a, uint32_t b) {
        switch (static_cast<Atomic>(op)) {
        case Atomic::kAnd: return old & a;
        case Atomic::kOr: return old | a;
        case Atomic::kXor: return old ^ a;
        case Atomic::kMov: return a;
        case Atomic::kAdd: return old + a;
        case Atomic::kIMax: return int32_t(a) > int32_t(old) ? a : old;
        case Atomic::kIMin: return int32_t(a) < int32_t(old) ? a : old;
        case Atomic::kUMax: return a > old ? a : old;
        case Atomic::kUMin: return a < old ? a : old;
        case Atomic::kCmpWr: return old == a ? b : old;
        default: return 0xbad0bad0u;
        }
    }
    // Untyped and typed messages of compute shaders. Shared memory accesses have to stay inside.
    void data_port(const Inst& in, uint32_t lanes, uint32_t src) {
        const uint32_t bti = in.desc & 0xff, ctl = in.desc >> 8 & 0x3f, type = in.desc >> 14 & 0x1f, n = in.exec, wr = n / 8;
        const bool typed = type == 5 || type == 13 || type == 6, atom = type == 2 || type == 6, wrt = type == 9 || type == 13;
        if (in.desc >> 19 & 1 || (!typed && !atom && type != 1 && type != 9)) error = "unexpected data port message";
        const uint32_t ch = uint32_t(__builtin_popcount(~ctl & 0xf)), op = ctl & 0xf;
        const bool cx = op == uint32_t(Atomic::kCmpWr), ret = ctl >> 5 & 1;
        if (!atom && (!ch || (~ctl & 0xf) != (1u << ch) - 1)) error = "channel mask";
        if (typed ? n != 8 || (atom ? (ctl >> 4 & 1) != in.group / 8 : (ctl >> 4) != 1u + in.group / 8)
                  : in.group || (atom ? (ctl >> 4 & 1) != (n == 8) : (ctl >> 4) != (n == 16 ? 1u : 2u)))
            error = "data port SIMD mode";
        const uint32_t nc = typed ? cs->typed[bti].coords : 1;
        if (in.mlen() != wr * (nc + (atom ? cx ? 2 : 1 : wrt ? ch : 0)) || in.rlen() != wr * (atom ? ret ? 1 : 0 : wrt ? 0 : ch)) error = "data port message length";
        if (!error.empty()) return;
        uint64_t a[16];
        uint32_t d[4][16] = {}, out[4][16] = {};
        for (uint32_t l = 0; l < n; ++l) {
            a[l] = reg(src, l);
            if (nc > 1) {
                const Compute::Typed& t = cs->typed[bti];
                const uint32_t y = reg(src + wr, l), z = nc > 2 ? reg(src + 2 * wr, l) : 0;
                a[l] = a[l] < t.w && y < t.h && z < t.d ? (uint64_t{z} * t.h + y) * t.row + a[l] : ~0ull;
            }
            for (uint32_t c = 0; c < 4 && wr * (nc + 1 + c) <= in.mlen(); ++c) d[c][l] = reg(src + wr * (nc + c), l);
        }
        const uint32_t first = in.op == Op::kSend ? rot++ : 0; // channels access memory in any order
        for (uint32_t k = 0; k < n; ++k) {
            const uint32_t l = (first + k) % n;
            if (!(lanes >> l & 1)) continue;
            if (typed) {
                const Compute::Typed& t = cs->typed[bti];
                if (!t.p) error = "typed access without a surface";
                if (a[l] >= t.texels) error = "typed access beyond the surface";
                if (!error.empty()) return;
                uint8_t* at = t.p + uint64_t(a[l]) * t.bytes;
                uint32_t v[4] = {d[0][l], d[1][l], d[2][l], d[3][l]};
                if (atom) {
                    if (t.bytes != 4) error = "atomic on a small texel";
                    std::memcpy(&v[0], at, 4);
                    out[0][l] = v[0], v[0] = atomic(op, v[0], d[0][l], d[1][l]);
                    std::memcpy(at, &v[0], 4);
                } else if (wrt) {
                    if (ch != 4) error = "partial typed write";
                    t.store(v, at);
                } else {
                    if (ch > t.channels) error = "read of absent channels";
                    t.load(at, v);
                    for (uint32_t c = 0; c < ch; ++c) out[c][l] = v[c];
                }
                continue;
            }
            const Compute::Buf b = bti == kBtiSlm ? Compute::Buf{cs->slm.data(), cs->slm.size()} : bti - kBtBuf < 32 ? cs->raw[bti - kBtBuf] : Compute::Buf{};
            for (uint32_t c = 0; c < (atom ? 1 : ch); ++c) {
                const uint64_t at = uint64_t(a[l]) + 4 * c;
                const bool ok = !(at & 3) && at + 4 <= b.size;
                if (!ok && bti == kBtiSlm) error = "shared memory access out of range";
                uint32_t v = 0;
                if (ok) std::memcpy(&v, b.p + at, 4);
                out[c][l] = v;
                if (atom) v = atomic(op, v, d[0][l], d[1][l]);
                if (wrt) v = d[c][l];
                if (ok && (atom || wrt)) std::memcpy(b.p + at, &v, 4);
            }
        }
        (atom ? cs->atomics : wrt ? cs->writes : cs->reads) += 1;
        for (uint32_t c = 0; c < in.rlen() / wr; ++c)
            for (uint32_t l = 0; l < n; ++l)
                if (lanes >> l & 1) set(in.dst.nr + c * wr, l, out[c][l]);
    }
    uint32_t rot = 0;
    bool send(const Inst& in, uint32_t exec) {
        const uint32_t mlen = in.mlen(), rlen = in.rlen(), n = in.exec, wr = n / 8;
        // bit l: lane l of the message, which is thread lane group + l
        const uint32_t lanes = ((in.nomask ? 0xffffu : exec) >> in.group) & pred_mask(in, n) & ((1u << n) - 1);
        const uint32_t src = in.src[0].nr;
        if (in.eot && src < 112) error = "EOT payload below g112";
        if (n != 8 && n != 16 && !(cs && n == 1 && in.nomask)) error = "message width";
        switch (in.sfid) {
        case kSfidUrb: {
            if (gs) {
                gs_urb(in, lanes, src);
                break;
            }
            if ((in.desc & 0xf) != 7 || !(in.desc >> 19 & 1) || n != 8) error = "unexpected URB message";
            for (uint32_t l = 0; l < 8; ++l)
                if (reg(src, l) != 0x100 + l) error = "URB handles";
            const uint32_t off = in.desc >> 4 & 0x7ff;
            for (uint32_t r = 1; r < mlen; ++r) {
                const uint32_t slot = off + (r - 1) / 4, c = (r - 1) % 4;
                for (uint32_t l = 0; l < 8; ++l)
                    if (lanes >> l & 1) vue[l][slot][c] = reg(src + r, l);
                vue_written[slot] |= lanes;
            }
            break;
        }
        case kSfidRenderCache: {
            const uint32_t rtn = in.desc & 0xff;
            const uint32_t sub = in.desc >> 8 & 0x7;
            const bool dual = sub == 2; // SIMD8, pixels 0 to 7
            if ((in.desc >> 14 & 0xf) != 12 || (dual ? n != 8 || rtn : sub != (n == 16 ? 0 : 4))) error = "unexpected RT write";
            const uint32_t colors = dual ? 8 : 4;
            const uint32_t len = mlen - omask;
            if (len != colors * wr && len != (colors + 1) * wr) error = "RT write length";
            if (omask)
                for (uint32_t l = 0; l < n; ++l) {
                    uint16_t m;
                    std::memcpy(&m, g + src * 32 + l * 2, 2);
                    if (lanes >> l & 1) rt[rtn][in.group + l][9] = m;
                }
            if ((in.ex_desc >> 12 & 0xff) != rtn) error = "RT index mismatch in ex_desc";
            if (in.ex_desc >> 20 & 1 && rtn) error = "null render target";
            for (uint32_t l = 0; l < n; ++l) {
                if (!(lanes >> l & 1)) continue;
                for (uint32_t c = 0; c < len / wr; ++c)
                    rt[rtn][in.group + l][c < 4 ? c : c == colors ? 4 : c + 1] = reg(src + omask + c * wr, l);
            }
            rt_lanes[rtn] |= lanes << in.group;
            break;
        }
        case kSfidPixelInterp: {
            const uint32_t mode = in.desc >> 12 & 3, data = in.desc & 0xff;
            if (!bary || (mode != 0 && mode != 3) || (mode == 3 && data) || (in.desc >> 16 & 1) != (n == 16) || in.desc >> 19 & 1 ||
                mlen != (mode ? 2 * wr : 1) || rlen != 2 * wr)
                error = "unexpected interpolator message";
            for (uint32_t l = 0; l < n && error.empty(); ++l) {
                if (!(lanes >> l & 1)) continue;
                const int dx = mode ? int(reg(src, l)) : int(data << 28) >> 28, dy = mode ? int(reg(src + wr, l)) : int(data << 24) >> 28;
                if (dx < -8 || dx > 7 || dy < -8 || dy > 7) error = "interpolation offset out of range";
                float o[2];
                bary(in.desc >> 14 & 1, l, dx, dy, o);
                const uint32_t at = in.dst.nr + l / 8 * 2; // x and y per 8 channels
                set(at, l % 8, U(o[0])), set(at + 1, l % 8, U(o[1]));
            }
            ++interps;
            break;
        }
        case kSfidSampler: {
            TexMsg t;
            const uint32_t hdr = in.desc >> 19 & 1;
            t.bti = in.desc & 0xff, t.sampler = in.desc >> 8 & 0xf, t.type = in.desc >> 12 & 0x1f, t.n = (mlen - hdr) / wr;
            if (hdr) {
                const uint32_t at = reg(src, 3) - (reg(0, 3) & ~31u);
                t.dw2 = reg(src, 2);
                if (reg(src, 0) || (at & 0xff)) error = "bad sampler header";
                t.sampler += at / 16;
            }
            t.lanes = lanes, t.simd = n;
            if ((in.desc >> 17 & 3) != wr) error = "unexpected sampler SIMD mode";
            if ((mlen - hdr) % wr || mlen > 11 || rlen % wr) error = "sampler message length";
            if (n == 16 && (t.type == 4 || t.type == 20)) error = "SIMD16 gradients";
            for (uint32_t k = 0; k < t.n && k < 11; ++k)
                for (uint32_t l = 0; l < n; ++l) t.param[k][l] = reg(src + hdr + k * wr, l);
            uint32_t o[4][16] = {};
            if (tex) tex(t, o);
            for (uint32_t c = 0; c < rlen / wr && c < 4; ++c)
                for (uint32_t l = 0; l < n; ++l)
                    if (lanes >> l & 1) set(in.dst.nr + c * wr, l, o[c][l]);
            break;
        }
        case kSfidDataCache1: {
            if (cs && (in.desc & 0xff) >= kBtBuf) {
                data_port(in, lanes, src);
                break;
            }
            if ((in.desc & 0xff00) != (n == 16 ? 0x5000 : 0x6000) || rlen != 4 * wr || mlen != wr) error = "unexpected untyped read";
            const uint32_t b = (in.desc & 0xff) - kBtCbuf;
            uint32_t off[16];
            for (uint32_t l = 0; l < n; ++l) off[l] = reg(src, l);
            for (uint32_t l = 0; l < n; ++l) {
                if (!(lanes >> l & 1)) continue;
                for (uint32_t c = 0; c < 4; ++c) {
                    uint32_t v = 0;
                    const uint64_t a = uint64_t(off[l]) + 4 * c;
                    if (b < 32 && a + 4 <= buf[b].size()) std::memcpy(&v, buf[b].data() + a, 4);
                    set(in.dst.nr + c * wr, l, v);
                }
            }
            break;
        }
        case kSfidDataCache: {
            const uint32_t type = in.desc >> 14 & 0x1f;
            if (type == 7) {
                const uint32_t bti = in.desc & 0xff;
                if (!cs || !in.nomask || !(in.desc >> 19 & 1) || (in.desc >> 8 & 0x3f) != 0x20 || mlen != 1 || rlen != 1 || (bti && bti != kBtiSlm) ||
                    src || pc == 0 || in.eot)
                    error = "unexpected fence";
                ++fences[bti != 0];
                for (uint32_t l = 0; l < 8; ++l) set(in.dst.nr, l, 0xfe0ce000u);
                break;
            }
            if (reg(src, 5) != kScratchAt || reg(src, 3) != 5 || reg(src, 0) || reg(src, 7)) error = "bad scratch header";
            if (type == 0 || type == 8) { // OWORD block: whole registers read, enabled dwords written
                const uint32_t code = in.desc >> 8 & 7, g = code == 2 ? 1 : code == 3 ? 2 : 0;
                if ((in.desc & 0xff) != 253 || !(in.desc >> 19 & 1) || !g || mlen != 1 || in.ex_mlen() != (type ? g : 0) ||
                    rlen != (type ? 0 : g) || g * 8 != n)
                    error = "unexpected OWORD block message";
                const uint64_t off = uint64_t(reg(src, 2)) * 16;
                if (off + g * 32 > scratch.size()) error = "scratch block out of range";
                if (!error.empty()) break;
                for (uint32_t l = 0; l < n; ++l) {
                    if (!type) {
                        uint32_t v;
                        std::memcpy(&v, scratch.data() + off + 4 * l, 4);
                        set(in.dst.nr, l, v);
                    } else if (lanes >> l & 1) {
                        const uint32_t v = reg(in.src[1].nr, l);
                        std::memcpy(scratch.data() + off + 4 * l, &v, 4);
                    }
                }
                break;
            }
            const bool wrt = type == 12;
            if ((in.desc & 0xff) != 253 || (in.desc >> 8 & 0x3f) != (n == 16 ? 9 : 8) || !(in.desc >> 19 & 1) ||
                (!wrt && type != 4) || mlen != 1 + (wrt ? 2 : 1) * wr || rlen != (wrt ? 0 : wr))
                error = "unexpected scattered message";
            uint32_t off[16];
            for (uint32_t l = 0; l < n; ++l) off[l] = reg(src + 1, l);
            for (uint32_t l = 0; l < n; ++l) {
                if (!(lanes >> l & 1)) continue;
                if (off[l] & 3 || uint64_t(off[l]) + 4 > scratch.size()) {
                    error = "scratch access out of range";
                    break;
                }
                uint32_t v = reg(src + 1 + wr, l);
                if (wrt) std::memcpy(scratch.data() + off[l], &v, 4);
                else std::memcpy(&v, scratch.data() + off[l], 4), set(in.dst.nr, l, v);
            }
            break;
        }
        case kSfidGateway: {
            bool ok = cs && in.nomask && (in.desc & 0x1ffff) == 4 && mlen == 1 && !rlen && !(in.desc >> 19 & 1) && !in.eot && !at_barrier;
            const uint32_t count = hs_threads ? hs_threads << 8 | 1u << 15 : 0;
            for (uint32_t l = 0; l < 8; ++l) ok &= reg(src, l) == (l == 2 ? (reg(0, 2) & 0x7f000000u) | count : 0);
            if (!ok) error = "unexpected gateway message";
            at_barrier = true;
            break;
        }
        case kSfidThreadSpawner: {
            bool ok = cs && in.nomask && !(in.desc & 0xfffff) && mlen == 1 && !rlen && in.eot;
            for (uint32_t l = 0; l < 8; ++l) ok &= reg(src, l) == reg(0, l);
            if (!ok) error = "unexpected thread spawner message";
            break;
        }
        default: error = "unexpected SFID";
        }
        return in.eot;
    }
};

} // namespace eusim
