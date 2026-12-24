// Host test of the R300 to R500 vertex shader compiler: random and GLSL vertex shaders run on the shared IR
// interpreter and on the PVS model from the compiled words, the program's register values checked on the way
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-r300/r300_pvs.h"
#include "core/shader/glsl.h"
#include "core/shader/interp.h"
#include "pvs_sim.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace pvs = fb::r300::pvs;
namespace S = gpu::shader;
namespace ip = gpu::shader::interp;
using pvssim::f;
using pvssim::u;

namespace {

int failures = 0, checks = 0, test_fails = 0, cases = 0, declined = 0;
std::string cur_test;
bool verbose = false;
const char* only = nullptr;
uint32_t seed = 1, rounds = 300;
bool size_ok = false; // random modules: R300 may decline at its 256 instructions

#define EXPECT(c, ...)                                                                                                 \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            ++failures;                                                                                                \
            if (++test_fails <= 3) {                                                                                   \
                std::printf("FAIL %s:%d [%s]: %s: ", __FILE__, __LINE__, cur_test.c_str(), #c);                        \
                std::printf(__VA_ARGS__);                                                                              \
                std::printf("\n");                                                                                     \
            }                                                                                                          \
        }                                                                                                              \
    } while (0)

bool skip(const std::string& name) { return only && name.find(only) == std::string::npos; }
void begin(const std::string& name) {
    cur_test = name;
    test_fails = 0;
    ++cases;
}

void dump_ir(const S::Module& m) {
    std::vector<char> text(1 << 20);
    S::dump(m, text.data(), text.size());
    std::printf("%s\n", text.data());
}
void dump_words(const pvs::Program& p) {
    for (uint32_t i = 0; i < p.insts(); ++i)
        std::printf("  %3u: %08x %08x %08x %08x\n", i, p.code[4 * i], p.code[4 * i + 1], p.code[4 * i + 2], p.code[4 * i + 3]);
}

struct Env {
    std::vector<uint32_t> cbuf; // binding 0
};
struct Vtx {
    float a[16][4] = {};
};
struct Outputs {
    float v[S::kMaxIo][4];
};

bool run_ir(const S::Module& m, const Env& e, const std::vector<Vtx>& vs, std::vector<Outputs>& out) {
    ip::Program* prog = ip::create(m);
    if (!prog) return false;
    auto mach = std::make_unique<ip::Machine>();
    mach->bind(prog);
    mach->set_cbuf(0, reinterpret_cast<const uint8_t*>(e.cbuf.data()), e.cbuf.size() * 4);
    out.assign(vs.size(), Outputs{});
    bool ok = true;
    for (size_t base = 0; base < vs.size(); base += ip::kRunLanes) {
        const uint32_t n = uint32_t(std::min<size_t>(ip::kRunLanes, vs.size() - base));
        for (uint32_t l = 0; l < n; ++l)
            for (uint32_t i = 0; i < m.inputs.size(); ++i) {
                ip::Reg* r = mach->in(i, 0, l / ip::kLanes);
                for (uint32_t c = 0; c < 4; ++c) r->v[c][l % ip::kLanes] = u(vs[base + l].a[m.inputs[i].index][c]);
            }
        const uint32_t all = n == ip::kRunLanes ? 0xffffu : (1u << n) - 1;
        if (mach->run(all, false) != all) ok = false;
        for (uint32_t l = 0; l < n; ++l)
            for (uint32_t o = 0; o < m.outputs.size(); ++o)
                for (uint32_t c = 0; c < 4; ++c) out[base + l].v[o][c] = f(mach->out(o, l / ip::kLanes)->v[c][l % ip::kLanes]);
    }
    ip::destroy(prog);
    return ok;
}

// Constant memory, input memory and flow control registers of the PVS model from the program
void sim_setup(const pvs::Program& p, bool r500, const Env& e, const Vtx& v, const S::Module& m, pvssim::Machine& s) {
    s.r500 = r500;
    s.code.assign(p.code.begin(), p.code.end());
    s.code_cntl0 = p.code_cntl0, s.code_cntl1 = p.code_cntl1, s.fc_opc = p.fc_opc;
    for (uint32_t i = 0; i < pvs::kFcOps; ++i) s.fc_addr[i] = p.fc_addr[i], s.fc_uw[i] = p.fc_uw[i], s.fc_loop_index[i] = p.fc_loop_index[i];
    for (const pvs::Const& c : p.consts)
        for (uint32_t k = 0; k < 4; ++k) {
            uint32_t bits = c.value[k];
            if (!c.imm) {
                const size_t w = size_t(c.vec4) * 4 + k;
                bits = c.buf == 0 && w < e.cbuf.size() ? e.cbuf[w] : 0;
                if (c.to_float >> k & 1) bits = u(float(int32_t(bits)));
            }
            s.consts.push_back(f(bits));
        }
    for (uint32_t i = 0; i < p.inputs.size(); ++i)
        for (uint32_t c = 0; c < 4; ++c) s.in[i][c] = v.a[m.inputs[p.inputs[i]].index][c];
}

bool close(float a, float b, float rel, float abs_tol) {
    if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
    // the DX reciprocals give the largest float where IEEE has infinity
    if (std::fabs(a) > 1e37f && std::fabs(b) > 1e37f) return (a > 0) == (b > 0);
    if (std::isinf(a) || std::isinf(b)) return a == b;
    return std::fabs(a - b) <= abs_tol + rel * std::max(std::fabs(a), std::fabs(b));
}

// Output vector of each IR output, from the slots and VAP_OUT_VTX_FMT alone (7.5.1: position, point size, colours,
// texcoords packed in that order); checks that the format registers and slots agree. wvec: the position copy's vector,
// cvec: each colour's vector
std::vector<int> output_vectors(const S::Module& m, const pvs::Program& p, int& wvec, int (&cvec)[4]) {
    wvec = -1;
    std::vector<int> ov(m.outputs.size(), -1);
    EXPECT(p.out_fmt0 & 1, "position not present: %08x", p.out_fmt0);
    EXPECT(bool(p.out_fmt0 >> 16 & 1) == p.psize, "point size bit %08x", p.out_fmt0);
    int v = 1;
    auto find = [&](S::Sem sem, uint8_t index) {
        for (uint32_t o = 0; o < m.outputs.size(); ++o)
            if (m.outputs[o].sem == sem && m.outputs[o].index == index) return int(o);
        return -1;
    };
    for (uint32_t o = 0; o < m.outputs.size(); ++o)
        if (m.outputs[o].sem == S::Sem::kPosition) ov[o] = 0;
    if (p.psize) ov[find(S::Sem::kPointSize, 0)] = v++;
    // colours from 0 without gaps, a back colour brings all four
    bool have[4];
    for (uint32_t c = 0; c < 4; ++c) have[c] = find(c < 2 ? S::Sem::kColor : S::Sem::kBackColor, uint8_t(c & 1)) >= 0;
    for (uint32_t c = 0; c < 4; ++c) {
        const bool present = p.out_fmt0 >> (1 + c) & 1;
        EXPECT(present == (have[c] || have[2] || have[3] || (c == 0 && have[1])), "colour %u present bit %08x", c, p.out_fmt0);
        EXPECT((p.color[c].mask != 0) == have[c], "colour %u mask %x", c, p.color[c].mask);
        cvec[c] = present ? v : -1;
        if (!present) continue;
        if (have[c]) {
            const int o = find(p.color[c].sem, p.color[c].index);
            EXPECT(o >= 0, "colour slot %u names no output", c);
            if (o >= 0) ov[o] = v;
        }
        ++v;
    }
    for (uint32_t t = 0; t < 8; ++t) {
        const uint32_t cnt = p.out_fmt1 >> (3 * t) & 7;
        EXPECT((cnt != 0) == (p.tex[t].mask != 0), "texcoord %u count %u mask %x", t, cnt, p.tex[t].mask);
        if (!cnt) continue;
        EXPECT(cnt == 32u - uint32_t(__builtin_clz(p.tex[t].mask)), "texcoord %u count %u for mask %x", t, cnt, p.tex[t].mask);
        if (t == p.wpos_tex) {
            EXPECT(cnt == 4 && p.tex[t].sem == S::Sem::kPosition, "position copy in texcoord %u: count %u", t, cnt);
            wvec = v++;
            continue;
        }
        const int o = find(p.tex[t].sem, p.tex[t].index);
        EXPECT(o >= 0, "texcoord slot %u names no output", t);
        if (o >= 0) ov[o] = v;
        ++v;
    }
    return ov;
}

// The program's own registers: inputs, constants, VAP_CNTL limits
void check_program(const S::Module& m, const pvs::Program& p, bool r500) {
    const pvs::Limits& lim = r500 ? pvs::kR500 : pvs::kR300;
    std::vector<bool> read(m.inputs.size()), seen(m.inputs.size());
    for (const S::Inst& in : m.code)
        for (uint32_t k = 0; k < S::op_info(in.op).srcs; ++k)
            if (in.src[k].file == S::File::kInput) read[in.src[k].index] = true;
    for (uint8_t i : p.inputs) {
        EXPECT(i < m.inputs.size() && !seen[i], "input register for IR input %u", i);
        if (i < m.inputs.size()) seen[i] = true;
    }
    for (uint32_t i = 0; i < m.inputs.size(); ++i) EXPECT(seen[i] == read[i], "IR input %u read %d mapped %d", i, int(read[i]), int(seen[i]));
    EXPECT(p.consts.size() <= lim.consts, "%zu constants", p.consts.size());
    for (const pvs::Const& c : p.consts) {
        if (c.imm) continue;
        uint32_t n = 0;
        for (const S::ConstBuf& cb : m.cbufs)
            if (cb.binding == c.buf) n = cb.vec4s;
        EXPECT(c.vec4 < n, "constant of buffer %u vec4 %u beyond %u", c.buf, c.vec4, n);
    }
    uint32_t nout = 1 + p.psize + uint32_t(__builtin_popcount(p.out_fmt0 >> 1 & 0xf));
    for (const pvs::Slot& s : p.tex) nout += s.mask != 0;
    const uint32_t nin = std::max<uint32_t>(1, uint32_t(p.inputs.size())), nt = std::max<uint32_t>(1, p.temps);
    EXPECT(p.vap_cntl_slots >= 1 && p.vap_cntl_slots <= 10 && p.vap_cntl_slots * nin <= lim.mem && p.vap_cntl_slots * nout <= lim.mem,
           "PVS_NUM_SLOTS %u for %u inputs, %u outputs", p.vap_cntl_slots, nin, nout);
    EXPECT(p.vap_cntl_cntlrs >= 1 && p.vap_cntl_cntlrs <= 5 && p.vap_cntl_cntlrs * nt <= lim.mem, "PVS_NUM_CNTLRS %u for %u temps",
           p.vap_cntl_cntlrs, nt);
    EXPECT(p.temps <= lim.temps && p.insts() <= lim.insts, "%u temps, %u instructions", p.temps, p.insts());
}

uint8_t written_mask(const S::Module& m, uint32_t o) {
    uint8_t w = 0;
    for (const S::Inst& in : m.code)
        if (in.dst.file == S::File::kOutput && in.dst.index == o) w |= in.dst.mask;
    return w;
}

// Compiles for one chip, runs both sides on the vertices and compares every output component the module writes
bool diff(const S::Module& m, bool r500, const Env& e, const std::vector<Vtx>& vs, float tol, bool expect_ok = true,
          const pvs::Options& opt = {}) {
    pvs::Program p;
    const char* why = nullptr;
    const bool ok = pvs::compile(m, r500, p, why, opt);
    if (!expect_ok) return ok;
    if (!ok && !r500 && size_ok && why && std::strstr(why, "256 instructions")) { // R300 code limit: a valid decline
        ++declined;
        return true;
    }
    EXPECT(ok, "%s declined: %s", r500 ? "R500" : "R300", why ? why : "?");
    if (!ok) {
        if (verbose) dump_ir(m);
        return false;
    }
    check_program(m, p, r500);
    int wvec, cvec[4];
    const std::vector<int> ov = output_vectors(m, p, wvec, cvec);
    int pos_out = -1;
    for (uint32_t o = 0; o < m.outputs.size(); ++o)
        if (m.outputs[o].sem == S::Sem::kPosition) pos_out = int(o);
    // the copy follows every other texcoord slot
    uint32_t other_tex = 0;
    for (uint32_t t = 0; t < 8; ++t) other_tex += p.tex[t].mask != 0 && t != p.wpos_tex;
    EXPECT(opt.want_wpos ? p.wpos_tex == other_tex && wvec > 0 : p.wpos_tex == pvs::kNoSlot && wvec < 0, "position copy in texcoord %u",
           p.wpos_tex);
    std::vector<Outputs> ref;
    if (!run_ir(m, e, vs, ref)) return true; // the interpreter's budget: no reference
    bool good = true;
    for (size_t vi = 0; vi < vs.size() && good; ++vi) {
        pvssim::Machine s;
        sim_setup(p, r500, e, vs[vi], m, s);
        const bool run = s.run();
        EXPECT(run, "%s vertex %zu: %s", r500 ? "R500" : "R300", vi, s.err.c_str());
        if (!run) {
            good = false;
            break;
        }
        EXPECT(s.max_temp <= p.temps, "temp %u used, %u reported", s.max_temp, p.temps);
        for (uint32_t o = 0; o < m.outputs.size() && good; ++o) {
            const uint8_t w = written_mask(m, o);
            for (uint32_t c = 0; c < 4; ++c) {
                if (!(w >> c & 1) || ov[o] < 0) continue;
                const float want = ref[vi].v[o][c], got = s.out[ov[o]][c];
                const bool same = close(got, want, tol, tol);
                EXPECT(same, "%s vertex %zu output %u.%c: %.9g, interpreter %.9g", r500 ? "R500" : "R300", vi, o, "xyzw"[c], got, want);
                if (!same) good = false;
            }
        }
        for (uint32_t c = 0; c < 4 && wvec > 0 && good; ++c) {
            const float got = s.out[wvec][c];
            const bool same = close(got, s.out[0][c], 0.0f, 0.0f) &&
                              (pos_out < 0 || !(written_mask(m, uint32_t(pos_out)) >> c & 1) || close(got, ref[vi].v[pos_out][c], tol, tol));
            EXPECT(same, "%s vertex %zu position copy .%c: %.9g, position %.9g", r500 ? "R500" : "R300", vi, "xyzw"[c], got, s.out[0][c]);
            if (!same) good = false;
        }
        // colour fillers: front (0, 0, 0, 1), back a copy of the front colour
        for (uint32_t c = 0; c < 4 && good; ++c) {
            if (cvec[c] < 0 || p.color[c].mask) continue;
            for (uint32_t k = 0; k < 4; ++k) {
                const float want = c < 2 ? (k == 3 ? 1.0f : 0.0f) : s.out[cvec[c - 2]][k], got = s.out[cvec[c]][k];
                const bool same = close(got, want, 0.0f, 0.0f);
                EXPECT(same, "%s vertex %zu colour filler %u.%c: %.9g, want %.9g", r500 ? "R500" : "R300", vi, c, "xyzw"[k], got, want);
                if (!same) good = false;
            }
        }
    }
    if (!good && verbose) {
        dump_ir(m);
        dump_words(p);
    }
    return good;
}

// ---- Random modules

struct Gen {
    std::mt19937 rng;
    S::Module m;
    uint32_t nf = 0, fbase = 0, cbase = 0, bbase = 0, ncnt = 0, nb = 0;
    std::vector<uint8_t> exact; // per float temp component
    int loop_depth = 0, if_depth = 0;
    uint32_t max_loop_depth = 1, ops_left = 0, cbuf_vec4s = 12;
    bool rets = true;

    uint32_t rnd(uint32_t n) { return rng() % n; }
    bool chance(uint32_t pct) { return rnd(100) < pct; }
    uint8_t rswz() { return S::swz(uint8_t(rnd(4)), uint8_t(rnd(4)), uint8_t(rnd(4)), uint8_t(rnd(4))); }
    uint8_t rmask() {
        uint8_t mk = uint8_t(rnd(16));
        return mk ? mk : 0xf;
    }
    float rfloat() { return std::uniform_real_distribution<float>(-2.0f, 2.0f)(rng); }

    bool src_exact(const S::Src& s, uint8_t positions) {
        if (s.file != S::File::kTemp || s.index < fbase || s.index >= fbase + nf) return true;
        for (uint32_t p = 0; p < 4; ++p)
            if ((positions >> p & 1) && !exact[(s.index - fbase) * 4 + S::swz_comp(s.swizzle, uint8_t(p))]) return false;
        return true;
    }
    // Float operand: temp, input, constant (vec4 1 on; vec4 0 holds integers) or immediate
    S::Src fsrc(bool mods = true) {
        S::Src s;
        switch (rnd(8)) {
        case 0: case 1: s = S::isrc(rnd(uint32_t(m.inputs.size())), rswz()); break;
        case 2: s = S::csrc(0, 1 + rnd(cbuf_vec4s - 1), rswz()); break;
        case 3: {
            const float k[4] = {rfloat(), chance(30) ? 1.0f : rfloat(), chance(30) ? 0.0f : rfloat(), chance(30) ? -1.0f : rfloat()};
            s = S::msrc(m.imm_f(k[0], k[1], k[2], k[3]), rswz());
            break;
        }
        default: s = S::rsrc(fbase + rnd(nf), rswz()); break;
        }
        if (mods && chance(25)) s.neg = true;
        if (mods && chance(15)) s.abs = true, s.neg = chance(50);
        return s;
    }
    void write_exact(const S::Dst& d, bool ex) {
        if (d.file != S::File::kTemp) return;
        for (uint32_t c = 0; c < 4; ++c)
            if (d.mask >> c & 1) {
                uint8_t& e = exact[(d.index - fbase) * 4 + c];
                e = (loop_depth || if_depth) ? uint8_t(e && ex) : uint8_t(ex);
            }
    }
    S::Dst fdst() {
        S::Dst d;
        if (chance(25)) {
            uint32_t o = rnd(uint32_t(m.outputs.size()));
            d = S::odst(o, rmask());
        } else {
            d = S::rdst(fbase + rnd(nf), rmask());
        }
        if (chance(10)) d.sat = true;
        return d;
    }
    // A comparison of exact values into boolean temp b.x
    uint32_t cond() {
        const uint32_t b = bbase + rnd(nb);
        for (int tries = 0; tries < 8; ++tries) {
            S::Src x = fsrc(), y = fsrc();
            if (!src_exact(x, 1) || !src_exact(y, 1)) continue;
            static const S::Op cmp[] = {S::Op::kSlt, S::Op::kSge, S::Op::kSgt, S::Op::kSle, S::Op::kSeq, S::Op::kSne};
            m.emit(cmp[rnd(6)], S::rdst(b, 1), x, y);
            return b;
        }
        m.emit(S::Op::kSlt, S::rdst(b, 1), S::isrc(0, S::swz_rep(0)), S::isrc(0, S::swz_rep(1)));
        return b;
    }
    void clamp_dst(const S::Dst& d) {
        if (d.file != S::File::kTemp) return;
        const uint32_t k = m.imm_f(1e4f, 1e4f, 1e4f, 1e4f), nk = m.imm_f(-1e4f, -1e4f, -1e4f, -1e4f);
        m.emit(S::Op::kMin, S::rdst(d.index, d.mask), S::rsrc(d.index), S::msrc(k));
        m.emit(S::Op::kMax, S::rdst(d.index, d.mask), S::rsrc(d.index), S::msrc(nk));
    }
    // A positive operand at least 0.5 in fresh-free form: |x| + 0.5 into temp t
    S::Src positive(uint8_t mask) {
        const uint32_t t = fbase + rnd(nf);
        m.emit(S::Op::kAdd, S::rdst(t, mask), abs(fsrc(false)), S::msrc(m.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
        write_exact(S::rdst(t, mask), false);
        return S::rsrc(t);
    }
    void op() {
        --ops_left;
        S::Dst d = fdst();
        const uint8_t mk = d.mask;
        static const S::Op exact_ops[] = {S::Op::kMov, S::Op::kAdd, S::Op::kMul, S::Op::kMin, S::Op::kMax};
        static const S::Op disc_ops[] = {S::Op::kFloor, S::Op::kCeil, S::Op::kFract, S::Op::kTrunc, S::Op::kRound,
                                         S::Op::kSign, S::Op::kSlt, S::Op::kSge, S::Op::kSgt, S::Op::kSle, S::Op::kSeq,
                                         S::Op::kSne, S::Op::kSel};
        switch (rnd(10)) {
        case 0: case 1: case 2: {
            const S::Op o = exact_ops[rnd(5)];
            m.emit(o, d, fsrc(), fsrc());
            if (o == S::Op::kMov) m.code.back().src[1] = S::Src{};
            write_exact(d, true);
            if (o == S::Op::kMul) clamp_dst(d);
            break;
        }
        case 3: { // inexact: mad and dot products, summed in an order the backends may choose
            static const S::Op o[] = {S::Op::kMad, S::Op::kDp2, S::Op::kDp3, S::Op::kDp4};
            const S::Op x = o[rnd(4)];
            m.emit(x, d, fsrc(), fsrc(), x == S::Op::kMad ? fsrc() : S::Src{});
            write_exact(d, false);
            clamp_dst(d);
            break;
        }
        case 4: case 5: { // discontinuous: exact operands only
            const S::Op o = disc_ops[rnd(13)];
            const uint32_t ns = S::op_info(o).srcs;
            for (int tries = 0; tries < 8; ++tries) {
                S::Src a = fsrc(), b = fsrc(), c = fsrc();
                if (o == S::Op::kSel) a = S::rsrc(cond(), S::swz_rep(0));
                if (!src_exact(a, mk) || (ns > 1 && !src_exact(b, mk)) || (ns > 2 && !src_exact(c, mk))) continue;
                if (o == S::Op::kSel) {
                    // the condition is a boolean: no float modifiers, no saturation of its kind
                    m.emit(o, d, a, b, c);
                } else {
                    m.emit(o, d, a, ns > 1 ? b : S::Src{});
                }
                if (o >= S::Op::kSlt && o <= S::Op::kSgt) {
                    // comparisons give booleans: keep floats by converting with a select
                    S::Inst& in = m.code.back();
                    const uint32_t b2 = bbase + rnd(nb);
                    const S::Dst real = in.dst;
                    in.dst = S::rdst(b2, mk), in.dst.sat = false;
                    m.emit(S::Op::kSel, real, S::rsrc(b2), S::msrc(m.imm_f(1.0f, 2.0f, 3.0f, 4.0f)), S::msrc(m.imm_f(-1.0f, 0.5f, 0.0f, 7.0f)));
                }
                write_exact(d, true);
                return;
            }
            break;
        }
        case 6: {
            m.emit(S::Op::kDiv, d, fsrc(), positive(0xf));
            write_exact(d, false);
            break;
        }
        default: { // math engine
            static const S::Op o[] = {S::Op::kRcp, S::Op::kRsq, S::Op::kSqrt, S::Op::kExp2, S::Op::kLog2, S::Op::kPow, S::Op::kSin, S::Op::kCos};
            const S::Op x = o[rnd(8)];
            if (x == S::Op::kExp2 || x == S::Op::kSin || x == S::Op::kCos) {
                m.emit(x, d, fsrc());
            } else if (x == S::Op::kPow) {
                const uint32_t t = fbase + rnd(nf);
                m.emit(S::Op::kMax, S::rdst(t), fsrc(false), S::msrc(m.imm_f(-2.0f, -2.0f, -2.0f, -2.0f)));
                m.emit(S::Op::kMin, S::rdst(t), S::rsrc(t), S::msrc(m.imm_f(2.0f, 2.0f, 2.0f, 2.0f)));
                write_exact(S::rdst(t), false);
                const S::Src base = positive(0xf);
                m.emit(x, d, base, S::rsrc(t, rswz()));
            } else {
                m.emit(x, d, positive(0xf));
            }
            write_exact(d, false);
            break;
        }
        }
    }
    void block(uint32_t n) {
        for (uint32_t s = 0; s < n && ops_left; ++s) {
            const uint32_t r = rnd(100);
            if (r < 12 && if_depth < 3) {
                const uint32_t b = cond();
                m.emit(S::Op::kIf, {}, S::rsrc(b, S::swz_rep(0)));
                ++if_depth;
                block(1 + rnd(4));
                if (chance(40)) {
                    m.emit(S::Op::kElse);
                    block(1 + rnd(3));
                }
                --if_depth;
                m.emit(S::Op::kEndIf);
            } else if (r < 20 && uint32_t(loop_depth) < max_loop_depth && ncnt > uint32_t(loop_depth)) {
                // for (i = 0; i < limit; ++i), the limit an immediate or an integer constant of vec4 0
                const uint32_t c = cbase + uint32_t(loop_depth), lb = bbase + rnd(nb);
                m.emit(S::Op::kMov, S::rdst(c, 1), S::msrc(m.imm_u(0, 0, 0, 0)));
                m.emit(S::Op::kLoop);
                // uniform limits only on the outermost loop: unknown counts run 255 iterations each
                const S::Src lim = !loop_depth && chance(50) ? S::csrc(0, 0, S::swz_rep(uint8_t(rnd(4)))) : S::msrc(m.imm_u(rnd(7), 0, 0, 0), S::swz_rep(0));
                m.emit(S::Op::kIGe, S::rdst(lb, 1), S::rsrc(c, S::swz_rep(0)), lim);
                m.emit(S::Op::kIf, {}, S::rsrc(lb, S::swz_rep(0)));
                m.emit(S::Op::kBreak);
                m.emit(S::Op::kEndIf);
                m.emit(S::Op::kIAdd, S::rdst(c, 1), S::rsrc(c, S::swz_rep(0)), S::msrc(m.imm_u(1, 0, 0, 0)));
                ++loop_depth;
                block(1 + rnd(5));
                --loop_depth;
                m.emit(S::Op::kEndLoop);
            } else if (r < 25 && loop_depth && if_depth) {
                m.emit(chance(50) ? S::Op::kBreak : S::Op::kCont);
                return;
            } else if (r < 26 && if_depth && rets) {
                m.emit(S::Op::kRet);
                return;
            } else if (r < 30 && ncnt) { // relative constant read, past the end of the buffer at times
                const uint32_t c = cbase + rnd(ncnt);
                S::Src s = S::csrc(0, cbuf_vec4s - 4, rswz());
                s.rel = c, s.rel_comp = 0;
                S::Dst d = fdst();
                m.emit(S::Op::kAdd, d, s, fsrc());
                write_exact(d, true);
            } else {
                op();
            }
        }
    }
    void build(uint32_t ops, uint32_t loops) {
        m = S::Module{};
        m.stage = S::Stage::kVertex;
        const uint32_t nin = 1 + rnd(5);
        for (uint32_t i = 0; i < nin; ++i) m.input(S::Sem::kGeneric, uint8_t(i * 2 + rnd(2)));
        m.output(S::Sem::kPosition);
        m.output(S::Sem::kGeneric, 0);
        if (chance(50)) m.output(S::Sem::kColor, 0);
        if (chance(30)) m.output(S::Sem::kColor, 1);
        if (chance(30)) m.output(S::Sem::kBackColor, 0);
        if (chance(30)) m.output(S::Sem::kGeneric, 3);
        if (chance(20)) m.output(S::Sem::kFog, 0, 1);
        if (chance(20)) m.output(S::Sem::kPointSize, 0, 1);
        if (chance(15)) m.output(S::Sem::kClipDist, 0);
        m.cbuf(0, cbuf_vec4s);
        nf = 3 + rnd(6), ncnt = loops ? max_loop_depth : (chance(50) ? 1 : 0), nb = 2;
        fbase = m.temp(nf), cbase = m.temp(ncnt), bbase = m.temp(nb);
        exact.assign(nf * 4, 1);
        for (uint32_t t = 0; t < nf; ++t) m.emit(S::Op::kMov, S::rdst(fbase + t), fsrc());
        for (uint32_t c = 0; c < ncnt; ++c) m.emit(S::Op::kMov, S::rdst(cbase + c), S::msrc(m.imm_u(rnd(3), 1, 2, 3)));
        ops_left = ops;
        while (ops_left) block(4);
    }
};

std::vector<Vtx> random_vertices(std::mt19937& rng, uint32_t n) {
    std::uniform_real_distribution<float> fd(-2.0f, 2.0f);
    std::vector<Vtx> vs(n);
    for (Vtx& v : vs)
        for (auto& a : v.a)
            for (float& x : a) x = fd(rng);
    return vs;
}
Env random_env(std::mt19937& rng, uint32_t vec4s) {
    Env e;
    std::uniform_real_distribution<float> fd(-2.0f, 2.0f);
    e.cbuf.resize(size_t(vec4s) * 4);
    for (uint32_t c = 0; c < 4; ++c) e.cbuf[c] = rng() % 7; // vec4 0: loop limits
    for (size_t w = 4; w < e.cbuf.size(); ++w) e.cbuf[w] = u(fd(rng));
    return e;
}

void test_random() {
    size_ok = true;
    struct Mode {
        const char* name;
        uint32_t ops, loops, depth;
    };
    const Mode modes[] = {{"straight", 14, 0, 0}, {"branches", 20, 1, 1}, {"loops", 18, 1, 1}, {"nested", 18, 1, 3}};
    for (const Mode& md : modes) {
        const std::string name = std::string("random ") + md.name;
        if (skip(name)) continue;
        begin(name);
        int bad = 0;
        for (uint32_t r = 0; r < rounds && bad < 3; ++r) {
            Gen g;
            g.rng.seed(seed * 1000003u + r * 7919u + uint32_t(md.ops * 31 + md.depth));
            g.max_loop_depth = md.depth ? md.depth : 1;
            if (!md.loops) g.rets = false;
            g.build(md.ops, md.loops);
            const char* err = nullptr;
            EXPECT(S::validate(g.m, &err), "invalid module: %s", err ? err : "?");
            std::mt19937 vr(r + 17);
            const Env e = random_env(vr, g.cbuf_vec4s);
            const std::vector<Vtx> vs = random_vertices(vr, 12);
            for (bool r500 : {false, true}) {
                if (!r500 && md.depth > 1) { // nested loops: R300 declines, or the module has none
                    pvs::Program p;
                    const char* why = nullptr;
                    if (!pvs::compile(g.m, false, p, why)) {
                        EXPECT(why && (std::strstr(why, "nest") || std::strstr(why, "256 instructions")), "R300 declined: %s", why ? why : "?");
                        ++declined;
                        continue;
                    }
                }
                pvs::Options opt;
                opt.want_wpos = r & 1;
                if (!diff(g.m, r500, e, vs, 2e-4f, true, opt)) {
                    ++bad;
                    if (verbose) std::printf("round %u\n", r);
                }
            }
        }
    }
}

// ---- GLSL

S::glsl::Options glsl_options() {
    S::glsl::Options o;
    o.max_version = 120;
    return o;
}

std::string reader_fs(const std::string& vs) {
    std::string decl, sum = "vec4 s = vec4(0.0);\n";
    size_t pos = 0;
    while ((pos = vs.find("varying ", pos)) != std::string::npos) {
        const size_t e = vs.find(';', pos);
        std::string d = vs.substr(pos + 8, e - pos - 8);
        const size_t sp = d.find(' ');
        const std::string type = d.substr(0, sp), name = d.substr(sp + 1);
        decl += "varying " + type + " " + name + ";\n";
        if (type == "float") sum += "s += vec4(" + name + ");\n";
        else if (type == "vec2") sum += "s += vec4(" + name + ", 0.0, 0.0);\n";
        else if (type == "vec3") sum += "s += vec4(" + name + ", 0.0);\n";
        else sum += "s += " + name + ";\n";
        pos = e;
    }
    if (vs.find("gl_FrontColor") != std::string::npos) sum += "s += gl_Color;\n";
    if (vs.find("gl_FrontSecondaryColor") != std::string::npos) sum += "s += gl_SecondaryColor;\n";
    if (vs.find("gl_TexCoord[0]") != std::string::npos) sum += "s += gl_TexCoord[0];\n";
    return "#version 120\n" + decl + "void main() {\n" + sum + "gl_FragColor = s;\n}\n";
}

bool glsl_module(const std::string& vs, std::unique_ptr<S::glsl::Program>& prog) {
    const S::glsl::Options opt = glsl_options();
    auto v = std::make_unique<S::glsl::Shader>(), fr = std::make_unique<S::glsl::Shader>();
    const std::string fs = reader_fs(vs);
    prog = std::make_unique<S::glsl::Program>();
    if (!S::glsl::compile(S::Stage::kVertex, vs.data(), vs.size(), opt, *v)) {
        EXPECT(false, "vs: %s", v->log.data() ? v->log.data() : "?");
        return false;
    }
    if (!S::glsl::compile(S::Stage::kFragment, fs.data(), fs.size(), opt, *fr)) {
        EXPECT(false, "fs: %s", fr->log.data() ? fr->log.data() : "?");
        return false;
    }
    if (!S::glsl::link(*v, *fr, nullptr, 0, *prog)) {
        EXPECT(false, "link: %s", prog->log.data() ? prog->log.data() : "?");
        return false;
    }
    return true;
}

bool is_int(S::glsl::GlType t) {
    using T = S::glsl::GlType;
    return t == T::kInt || t == T::kIVec2 || t == T::kIVec3 || t == T::kIVec4;
}
bool is_bool(S::glsl::GlType t) {
    using T = S::glsl::GlType;
    return t == T::kBool || t == T::kBVec2 || t == T::kBVec3 || t == T::kBVec4;
}

// Uniforms: floats in [-2, 2], integers in [0, imax], booleans 0 / 1
Env glsl_env(const S::glsl::Program& p, std::mt19937& rng, uint32_t imax) {
    Env e;
    e.cbuf.assign(size_t(p.uniform_vec4s[S::glsl::kLinkVertex]) * 4, 0);
    std::uniform_real_distribution<float> fd(-2.0f, 2.0f);
    for (const S::glsl::Uniform& un : p.uniforms) {
        const uint32_t off = un.offset[S::glsl::kLinkVertex];
        if (off == S::glsl::kNoSlot || un.sampler != S::glsl::kNoSlot) continue;
        for (uint32_t k = 0; k < un.array; ++k)
            for (uint32_t c = 0; c < un.cols; ++c)
                for (uint32_t r = 0; r < un.rows; ++r) {
                    const uint32_t w = off + (k * un.cols + c) * un.col_slots() * 4 + r;
                    if (w >= e.cbuf.size()) continue;
                    if (is_int(un.type)) e.cbuf[w] = rng() % (imax + 1);
                    else if (is_bool(un.type)) e.cbuf[w] = rng() & 1;
                    else e.cbuf[w] = u(fd(rng));
                }
    }
    return e;
}

struct GlslCase {
    const char* name;
    const char* vs;
    bool r300 = true; // compiles for R300
    uint32_t imax = 6;
    float tol = 2e-4f;
};

void test_glsl() {
    const GlslCase cs[] = {
        {"transform", "#version 120\nuniform mat4 mvp;\nattribute vec4 p;\nattribute vec4 c;\nattribute vec2 t;\n"
                      "varying vec2 tc;\nvoid main() { gl_Position = mvp * p; gl_FrontColor = c; tc = t * 0.5 + 0.25; }\n"},
        {"lighting", "#version 120\nuniform mat4 mv;\nuniform mat3 nm;\nuniform vec3 l;\nuniform float sh;\n"
                     "attribute vec4 p;\nattribute vec3 n;\nvoid main() { vec3 N = normalize(nm * n);\n"
                     "  vec3 E = normalize(-(mv * p).xyz); vec3 H = normalize(l + E);\n"
                     "  float d = max(dot(N, l), 0.0); float s = d > 0.0 ? pow(max(dot(N, H), 0.0), abs(sh) * 8.0 + 1.0) : 0.0;\n"
                     "  gl_Position = mv * p; gl_FrontColor = vec4(d, s, d * s, 1.0); }\n"},
        {"light loop", "#version 120\nuniform int nl;\nuniform vec3 lp[8];\nuniform vec3 lc[8];\nattribute vec4 p;\n"
                       "attribute vec3 n;\nvoid main() { vec3 acc = vec3(0.1);\n"
                       "  for (int i = 0; i < nl; ++i) { vec3 L = normalize(lp[i] - p.xyz);\n"
                       "    acc += lc[i] * max(dot(normalize(n), L), 0.0); }\n"
                       "  gl_Position = p; gl_FrontColor = vec4(acc, 1.0); }\n", true, 8},
        {"skinning", "#version 120\nuniform vec4 bones[24];\nattribute vec4 p;\nattribute vec2 w;\nattribute vec2 idx;\n"
                     "void main() { int a = int(idx.x * 3.0 + 3.0); int b = int(idx.y * 3.0 + 3.0);\n"
                     "  vec4 q = vec4(dot(bones[a * 2], p), dot(bones[a * 2 + 1], p), dot(bones[b * 2], p), 1.0);\n"
                     "  gl_Position = q * w.x + p * w.y; }\n"},
        {"branches", "#version 120\nuniform vec4 k;\nattribute vec4 p;\nvarying vec4 v;\n"
                     "void main() { vec4 r = p;\n  if (p.x > k.x) { r.y = r.y * 2.0; if (p.z < k.z) r.w = -1.0; else r.w = 3.0; }\n"
                     "  else { r.x = sin(p.y * 4.0); }\n  if (r.x > 1.5) { gl_Position = r; v = vec4(1.0); return; }\n"
                     "  gl_Position = r * 0.5; v = vec4(cos(r.x), exp2(r.y), log2(abs(r.z) + 1.0), fract(r.w * 3.7)); }\n"},
        {"builtins", "#version 120\nattribute vec4 p;\nattribute vec4 q;\nvarying vec4 a;\nvarying vec4 b;\nvarying vec4 c;\n"
                     "void main() { gl_Position = p; a = clamp(p * 3.0, -1.0, 1.0) + step(q, p);\n"
                     "  b = mix(p, q, 0.25) + smoothstep(-1.0, 1.0, q) + floor(p * 2.5) + ceil(q * 1.5);\n"
                     "  c = vec4(mod(p.x * 4.0, 1.5), sign(q.y), inversesqrt(abs(q.z) + 0.5), sqrt(abs(p.w))); }\n"},
        {"while", "#version 120\nuniform float lim;\nattribute vec4 p;\nvarying vec4 v;\n"
                  "void main() { float x = abs(p.x) + 0.1; int n = 0; while (x < abs(lim) * 4.0 + 1.0 && n < 40) { x = x * 1.5; ++n; }\n"
                  "  gl_Position = p; v = vec4(x, float(n), 0.0, 1.0); }\n"},
        {"continue", "#version 120\nattribute vec4 p;\nvarying vec4 v;\n"
                     "void main() { vec4 s = vec4(0.0); for (int i = 0; i < 10; ++i) { if (mod(float(i), 3.0) == 1.0) continue;\n"
                     "  s += p * float(i); if (s.x > 20.0) break; }\n  gl_Position = p; v = s; }\n"},
        {"nested loops", "#version 120\nuniform int n;\nattribute vec4 p;\nvarying vec4 v;\n"
                         "void main() { vec4 s = vec4(0.0); for (int i = 0; i < n; ++i) for (int j = 0; j <= i; ++j) s += p * float(i - j);\n"
                         "  gl_Position = p; v = s; }\n", false},
        {"point size bool", "#version 120\nuniform bool big;\nattribute vec4 p;\nvoid main() { gl_Position = p;\n"
                            "  gl_PointSize = big ? 8.0 : abs(p.x) * 2.0; gl_FrontSecondaryColor = vec4(p.zw, 0.0, 1.0); }\n"},
    };
    for (const GlslCase& c : cs) {
        const std::string name = std::string("glsl ") + c.name;
        if (skip(name)) continue;
        begin(name);
        std::unique_ptr<S::glsl::Program> prog;
        if (!glsl_module(c.vs, prog)) continue;
        const S::Module& m = prog->vs;
        if (verbose) dump_ir(m);
        for (uint32_t r = 0; r < 8; ++r) {
            std::mt19937 rng(seed * 31 + r);
            const Env e = glsl_env(*prog, rng, c.imax);
            std::vector<Vtx> vs = random_vertices(rng, 16);
            for (bool r500 : {false, true}) {
                if (!r500 && !c.r300) {
                    pvs::Program p;
                    const char* why = nullptr;
                    EXPECT(!pvs::compile(m, false, p, why) && why && std::strstr(why, "nest"), "R300: %s", why ? why : "compiled");
                    continue;
                }
                pvs::Options opt;
                opt.want_wpos = r & 1;
                diff(m, r500, e, vs, c.tol, true, opt);
            }
        }
    }
}

// ---- Limits

S::Module base_module() {
    S::Module m;
    m.stage = S::Stage::kVertex;
    m.input(S::Sem::kGeneric, 0);
    m.output(S::Sem::kPosition);
    m.output(S::Sem::kGeneric, 0);
    return m;
}

void expect_decline(const char* name, const S::Module& m, bool r500, const char* reason, const pvs::Options& opt = {}) {
    begin(name);
    pvs::Program p;
    const char* why = nullptr;
    const bool ok = pvs::compile(m, r500, p, why, opt);
    EXPECT(!ok && why && std::strstr(why, reason), "%s: %s", r500 ? "R500" : "R300", ok ? "compiled" : why);
}

void test_limits() {
    std::mt19937 rng(seed);
    const Env e = random_env(rng, 4);
    const std::vector<Vtx> vs = random_vertices(rng, 8);
    if (!skip("limit temps")) { // 40 vec4 values live at once
        S::Module m = base_module();
        const uint32_t t = m.temp(40);
        for (uint32_t i = 0; i < 40; ++i) m.emit(S::Op::kMul, S::rdst(t + i), S::isrc(0, uint8_t(i * 37)), S::msrc(m.imm_f(float(i), 1.5f, -2.0f, 0.25f)));
        for (uint32_t i = 1; i < 40; ++i) m.emit(S::Op::kAdd, S::rdst(t), S::rsrc(t), S::rsrc(t + i));
        m.emit(S::Op::kMov, S::odst(0), S::rsrc(t));
        expect_decline("limit temps R300", m, false, "temporaries");
        expect_decline("limit temps R500", m, true, "temporaries");
        begin("limit temps 30 live");
        S::Module k = base_module();
        const uint32_t q = k.temp(30);
        for (uint32_t i = 0; i < 30; ++i) k.emit(S::Op::kMul, S::rdst(q + i), S::isrc(0, uint8_t(i * 37)), S::msrc(k.imm_f(float(i), 1.5f, -2.0f, 0.25f)));
        for (uint32_t i = 1; i < 30; ++i) k.emit(S::Op::kAdd, S::rdst(q), S::rsrc(q), S::rsrc(q + i));
        k.emit(S::Op::kMov, S::odst(0), S::rsrc(q));
        k.emit(S::Op::kMov, S::odst(1), S::isrc(0));
        diff(k, false, e, vs, 1e-5f);
        diff(k, true, e, vs, 1e-5f);
    }
    if (!skip("limit instructions")) { // 300: R500 only; 1100: neither
        for (uint32_t n : {300u, 1100u}) {
            S::Module m = base_module();
            const uint32_t t = m.temp(1);
            m.emit(S::Op::kMov, S::rdst(t), S::isrc(0));
            for (uint32_t i = 0; i < n; ++i)
                m.emit(i & 1 ? S::Op::kMul : S::Op::kAdd, S::rdst(t, uint8_t(1u << (i & 3))), S::rsrc(t, uint8_t(i * 13)),
                       S::msrc(m.imm_f(0.999f, 1.001f, 0.5f, 0.25f), uint8_t(i)));
            m.emit(S::Op::kMov, S::odst(0), S::rsrc(t));
            m.emit(S::Op::kMov, S::odst(1), S::rsrc(t));
            expect_decline(n == 300 ? "limit 300 instructions R300" : "limit 1100 instructions R300", m, false, "256 instructions");
            if (n == 300) {
                begin("limit 300 instructions R500");
                diff(m, true, e, vs, 1e-4f);
            } else {
                expect_decline("limit 1100 instructions R500", m, true, "1024 instructions");
            }
        }
    }
    if (!skip("limit constants")) {
        S::Module m = base_module();
        m.cbuf(0, 300);
        const uint32_t t = m.temp(1);
        m.emit(S::Op::kMov, S::rdst(t), S::isrc(0));
        for (uint32_t i = 0; i < 300; ++i) m.emit(S::Op::kAdd, S::rdst(t), S::rsrc(t), S::csrc(0, i));
        m.emit(S::Op::kMov, S::odst(0), S::rsrc(t));
        expect_decline("limit constants R500", m, true, "constants");
    }
    if (!skip("limit loops")) {
        auto loops = [](uint32_t seq, uint32_t depth) {
            S::Module m = base_module();
            const uint32_t t = m.temp(1), c = m.temp(depth), b = m.temp(1);
            m.emit(S::Op::kMov, S::rdst(t), S::isrc(0));
            for (uint32_t s = 0; s < seq; ++s) {
                for (uint32_t d = 0; d < depth; ++d) {
                    m.emit(S::Op::kMov, S::rdst(c + d, 1), S::msrc(m.imm_u(0, 0, 0, 0)));
                    m.emit(S::Op::kLoop);
                    m.emit(S::Op::kIGe, S::rdst(b, 1), S::rsrc(c + d, S::swz_rep(0)), S::msrc(m.imm_u(2, 0, 0, 0)));
                    m.emit(S::Op::kIf, {}, S::rsrc(b, S::swz_rep(0)));
                    m.emit(S::Op::kBreak);
                    m.emit(S::Op::kEndIf);
                    m.emit(S::Op::kIAdd, S::rdst(c + d, 1), S::rsrc(c + d, S::swz_rep(0)), S::msrc(m.imm_u(1, 0, 0, 0)));
                }
                m.emit(S::Op::kMad, S::rdst(t), S::rsrc(t), S::msrc(m.imm_f(0.5f, 0.5f, 0.5f, 0.5f)), S::msrc(m.imm_f(1.0f, 2.0f, 3.0f, 4.0f)));
                for (uint32_t d = 0; d < depth; ++d) m.emit(S::Op::kEndLoop);
            }
            m.emit(S::Op::kMov, S::odst(0), S::rsrc(t));
            m.emit(S::Op::kMov, S::odst(1), S::rsrc(t));
            return m;
        };
        expect_decline("limit 17 loops", loops(17, 1), true, "16 loops");
        begin("limit 16 loops");
        size_ok = true; // R300 reaches 256 instructions before 16 loops
        diff(loops(16, 1), false, e, vs, 1e-5f);
        size_ok = false;
        diff(loops(6, 1), false, e, vs, 1e-5f);
        diff(loops(16, 1), true, e, vs, 1e-5f);
        expect_decline("limit nested loops R300", loops(1, 2), false, "nest");
        begin("limit 4 nested loops R500");
        diff(loops(1, 4), true, e, vs, 1e-5f);
        expect_decline("limit 5 nested loops R500", loops(1, 5), true, "nested deeper");
    }
    if (!skip("limit outputs")) {
        S::Module m = base_module();
        for (uint8_t i = 1; i < 9; ++i) m.output(S::Sem::kGeneric, i);
        for (uint32_t o = 0; o < m.outputs.size(); ++o) m.emit(S::Op::kMov, S::odst(o), S::isrc(0));
        expect_decline("limit 9 texcoords", m, false, "8 texture");
        // 8 texcoords leave no slot for the position copy, 7 do
        pvs::Options w;
        w.want_wpos = true;
        S::Module full = base_module(), seven = base_module();
        for (uint8_t i = 1; i < 8; ++i) full.output(S::Sem::kGeneric, i);
        for (uint8_t i = 1; i < 7; ++i) seven.output(S::Sem::kGeneric, i);
        for (S::Module* k : {&full, &seven})
            for (uint32_t o = 0; o < k->outputs.size(); ++o) k->emit(S::Op::kMov, S::odst(o), S::isrc(0, uint8_t(o * 27)));
        for (bool r500 : {false, true}) {
            expect_decline(r500 ? "limit wpos 8 texcoords R500" : "limit wpos 8 texcoords R300", full, r500, "gl_FragCoord", w);
            begin(r500 ? "limit wpos 7 texcoords R500" : "limit wpos 7 texcoords R300");
            diff(full, r500, e, vs, 0.0f);
            diff(seven, r500, e, vs, 0.0f, true, w);
        }
        S::Module t = base_module();
        t.input(S::Sem::kVertexId);
        t.emit(S::Op::kI2F, S::odst(0), S::isrc(1, S::swz_rep(0)));
        expect_decline("vertex id", t, true, "vertex ID");
    }
}

// Interface details the r300 side relies on: slot order, clip distances, input registers
void test_interface() {
    if (skip("interface")) return;
    begin("interface slots");
    S::Module m;
    m.stage = S::Stage::kVertex;
    m.input(S::Sem::kGeneric, 5);
    m.input(S::Sem::kGeneric, 2); // never read
    m.input(S::Sem::kGeneric, 1);
    const uint32_t cd = m.output(S::Sem::kClipDist, 0), g = m.output(S::Sem::kGeneric, 4), bc = m.output(S::Sem::kBackColor, 0);
    const uint32_t pos = m.output(S::Sem::kPosition), ps = m.output(S::Sem::kPointSize, 0, 1), fog = m.output(S::Sem::kFog, 0, 1);
    m.emit(S::Op::kMov, S::odst(cd), S::isrc(0));
    m.emit(S::Op::kMov, S::odst(g, 0x3), S::isrc(2));
    m.emit(S::Op::kMov, S::odst(bc), S::isrc(0));
    m.emit(S::Op::kMov, S::odst(pos), S::isrc(2));
    m.emit(S::Op::kMov, S::odst(ps, 1), S::isrc(0));
    m.emit(S::Op::kMov, S::odst(fog, 1), S::isrc(2, S::swz_rep(3)));
    pvs::Program p;
    const char* why = nullptr;
    const bool ok = pvs::compile(m, false, p, why);
    EXPECT(ok, "%s", why ? why : "");
    if (!ok) return;
    EXPECT(p.inputs.size() == 2 && p.inputs[0] == 0 && p.inputs[1] == 2, "inputs %zu", p.inputs.size());
    EXPECT(p.out_fmt0 == (1u | 0xfu << 1 | 1u << 16), "VAP_OUT_VTX_FMT_0 %08x", p.out_fmt0);
    EXPECT(p.out_fmt1 == (4u | 1u << 3 | 4u << 6), "VAP_OUT_VTX_FMT_1 %08x", p.out_fmt1);
    EXPECT(p.psize && p.color[2].sem == S::Sem::kBackColor && p.tex[0].sem == S::Sem::kGeneric && p.tex[0].index == 4 &&
               p.tex[1].sem == S::Sem::kFog && p.tex[2].sem == S::Sem::kClipDist && p.clip_tex == 2,
           "slots: clip_tex %u", p.clip_tex);
    std::mt19937 rng(seed);
    diff(m, false, random_env(rng, 1), random_vertices(rng, 4), 0.0f);
    diff(m, true, random_env(rng, 1), random_vertices(rng, 4), 0.0f);
    // gl_FragCoord: the position copy after the clip distances, 4 components
    pvs::Options w;
    w.want_wpos = true;
    for (bool r500 : {false, true}) {
        begin(r500 ? "interface wpos R500" : "interface wpos R300");
        const bool wok = pvs::compile(m, r500, p, why, w);
        EXPECT(wok, "%s", why ? why : "");
        if (!wok) continue;
        EXPECT(p.out_fmt1 == (4u | 1u << 3 | 4u << 6 | 4u << 9) && p.wpos_tex == 3 && p.clip_tex == 2 && p.tex[3].sem == S::Sem::kPosition &&
                   p.tex[3].mask == 0xf,
               "VAP_OUT_VTX_FMT_1 %08x wpos_tex %u", p.out_fmt1, p.wpos_tex);
        diff(m, r500, random_env(rng, 1), random_vertices(rng, 4), 0.0f, true, w);
    }
}

// Every combination of front and back colours: VAP_OUT_VTX_FMT_0 and the filler values, front colour 0 written
// under a branch for the copies made under flow control
void test_colours() {
    if (skip("colours")) return;
    std::mt19937 rng(seed);
    const Env e = random_env(rng, 1);
    const std::vector<Vtx> vs = random_vertices(rng, 8);
    for (uint32_t set = 1; set < 16; ++set) {
        S::Module m;
        m.stage = S::Stage::kVertex;
        m.input(S::Sem::kGeneric, 0);
        m.input(S::Sem::kGeneric, 1);
        const uint32_t pos = m.output(S::Sem::kPosition), b = m.temp(1);
        m.emit(S::Op::kMov, S::odst(pos), S::isrc(0));
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(set >> c & 1)) continue;
            const uint32_t o = m.output(c < 2 ? S::Sem::kColor : S::Sem::kBackColor, uint8_t(c & 1));
            if (c == 0) {
                m.emit(S::Op::kSlt, S::rdst(b, 1), S::isrc(0, S::swz_rep(0)), S::msrc(m.imm_f(0.0f, 0.0f, 0.0f, 0.0f)));
                m.emit(S::Op::kIf, {}, S::rsrc(b, S::swz_rep(0)));
                m.emit(S::Op::kMov, S::odst(o), S::isrc(1, 0x1b));
                m.emit(S::Op::kElse);
                m.emit(S::Op::kMul, S::odst(o), S::isrc(1), S::msrc(m.imm_f(0.5f, 0.25f, 2.0f, 4.0f)));
                m.emit(S::Op::kEndIf);
            } else {
                m.emit(S::Op::kMov, S::odst(o), S::isrc(1, uint8_t(c * 57)));
            }
        }
        const uint32_t want = (set & 0xc) ? 0xfu : (set & 2) ? 0x3u : 0x1u;
        for (bool r500 : {false, true}) {
            begin(std::string("colours ") + std::to_string(set) + (r500 ? " R500" : " R300"));
            pvs::Program p;
            const char* why = nullptr;
            const bool ok = pvs::compile(m, r500, p, why);
            EXPECT(ok, "%s", why ? why : "");
            if (!ok) continue;
            EXPECT(p.out_fmt0 == (1u | want << 1), "colours %x: VAP_OUT_VTX_FMT_0 %08x", set, p.out_fmt0);
            for (uint32_t c = 0; c < 4; ++c)
                EXPECT((p.color[c].mask != 0) == bool(set >> c & 1), "colours %x: colour %u mask %x", set, c, p.color[c].mask);
            diff(m, r500, e, vs, 0.0f);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-v")) verbose = true;
        else if (!std::strcmp(argv[i], "-t") && i + 1 < argc) only = argv[++i];
        else if (!std::strcmp(argv[i], "-n") && i + 1 < argc) rounds = uint32_t(std::atoi(argv[++i]));
        else seed = uint32_t(std::atoi(argv[i]));
    }
    test_interface();
    test_colours();
    test_limits();
    test_glsl();
    test_random();
    std::printf("pvs_test: %d cases, %d checks, %d failures, %d R300 declines (nested loops, 256 instructions)\n", cases, checks, failures, declined);
    return failures ? 1 : 0;
}
