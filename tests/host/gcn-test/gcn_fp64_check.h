// amd-gcn doubles: every operation of class kD on the GFX8 emulator against the IR interpreter, with the native
// sets of GFX7 and GFX6 (the others through lower_doubles()), source modifiers, double swizzles and sat
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/shader/interp.h"
#include "gcn_emu.h"
#include <cmath>
#include <random>

namespace fp64check {

namespace S = gpu::shader;
namespace I = gpu::shader::interp;

inline double dbl(uint64_t b) { double x; std::memcpy(&x, &b, 8); return x; }
inline uint64_t bits(double x) { uint64_t b; std::memcpy(&b, &x, 8); return b; }
inline bool denorm(uint64_t b) { return !(b >> 52 & 0x7FF) && (b << 12); }
inline bool nan(uint64_t b) { return std::isnan(dbl(b)); }
// ulps between two finite doubles of the same sign
inline uint64_t ulps(uint64_t a, uint64_t b) {
    if ((a ^ b) >> 63) return (a << 1 | b << 1) ? ~0ull : 0;
    return a > b ? a - b : b - a;
}

struct Variant {
    bool neg0, abs1, swap2, sat;
};

// Double operands of a lane: specials, integers and halves (rounding, conversions), random finite values; denormals
// only where the operation is native
inline uint64_t pick(std::mt19937& rng, bool denormals) {
    static const double sp[] = {0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1.5, -2.5, 3.0, 1e300, -1e-300, 4294967295.0,
                                2147483647.0, -2147483648.0, 4294967296.5, -3e9, 0.3, 123456789.75, 1e-10, 65536.0};
    const uint32_t k = rng() % 16u;
    if (k < 6) return bits(sp[rng() % (sizeof sp / sizeof sp[0])]);
    if (k == 6) return rng() % 2 ? bits(INFINITY) : bits(-INFINITY);
    if (k == 7) return 0x7FF8000000000000ull | (rng() % 2 ? 1ull << 63 : 0);
    if (k == 8 && denormals) return (static_cast<uint64_t>(rng()) << 20 ^ rng()) & 0xFFFFFFFFFFFFFull;
    if (k == 9) return bits(std::ldexp(static_cast<double>(static_cast<int32_t>(rng() % 2001) - 1000), -1)); // halves
    const int e = static_cast<int>(rng() % 120) - 60;
    return bits(std::ldexp(static_cast<double>(rng()) / 4294967296.0 + 0.5, e) * (rng() % 2 ? -1.0 : 1.0));
}

inline S::Module module(S::Op op, const Variant& v) {
    S::Module m;
    m.stage = S::Stage::kFragment;
    const uint32_t i0 = m.input(S::Sem::kGeneric, 0), i1 = m.input(S::Sem::kGeneric, 1);
    const uint32_t o = m.output(S::Sem::kColor, 0), t = m.temp();
    m.emit(S::Op::kMov, S::rdst(t), S::msrc(m.imm_u(0, 0, 0, 0)));
    const uint8_t n = S::op_info(op).srcs;
    S::Src s[3] = {S::isrc(i0), S::isrc(i1), S::isrc(i0)};
    if (S::double_sources(op)) {
        s[0].neg = v.neg0, s[1].abs = v.abs1;
        if (v.swap2) s[2].swizzle = S::swz(1, 0, 1, 0);
    }
    S::Inst& in = m.emit(op, S::rdst(t, 3), s[0], n > 1 ? s[1] : S::Src{}, n > 2 ? s[2] : S::Src{});
    in.dst.sat = v.sat && S::double_result(op);
    m.emit(S::Op::kMov, S::odst(o), S::rsrc(t));
    m.emit(S::Op::kRet);
    return m;
}

struct Lane {
    uint32_t in[2][4];
};

// What may differ: the open cases of ir.h (min, max and sign of NaNs and zeros, NaN to integers and with sat), roots
// and quotients from Newton steps within 2.5 ulp that flush denormals, f32 denormals the hardware flushes
inline bool accept(S::Op op, const Variant& v, const uint64_t a[3], uint64_t want, uint64_t got, bool d64) {
    if (got == want) return true;
    if (!d64) {
        const uint32_t g = static_cast<uint32_t>(got), w = static_cast<uint32_t>(want);
        if ((op == S::Op::kD2I || op == S::Op::kD2U) && nan(a[0])) return true;
        if (op == S::Op::kD2F) return !(w >> 23 & 0xFF) && !(g & 0x7FFFFFFFu); // f32 denormal flushed
        return false;
    }
    if (nan(got) && nan(want)) return true;
    bool anynan = false, anyden = false;
    for (int i = 0; i < 3; ++i) anynan |= nan(a[i]), anyden |= denorm(a[i]);
    if (v.sat && anynan) return true;
    switch (op) {
        case S::Op::kDMin: case S::Op::kDMax:
            if (anynan) return true;
            return dbl(got) == 0.0 && dbl(want) == 0.0;
        case S::Op::kDSign: return anynan || anyden || (dbl(got) == 0.0 && dbl(want) == 0.0);
        case S::Op::kDMad: return true; // checked against the fused and the unfused result by the caller
        case S::Op::kDDiv: case S::Op::kDRcp: case S::Op::kDSqrt: case S::Op::kDRsq:
            if (anyden || denorm(want) || denorm(got)) return true;
            return std::isfinite(dbl(want)) && ulps(got, want) <= 3;
        default: return false;
    }
}

inline const S::Op kOps[] = {S::Op::kDAdd, S::Op::kDMul, S::Op::kDMad, S::Op::kDFma, S::Op::kDDiv, S::Op::kDRcp,
                             S::Op::kDSqrt, S::Op::kDRsq, S::Op::kDMin, S::Op::kDMax, S::Op::kDFloor, S::Op::kDCeil,
                             S::Op::kDTrunc, S::Op::kDRound, S::Op::kDFract, S::Op::kDSign, S::Op::kF2D, S::Op::kI2D,
                             S::Op::kU2D, S::Op::kDLt, S::Op::kDGe, S::Op::kDEq, S::Op::kDNe, S::Op::kD2F, S::Op::kD2I,
                             S::Op::kD2U};

// One module with the native set of gen, compiled for GFX8: 64 lanes against the interpreter
// 80 temps of two doubles each live at once (more than 256 VGPRs: spills around pair operands), summed in reverse
inline S::Module pressure_module() {
    S::Module m;
    m.stage = S::Stage::kFragment;
    const uint32_t i0 = m.input(S::Sem::kGeneric, 0), i1 = m.input(S::Sem::kGeneric, 1), o = m.output(S::Sem::kColor, 0);
    constexpr uint32_t kN = 80;
    const uint32_t t = m.temp(kN), acc = m.temp();
    for (uint32_t i = 0; i < kN; ++i) {
        const uint64_t c = bits(1.0 + i * 0.0625), c2 = bits(-0.5 - i);
        const uint32_t im = m.imm_u(static_cast<uint32_t>(c), static_cast<uint32_t>(c >> 32), static_cast<uint32_t>(c2),
                                    static_cast<uint32_t>(c2 >> 32));
        m.emit(S::Op::kDFma, S::rdst(t + i, 3), S::isrc(i0), S::msrc(im), S::isrc(i1));
    }
    m.emit(S::Op::kMov, S::rdst(acc), S::rsrc(t + kN - 1));
    for (uint32_t i = kN - 1; i-- > 0;) m.emit(S::Op::kDAdd, S::rdst(acc, 3), S::rsrc(acc), S::rsrc(t + i, S::swz(1, 0, 1, 0)));
    m.emit(S::Op::kMov, S::odst(o), S::rsrc(acc));
    m.emit(S::Op::kRet);
    return m;
}

// a double result written to and read from a temp array through relative addressing (piglit fs-indirect-temp-double-dst)
inline S::Module indirect_module() {
    S::Module m;
    m.stage = S::Stage::kFragment;
    const uint32_t i0 = m.input(S::Sem::kGeneric, 0), i1 = m.input(S::Sem::kGeneric, 1), o = m.output(S::Sem::kColor, 0);
    const uint32_t ix = m.temp(), t = m.temp(4);
    m.arrays.push({t, 4});
    for (uint32_t i = 0; i < 4; ++i) m.emit(S::Op::kMov, S::rdst(t + i), S::isrc(i1));
    m.emit(S::Op::kMov, S::rdst(ix), S::msrc(m.imm_u(2, 0, 0, 0)));
    S::Inst& w = m.emit(S::Op::kDAdd, S::rdst(t, 3), S::isrc(i0), S::isrc(i1));
    w.dst.rel = ix, w.dst.rel_comp = 0;
    S::Src r = S::rsrc(t);
    r.rel = ix, r.rel_comp = 0;
    m.emit(S::Op::kDMul, S::rdst(t + 3, 3), r, S::isrc(i0));
    m.emit(S::Op::kMov, S::odst(o), S::rsrc(t + 3));
    m.emit(S::Op::kRet);
    return m;
}

inline bool run(S::Op op, const Variant& v, fb::gcn::GcnGen gen, uint32_t seed, std::string& why, uint32_t& lanes,
                const S::Module* mm = nullptr) {
    S::Module own;
    if (!mm) own = module(op, v);
    const S::Module& m = mm ? *mm : own;
    const char* ve = nullptr;
    if (!S::validate(m, &ve)) return why = std::string("validate: ") + (ve ? ve : "?"), false;
    S::Module low;
    const uint32_t native = fb::gcn::gcn_native_doubles(gen);
    const bool lowered = (S::double_ops(m) & ~native) != 0;
    if (!S::lower_doubles(m, native, low) || !S::compact_temps(low)) return why = "lower", false;
    fb::gcn::GcnShaderProg pg;
    fb::gcn::GcnPipeShader mt;
    fb::gcn::GcnCgOpts co;
    co.exp_f32 = true;
    if (!fb::gcn::gcn_compile_pipe_shader(gen, m, pg, mt, co)) return why = "compile for the generation", false;
    if (!fb::gcn::gcn_compile_pipe_shader(fb::gcn::GcnGen::kVi, low, pg, mt, co)) return why = "compile", false;
    if (const char* dmp = std::getenv("FP64_DUMP"); dmp && !std::strcmp(dmp, S::op_info(op).name))
        std::printf("%s\n", gfx8_disasm(pg.code.data(), pg.count).c_str());
    std::mt19937 rng(seed);
    const bool dsrc = S::double_sources(op), dres = S::double_result(op);
    const bool den = !lowered || !(op == S::Op::kDDiv || op == S::Op::kDRcp || op == S::Op::kDSqrt || op == S::Op::kDRsq);
    Lane ln[64];
    for (auto& l : ln)
        for (int r = 0; r < 2; ++r)
            for (int dd = 0; dd < 2; ++dd) {
                uint64_t b;
                if (dsrc) {
                    b = pick(rng, den);
                } else { // 32-bit sources: floats, ints, uints
                    const uint32_t lo = op == S::Op::kF2D ? GcnEmu::u(static_cast<float>(dbl(pick(rng, false)))) : rng() % 4 ? rng() % 2001u - 1000u : rng();
                    const uint32_t hi = op == S::Op::kF2D ? GcnEmu::u(static_cast<float>(dbl(pick(rng, false)))) : rng();
                    b = lo | static_cast<uint64_t>(hi) << 32;
                    if (op == S::Op::kF2D) // normal floats only: the hardware flushes f32 denormals
                        for (int h = 0; h < 2; ++h)
                            if (!((b >> (32 * h + 23)) & 0xFF)) b &= ~(0xFFFFFFFFull << (32 * h));
                }
                l.in[r][2 * dd] = static_cast<uint32_t>(b), l.in[r][2 * dd + 1] = static_cast<uint32_t>(b >> 32);
            }
    GcnEmu e;
    e.code.assign(pg.code.data(), pg.code.data() + pg.count);
    // scratch V# in the tex table at 0x200 as in the cg check, scratch at 0x10000
    constexpr uint64_t kScr = 0x10000;
    e.mem.assign(kScr + 64ull * mt.scratch_lane_bytes + 4096, 0);
    const uint64_t vs = 0x200 + fb::gcn::kGcnScratchDescDw * 4;
    e.wr32(vs, static_cast<uint32_t>(kScr)), e.wr32(vs + 4, 1u << 31), e.wr32(vs + 8, 0xFFFFFFFFu);
    e.wr32(vs + 12, (1u << 23) | (3u << 21) | (1u << 19));
    e.s[0] = 0x200, e.s[1] = 0, e.s[2] = 0x100, e.s[3] = 0, e.s[6] = 0, e.s[7] = 0;
    for (int l = 0; l < 64; ++l)
        for (int r = 0; r < 2; ++r)
            for (int c = 0; c < 4; ++c) std::memcpy(&e.interp[r][c][l], &ln[l].in[r][c], 4);
    if (!e.run()) return why = "emu: " + e.err, false;
    const GcnEmu::Export* ex = nullptr;
    for (const auto& x : e.exports) ex = x.target == 0 ? &x : ex;
    if (!ex) return why = "no export", false;
    I::Program* p = I::create(m);
    if (!p) return why = "interp", false;
    I::Machine mc;
    bool good = true;
    for (int q = 0; q < 16 && good; ++q) {
        mc.bind(p);
        for (int c = 0; c < 4; ++c)
            for (int l = 0; l < 4; ++l) mc.in(0)->v[c][l] = ln[q * 4 + l].in[0][c], mc.in(1)->v[c][l] = ln[q * 4 + l].in[1][c];
        mc.run(I::kAllLanes, true);
        for (int l = 0; l < 4 && good; ++l) {
            const int lane = q * 4 + l;
            ++lanes;
            for (int k = 0; k < 2 && good; ++k) {
                uint64_t a[3] = {};
                for (int i = 0; i < 3; ++i) {
                    const int r = i == 1 ? 1 : 0, dd = i == 2 && v.swap2 ? 1 - k : k;
                    a[i] = ln[lane].in[r][2 * dd] | static_cast<uint64_t>(ln[lane].in[r][2 * dd + 1]) << 32;
                    if (i == 0 && v.neg0) a[i] ^= 1ull << 63;
                    if (i == 1 && v.abs1) a[i] &= ~(1ull << 63);
                }
                if (S::op_info(op).srcs < 3) a[2] = 0;
                if (S::op_info(op).srcs < 2) a[1] = 0;
                uint64_t got, want;
                if (dres) {
                    got = ex->val[2 * k][lane] | static_cast<uint64_t>(ex->val[2 * k + 1][lane]) << 32;
                    want = mc.out(0)->v[2 * k][l] | static_cast<uint64_t>(mc.out(0)->v[2 * k + 1][l]) << 32;
                } else {
                    got = ex->val[k][lane], want = mc.out(0)->v[k][l];
                }
                bool ok = accept(op, v, a, want, got, dres);
                if (op == S::Op::kDMad && got != want && !(nan(got) && nan(want))) { // fused or rounded after the product
                    double f = std::fma(dbl(a[0]), dbl(a[1]), dbl(a[2])), u = dbl(a[0]) * dbl(a[1]) + dbl(a[2]);
                    if (v.sat) f = std::isnan(f) ? 0.0 : std::fmin(std::fmax(f, 0.0), 1.0), u = std::isnan(u) ? 0.0 : std::fmin(std::fmax(u, 0.0), 1.0);
                    ok = got == bits(f) || got == bits(u) || (nan(got) && std::isnan(f));
                }
                if (!ok) {
                    char b[200];
                    std::snprintf(b, sizeof b, "lane %d double %d: a %016llx b %016llx c %016llx interp %016llx emu %016llx", lane, k,
                                  (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)a[2],
                                  (unsigned long long)want, (unsigned long long)got);
                    why = b, good = false;
                }
            }
            if (!dres) // the other components stay 0
                good = good && ex->val[2][lane] == 0u && ex->val[3][lane] == 0u;
        }
    }
    I::destroy(p);
    return good;
}

} // namespace fp64check

static void fp64_tests() {
    using namespace fp64check;
    uint32_t cases = 0, good = 0, lanes = 0;
    const Variant vs[4] = {{false, false, false, false}, {true, true, true, false}, {false, true, false, true}, {true, false, true, true}};
    for (fb::gcn::GcnGen gen : {fb::gcn::GcnGen::kCik, fb::gcn::GcnGen::kSi})
        for (S::Op op : kOps)
            for (uint32_t vi = 0; vi < 4; ++vi) {
                std::string why;
                ++cases;
                const bool ok = run(op, vs[vi], gen, cases * 131u + 7u, why, lanes);
                if (!ok) std::printf("fp64 %s variant %u gen %u: %s\n", S::op_info(op).name, vi, unsigned(gen), why.c_str());
                good += ok;
            }
    { // register pressure: the sums of the emulator and the interpreter in the same order, bit for bit
        const S::Module pm = pressure_module();
        fb::gcn::GcnShaderProg pg;
        fb::gcn::GcnPipeShader mt;
        CHECK(fb::gcn::gcn_compile_pipe_shader(fb::gcn::GcnGen::kVi, pm, pg, mt) && mt.scratch_lane_bytes);
        std::string why;
        ++cases;
        const bool ok = run(S::Op::kDAdd, vs[0], fb::gcn::GcnGen::kCik, 99u, why, lanes, &pm);
        if (!ok) std::printf("fp64 pressure: %s\n", why.c_str());
        good += ok;
    }
    { // relative destination and source
        const S::Module im = indirect_module();
        std::string why;
        ++cases;
        const bool ok = run(S::Op::kDAdd, vs[0], fb::gcn::GcnGen::kCik, 77u, why, lanes, &im);
        if (!ok) std::printf("fp64 indirect: %s\n", why.c_str());
        good += ok;
    }
    std::printf("fp64: %u of %u cases, %u lanes\n", good, cases, lanes);
    CHECK(good == cases);
    abi::PipeCaps pc{};
    pipe_caps_hook(&g_d->base, pc);
    CHECK((pc.features2 & abi::kPipeFeat2Doubles) && (pc.features2 & abi::kPipeFeat2DoubleFma));
}
