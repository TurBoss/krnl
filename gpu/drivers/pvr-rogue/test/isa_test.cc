// Host test of the Rogue USC code generation: random IR programs with integer, comparison and float ops, branches,
// loops, discard and storage buffer access, compiled by usc.cc, run on the USC model (rogue_model.h, decoding after
// the Mesa ISA description) against the IR interpreter. isa_test [programs per stage] [-v]
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/pvr-rogue/usc.h"
#include "drivers/pvr-rogue/test/rogue_model.h"
#include "core/shader/interp.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
void* realloc(void* p, size_t n) { return std::realloc(p, n); }
} // namespace usr

namespace {

namespace S = gpu::shader;
namespace ip = gpu::shader::interp;
namespace usc = pvr::rogue::usc;
using rogue_model::f32;
using rogue_model::u32;

std::mt19937 g_rng(20261224u);
bool g_verbose = false;
uint32_t g_budget = 0; // IR ops per random program, 0 random
uint32_t g_large = 0;  // programs of at least this many IR ops, blocks repeated
bool g_flow = true;
int g_only = -1; // program to dump

void dump(const S::Module& m, const rogue_model::Quad& q) {
    std::vector<char> b(1u << 20);
    S::dump(m, b.data(), b.size());
    std::printf("%s\n", b.data());
    for (const std::string& t : q.trace) std::printf("%s ", t.c_str());
    std::printf("\n");
}
uint32_t rnd(uint32_t n) { return n ? static_cast<uint32_t>(g_rng() % n) : 0u; }

struct Stats {
    uint32_t programs = 0, declined = 0, failed = 0, model_errors = 0, taken = 0, killed = 0, above4k = 0, max_bytes = 0;
    uint64_t groups = 0;
};

// Random structured program. Integer temps hold any bits, float temps integers in [-2048, 2048] so that every result
// is exact and fused or separate multiply-add agree.
struct Gen {
    S::Module& m;
    S::Stage stage;
    bool conv, mods; // stage compiles conversions, float source modifiers
    static constexpr uint32_t kInts = 4, kFloats = 2, kDepth = 3;
    uint32_t ti[kInts], tf[kFloats], cnt[kDepth], bnd[kDepth], cond;
    uint32_t ops = 0, budget = 0, loop_depth = 0, lane_off = 0; // compute: 16 + 64 instance number
    bool killed = false;

    Gen(S::Module& mod, S::Stage s) : m(mod), stage(s) {
        conv = mods = s == S::Stage::kFragment;
        mods |= s == S::Stage::kVertex;
        for (uint32_t& t : ti) t = m.temp();
        for (uint32_t& t : tf) t = m.temp();
        for (uint32_t d = 0; d < kDepth; ++d) cnt[d] = m.temp(), bnd[d] = m.temp();
        cond = m.temp();
    }

    uint8_t mask() { return static_cast<uint8_t>(rnd(2u) ? 1u << rnd(4u) : 1u + rnd(15u)); }
    uint8_t swz() { return static_cast<uint8_t>(rnd(256u)); }
    uint32_t bits() {
        switch (rnd(7u)) {
        case 0: return rnd(32u);
        case 1: return 0xffffffffu;
        case 2: return 0x3f800000u;
        case 3: return 0u - rnd(64u);
        case 4: return 1u << rnd(32u);
        default: return static_cast<uint32_t>(g_rng());
        }
    }
    S::Src isrc_() {
        if (rnd(4u) == 0u) return S::msrc(m.imm_u(bits(), bits(), bits(), bits()));
        return S::rsrc(ti[rnd(kInts)], swz());
    }
    float fval() { return static_cast<float>(static_cast<int32_t>(rnd(64u)) - 32); }
    S::Src fsrc() {
        if (rnd(4u) == 0u) return S::msrc(m.imm_f(fval(), fval(), fval(), fval()));
        S::Src s = S::rsrc(tf[rnd(kFloats)], swz());
        if (mods && rnd(4u) == 0u) s = rnd(2u) ? S::neg(s) : S::abs(s);
        return s;
    }
    void clamp(uint32_t t, uint8_t mk) {
        m.emit(S::Op::kMax, S::rdst(t, mk), S::rsrc(t), S::msrc(m.imm_f(-2048.0f, -2048.0f, -2048.0f, -2048.0f)));
        m.emit(S::Op::kMin, S::rdst(t, mk), S::rsrc(t), S::msrc(m.imm_f(2048.0f, 2048.0f, 2048.0f, 2048.0f)));
    }

    void simple() {
        ++ops;
        static constexpr S::Op kInt[] = {S::Op::kIAdd, S::Op::kISub, S::Op::kIMul, S::Op::kINeg, S::Op::kIAbs,
                                         S::Op::kIMin, S::Op::kIMax, S::Op::kUMin, S::Op::kUMax, S::Op::kAnd,
                                         S::Op::kOr,   S::Op::kXor,  S::Op::kNot,  S::Op::kShl,  S::Op::kIShr,
                                         S::Op::kUShr, S::Op::kILt,  S::Op::kIGe,  S::Op::kIEq,  S::Op::kINe,
                                         S::Op::kULt,  S::Op::kUGe,  S::Op::kSel,  S::Op::kMov};
        static constexpr S::Op kFlt[] = {S::Op::kAdd, S::Op::kMul, S::Op::kMad, S::Op::kMin, S::Op::kMax};
        static constexpr S::Op kCmp[] = {S::Op::kSlt, S::Op::kSle, S::Op::kSeq, S::Op::kSne, S::Op::kSge, S::Op::kSgt};
        const uint32_t r = rnd(100u);
        if (r < 55u) {
            const S::Op op = kInt[rnd(sizeof kInt / sizeof kInt[0])];
            const uint32_t n = S::op_info(op).srcs;
            m.emit(op, S::rdst(ti[rnd(kInts)], mask()), isrc_(), n > 1 ? isrc_() : S::Src{}, n > 2 ? isrc_() : S::Src{});
        } else if (r < 75u) {
            const S::Op op = kFlt[rnd(sizeof kFlt / sizeof kFlt[0])];
            const uint32_t t = tf[rnd(kFloats)];
            const uint8_t mk = mask();
            m.emit(op, S::rdst(t, mk), fsrc(), fsrc(), op == S::Op::kMad ? fsrc() : S::Src{});
            clamp(t, mk);
        } else if (r < 87u) {
            m.emit(kCmp[rnd(6u)], S::rdst(ti[rnd(kInts)], mask()), fsrc(), fsrc());
        } else if (conv && r < 95u) {
            const uint8_t mk = mask();
            switch (rnd(4u)) {
            case 0: m.emit(S::Op::kF2I, S::rdst(ti[rnd(kInts)], mk), fsrc()); break;
            case 1: m.emit(S::Op::kF2U, S::rdst(ti[rnd(kInts)], mk), fsrc()); break;
            default: {
                const uint32_t t = tf[rnd(kFloats)];
                m.emit(rnd(2u) ? S::Op::kI2F : S::Op::kU2F, S::rdst(t, mk), S::rsrc(ti[rnd(kInts)], swz()));
                clamp(t, mk);
            }
            }
        } else if (conv && r < 98u) {
            // Halves rounded back to integers
            const uint32_t t = tf[rnd(kFloats)];
            const uint8_t mk = mask();
            m.emit(S::Op::kMul, S::rdst(t, mk), fsrc(), S::msrc(m.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
            const uint32_t k = rnd(3u);
            m.emit(k == 0u ? S::Op::kFloor : k == 1u ? S::Op::kCeil : S::Op::kFract, S::rdst(t, mk), S::rsrc(t));
            if (k == 2u) m.emit(S::Op::kAdd, S::rdst(t, mk), S::rsrc(t), S::rsrc(t));
        } else if (stage == S::Stage::kFragment && !killed && loop_depth == 0u && depth == 0u) {
            // Derivatives where all four instances run
            const uint32_t t = tf[rnd(kFloats)];
            const uint8_t mk = mask();
            m.emit(rnd(2u) ? S::Op::kDdx : S::Op::kDdy, S::rdst(t, mk), S::rsrc(tf[rnd(kFloats)], swz()));
            clamp(t, mk);
        } else if (stage == S::Stage::kCompute) {
            memory();
        } else {
            m.emit(S::Op::kMov, S::rdst(ti[rnd(kInts)], mask()), isrc_());
        }
    }

    // Storage buffer unit 0: per instance dword addresses in [16, 272)
    S::Src address() {
        const uint32_t a = cond;
        m.emit(S::Op::kAnd, S::rdst(a, 1u), S::rsrc(ti[rnd(kInts)], swz()), S::msrc(m.imm_u(0xfcu, 0, 0, 0)));
        m.emit(S::Op::kIAdd, S::rdst(a, 1u), S::rsrc(a), S::msrc(m.imm_u(16u, 0, 0, 0)));
        return S::rsrc(a);
    }
    void memory() {
        const uint32_t r = rnd(3u);
        if (r == 0u) {
            m.emit(S::Op::kLdG, S::rdst(ti[rnd(kInts)], mask()), address()).unit = 0;
        } else if (r == 1u) {
            // Instances store to their own 64 bytes: no unordered writes to one word
            const uint32_t a = cond;
            m.emit(S::Op::kAnd, S::rdst(a, 1u), S::rsrc(ti[rnd(kInts)], swz()), S::msrc(m.imm_u(0x30u, 0, 0, 0)));
            m.emit(S::Op::kIAdd, S::rdst(a, 1u), S::rsrc(a), S::rsrc(lane_off));
            m.emit(S::Op::kStG, S::Dst{S::File::kNone, mask()}, S::rsrc(a), isrc_()).unit = 0;
        } else {
            const S::Src a = address();
            S::Inst& i = m.emit(S::Op::kAtomG, S::rdst(ti[rnd(kInts)], 1u), a, isrc_(), S::msrc(m.imm_u(0, 0, 0, 0)));
            i.unit = 0;
            i.atom = static_cast<S::AtomOp>(rnd(9u)); // all but compare and exchange
        }
    }

    void body() {
        if (g_large) budget = g_large + rnd(g_large);
        do block();
        while (g_large && ops < budget);
    }

    uint32_t depth = 0;
    void block() {
        const uint32_t n = 1u + rnd(6u);
        for (uint32_t i = 0; i < n && ops < budget; ++i) {
            const uint32_t r = rnd(100u);
            if (!g_flow && r < 25u) {
                simple();
            } else if (r < 12u && depth < kDepth) {
                ++depth;
                m.emit(S::Op::kIf, S::Dst{}, S::rsrc(ti[rnd(kInts)], swz()));
                block();
                if (rnd(2u)) {
                    m.emit(S::Op::kElse);
                    block();
                }
                m.emit(S::Op::kEndIf);
                --depth;
            } else if (r < 18u && depth < kDepth && loop_depth < 2u) {
                // Up to 1 + 3 iterations per instance: counter and bound reserved per level
                const uint32_t d = loop_depth;
                m.emit(S::Op::kMov, S::rdst(cnt[d], 1u), S::msrc(m.imm_u(0, 0, 0, 0)));
                m.emit(S::Op::kAnd, S::rdst(bnd[d], 1u), S::rsrc(ti[rnd(kInts)], swz()), S::msrc(m.imm_u(3u, 3u, 3u, 3u)));
                m.emit(S::Op::kLoop);
                m.emit(S::Op::kIGe, S::rdst(cond, 1u), S::rsrc(cnt[d]), S::rsrc(bnd[d]));
                m.emit(S::Op::kIf, S::Dst{}, S::rsrc(cond));
                m.emit(S::Op::kBreak);
                m.emit(S::Op::kEndIf);
                m.emit(S::Op::kIAdd, S::rdst(cnt[d], 1u), S::rsrc(cnt[d]), S::msrc(m.imm_u(1u, 1u, 1u, 1u)));
                ++depth, ++loop_depth;
                block();
                --depth, --loop_depth;
                m.emit(S::Op::kEndLoop);
            } else if (r < 22u && loop_depth) {
                m.emit(rnd(2u) ? S::Op::kBreak : S::Op::kCont);
            } else if (r < 25u && stage == S::Stage::kFragment) {
                killed = true;
                if (depth && rnd(4u) == 0u) m.emit(S::Op::kKill);
                else m.emit(S::Op::kKill, S::Dst{}, S::rsrc(ti[rnd(kInts)], swz()));
            } else {
                simple();
            }
        }
    }
};

struct Owned {
    ip::Program* p;
    ~Owned() {
        if (p) ip::destroy(p);
    }
};

// Interpreter side storage buffer accesses, instances in order like the model
struct IrMem {
    std::vector<uint32_t>* buf;
};
uint32_t atom(S::AtomOp op, uint32_t a, uint32_t b) {
    const int32_t sa = static_cast<int32_t>(a), sb = static_cast<int32_t>(b);
    switch (op) {
    case S::AtomOp::kAdd: return a + b;
    case S::AtomOp::kIMin: return static_cast<uint32_t>(sa < sb ? sa : sb);
    case S::AtomOp::kIMax: return static_cast<uint32_t>(sa > sb ? sa : sb);
    case S::AtomOp::kUMin: return a < b ? a : b;
    case S::AtomOp::kUMax: return a > b ? a : b;
    case S::AtomOp::kAnd: return a & b;
    case S::AtomOp::kOr: return a | b;
    case S::AtomOp::kXor: return a ^ b;
    default: return b;
    }
}
void ir_mem(void* user, const ip::MemReq& q) {
    std::vector<uint32_t>& b = *static_cast<IrMem*>(user)->buf;
    for (uint32_t l = 0; l < ip::kLanes; ++l) {
        if (!(q.lanes >> l & 1u)) continue;
        const uint32_t a = q.src[0]->v[0][l] / 4u;
        for (uint32_t c = 0; c < 4u; ++c) {
            if (q.op == S::Op::kAtomG && c) break;
            if (q.op != S::Op::kAtomG && !(q.mask >> c & 1u)) continue;
            if (a + c >= b.size()) std::abort();
            if (q.op == S::Op::kLdG) q.dst->v[c][l] = b[a + c];
            else if (q.op == S::Op::kStG) b[a + c] = q.src[1]->v[c][l];
            else {
                const uint32_t old = b[a];
                b[a] = atom(q.atom, old, q.src[1]->v[0][l]);
                q.dst->v[0][l] = old;
            }
        }
    }
}

void model_stats(Stats& st, const rogue_model::Quad& q) {
    st.groups += q.groups;
    for (const std::string& s : q.trace)
        if (s == "br taken") {
            ++st.taken;
            break;
        }
}

const S::Module* g_mod = nullptr;
const rogue_model::Quad* g_quad = nullptr;

void code_stats(Stats& st, uint32_t bytes) {
    st.above4k += bytes > 4096u;
    st.max_bytes = std::max(st.max_bytes, bytes);
}

bool report(Stats& st, const char* stage, uint32_t n, const char* what) {
    ++st.failed;
    if (g_only == static_cast<int>(n) && g_mod && g_quad) dump(*g_mod, *g_quad);
    if (g_verbose || st.failed <= 5u) std::printf("FAIL %s program %u: %s\n", stage, n, what);
    return false;
}

// Fragment: four inputs iterated per pixel, the folded integer temps leave byte by byte through four colour targets
bool run_fragment(Stats& st, uint32_t n) {
    g_mod = nullptr;
    S::Module m;
    m.stage = S::Stage::kFragment;
    uint32_t in[2], out[4];
    for (uint32_t i = 0; i < 2u; ++i) in[i] = m.input(S::Sem::kGeneric, static_cast<uint8_t>(i));
    for (uint32_t k = 0; k < 4u; ++k) out[k] = m.output(S::Sem::kColor, static_cast<uint8_t>(k));
    Gen g(m, S::Stage::kFragment);
    g.budget = g_budget ? g_budget : rnd(12u);
    for (uint32_t i = 0; i < Gen::kInts; ++i) m.emit(S::Op::kF2I, S::rdst(g.ti[i]), S::isrc(in[i & 1u], g.swz()));
    for (uint32_t i = 0; i < Gen::kFloats; ++i) m.emit(S::Op::kMov, S::rdst(g.tf[i]), S::isrc(in[i & 1u], g.swz()));
    for (uint32_t d = 0; d < Gen::kDepth; ++d) {
        m.emit(S::Op::kMov, S::rdst(g.cnt[d]), S::msrc(m.imm_u(0, 0, 0, 0)));
        m.emit(S::Op::kMov, S::rdst(g.bnd[d]), S::msrc(m.imm_u(0, 0, 0, 0)));
    }
    m.emit(S::Op::kMov, S::rdst(g.cond), S::msrc(m.imm_u(0, 0, 0, 0)));
    g.body();
    const uint32_t acc = g.cond;
    m.emit(S::Op::kF2I, S::rdst(acc), S::rsrc(g.tf[0]));
    for (uint32_t i = 1; i < Gen::kFloats; ++i) {
        const uint32_t t = g.cnt[0];
        m.emit(S::Op::kF2I, S::rdst(t), S::rsrc(g.tf[i]));
        m.emit(S::Op::kShl, S::rdst(t), S::rsrc(t), S::msrc(m.imm_u(11u * i, 11u * i, 11u * i, 11u * i)));
        m.emit(S::Op::kXor, S::rdst(acc), S::rsrc(acc), S::rsrc(t));
    }
    for (uint32_t i = 0; i < Gen::kInts; ++i) m.emit(S::Op::kXor, S::rdst(acc), S::rsrc(acc), S::rsrc(g.ti[i], g.swz()));
    const float inv = 1.0f / 255.0f;
    for (uint32_t k = 0; k < 4u; ++k) {
        const uint32_t t = g.cnt[0];
        m.emit(S::Op::kUShr, S::rdst(t), S::rsrc(acc), S::msrc(m.imm_u(8u * k, 8u * k, 8u * k, 8u * k)));
        m.emit(S::Op::kAnd, S::rdst(t), S::rsrc(t), S::msrc(m.imm_u(255u, 255u, 255u, 255u)));
        m.emit(S::Op::kU2F, S::rdst(t), S::rsrc(t));
        m.emit(S::Op::kMul, S::odst(out[k]), S::rsrc(t), S::msrc(m.imm_f(inv, inv, inv, inv)));
    }
    const char* err = nullptr;
    if (m.failed() || !S::validate(m, &err)) return report(st, "fragment", n, err ? err : "IR");
    ++st.programs;
    usc::FragProgram p{};
    const bool compiled = usc::compile_fragment(m, p);
    code_stats(st, p.bytes());
    if (g_verbose) std::printf("fragment %u: %u IR instructions, %u bytes\n", n, static_cast<uint32_t>(m.code.size()), p.bytes());
    if (!compiled) {
        ++st.declined;
        if (g_verbose) std::printf("declined fragment %u: %s\n", n, p.why);
        return false;
    }
    // Inputs: A x + B y + C with small integers, exact on both sides
    rogue_model::Quad q{};
    const float px = static_cast<float>(4u + rnd(64u)), py = static_cast<float>(4u + rnd(64u));
    for (uint32_t l = 0; l < 4u; ++l) q.x[l] = px + static_cast<float>(l & 1u), q.y[l] = py + static_cast<float>(l >> 1);
    ip::Program* prog = ip::create(m);
    const Owned own{prog};
    ip::Machine mach;
    if (!prog || !mach.bind(prog)) return report(st, "fragment", n, "interpreter");
    for (uint32_t i = 0; i < 2u; ++i)
        for (uint32_t c = 0; c < 4u; ++c) {
            const float a = static_cast<float>(static_cast<int32_t>(rnd(9u)) - 4);
            const float b = static_cast<float>(static_cast<int32_t>(rnd(9u)) - 4);
            const float k = static_cast<float>(static_cast<int32_t>(rnd(200u)) - 100);
            const uint32_t ci = 16u * i + 4u * c;
            q.coeff[ci] = u32(a), q.coeff[ci + 1u] = u32(b), q.coeff[ci + 2u] = u32(k);
            for (uint32_t l = 0; l < 4u; ++l) mach.in(in[i])->v[c][l] = u32(a * q.x[l] + b * q.y[l] + k);
        }
    const uint32_t done = mach.run(ip::kAllLanes, true);
    rogue_model::Memory mem;
    rogue_model::Usc u(q, mem);
    g_mod = &m, g_quad = &q;
    const bool ran = u.run(p.code.data(), p.bytes());
    model_stats(st, q);
    if (!ran) {
        ++st.model_errors;
        return report(st, "fragment", n, ("model: " + u.error).c_str());
    }
    uint32_t kept = 0;
    for (uint32_t l = 0; l < 4u; ++l) kept |= (!q.feedback || q.fed[l] ? 1u : 0u) << l;
    if (kept != 0xfu) ++st.killed;
    if (kept != done) {
        char b[64];
        std::snprintf(b, sizeof b, "kept instances %x, interpreter %x", kept, done);
        return report(st, "fragment", n, b);
    }
    if (g_only == static_cast<int>(n))
        for (uint32_t l = 0; l < 4u; ++l) {
            std::printf("lane %u in", l);
            for (uint32_t i = 0; i < 8u; ++i) std::printf(" %g", f32(mach.in(in[i / 4u])->v[i % 4u][l]));
            std::printf(" | model");
            for (uint32_t k = 0; k < 4u; ++k) std::printf(" %08x", q.pixout[k][l]);
            std::printf("\n");
        }
    for (uint32_t l = 0; l < 4u; ++l) {
        if (!(done >> l & 1u)) continue;
        for (uint32_t k = 0; k < 4u; ++k)
            for (uint32_t c = 0; c < 4u; ++c) {
                const float f = std::fmin(std::fmax(f32(mach.out(out[k])->v[c][l]), 0.0f), 1.0f);
                const uint32_t want = static_cast<uint32_t>(std::nearbyint(f * 255.0f));
                const uint32_t got = (q.pixout[k][l] >> (8u * c)) & 255u;
                if (got != want) {
                    char b[96];
                    std::snprintf(b, sizeof b, "lane %u target %u comp %u: model %u, interpreter %u", l, k, c, got, want);
                    return report(st, "fragment", n, b);
                }
            }
    }
    return true;
}

// Vertex: inputs any bits, every temp leaves as an output
bool run_vertex(Stats& st, uint32_t n) {
    g_mod = nullptr;
    S::Module m;
    m.stage = S::Stage::kVertex;
    uint32_t in[2], out[Gen::kInts + Gen::kFloats];
    for (uint32_t i = 0; i < 2u; ++i) in[i] = m.input(S::Sem::kGeneric, static_cast<uint8_t>(i));
    out[0] = m.output(S::Sem::kPosition, 0);
    for (uint32_t k = 1; k < Gen::kInts + Gen::kFloats; ++k) out[k] = m.output(S::Sem::kGeneric, static_cast<uint8_t>(k));
    Gen g(m, S::Stage::kVertex);
    g.budget = g_budget ? g_budget : rnd(16u);
    for (uint32_t i = 0; i < Gen::kInts; ++i) m.emit(S::Op::kMov, S::rdst(g.ti[i]), S::isrc(in[i & 1u], g.swz()));
    for (uint32_t i = 0; i < Gen::kFloats; ++i) m.emit(S::Op::kMov, S::rdst(g.tf[i]), S::msrc(m.imm_f(g.fval(), g.fval(), g.fval(), g.fval())));
    for (uint32_t d = 0; d < Gen::kDepth; ++d) {
        m.emit(S::Op::kMov, S::rdst(g.cnt[d]), S::msrc(m.imm_u(0, 0, 0, 0)));
        m.emit(S::Op::kMov, S::rdst(g.bnd[d]), S::msrc(m.imm_u(0, 0, 0, 0)));
    }
    m.emit(S::Op::kMov, S::rdst(g.cond), S::msrc(m.imm_u(0, 0, 0, 0)));
    g.body();
    for (uint32_t k = 0; k < Gen::kInts + Gen::kFloats; ++k)
        m.emit(S::Op::kMov, S::odst(out[k]), S::rsrc(k < Gen::kInts ? g.ti[k] : g.tf[k - Gen::kInts]));
    const char* err = nullptr;
    if (m.failed() || !S::validate(m, &err)) return report(st, "vertex", n, err ? err : "IR");
    ++st.programs;
    usc::VertProgram p{};
    if (!usc::compile_vertex(m, p)) {
        ++st.declined;
        if (g_verbose) std::printf("declined vertex %u: %s\n", n, p.why);
        return false;
    }
    rogue_model::Quad q{};
    ip::Program* prog = ip::create(m);
    const Owned own{prog};
    ip::Machine mach;
    if (!prog || !mach.bind(prog)) return report(st, "vertex", n, "interpreter");
    for (uint32_t i = 0; i < 2u; ++i)
        for (uint32_t c = 0; c < 4u; ++c)
            for (uint32_t l = 0; l < 4u; ++l) {
                const uint32_t v = rnd(2u) ? rnd(16u) : static_cast<uint32_t>(g_rng());
                q.vtxin[4u * in[i] + c][l] = v;
                mach.in(in[i])->v[c][l] = v;
            }
    const uint32_t done = mach.run(ip::kAllLanes, false);
    rogue_model::Memory mem;
    rogue_model::Usc u(q, mem);
    g_mod = &m, g_quad = &q;
    const bool ran = u.run(p.code.data(), p.bytes());
    model_stats(st, q);
    bool ok = true;
    char b[96] = "model: ";
    if (!ran) {
        ++st.model_errors;
        std::snprintf(b, sizeof b, "model: %s", u.error.c_str());
        ok = false;
    } else if (done != ip::kAllLanes) {
        std::snprintf(b, sizeof b, "interpreter completed %x", done);
        ok = false;
    }
    for (uint32_t k = 0; ok && k < Gen::kInts + Gen::kFloats; ++k)
        for (uint32_t c = 0; ok && c < 4u; ++c)
            for (uint32_t l = 0; ok && l < 4u; ++l) {
                const uint32_t want = mach.out(out[k])->v[c][l], got = q.temp[4u * out[k] + c][l];
                if (got != want) {
                    std::snprintf(b, sizeof b, "output %u comp %u lane %u: model %08x, interpreter %08x", k, c, l, got, want);
                    ok = false;
                }
            }
    return ok ? true : report(st, "vertex", n, b);
}

// Compute: four instances; an atomic counter numbers them, each stores its temps to its own region at the end
bool run_compute(Stats& st, uint32_t n) {
    g_mod = nullptr;
    static constexpr uint32_t kRegion = 512u, kWords = 512u;
    S::Module m;
    m.stage = S::Stage::kCompute;
    m.local_size[0] = 4u;
    m.sbuf(0, true);
    Gen g(m, S::Stage::kCompute);
    g.budget = g_budget ? g_budget : rnd(16u);
    const uint32_t id = g.cnt[2];
    S::Inst& a = m.emit(S::Op::kAtomG, S::rdst(id, 1u), S::msrc(m.imm_u(0, 0, 0, 0)), S::msrc(m.imm_u(1u, 0, 0, 0)),
                       S::msrc(m.imm_u(0, 0, 0, 0)));
    a.unit = 0, a.atom = S::AtomOp::kAdd;
    for (uint32_t i = 0; i < Gen::kInts; ++i) {
        m.emit(S::Op::kLdG, S::rdst(g.ti[i]), S::msrc(m.imm_u(16u + 16u * i, 0, 0, 0))).unit = 0;
        m.emit(S::Op::kIAdd, S::rdst(g.ti[i]), S::rsrc(g.ti[i]), S::rsrc(id, S::swz(0, 0, 0, 0)));
    }
    for (uint32_t i = 0; i < Gen::kFloats; ++i) m.emit(S::Op::kMov, S::rdst(g.tf[i]), S::msrc(m.imm_f(g.fval(), g.fval(), g.fval(), g.fval())));
    g.lane_off = g.bnd[2];
    m.emit(S::Op::kShl, S::rdst(g.lane_off, 1u), S::rsrc(id), S::msrc(m.imm_u(6u, 0, 0, 0)));
    m.emit(S::Op::kIAdd, S::rdst(g.lane_off, 1u), S::rsrc(g.lane_off), S::msrc(m.imm_u(16u, 0, 0, 0)));
    for (uint32_t d = 0; d < 2u; ++d) {
        m.emit(S::Op::kMov, S::rdst(g.cnt[d]), S::msrc(m.imm_u(0, 0, 0, 0)));
        m.emit(S::Op::kMov, S::rdst(g.bnd[d]), S::msrc(m.imm_u(0, 0, 0, 0)));
    }
    m.emit(S::Op::kMov, S::rdst(g.cond), S::msrc(m.imm_u(0, 0, 0, 0)));
    g.body();
    // Own region: kRegion + id * 16 * temps
    const uint32_t base = g.bnd[2];
    m.emit(S::Op::kIMul, S::rdst(base, 1u), S::rsrc(id), S::msrc(m.imm_u(16u * (Gen::kInts + Gen::kFloats), 0, 0, 0)));
    m.emit(S::Op::kIAdd, S::rdst(base, 1u), S::rsrc(base), S::msrc(m.imm_u(kRegion, 0, 0, 0)));
    for (uint32_t k = 0; k < Gen::kInts + Gen::kFloats; ++k) {
        m.emit(S::Op::kStG, S::Dst{}, S::rsrc(base), S::rsrc(k < Gen::kInts ? g.ti[k] : g.tf[k - Gen::kInts])).unit = 0;
        m.emit(S::Op::kIAdd, S::rdst(base, 1u), S::rsrc(base), S::msrc(m.imm_u(16u, 0, 0, 0)));
    }
    const char* err = nullptr;
    if (m.failed() || !S::validate(m, &err)) return report(st, "compute", n, err ? err : "IR");
    ++st.programs;
    usc::ComputeProgram p{};
    const bool compiled = usc::compile_compute(m, p);
    code_stats(st, p.bytes());
    if (!compiled) {
        ++st.declined;
        if (g_verbose) std::printf("declined compute %u: %s\n", n, p.why);
        return false;
    }
    std::vector<uint32_t> init(kWords);
    for (uint32_t i = 0; i < 128u; ++i) init[i] = g.bits();
    init[0] = 0u;
    std::vector<uint32_t> ref = init, dev = init;
    ip::Program* prog = ip::create(m);
    const Owned own{prog};
    ip::Machine mach;
    if (!prog || !mach.bind(prog)) return report(st, "compute", n, "interpreter");
    IrMem im{&ref};
    mach.set_mem(ir_mem, &im);
    mach.start(ip::kAllLanes, false, false);
    while (!mach.resume()) {}
    // Buffer at a GPU address whose low word carries into the high one
    rogue_model::Quad q{};
    const uint64_t gva = (uint64_t{0x12u} << 32) | 0xffffff00u;
    q.shared[0] = static_cast<uint32_t>(gva), q.shared[1] = static_cast<uint32_t>(gva >> 32);
    rogue_model::Memory mem{gva, reinterpret_cast<const uint8_t*>(dev.data()), kWords * 4u,
                            reinterpret_cast<uint8_t*>(dev.data())};
    rogue_model::Usc u(q, mem);
    g_mod = &m, g_quad = &q;
    const bool ran = u.run(p.code.data(), p.bytes());
    model_stats(st, q);
    if (!ran) {
        ++st.model_errors;
        return report(st, "compute", n, ("model: " + u.error).c_str());
    }
    if (g_only == static_cast<int>(n))
        for (uint32_t i = 0; i < kWords; ++i)
            if (dev[i] != ref[i] || i < 8u) std::printf("word %u: init %08x model %08x interpreter %08x\n", i, init[i], dev[i], ref[i]);
    for (uint32_t i = 0; i < kWords; ++i)
        if (dev[i] != ref[i]) {
            char b[80];
            std::snprintf(b, sizeof b, "word %u: model %08x, interpreter %08x", i, dev[i], ref[i]);
            return report(st, "compute", n, b);
        }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    uint32_t count = 1500u;
    bool failfast = false; // stop at the first failing program
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-v")) g_verbose = true;
        else if (!std::strcmp(argv[i], "-noflow")) g_flow = false;
        else if (!std::strcmp(argv[i], "-x")) failfast = true;
        else if (!std::strcmp(argv[i], "-only") && i + 1 < argc) g_only = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "-b") && i + 1 < argc) g_budget = static_cast<uint32_t>(std::atoi(argv[++i]));
        else count = static_cast<uint32_t>(std::strtoul(argv[i], nullptr, 0));
    }
    bool fail = false;
    const char* names[] = {"fragment", "vertex", "compute"};
    bool (*runs[])(Stats&, uint32_t) = {run_fragment, run_vertex, run_compute};
    for (uint32_t s = 0; s < 3u; ++s) {
        Stats st;
        for (uint32_t n = 0; n < count; ++n)
            if (!runs[s](st, n) && failfast) return 1;
        std::printf("rogue isa %s: %u programs, %u declined, %u failed (%u model errors), %u with a taken branch, "
                    "%u with discards, %llu groups\n",
                    names[s], st.programs, st.declined, st.failed, st.model_errors, st.taken, st.killed,
                    static_cast<unsigned long long>(st.groups));
        fail |= st.failed != 0u || st.declined != 0u;
    }
    // Programs beyond the first USC page of code
    g_large = 120u;
    for (uint32_t s = 0; s < 3u; s += 2u) {
        Stats st;
        for (uint32_t n = 0; n < (count + 29u) / 30u; ++n)
            if (!runs[s](st, n) && failfast) return 1;
        std::printf("rogue isa %s large: %u programs, %u declined, %u failed, %u above 4 KiB, %u bytes at most\n",
                    names[s], st.programs, st.declined, st.failed, st.above4k, st.max_bytes);
        fail |= st.failed != 0u || st.declined != 0u || st.above4k == 0u;
    }
    return fail ? 1 : 0;
}
