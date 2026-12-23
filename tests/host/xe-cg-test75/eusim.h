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
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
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
        std::function<void(const uint8_t*, uint32_t out[4])> load;
        std::function<void(const uint32_t in[4], uint8_t*)> store;
    };
    std::vector<uint8_t> slm;         // Gfx7.5: the 64 KB of a half-slice, where a thread finds its part by sr0.1
    uint32_t slm_bytes = 0;           // of the workgroup
    Buf raw[64];        // by BTI - kBtBuf, storage buffers and, on Gfx6, images
    Typed typed[256];   // by BTI
    uint32_t atomics = 0, reads = 0, writes = 0;
};

// What the hull threads of a Gfx7.5 patch share: its URB entry (handle 0x100), those of the input vertices, the semaphores
struct Hull {
    std::vector<uint32_t> entry;
    std::vector<bool> set;
    std::vector<std::vector<uint32_t>> vin;
    std::vector<uint32_t> released;
    uint32_t sem[256] = {}, instances = 1, counted = 0, ended = 0, reads = 0, writes = 0, vertex_reads = 0;
    static constexpr uint32_t kPatch = 0x100, kDomain = 0x300;
    static uint32_t vertex(uint32_t k) { return (0x7000 + 3 * k) << 16 | (0x200 + k); }
};

// Scratch memory of a stage: a part for every thread number, which the next thread with that number finds as it was left.
// PRM, "Stateless model" and the message headers: address = pointer in the header + offset, the size there limits the offset.
struct Scratch {
    static constexpr uint32_t kBase = 0x12340000u;
    struct Dword {
        uint32_t v = 0, owner = 0;
    };
    std::unordered_map<uint32_t, std::vector<Dword>> part; // by thread number, for the threads that used it
    uint32_t log = 0, threads = 0, last = 0;
    // Surface state of Gfx7.5 at this index of the binding table, 0: stateless. pointer: what the fixed function adds threads to
    uint32_t bti = 0, pointer = kBase;
    uint64_t surface = ~0ull; // bytes the entry has, the driver's room for all threads when not set
    uint32_t next_id() { return last * 37; } // reaches all numbers, the highest too
    uint64_t seed = 0x9e3779b97f4a7c15ull;
    struct Counts {
        uint64_t threads, again, writes, reads, block_reads, disabled, unset, unset_block, used, stateless, outside;
    };
    static Counts& counts() {
        static Counts c = {};
        return c;
    }
    static std::string& program() {
        static std::string s;
        return s;
    }
    static std::map<std::string, uint64_t>& users() { // of undefined dwords
        static std::map<std::string, uint64_t> m;
        return m;
    }
    static void report() {
        if (std::getenv("XE_CG_UNDEF"))
            for (const auto& [k, n] : users()) std::printf("undefined: %s: %llu\n", k.c_str(), (unsigned long long)n);
        const Counts& c = counts();
        std::printf("scratch memory: %llu threads, %llu with a number used before; dwords: %llu written, %llu read alone, %llu in registers\n",
                    (unsigned long long)c.threads, (unsigned long long)c.again, (unsigned long long)c.writes, (unsigned long long)c.reads, (unsigned long long)c.block_reads);
        std::printf("read before the thread wrote them: %llu alone, %llu in registers, %llu of channels that are off; %llu of those in registers used\n",
                    (unsigned long long)c.unset, (unsigned long long)c.unset_block, (unsigned long long)c.disabled, (unsigned long long)c.used);
        std::printf("%llu stateless messages\n", (unsigned long long)c.stateless);
    }
    uint32_t junk() { return seed = seed * 6364136223846793005ull + 1442695040888963407ull, uint32_t(seed >> 32); }
};

struct Machine {
    Hull* hull = nullptr;
    std::vector<uint32_t> ds_patch; // domain shaders: the entry of the patch, handle 0x300
    bool step = false, stepped = false; // resume() returns false after a message, too
    uint32_t a0 = 0, patch_reads = 0;
    uint32_t a0d[8] = {}; // a0 by dwords: extended descriptors of Gfx11 render target writes in a0.2
    uint8_t g[(128 + 24) * 32] = {}; // GRFs, then the message registers of Gfx6
    static constexpr uint32_t kMrf = 128;
    bool undef[(128 + 24) * 8] = {}, rd_undef = false, track = false; // dwords that came from scratch memory without having been written there
    Op track_op = Op::kMov;
    Compute* cs = nullptr;
    bool at_barrier = false;           // the gateway knows that the thread waits
    uint32_t fences[2] = {}, barriers = 0; // buffers, shared memory
    // Compute threads of Gfx6: the register a barrier writes a byte to, accesses nobody waited for
    uint32_t barrier_reg = 0, sr0 = 0;
    bool unfenced = false;
    bool denormals = false; // doubles keep them: cr0.0 bit 6, set by 3DSTATE_PS or the program
    bool half_denormals = false; // HF keeps them from Gfx9: cr0.0 bit 10 (SKL vol 7, ICL vol 9), 0 at dispatch
    bool has_slm_index = false; // Gfx7.5: the thread wrote sr0.1
    uint32_t slm_index = 0;
    std::vector<uint32_t> fence_regs; // filled by reads and fences behind the last write, nothing else wrote them since

    uint16_t flag[4] = {}; // f0.0 f0.1 f1.0 f1.1
    uint32_t dispatch = 0xff, simd = 8;
    bool gfx7 = false; // Gfx7.5 messages; vertex and geometry threads in SIMD4x2
    bool gfx6 = false; // with gfx7: messages from MRFs and the older descriptors
    bool ivb = false;  // with gfx7: Gfx7.0 untyped messages in data cache 0, no SLM index, images as raw buffers only
    uint32_t ver = 0;  // verx10 of Gfx8-11 (BDW/SKL/ICL PRMs); 0: Gfx6/7 by the flags above, else Gfx12
    uint32_t gen() const { return ver ? ver : gfx6 ? 60 : gfx7 ? 75 : 120; }
    bool legacy() const { return gen() < 120; } // the data port and URB messages before Gfx12
    bool split() const { return gen() >= 90; }  // split sends from Gfx9 (SKL vol 2a SENDS)
    // BarrierID in r0.2: BDW 27:24 (vol 7 p.748), SKL 31 and 27:24 (vol 7), ICL 30:24 (vol 9)
    uint32_t barrier_id_mask() const { return gen() < 90 ? 0x0f000000u : gen() < 110 ? 0x8f000000u : 0x7f000000u; }
    std::string error;
    // outputs
    uint32_t vue[8][64][4] = {};       // VS: per lane VUE slots
    uint32_t vue_written[64] = {};     // slot -> lanes written
    // geometry shaders: VUEs of the input vertices [vertex][lane][slot * 4 + c], URB entries written per lane
    bool gs = false, gs_inst = false; // gs_inst: the lanes are invocations of one primitive
    std::vector<uint32_t> vin[6][8], entry[8];
    std::vector<bool> entry_set[8];
    // Gfx6 geometry threads: a URB entry per vertex, stream output elements by binding table index and index
    struct Vertex6 {
        uint32_t flags = 0;
        bool done = false;
        std::vector<uint32_t> data = std::vector<uint32_t>(64 * 4, 0xdeadbeefu);
        std::vector<bool> set = std::vector<bool>(64 * 4, false);
    };
    std::vector<Vertex6> verts6;
    struct Stream6 {
        uint32_t bti, index, data[4];
    };
    std::vector<Stream6> stream6;
    uint32_t sync6 = 0, sync_sizes = 0, sync_prims = 0, svbi6 = 0, streamed6 = 0;
    bool uncommitted = false;
    int commit_reg = -1;
    std::function<void(bool np, uint32_t lane, int dx, int dy, float out[2])> bary; // of the pixel interpolator
    uint32_t interps = 0;
    uint32_t gs_count[2] = {}; // Gfx7.5: vertices output per primitive, from the last message
    uint32_t rt[8][16][6] = {};         // FS: rt, lane, RGBA + depth + sample mask
    bool omask = false;                 // render target writes carry sample masks
    uint32_t rt_src1[16][4] = {};       // second colour of target 0
    uint32_t rt_lanes[8] = {}, rt0_alpha[8][16] = {};
    bool rt_kills = false, rt_alpha = false; // the header needs the pixel mask; source 0 alpha expected
    std::function<void(const TexMsg&, uint32_t out[4][16])> tex;
    std::vector<uint8_t> buf[32];      // untyped read surfaces by BTI - kBtCbuf
    Scratch* scratch = nullptr;        // of the stage, behind the stateless surface
    uint32_t scratch_id = 0, scratch_owner = 0, scratch_size = 0; // thread number, this thread, bytes the program asked for
    uint32_t steps = 0, budget = 2000000;
    // Integer division results for the cases the IR leaves to the backend (deliberately garbage)
    static constexpr uint32_t kDivGarbage = 0xdeadbeefu;

    uint32_t rd32(uint32_t byte) const {
        uint32_t v;
        std::memcpy(&v, g + byte, 4);
        return v;
    }
    void wr32(uint32_t byte, uint32_t v) {
        undef[byte / 4] = false;
        if (!fence_regs.empty()) std::erase(fence_regs, byte / 32);
        std::memcpy(g + byte, &v, 4);
    }
    uint32_t reg(uint32_t nr, uint32_t lane) const { return rd32(nr * 32 + lane * 4); }
    void set(uint32_t nr, uint32_t lane, uint32_t v) { wr32(nr * 32 + lane * 4, v); }

    // element value of a source; returns raw bits sign / zero extended to 64 bits, or float bits
    struct Val {
        bool fl = false, dbl = false;
        double f = 0;
        int64_t i = 0;
    };

    static bool is_float(Type t) { return t == Type::kF || t == Type::kHF || t == Type::kVF || t == Type::kDF; }
    static uint32_t tsize(Type t) { return type_size(t); }

    Val read(const Reg& r, uint32_t i, uint32_t& addr_ok, bool a16 = false) {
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
                v.i = flag[(r.nr & 1) * 2 + r.subnr / 2];
                return v;
            }
            if (legacy() && !gfx6 && r.nr == kArfControl && !r.subnr && r.type == Type::kUD) return v.i = denormals << 6 | half_denormals << 10, v;
            if (gfx6 && cs && r.nr == kArfState && !r.subnr && r.type == Type::kUD) return v.i = sr0, v;
            error = "ARF source not modelled";
            return v;
        }
        if (r.file != File::kGrf) {
            error = "message registers cannot be read";
            return v;
        }
        if (r.indirect) {
            error = "indirect source not modelled";
            return v;
        }
        if (int(r.nr) == commit_reg) commit_reg = -1;
        for (const uint32_t f : fence_regs)
            if (f == r.nr) unfenced = false;
        const uint32_t ts = tsize(r.type);
        const uint32_t w = r.width ? r.width : 1;
        uint32_t byte = r.nr * 32 + r.subnr + ((i / w) * r.vstride + (i % w) * r.hstride) * ts;
        if (a16) byte = r.nr * 32 + r.subnr + (r.rep ? 0 : (i / 4 * 4 + (r.swizzle >> (2 * (i % 4)) & 3)) * 4);
        if (a16 && ts == 8) {
            if (r.rep || r.swizzle != 0xe4 || r.subnr) error = "align16 operand of doubles";
            byte = r.nr * 32 + i * 8;
        }
        if (byte + ts > kMrf * 32) {
            addr_ok = 0;
            error = "source outside the register file";
            return v;
        }
        if (track && undef[byte / 4]) ++Scratch::counts().used, ++Scratch::users()[Scratch::program() + " " + std::to_string(pc) + " op " + std::to_string(int(track_op))];
        switch (r.type) {
        case Type::kDF: v.fl = v.dbl = true, std::memcpy(&v.f, g + byte, 8); break;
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
        case Type::kHF: {
            _Float16 x;
            std::memcpy(&x, g + byte, 2);
            v.fl = true, v.f = float(x);
            if (legacy() && !half_denormals && std::fabs(v.f) < 0x1p-14) v.f = std::copysign(0.0, v.f); // BDW vol 7 p.870: always
            break;
        }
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
            if (legacy() && !gfx6 && d.nr == kArfControl && !d.subnr && !i && d.type == Type::kUD) {
                if (v.i & ~(gen() >= 90 ? 0x440ll : 64ll)) error = "bits of cr0.0";
                return void((denormals = v.i & 64, half_denormals = v.i >> 10 & 1));
            }
            if (gfx7 && !gfx6 && !ivb && cs && d.nr == kArfState && d.subnr == 4 && !i && d.type == Type::kUW) {
                if (v.i & ~0xf00ll || has_slm_index) error = "reserved bits of sr0.1"; // PRM: bits 11:8, once at the start of the thread
                return void((slm_index = uint32_t(v.i) >> 8 & 15, has_slm_index = true));
            }
            if (legacy() && d.nr == kArfAddr && (!d.subnr || (gen() >= 110 && !(d.subnr % 4))) && !i && d.type == Type::kUD) {
                a0d[d.subnr / 4] = uint32_t(v.i);
                return void(a0 = a0d[0]);
            }
            error = "ARF destination not modelled";
            return;
        }
        const uint32_t ts = tsize(d.type);
        const bool mrf = d.file == File::kMrf;
        const uint32_t byte = (d.nr + (mrf ? kMrf : 0)) * 32 + d.subnr + i * d.hstride * ts;
        if (byte + ts > (mrf ? sizeof(g) : kMrf * 32) || (mrf && (!gfx6 || !d.nr))) {
            error = "destination outside the register file";
            return;
        }
        if (d.type == Type::kDF) {
            double f = v.fl ? v.f : double(v.i);
            if (sat) f = f > 0 ? (f < 1 ? f : 1) : 0;
            uint32_t w[2];
            std::memcpy(w, &f, 8);
            wr32(byte, w[0]), wr32(byte + 4, w[1]);
            return;
        }
        if (d.type == Type::kHF) { // round to nearest even
            float f = v.fl ? float(v.f) : float(v.i);
            if (sat) f = f > 0.0f ? (f < 1.0f ? f : 1.0f) : 0.0f;
            _Float16 h = static_cast<_Float16>(f);
            if (legacy() && !half_denormals && std::fabs(float(h)) < 0x1p-14f) h = static_cast<_Float16>(std::copysign(0.0f, f));
            std::memcpy(g + byte, &h, 2);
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
        static const bool hash_only = std::getenv("XE_CG_HASHONLY");
        if (hash_only) return true; // same.sh compares programs, not results
        while (pc < p.size() && error.empty()) {
            if (++steps > budget) {
                error = "step budget exceeded";
                return true;
            }
            const Inst& in = p[pc];
            const bool flow = in.op == Op::kIf || in.op == Op::kElse || in.op == Op::kEndif || in.op == Op::kDo || in.op == Op::kWhile || in.op == Op::kHalt;
            if (((gs && gfx6) || hull) && !exec && !flow) { // the jumps skip blocks without channels
                ++pc;
                continue;
            }
            switch (in.op) {
            case Op::kSync:
                ++pc;
                if (in.cmod != kSyncBar) continue;
                if (!at_barrier) error = "SYNC.BAR without a barrier message";
                at_barrier = false, ++barriers;
                return false;
            case Op::kWait:
                ++pc;
                if (!cs || !at_barrier || !in.nomask || in.exec != 1 || in.src[0].file != File::kArf || in.src[0].nr != kArfNotify) error = "unexpected WAIT";
                at_barrier = false, ++barriers;
                if (gfx6) g[barrier_reg * 32] = 0x5a;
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
                const uint32_t t = (in.pred ? pred_mask(in, simd) : (1u << simd) - 1) & exec; // channels above the width stay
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
                if (step && error.empty()) return stepped = true, false;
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
        if (gfx7) rules(in);
        else if (legacy()) rules8(in);
        track = !in.nomask, track_op = in.op; // copies of whole registers pass on what nobody uses
        const uint32_t emask = in.nomask ? 0xffffffffu : (exec >> in.group);
        const uint32_t pm = in.op == Op::kSel ? 0xffffffffu : pred_mask(in, n);
        const uint32_t selp = in.op == Op::kSel && in.pred ? pred_mask(in, n) : 0;
        uint16_t newflag = flag[in.flag & 3];
        std::vector<std::pair<uint32_t, Val>> out;
        auto commit = [&] {
            for (auto& [i, r] : out) {
                Reg d = in.dst; // CMP writes the mask bits whatever the destination type
                if (in.op == Op::kCmp && d.type == Type::kF) d.type = Type::kD;
                if (in.op == Op::kCmp && d.type == Type::kDF) {
                    d.type = Type::kD, d.hstride = uint8_t(2 * d.hstride);
                    write(d, i, r, false), d = offset(d, 4);
                }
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
            Val a = mods(read(in.src[0], i, ok, in.align16), in.src[0]);
            Val b, c;
            const bool two = in.op != Op::kMov && in.op != Op::kNot && in.op != Op::kRndd && in.op != Op::kRndz &&
                             in.op != Op::kRnde && in.op != Op::kFrc;
            if (in.op == Op::kPln) {
                const Reg& p = in.src[0];
                const Reg& q = in.src[1];
                const uint32_t at = p.nr * 32 + p.subnr, xy = q.nr * 32 + q.subnr + i / 8 * 64 + i % 8 * 4;
                if (p.subnr % 16 || p.neg || p.abs || q.neg || q.abs || q.subnr || (n == 16 && q.nr % 2)) error = "PLN operands";
                out.push_back({i, fv(mad(mad(F(rd32(at + 12)), F(rd32(xy + 32)), F(rd32(at + 4))), F(rd32(xy)), F(rd32(at))))});
                continue;
            }
            if (two) b = mods(read(in.src[1], i, ok, in.align16), in.src[1]);
            if (is_3src(in.op)) c = mods(read(in.src[2], i, ok, in.align16), in.src[2]);
            const auto flush = [&](Val& v) { if (v.dbl && !denormals && std::fabs(v.f) < 0x1p-1022) v.f = std::copysign(0.0, v.f); };
            if (in.op != Op::kMov) flush(a), flush(b), flush(c);
            Val r;
            const bool fl = a.fl || b.fl || c.fl;
            if ((a.dbl || b.dbl || c.dbl) && in.op != Op::kMov && in.op != Op::kSel && in.op != Op::kCmp) {
                if (!a.dbl || !b.dbl || (is_3src(in.op) && !c.dbl) || in.dst.type != Type::kDF) error = "doubles and others mixed";
                r.fl = true;
                if (in.op == Op::kAdd) r.f = a.f + b.f;
                else if (in.op == Op::kMul) r.f = a.f * b.f;
                else if (in.op == Op::kMad) r.f = std::fma(b.f, c.f, a.f); // as measured on Haswell
                else error = "operation on doubles";
                r.dbl = true, flush(r);
                out.push_back({i, r});
                continue;
            }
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
            case Op::kF32to16: {
                const _Float16 h = _Float16(tof(a));
                uint16_t w;
                std::memcpy(&w, &h, 2);
                if (gfx6 || !a.fl || in.dst.type != Type::kW || in.dst.hstride != 2) error = "F32TO16 operands";
                r = iv(int16_t(w));
                break;
            }
            case Op::kF16to32: {
                const uint16_t w = uint16_t(a.i);
                _Float16 h;
                std::memcpy(&h, &w, 2);
                if (gfx6 || a.fl || in.src[0].type != Type::kW || in.dst.type != Type::kF) error = "F16TO32 operands";
                r = fv(float(h));
                break;
            }
            default: error = "opcode not modelled"; return;
            }
            out.push_back({i, r});
        }
        if (in.cmod && in.op == Op::kCmp) flag[in.flag & 3] = newflag;
        commit();
    }

    // Restrictions of Gfx7.5 the elk validator does not check for every form
    void rules(const Inst& in) {
        const uint32_t n = in.exec;
        control(in);
        if (gfx6) {
            if ((is_3src(in.op) || in.op == Op::kMath || in.align16) && n > 8) error = "SIMD8 at most on Gfx6";
            if (in.op == Op::kBfe || in.op == Op::kBfi2) error = "not on Gfx6";
            if (in.op == Op::kMath)
                for (const Reg& r : in.src)
                    if (r.neg || r.abs || (r.is_grf() && (!r.vstride || r.subnr))) error = "MATH operands on Gfx6";
            if (in.op == Op::kMath && in.dst.file != File::kGrf) error = "MATH destination";
            if (in.op == Op::kPln && in.src[1].nr % 2) error = "PLN operands";
            if (in.op == Op::kMul && !is_float(in.src[0].type) && tsize(in.src[1].type) == 4 && tsize(in.src[0].type) == 4) error = "dword MUL";
            if (in.op == Op::kMul && !is_float(in.src[0].type) && tsize(in.src[1].type) < tsize(in.src[0].type)) error = "word operand of MUL";
            const bool f = in.pred || in.op == Op::kCmp;
            if ((f && in.flag > 1) || (in.dst.file == File::kArf && in.dst.nr == (kArfFlag | 1)) || (in.src[0].file == File::kArf && in.src[0].nr == (kArfFlag | 1))) error = "f1 on Gfx6";
        }
        if (in.op == Op::kBfi2 && n > 8) error = "SIMD16 BFI2"; // WaForceSIMD8ForBFI
        if (in.op == Op::kCsel) error = "not on Gfx7.5";
        bool dbl = in.dst.type == Type::kDF;
        for (const Reg& r : in.src) dbl |= r.type == Type::kDF;
        if (dbl && (n > 8 || gfx6 || in.op == Op::kMath || (is_3src(in.op) && n > 4))) error = "width of an instruction on doubles";
        if (dbl && ivb) error = "doubles of Gfx7.0 not modelled"; // element size 4, IVB PRM vol. 4 part 3 p.13
        if (ivb && (in.op == Op::kCmp || in.op == Op::kCmpn) && n == 16 && (!in.dst.is_null() || in.dst.type != Type::kD))
            error = "SIMD16 CMP on Gfx7.0"; // WaCMPInstFlagDepClearedEarly, elk_fs.cpp:4515, elk_fs_generator.cpp:1716
        if (dbl && in.dst.is_grf() && in.dst.hstride * tsize(in.dst.type) != 8) error = "stride of a result narrower than its operands";
        if (is_3src(in.op) != (in.align16 && in.op != Op::kAdd)) error = "align16 expected for 3 sources only";
        if (in.op == Op::kMath)
            for (const Reg& r : in.src)
                if (r.is_imm() || (r.is_grf() && r.vstride && (r.vstride != 8 || r.width != 8 || r.hstride != 1))) error = "MATH operands";
        if (in.align16 && !is_3src(in.op))
            for (const Reg& r : in.src)
                if (r.is_grf() && (r.vstride != r.width || r.hstride != 1)) error = "align16 region";
        if (n * (in.dst.hstride ? in.dst.hstride : 1) * tsize(in.dst.type) <= 32 || in.op == Op::kPln || in.align16) return;
        if (n != 16 && !(n == 8 && in.dst.hstride * tsize(in.dst.type) == 8) && !in.nomask) error = "channels of a compressed instruction"; // the halves are 8 channels apart
        for (const Reg& r : in.src) {
            if (!r.is_grf() || (!r.vstride && !r.hstride)) continue;
            const uint32_t w = r.width ? r.width : 1, ts = tsize(r.type);
            const auto at = [&](uint32_t i) { return r.subnr + (i / w * r.vstride + i % w * r.hstride) * ts; };
            const bool word = ts == 2 && &r == in.src && r.hstride == 1 && r.vstride == w;
            for (uint32_t i = 0; i < n / 2; ++i) // the second half is the first one a register further
                if (!word && at(i + n / 2) != at(i) + 32) error = "compressed source region";
        }
    }

    // Gfx8-11: operands spanning two registers lost the Gfx7 restrictions (BDW vol 7 p.870), the validators check regions;
    // 3 sources are align16 before Gfx11 (BDW vol 7), align1 from it (ICL vol 9), nothing else is align16 here
    void rules8(const Inst& in) {
        control(in);
        if (in.align16 != (is_3src(in.op) && gen() < 110)) error = "align16 for 3 sources before Gfx11 only";
    }
    void control(const Inst& in) {
        if (in.dst.file == File::kArf && in.dst.nr == kArfControl && (in.exec != 1 || !in.nomask || in.thread_ctrl != kThreadSwitch)) error = "write of cr0.0"; // PRM: needs the thread switch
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
    static double mad(double a, double b, double c) { return a + b * c; }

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
        if (!(in.desc >> 19 & 1) || in.exec != 8 || (op != 7 && op != 8)) error = "unexpected URB message";
        if (in.eot && lanes != (dispatch & ((1u << simd) - 1))) error = "EOT without all channels";
        for (uint32_t l = 0; l < 8 && error.empty(); ++l) {
            if (!(lanes >> l & 1)) continue;
            uint32_t at = src, h = reg(at++, l), dw = (off + (slot ? reg(at++, l) : 0)) * 4;
            if (op == 8) {
                h -= 0x200;
                if (h >= 48 || h % 8 != (gs_inst ? 0 : l) || vin[h / 8][l].empty()) error = "input vertex handle";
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
    // Messages of hull threads, and reads of domain threads
    void urb_patch(const Inst& in, uint32_t lanes, uint32_t src) {
        const uint32_t op = in.desc & 7, off = in.desc >> 3 & 0x7ff, mlen = in.mlen(), rlen = in.rlen();
        const bool inter = in.desc >> 14 & 1, complete = in.desc >> 15 & 1, slot = in.desc >> 16 & 1;
        if (!(in.desc >> 19 & 1) || in.exec != 8 || in.desc >> 17 & 3) error = "URB message";
        if (op > 3) {
            if (!hull || op > 5 || slot || in.eot || mlen != 1 || rlen != op - 4 || !in.nomask) error = "URB atomic";
            else if ((reg(src, 0) & 0xffff) != (reg(0, 2) & 0x1fff) || off != reg(0, 2) >> 24) error = "semaphore of another patch";
            else if (op == 5) set(in.dst.nr, 0, hull->sem[off]++), ++hull->counted;
            else if (hull->sem[off] != hull->instances) error = "semaphore reset too early";
            else hull->sem[off] = reg(src, 2);
            return;
        }
        const bool oword = op & 1, rd = op & 2;
        const uint32_t rows = rd ? rlen : mlen - 1, mask = reg(src, 5) >> 8 & 0xff;
        if (hull && reg(src, 5) & ~0xff00u) error = "cull test or high OWORD in the header";
        if (reg(src, 2) || reg(src, 6) || reg(src, 7) || (!slot && (reg(src, 3) || reg(src, 4)))) error = "URB header";
        if (rd ? mlen != 1 || in.eot || (!rlen && !complete) : !rows || rlen || complete) error = "URB message form";
        if (oword && rows > 1) error = "URB OWORD data";
        if (in.eot && (!hull || lanes != dispatch)) error = "end of the thread";
        for (uint32_t v = 0; v < (inter ? 2 : 1) && error.empty(); ++v) {
            const uint32_t width = inter || oword ? 4 : 8, h = reg(src, v), base = (off + (slot ? reg(src, 3 + v) : 0)) * (oword ? 4 : 8);
            const uint32_t on = (lanes & mask) >> (v * 4) & ((1u << width) - 1), at = h & 0xffff;
            const uint32_t k = at - 0x200;
            const bool vertex = hull && k < hull->vin.size(), dom = !hull && at == Hull::kDomain;
            if (!on && !complete) continue;
            if (!vertex && !dom && !(hull && at == Hull::kPatch)) { error = "URB handle"; return; }
            if ((vertex && h != Hull::vertex(k)) || (complete && !vertex) || (vertex && !rd)) { error = "vertex handle"; return; }
            if (vertex && hull->released[k]) { error = "input vertex after its release"; return; }
            std::vector<uint32_t>& e = vertex ? hull->vin[k] : dom ? ds_patch : hull->entry;
            if (rd && rlen) ++(vertex ? hull->vertex_reads : dom ? patch_reads : hull->reads);
            for (uint32_t r = 0; r < rows; ++r)
                for (uint32_t c = 0; c < width; ++c) {
                    const uint32_t dw = base + r * width + c;
                    if (!(on >> c & 1)) continue;
                    if (dw >= e.size()) { error = "beyond the URB entry"; return; }
                    if (rd) set(in.dst.nr + r, v * 4 + c, e[dw]);
                    else e[dw] = reg(src + 1 + r, v * 4 + c), hull->set[dw] = true;
                }
            if (!complete) continue;
            if (hull->instances > 1 && hull->counted != hull->instances) { error = "release while others may read"; return; }
            ++hull->released[k];
        }
        if (rd && rlen) fence_regs.push_back(in.dst.nr);
        if (!rd) unfenced = true, fence_regs.clear(), ++hull->writes;
        if (in.eot) ++hull->ended;
    }
    // SIMD4x2 interleaved write: vec4s of vertex 0 and 1 in the halves of a register
    void urb_vec4(const Inst& in, uint32_t lanes, uint32_t src) {
        const uint32_t op = in.desc & (gfx6 ? 15 : 7), off = gfx6 ? in.desc >> 4 & 0x3f : in.desc >> 3 & 0x7ff, mlen = in.mlen();
        const bool inter = gfx6 ? (in.desc >> 10 & 3) == 1 : in.desc >> 14 & 1, complete = in.desc >> 15 & 1, slot = !gfx6 && in.desc >> 16 & 1;
        if (gfx6 && ((in.desc >> 12 & 7) != 4 || op || mlen > 15)) error = "URB write on Gfx6";
        for (uint32_t k = 0; gfx6 && k < 8; ++k)
            if (reg(src, k) != reg(0, k)) error = "URB header";
        if (!(in.desc >> 19 & 1) || in.exec != 8 || !inter || op > 3 || in.desc >> 17 & 3) error = "unexpected URB message";
        if (in.eot && (lanes != dispatch || (!gs && !complete))) error = "end of the thread";
        if (!in.eot && complete) error = "entry complete before the end";
        const bool oword = op & 1, rd = op & 2;
        const uint32_t rows = rd ? in.rlen() : mlen - 1, h5 = gfx6 ? 0xff00u : reg(src, 5);
        if (!oword && rows % 2) error = "URB data in odd registers";
        if (oword && rows != 1) error = "URB OWORD data";
        if (gs && in.eot) {
            if (rows || complete) error = "GS thread end";
            gs_count[0] = reg(src, 2) & 0xffff, gs_count[1] = reg(src, 2) >> 16;
        } else if (gs && reg(src, 2)) error = "header dword 2";
        if (rd && mlen != 1) error = "URB read";
        if (!gs && (h5 & 0xff00) != 0xff00) error = "URB channel mask";
        for (uint32_t v = 0; v < 2 && error.empty(); ++v) {
            const uint32_t want = (gs ? 0x100u : 0x500u) + v, h = reg(src, v);
            uint32_t dw = (off + (slot ? reg(src, 3 + v) : 0)) * (oword ? 4 : 8);
            for (uint32_t r = 0; r < rows; ++r)
                for (uint32_t c = 0; c < 4; ++c, ++dw) {
                    if (!(lanes >> (v * 4 + c) & 1) || !(h5 >> (8 + v * 4 + c) & 1)) continue;
                    const uint32_t x = reg(src + 1 + r, v * 4 + c);
                    if (rd) { error = "URB read"; return; }
                    if ((h & 0xffff) != want) { error = "URB handles"; return; }
                    if (!gs) {
                        if (dw >= 64 * 4) { error = "VUE slot"; return; }
                        for (uint32_t l = 0; l < 4; ++l) vue[v * 4 + l][dw / 4][c] = x;
                        vue_written[dw / 4] |= 0xfu << (v * 4);
                    } else if (dw >= entry[v].size()) { error = "URB write beyond the entry"; return; }
                    else entry[v][dw] = x, entry_set[v][dw] = true;
                }
        }
    }
    // Number id of threads, as the fixed functions do it: base + number * size. The size is a power of two, least is 1 << min_log.
    void scratch_space(Scratch& s, uint32_t bytes, uint32_t threads, uint32_t id, bool header = true, uint32_t min_log = 10) {
        while (bytes > 1u << min_log) ++min_log;
        if (s.log != min_log || s.threads != threads) s.part.clear();
        s.log = min_log, s.threads = threads, scratch = &s, scratch_size = bytes, scratch_owner = ++s.last;
        scratch_id = id % threads;
        // Faults of a driver: room for one thread less, sizes as the programs say, more threads than it said
        static const char* const fault = std::getenv("XE_CG_SCRATCH_FAULT");
        const std::string f = fault ? fault : "";
        if (f == "small") s.surface = uint64_t(threads - 1) << min_log;
        if (f == "unrounded") s.surface = uint64_t(threads) * bytes;
        if (f == "high" && id % threads == threads - 1) scratch_id = threads;
        if (bytes) ++Scratch::counts().threads, Scratch::counts().again += s.part.count(scratch_id);
        set(0, 3, 0xabcd0000u | (header ? min_log - 10 : 0)), set(0, 5, (header ? s.pointer + (scratch_id << min_log) : 0) | scratch_id);
    }
    // The dword at an offset from the header at GRF or MRF h, of this thread or an error
    Scratch::Dword* scratch_at(uint32_t h, uint64_t off) {
        static Scratch::Dword none;
        none = {};
        if (!scratch || !scratch_size) return error = "scratch memory without any", &none;
        const uint32_t ptr = reg(h, 5) & ~0x3ffu, code = reg(h, 3) & 15;
        if (off & 3 || off + 4 > 1024ull << code) return error = "scratch access beyond the size in the header", &none;
        const uint64_t at = ptr + off - Scratch::kBase;
        return scratch_part(at);
    }
    // At an offset from the start of the memory. Beyond the surface reads give 0 and writes are lost, as the PRM has it
    Scratch::Dword* scratch_part(uint64_t at) {
        static Scratch::Dword none;
        none = {0, scratch_owner};
        if (!scratch || !scratch_size) return error = "scratch memory without any", &none;
        const uint32_t size = 1u << scratch->log;
        const uint64_t all = uint64_t(scratch->threads) * size;
        if (at & 3) return error = "scratch access not aligned", &none;
        if (at + 4 > (scratch->surface < all ? scratch->surface : all)) return ++Scratch::counts().outside, error = "access outside of the scratch memory", &none;
        if (at >> scratch->log != scratch_id) return error = "scratch memory of another thread", &none;
        if ((at & (size - 1)) + 4 > scratch_size) return error = "scratch access out of range", &none;
        auto& p = scratch->part[scratch_id];
        if (p.empty()) {
            p.resize(size / 4);
            for (auto& d : p) d.v = scratch->junk();
        }
        return &p[(at & (size - 1)) / 4];
    }
    void scratch_wr(Scratch::Dword* d, uint32_t v) { *d = {v, scratch_owner}, ++Scratch::counts().writes; }
    void scratch_wr(uint32_t h, uint64_t off, uint32_t v) { scratch_wr(scratch_at(h, off), v); }
    // What this thread has not written is never what a program may depend on: something else each time
    uint32_t scratch_rd(uint32_t h, uint64_t off, bool enabled, bool block) { return scratch_rd(scratch_at(h, off), enabled, block); }
    uint32_t scratch_rd(const Scratch::Dword* d, bool enabled, bool block) {
        auto& c = Scratch::counts();
        rd_undef = false;
        ++(block ? c.block_reads : c.reads);
        if (d->owner == scratch_owner) return d->v;
        ++(!enabled ? c.disabled : block ? c.unset_block : c.unset), rd_undef = enabled;
        return scratch ? scratch->junk() : 0;
    }
    // Messages to the surface entry of the scratch memory: untyped dwords, scattered dwords and blocks of OWORDs
    void scratch_surface(const Inst& in, uint32_t lanes, uint32_t src) {
        const uint32_t type = in.desc >> 14 & 0x1f, ctl = in.desc >> 8 & 0x3f, n = in.exec, wr = n / 8, hdr = in.desc >> 19 & 1;
        const bool untyped = in.sfid == kSfidDataCache1, block = !untyped && (type == 0 || type == 8), wrt = type >= 8;
        const uint32_t ch = untyped ? uint32_t(__builtin_popcount(~ctl & 0xf)) : 1, at = src + hdr, data = at + (block ? 0 : wr);
        bool ok = !in.eot && !in.group && (n == 8 || n == 16) && in.mlen() == hdr + (block ? 0 : wr) + (wrt ? ch * wr : 0) && in.rlen() == (wrt ? 0 : ch * wr);
        if (untyped) ok &= (type == 1 || type == 9) && !hdr && ch && (~ctl & 0xf) == (1u << ch) - 1 && ctl >> 4 == (n == 16 ? 1u : 2u);
        else if (block) ok &= hdr && (ctl & 7) == 1 + wr;
        else ok &= (type == 4 || type == 12) && ctl == (8u | (n == 16));
        if (!ok) return void(error = "unexpected message to the scratch surface");
        uint32_t off[16];
        for (uint32_t l = 0; l < n; ++l) off[l] = block ? reg(src, 2) * 16 + 4 * l : reg(at, l);
        for (uint32_t l = 0; l < n && error.empty(); ++l)
            for (uint32_t c = 0; c < ch; ++c) {
                if (!(lanes >> l & 1) && (wrt || !block)) continue;
                Scratch::Dword* d = scratch_part(uint64_t(off[l]) + 4 * c);
                if (wrt) scratch_wr(d, reg(data + c * wr, l));
                else set(in.dst.nr + c * wr, l, scratch_rd(d, exec >> l & 1, block)), undef[(in.dst.nr + c * wr) * 8 + l] = rd_undef;
            }
    }
    // Gfx6: through the render cache, headers are g0 with the offset of blocks in OWORDs, scattered offsets in dwords
    void scratch6(const Inst& in, uint32_t lanes, uint32_t src) {
        const uint32_t type = in.desc >> 13 & 0xf, ctrl = in.desc >> 8 & 0x1f, n = in.exec, wr = n / 8, mlen = in.mlen(), rlen = in.rlen();
        const bool block = type == 0 || type == 8, wrt = type >= 8;
        for (uint32_t k = 0; k < 8; ++k)
            if (k != 2 && reg(src, k) != reg(0, k)) error = "bad scratch header";
        if ((in.desc & 0xff) != 255 || !(in.desc >> 19 & 1) || in.desc >> 17 & 1) error = "scratch message";
        if (block ? ctrl != 1 + wr || mlen != 1 + wrt * wr : (type != 6 && type != 11) || ctrl != 1 + wr || mlen != 1 + (1 + wrt) * wr) error = "scratch message form";
        if (rlen != (wrt ? 0 : wr) || (!block && reg(src, 2))) error = "scratch message form";
        for (uint32_t l = 0; l < n && error.empty(); ++l) {
            const uint64_t at = block ? uint64_t(reg(src, 2)) * 16 + 4 * l : uint64_t(reg(src + 1, l)) * 4;
            if (!(lanes >> l & 1) && (!block || wrt)) continue;
            if (wrt) scratch_wr(src, at, reg(src + 1 + (block ? 0 : wr), l));
            else set(in.dst.nr, l, scratch_rd(src, at, exec >> l & 1, block));
        }
    }
    // Compute threads on the binding table: OWORD block reads as fences, scattered dwords and atomics. Sizes count 16 bytes.
    void port6(const Inst& in, uint32_t lanes, uint32_t src) {
        const uint32_t type = in.desc >> 13 & 0xf, ctrl = in.desc >> 8 & 0x1f, bti = in.desc & 0xff, n = in.exec, wr = n / 8, mlen = in.mlen(), rlen = in.rlen();
        for (uint32_t k = 0; k < 8; ++k)
            if (reg(src, k) != (k == 2 ? 0 : reg(0, k))) error = "data port header";
        if (!(in.desc >> 19 & 1) || in.desc >> 17 & 3 || in.eot) error = "data port message";
        Compute::Buf b = bti == kBtShared ? Compute::Buf{cs->slm.data(), cs->slm.size()} : bti - kBtBuf < 64 ? cs->raw[bti - kBtBuf] : Compute::Buf{};
        if (type == 0) {
            if (ctrl || n != 8 || !in.nomask || in.pred || mlen != 1 || rlen != 1 || b.size < 16) error = "unexpected fence";
            ++fences[bti == kBtShared];
            for (uint32_t l = 0; l < 8; ++l) set(in.dst.nr, l, 0xfe0ce000u);
            fence_regs.push_back(in.dst.nr);
            return;
        }
        const bool atom = type == 7, wrt = type == 11, cx = atom && ctrl >> 4;
        static constexpr Atomic kOps[16] = {Atomic::kAdd, Atomic::kSub, Atomic::kInc, Atomic::kDec, Atomic::kUMin, Atomic::kUMax, Atomic::kMov, Atomic::kCmpWr,
                                            Atomic::kAnd, Atomic::kOr, Atomic::kXor, Atomic::kIMin, Atomic::kIMax, Atomic::kPreDec, Atomic::kPreDec, Atomic::kPreDec};
        const Atomic op = kOps[ctrl & 15];
        if (!atom && !wrt && type != 6) error = "unexpected data port type";
        if (atom ? n != 8 || cx != (op == Atomic::kCmpWr) : in.group || ctrl != 1 + wr) error = "data port SIMD mode";
        if (mlen != 1 + wr * (cx ? 3 : atom || wrt ? 2 : 1) || rlen != (wrt ? 0 : wr)) error = "data port message length";
        if (!error.empty()) return;
        uint32_t a[16], d[2][16] = {}, out[16] = {};
        for (uint32_t l = 0; l < n; ++l) {
            a[l] = reg(src + 1, l);
            for (uint32_t k = 0; k < 2 && 1 + wr * (2 + k) <= mlen; ++k) d[k][l] = reg(src + 1 + wr * (1 + k), l);
        }
        const uint32_t first = rot++;
        for (uint32_t k = 0; k < n; ++k) {
            const uint32_t l = (first + k) % n;
            if (!(lanes >> l & 1)) continue;
            const uint64_t at = uint64_t(a[l]) * 4;
            if (a[l] > 0x3fffffffu) error = "data port offset";
            const bool ok = at + 4 <= b.size;
            uint32_t v = 0;
            if (ok) std::memcpy(&v, b.p + at, 4);
            out[l] = v;
            if (atom) v = cx ? (v == d[1][l] ? d[0][l] : v) : atomic(uint32_t(op), v, d[0][l], 0); // the value to compare with comes last
            if (wrt) v = d[0][l];
            if (ok && (atom || wrt)) std::memcpy(b.p + at, &v, 4);
        }
        (atom ? cs->atomics : wrt ? cs->writes : cs->reads) += 1;
        if (atom || wrt) unfenced = true, fence_regs.clear();
        for (uint32_t l = 0; rlen && l < n; ++l)
            if (lanes >> l & 1) set(in.dst.nr, l, out[l]);
    }
    // Byte scattered messages of Gfx7.5 on the binding table: bounds count dwords, reads leave the bytes above alone (PRM)
    void port_bytes(const Inst& in, uint32_t lanes, uint32_t src) {
        const uint32_t bti = in.desc & 0xff, bytes = 1u << (in.desc >> 10 & 3), n = in.exec, wr = n / 8;
        const bool wrt = (in.desc >> 14 & 0x1f) == 12;
        if (!legacy() || gfx6 || in.desc >> 19 & 1 || bytes > 4 || (in.desc >> 8 & 1) != (n == 16) || in.desc >> 9 & 1 || in.desc >> 12 & 3 || in.eot || in.group ||
            in.mlen() != wr * (1 + wrt) || in.rlen() != (wrt ? 0 : wr) || bti - kBtBuf >= 64)
            error = "unexpected byte message";
        if (!error.empty()) return;
        const Compute::Buf b = cs->raw[bti - kBtBuf];
        uint32_t a[16], d[16] = {};
        for (uint32_t l = 0; l < n; ++l) a[l] = reg(src, l), d[l] = wrt ? reg(src + wr, l) : reg(in.dst.nr, l);
        const uint32_t first = rot++;
        for (uint32_t k = 0; k < n; ++k) {
            const uint32_t l = (first + k) % n;
            if (!(lanes >> l & 1)) continue;
            const bool ok = ((uint64_t(a[l]) + bytes - 1) | 3) < b.size;
            if (wrt && ok) std::memcpy(b.p + a[l], &d[l], bytes);
            if (wrt) continue;
            uint32_t v = 0;
            if (ok) std::memcpy(&v, b.p + a[l], bytes);
            std::memcpy(&d[l], &v, bytes), set(in.dst.nr, l, d[l]);
        }
        (wrt ? cs->writes : cs->reads) += 1;
        if (wrt) unfenced = true, fence_regs.clear();
    }
    void gs_urb6(const Inst& in, uint32_t lanes, uint32_t src) {
        const uint32_t op = in.desc & 15, off = in.desc >> 4 & 0x3f, mlen = in.mlen(), rlen = in.rlen();
        const bool alloc = in.desc >> 13 & 1, used = in.desc >> 14 & 1, complete = in.desc >> 15 & 1;
        if (!(in.desc >> 19 & 1) || in.exec != 8 || in.desc >> 10 & 7 || in.desc >> 16 & 7 || !lanes) error = "unexpected URB message";
        for (uint32_t k = 0; k < 8; ++k)
            if (k > 2 && reg(src, k) != reg(0, k)) error = "URB header";
        if (rlen != alloc) error = "URB response";
        auto next = [&] {
            verts6.push_back({});
            for (uint32_t k = 0; k < 8; ++k) set(in.dst.nr, k, 0xbad00000u + k);
            set(in.dst.nr, 0, 0x700 + uint32_t(verts6.size()) - 1);
        };
        if (op == 1) {
            if (!alloc || used || complete || off || mlen != 1 || in.eot || sync6++) error = "FF_SYNC";
            sync_sizes = reg(src, 0), sync_prims = reg(src, 1), next(), set(in.dst.nr, 1, svbi6);
            return;
        }
        if (op || verts6.empty() || reg(src, 0) != 0x700 + uint32_t(verts6.size()) - 1) {
            error = "URB handle";
            return;
        }
        Vertex6& v = verts6.back();
        if (in.eot) {
            if (alloc || used || !complete || off || mlen != 1 || lanes != dispatch) error = "GS thread end";
            if (reg(src, 2) & 0xffff || uncommitted || commit_reg >= 0) error = "GS thread end before its stream output is written";
            for (const bool b : v.set)
                if (b) error = "unfinished vertex";
            streamed6 = reg(src, 2) >> 16;
            return;
        }
        if (!used || alloc != complete || mlen < 2 || mlen > 15 || in.nomask) error = "URB write";
        if (v.set[4] && reg(src, 2) != v.flags) error = "vertex flags";
        v.flags = reg(src, 2);
        for (uint32_t r = 0; r + 1 < mlen; ++r)
            for (uint32_t c = 0; c < 8; ++c) {
                const uint32_t dw = (off + r) * 8 + c;
                if (dw >= v.data.size()) { error = "VUE slot"; return; }
                if (v.set[dw]) { error = "VUE slot written twice"; return; }
                v.data[dw] = reg(src + 1 + r, c), v.set[dw] = true;
            }
        if (complete) v.done = true, next();
    }
    void svb6(const Inst& in, uint32_t lanes, uint32_t src) {
        const bool commit = in.desc >> 17 & 1;
        if (!lanes || in.mlen() != 1 || in.rlen() != uint32_t(commit) || in.desc >> 8 & 0x1f || !(in.desc >> 19 & 1)) error = "stream output message";
        Stream6 s{in.desc & 0xff, reg(src, 5), {}};
        for (uint32_t c = 0; c < 4; ++c) s.data[c] = reg(src, c);
        stream6.push_back(s);
        uncommitted = !commit;
        if (commit) commit_reg = in.dst.nr;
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
        // Gfx7.0: untyped messages are types 5, 13, 6 in data cache 0 (IVB PRM vol. 4 part 1 p.229)
        const bool typed = !ivb && (type == 5 || type == 13 || type == 6);
        const bool atom = type == 6 || (!ivb && type == 2), wrt = type == 13 || (!ivb && type == 9);
        if (in.desc >> 19 & 1 || (ivb ? type != 5 && type != 13 && type != 6 : !typed && !atom && type != 1 && type != 9)) error = "unexpected data port message";
        const uint32_t ch = uint32_t(__builtin_popcount(~ctl & 0xf)), op = ctl & 0xf;
        const bool cx = op == uint32_t(Atomic::kCmpWr), ret = ctl >> 5 & 1;
        if (!atom && (!ch || (~ctl & 0xf) != (1u << ch) - 1)) error = "channel mask";
        if (typed ? n != 8 || (atom ? (ctl >> 4 & 1) != in.group / 8 : (ctl >> 4) != 1u + in.group / 8)
                  : in.group || (atom ? (ctl >> 4 & 1) != (n == 8) : (ctl >> 4) != (n == 16 ? 1u : 2u)))
            error = "data port SIMD mode";
        if (in.mlen() != wr * (1 + (atom ? cx ? 2 : 1 : wrt ? ch : 0)) || in.rlen() != wr * (atom ? ret ? 1 : 0 : wrt ? 0 : ch)) error = "data port message length";
        if (!error.empty()) return;
        uint32_t a[16], d[4][16] = {}, out[4][16] = {};
        for (uint32_t l = 0; l < n; ++l) {
            a[l] = reg(src, l);
            for (uint32_t c = 0; c < 4 && wr * (2 + c) <= in.mlen(); ++c) d[c][l] = reg(src + wr * (1 + c), l);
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
            const bool hsw = gfx7 && !gfx6; // no bounds check; on Gfx7.5 the start of the part comes from the thread
            if (hsw && !ivb && bti == kBtiSlm && !has_slm_index) error = "shared memory without its index";
            if (hsw && bti == kBtiSlm && uint64_t(a[l]) + 4 * (atom ? 1 : ch) > cs->slm_bytes) error = "shared memory of another workgroup";
            if (!error.empty()) return;
            const Compute::Buf b = bti == kBtiSlm ? hsw ? Compute::Buf{cs->slm.data() + (ivb ? 0 : slm_index * 4096), cs->slm_bytes} : Compute::Buf{cs->slm.data(), cs->slm.size()} : bti - kBtBuf < 64 ? cs->raw[bti - kBtBuf] : Compute::Buf{};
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
        if (legacy() && (atom || wrt)) unfenced = true, fence_regs.clear(); // PRM: shared memory can do without for write, barrier, read only
        for (uint32_t c = 0; c < in.rlen() / wr; ++c)
            for (uint32_t l = 0; l < n; ++l)
                if (lanes >> l & 1) set(in.dst.nr + c * wr, l, out[c][l]);
    }
    // Untyped reads of four channels from constant buffers, message type 1 (Gfx7.5) or 5 (Gfx7.0)
    void cbuf_read(const Inst& in, uint32_t lanes, uint32_t src, uint32_t type) {
        const uint32_t n = in.exec, wr = n / 8;
        if ((in.desc >> 14 & 0x1f) != type || (in.desc >> 8 & 0x3f) != (n == 16 ? 0x10u : 0x20u) || in.desc >> 19 & 1 || in.rlen() != 4 * wr || in.mlen() != wr)
            error = "unexpected untyped read";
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
    }
    uint32_t rot = 0;
    bool send(const Inst& in, uint32_t exec) {
        if (in.desc_reg) {
            Inst d = in;
            d.desc = a0, d.desc_reg = false;
            if (d.mlen() != in.mlen() || d.rlen() != in.rlen() || in.eot) error = "descriptor in a0";
            return send(d, exec);
        }
        const uint32_t mlen = in.mlen(), rlen = in.rlen(), n = in.exec, wr = n / 8;
        // bit l: lane l of the message, which is thread lane group + l
        const uint32_t lanes = ((in.nomask ? 0xffffu : exec) >> in.group) & pred_mask(in, n) & ((1u << n) - 1);
        const uint32_t src = in.src[0].nr + (gfx6 ? kMrf : 0);
        if (gfx6 && (in.src[0].file != File::kMrf || !in.src[0].nr || in.src[0].nr + mlen > 24)) error = "payload outside the message registers";
        if (gfx6 && (in.ex_mlen() || (rlen && in.dst.file != File::kGrf))) error = "message form";
        if (!error.empty()) return true;
        if (!gfx6 && in.eot && src < 112) error = "EOT payload below g112";
        if (n != 8 && n != 16 && !(cs && n == 1 && in.nomask)) error = "message width";
        if (legacy() && !gfx6 && (in.sfid == kSfidDataCache || in.sfid == kSfidDataCache1)) {
            const uint32_t bti = in.desc & 0xff;
            if (bti == 255) ++Scratch::counts().stateless;
            if (bti == 255 && scratch && scratch->bti) return error = "stateless message", true; // may take its base from entry 255
            if (scratch && scratch->bti && bti == scratch->bti) return scratch_surface(in, lanes, src), !error.empty();
        }
        switch (in.sfid) {
        case kSfidUrb: {
            if (gfx6 && gs) {
                gs_urb6(in, lanes, src);
                break;
            }
            if (hull || (!ds_patch.empty() && (in.desc & 7) > 1)) {
                urb_patch(in, lanes, src);
                break;
            }
            if (gfx7) {
                urb_vec4(in, lanes, src);
                break;
            }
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
            if (ivb && (in.desc >> 14 & 0xf) != 12) {
                error = "render cache message other than RT write on Gfx7.0"; // images are raw buffers
                break;
            }
            if (gfx6 && gs && (in.desc >> 13 & 0xf) == 13) {
                svb6(in, lanes, src);
                break;
            }
            if (gfx6 && cs && (in.desc & 0xff) != 255) {
                port6(in, lanes, src);
                break;
            }
            if (gfx6 && (in.desc >> 13 & 0xf) != 12) {
                scratch6(in, lanes, src);
                break;
            }
            const uint32_t rtn = in.desc & 0xff, hdr = in.desc >> 19 & 1 ? 2 : 0;
            if (legacy()) {
                // Gfx11: index and source 0 alpha in the extended descriptor, from a0 for bits 15:12 (ICL vol 2d)
                const uint32_t ex = in.ex_desc_reg ? a0d[in.ex_desc_sub / 4 % 8] : in.ex_desc;
                const bool exd = gen() >= 110;
                if (exd && in.ex_desc_reg && ((ex & 0xf) != in.sfid || (ex >> 5 & 1) != in.eot || ex >> 6 & 0xf)) error = "RT extended descriptor in a0";
                if (!exd && ex) error = "RT extended descriptor before Gfx11";
                const bool a0 = exd ? ex >> 15 & 1 : hdr && reg(src, 0) >> 11 & 1;
                const uint32_t len = mlen - hdr - a0 * wr - omask, data = src + hdr + a0 * wr + omask;
                if (gfx6 && omask && n != 16) error = "sample masks need SIMD16"; // PRM volume 4 part 1, 3.9.9.2.1
                if (gfx6 && hdr && (reg(src, 0) & ~0x800u) != reg(0, 0)) error = "RT header without the thread's sample pair";
                const bool dual = (in.desc >> 8 & 7) == 2;
                if ((!gfx6 && (in.desc >> 14 & 0xf) != 12) || (!dual && (in.desc >> 8 & 0x7) != (n == 16 ? 0 : 4))) error = "unexpected RT write";
                if (gfx6 && (in.pred || in.desc >> 17 & 3 || (rt_kills && !hdr) || (dual ? !hdr || n != 8 || rtn : n == 16 && len != 8 && !omask))) error = "RT write on Gfx6";
                const uint32_t live = gfx6 && hdr ? reg(src, 15) >> in.group : ~0u;
                if (dual && n != 8) error = "dual source writes are SIMD8";
                if (dual ? len != 8 && len != 9 : len != 4 * wr && len != 5 * wr) error = "RT write length";
                if (rtn > 7 || (exd ? (ex >> 12 & 7) != rtn || hdr : hdr ? reg(src, 2) != rtn : rtn) || in.ex_mlen()) error = "RT index";
                if (hdr && rt_kills && (reg(src, 15) & 0xffff) != flag[gfx6 ? 1 : 2]) error = "RT pixel mask";
                if (hdr && (reg(src, 8 + 2) != reg(1, 2) || reg(src, 1) != reg(0, 1))) error = "RT header";
                if (!a0 != !(rt_alpha && rtn)) error = "source 0 alpha";
                for (uint32_t l = 0; l < n && error.empty(); ++l) {
                    if (!(lanes & live) >> l & 1) continue;
                    for (uint32_t c = 0; c < 4; ++c) rt[rtn][in.group + l][c] = reg(data + c * wr, l);
                    for (uint32_t c = 0; dual && c < 4; ++c) rt_src1[l][c] = reg(data + 4 + c, l);
                    if (len > 4 * wr) rt[rtn][in.group + l][4] = reg(data + (dual ? 8 : 4) * wr, l); // depth follows the colours
                    if (a0) rt0_alpha[rtn][l] = reg(src + hdr, l);
                    if (omask) rt[rtn][in.group + l][5] = reg(data - 1, l / 2) >> (l % 2 * 16) & 0xffff;
                }
                rt_lanes[rtn] |= (lanes & live) << in.group;
                break;
            }
            if ((in.desc >> 14 & 0xf) != 12 || (in.desc >> 8 & 0x7) != (n == 16 ? 0 : 4)) error = "unexpected RT write";
            if (mlen != 4 * wr && mlen != 5 * wr) error = "RT write length";
            if ((in.ex_desc >> 12 & 0xff) != rtn) error = "RT index mismatch in ex_desc";
            if (in.ex_desc >> 20 & 1) break; // null render target
            for (uint32_t l = 0; l < n; ++l) {
                if (!(lanes >> l & 1)) continue;
                for (uint32_t c = 0; c < mlen / wr; ++c) rt[rtn][in.group + l][c] = reg(src + c * wr, l);
            }
            rt_lanes[rtn] |= lanes << in.group;
            break;
        }
        case kSfidPixelInterp: {
            const uint32_t mode = in.desc >> 12 & 3, data = in.desc & 0xff;
            if (gfx6 || !bary || (mode != 0 && mode != 3) || (mode == 3 && data) || (in.desc >> 16 & 1) != (n == 16) || in.desc >> 19 & 1 ||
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
            t.bti = in.desc & 0xff, t.sampler = in.desc >> 8 & 0xf, t.type = in.desc >> 12 & (gfx6 ? 0xf : 0x1f), t.n = (mlen - hdr) / wr;
            if (hdr) {
                const uint32_t at = reg(src, 3) - (reg(0, 3) & ~31u);
                t.dw2 = reg(src, 2);
                if (!gfx6 && (reg(src, 0) || (at & 0xff))) error = "bad sampler header";
                for (uint32_t k = 0; gfx6 && k < 8; ++k)
                    if (k != 2 && reg(src, k) != reg(0, k)) error = "bad sampler header";
                t.sampler += at / 16;
            }
            t.lanes = lanes, t.simd = n;
            if ((in.desc >> (gfx6 ? 16 : 17) & 3) != wr) error = "unexpected sampler SIMD mode";
            if ((mlen - hdr) % wr || mlen > 11 || rlen % wr) error = "sampler message length";
            if (n == 16 && (t.type == 4 || t.type == 20)) error = "SIMD16 gradients";
            for (uint32_t k = 0; k < t.n && k < 11; ++k)
                for (uint32_t l = 0; l < n; ++l) t.param[k][l] = reg(src + hdr + k * wr, l);
            uint32_t o[4][16] = {};
            const uint32_t b = t.bti - kBtCbuf;
            if (gfx6 && t.type == 7 && t.bti >= kBtCbuf && b < 32 && buf[b].size()) { // texels of 16 bytes
                if (t.n != 1 || hdr) error = "constant fetch";
                for (uint32_t l = 0; l < n; ++l)
                    for (uint32_t c = 0; c < 4; ++c)
                        if ((uint64_t(t.param[0][l]) + 1) * 16 <= buf[b].size()) std::memcpy(&o[c][l], buf[b].data() + t.param[0][l] * 16ull + 4 * c, 4);
            } else if (tex) tex(t, o);
            for (uint32_t c = 0; c < rlen / wr && c < 4; ++c)
                for (uint32_t l = 0; l < n; ++l)
                    if (lanes >> l & 1) set(in.dst.nr + c * wr, l, o[c][l]);
            break;
        }
        case kSfidDataCache1: {
            if (ivb) {
                error = "data cache 1 on Gfx7.0";
                break;
            }
            if (cs && (in.desc & 0xff) >= kBtBuf) {
                data_port(in, lanes, src);
                break;
            }
            cbuf_read(in, lanes, src, 1);
            break;
        }
        case kSfidDataCache: {
            const uint32_t type = in.desc >> 14 & 0x1f;
            if (ivb && (type == 5 || type == 13 || type == 6)) {
                if (cs && ((in.desc & 0xff) >= kBtBuf || (in.desc & 0xff) == kBtiSlm)) data_port(in, lanes, src);
                else cbuf_read(in, lanes, src, 5);
                break;
            }
            if (type == 7) {
                const uint32_t bti = in.desc & 0xff;
                if (!cs || !in.nomask || !(in.desc >> 19 & 1) || (in.desc >> 8 & 0x3f) != 0x20 || mlen != 1 || rlen != 1 || (bti && bti != kBtiSlm) ||
                    src || (pc == 0 && gen() < 80 && !ivb) || in.eot) // Gfx7.5 sets its SLM index first
                    error = "unexpected fence";
                ++fences[bti != 0];
                for (uint32_t l = 0; l < 8; ++l) set(in.dst.nr, l, 0xfe0ce000u);
                if (legacy()) fence_regs.push_back(in.dst.nr);
                break;
            }
            if (cs && (type == 4 || type == 12) && (in.desc & 0xff) != (gen() < 80 ? 255u : 253u)) {
                port_bytes(in, lanes, src);
                break;
            }
            if (reg(src, 5) & 0x3ff || reg(src, 3) & ~15u || reg(src, 0) || reg(src, 7)) error = "bad scratch header";
            if (type == 0 || type == 8) { // OWORD block: whole registers read, enabled dwords written
                const uint32_t code = in.desc >> 8 & 7, g = code == 2 ? 1 : code == 3 ? 2 : 0;
                const bool join = !split() && type;
                const uint32_t data = join ? src + 1 : in.src[1].nr;
                if ((in.desc & 0xff) != (gen() < 80 ? 255 : 253) || !(in.desc >> 19 & 1) || !g || mlen != (join ? 1 + g : 1) || in.ex_mlen() != (type && !join ? g : 0) ||
                    rlen != (type ? 0 : g) || g * 8 != n)
                    error = "unexpected OWORD block message";
                const uint64_t off = uint64_t(reg(src, 2)) * 16;
                if (!error.empty()) break;
                for (uint32_t l = 0; l < n; ++l) {
                    if (!type) {
                        set(in.dst.nr, l, scratch_rd(src, off + 4 * l, exec >> l & 1, true)), undef[in.dst.nr * 8 + l] = rd_undef;
                    } else if (lanes >> l & 1) {
                        scratch_wr(src, off + 4 * l, reg(data, l));
                    }
                }
                break;
            }
            const bool wrt = type == 12;
            if ((in.desc & 0xff) != (gen() < 80 ? 255 : 253) || (in.desc >> 8 & 0x3f) != (n == 16 ? 9 : 8) || !(in.desc >> 19 & 1) ||
                (!wrt && type != 4) || mlen != 1 + (wrt ? 2 : 1) * wr || rlen != (wrt ? 0 : wr))
                error = "unexpected scattered message";
            uint32_t off[16];
            for (uint32_t l = 0; l < n; ++l) off[l] = reg(src + 1, l);
            for (uint32_t l = 0; l < n; ++l) {
                if (!(lanes >> l & 1)) continue;
                if (wrt) scratch_wr(src, off[l], reg(src + 1 + wr, l));
                else set(in.dst.nr, l, scratch_rd(src, off[l], true, false));
                if (!error.empty()) break;
            }
            break;
        }
        case kSfidGateway: {
            if (gfx6) {
                const uint32_t to = reg(src, 2);
                barrier_reg = to >> 16 & 0xff;
                bool ok = cs && in.nomask && n == 8 && (in.desc & 0xfffff) == (1u << 15 | 4) && mlen == 1 && !rlen && !in.eot && !at_barrier;
                for (uint32_t l = 0; l < 8; ++l) ok &= l == 2 || !reg(src, l);
                ok &= (to & 0xff00ffffu) == (reg(0, 2) & 0xf000000u) && barrier_reg && barrier_reg < 128 && !(barrier_reg & 1);
                if (!ok) error = "unexpected gateway message";
                if (unfenced) error = "barrier before accesses are done";
                at_barrier = true;
                break;
            }
            bool ok = cs && in.nomask && (in.desc & 0x1ffff) == 4 && mlen == 1 && !rlen && !(in.desc >> 19 & 1) && !in.eot && !at_barrier;
            for (uint32_t l = 0; l < 8; ++l) ok &= reg(src, l) == (l != 2 ? 0 : hull ? (reg(0, 2) & 0x1e000) << 11 | 1u << 15 | hull->instances << 9 : reg(0, 2) & barrier_id_mask());
            if (hull && unfenced) error = "barrier before the outputs are written";
            if (legacy() && !hull && unfenced) error = "barrier before accesses are done";
            if (!ok) error = "unexpected gateway message";
            at_barrier = true;
            break;
        }
        case kSfidThreadSpawner: {
            bool ok = cs && in.nomask && (in.desc & 0xfffff) == (gen() < 110 ? 1u << 4 : 0) && mlen == 1 && !rlen && in.eot;
            if (gfx6 && unfenced) error = "thread end before accesses are done";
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
