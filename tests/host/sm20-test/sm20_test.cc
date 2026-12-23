// Host tests for the SM20 shader compiler: golden encodings, SPH, RA invariants and
// differential execution against the IR interpreter on a simulated quad
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Build from the repository root:
//   clang++ -std=c++20 -O1 -g -Wall -Wextra -Iinclude -Iuser -Igpu tests/host/sm20-test/sm20_test.cc gpu/drivers/nv-fermi/cg/*.cc
//     gpu/core/shader/ir.cc gpu/core/shader/interp.cc tests/host/shader-test/host_usr.cc -o objs/host/bin/sm20_test
// Cross-check with envydis (tmp/envytools/build): SM20_DUMP=<dir> writes each program's instructions, then
//   for f in <dir>/*.bin; do envydis -m gf100 -i -n $f; done | grep -E '\?\?\?|unk'

#include "core/shader/interp.h"
#include "core/util/sw_fmt.h"
#include "core/util/sw_mem.h"
#include "drivers/nv-fermi/layout.h"
#include "drivers/nv-fermi/cg/lir.h"
#include "drivers/nv-fermi/cg/sm20_cg.h"
#include "drivers/nv-fermi/sm20.h"
#include "sim.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>

using namespace fb::nvf;
namespace ir = gpu::shader;
using ir::File;
using ir::Interp;
using ir::Module;
using ir::Op;
using ir::Sem;
using ir::Stage;
using ir::TexTarget;
using sim::F;
using sim::U;

static int g_fail = 0, g_checks = 0;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(c)) {                                                                                                    \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                         \
            std::printf(__VA_ARGS__);                                                                                  \
            std::printf("\n");                                                                                         \
        }                                                                                                              \
    } while (0)

// --- golden encodings: gf100.asm.h (Mesa codegen/lib, envyas output) and emitter derived words ---
static_assert(imul(Reg{3}, Reg{1}, Reg{2}) == 0x500000000810dc03ull);                     // mul $r3 u32 $r1 u32 $r2
static_assert(imul(Reg{0}, Reg{0}, Reg{2}, true) == 0x5000000008001c43ull);               // mul high $r0 u32 $r0 u32 $r2
static_assert(mov(Reg{3}, Reg{0}) == 0x280000000000dde4ull);                              // mov b32 $r3 $r0
static_assert(isetp(P0, Cmp::kGe, Reg{1}, Reg{2}, false) == 0x1b0e00000811dc03ull);       // set $p0 0x1 ge u32 $r1 $r2
static_assert(with_pred(isetp(P0, Cmp::kGe, Reg{1}, Reg{2}, false), P0) == 0x1b0e00000811c003ull);
static_assert(with_pred(iadd(Reg{1}, Reg{1}, Reg{2}, false, true), P0) == 0x4800000008104103ull); // $p0 sub b32
static_assert(with_pred(sm20::form_limm(0x02, Reg{0}, Reg{0}, 1), P0) == 0x0800000004000002ull); // $p0 add b32 $r0 $r0 0x1
static_assert(isetp(Pred{2}, Cmp::kLt, Reg{0}, RZ, true) == 0x188e0000fc05dc23ull);       // set $p2 0x1 lt s32 $r0 0x0
static_assert(shl(Reg{2}, Reg{3}, Reg{2}, false) == 0x6000000008309c03ull);               // shl b32 $r2 $r3 clamp $r2
static_assert(nop() == 0x4000000000001de4ull && nop_sync() == 0x4000000000001df4ull && exit() == 0x8000000000001de7ull);
// emitQUADOP (:1436) + OP_DFDX/OP_DFDY (:2889): code[0] = 0x200 | lanes << 6, code[1] = 0x48000000 | qop
static_assert(quadop(Reg{1}, Reg{2}, Reg{2}, kQopDdx, kLaneSwapH) == ((0x48000000ull | 0x99) << 32 | 0x08201c00 | 0x300 | 1 << 14));
static_assert(quadop(Reg{1}, Reg{2}, Reg{2}, kQopDdy, kLaneSwapV) == ((0x48000000ull | 0xa5) << 32 | 0x08201c00 | 0x340 | 1 << 14));
// emitFlow (:1449): BRA code[0] = 0x1e7 | rel << 26, code[1] = 0x40000000 | rel >> 6; SSY 0x60000000, PBK 0x68000000, PCNT 0x70000000
static_assert(bra(0x48) == 0x4000000120001de7ull);
static_assert(bra(-16) == 0x4003ffffc0001de7ull); // code[1] |= (pos >> 6) & 0x3ffff
static_assert((ssy(8) & ~0x1c00ull) == 0x6000000020000007ull && (pbk(8) >> 32) == 0x68000000 && (pcnt(8) >> 32) == 0x70000000);
static_assert(brk() == 0xa800000000001de7ull && cont() == 0xb000000000001de7ull); // emitFlow OP_BREAK / OP_CONT
// emitSFnOp (:996): MUFU RCP code[0] = 0x00000000 | 4 << 26 (op), code[1] = 0xc8000000
static_assert(mufu(Mufu::kRcp, Reg{1}, Reg{2}) == 0xc800000010205c00ull);
// emitFMUL (:592): LIMM HEX64(30000000, 00000002), imm (u32 & 0x3f) << 26 | (u32 >> 6) << 32; 20-bit form
// HEX64(58000000, 0) with setImmediate float: code[1] |= 0xc000 | u32 >> 18
static_assert(fmul(Reg{1}, Reg{2}, fimm(1.0f / 3.0f)) == (0x30000000ull << 32 | 0x00205c02 | (uint64_t(0x3eaaaaab) << 26)));
static_assert(fmul(Reg{1}, Reg{2}, fimm(1.5f)) == 0x5800cff000205c00ull); // 0x3fc00000 >> 18 = 0xff0
static_assert(fmul(Reg{1}, Reg{2}, Reg{3}, Mod::kNegA) == 0x5a0000000c205c00ull); // neg: code[1] ^= 1 << 25
// emitCVT (:1081): HEX64(10000000, 4), sizes log2 << 20 / 23, roundMode_C (MI: code[0] |= 0x80, code[1] |= 1 << 17),
// I2F code[1] |= 0x08000000 + signed src 0x200, F2I 0x04000000 + signed dst 0x80, ftz code[1] |= 1 << 23
static_assert(f2f(Reg{1}, Reg{2}, Rnd::kM, true) == 0x1002000009205c84ull);
static_assert(i2f(Reg{1}, Reg{2}, true) == 0x1800000009205e04ull);
static_assert(f2i(Reg{1}, Reg{2}, true, Rnd::kZ, Mod::kFtz) == 0x1486000009205c84ull);
// emitLOAD c[] indexed: code[0] = 6 | type 0x80, code[1] = 0x14000000 | bank << 10, setAddress16; l[]: 5 | 0x80, 0xc0000000 / 0xc8000000
static_assert(ldc(Reg{1}, Reg{2}, 3, 0x40) == 0x14000c0100205c86ull);
static_assert(ldl(Reg{1}, RZ, 0x10) == 0xc000000043f05c85ull && stl(RZ, 0x10, Reg{1}) == 0xc800000043f05c85ull);

// Compute encoders against the code words Mesa's emitters build (nv50_ir_emit_nvc0.cpp), guard PT = 0x1c00
constexpr uint64_t w2(uint32_t c1, uint32_t c0) { return uint64_t(c1) << 32 | c0 | 0x1c00; }
static_assert(s2r(Reg{1}, SReg::kTidX) == w2(0x2c000000, 0x4 | 0x21u << 26 | 1 << 14));
static_assert(s2r(Reg{3}, SReg::kNctaIdZ) == w2(0x2c000000, 0x4 | 0x2fu << 26 | 3 << 14));
static_assert(ldg(Reg{2}, Reg{4}, 0x10, true) == w2(0x80000000 | 1 << 26, 0x5 | 0x80 | 2 << 14 | 4 << 20 | 0x10u << 26));
static_assert(ldg(Reg{2}, Reg{4}, 0x1040, false) == w2(0x80000000 | 0x41, 0x5 | 0x80 | 2 << 14 | 4 << 20));
static_assert(stg(Reg{4}, 0, Reg{2}, true) == w2(0x90000000 | 1 << 26, 0x5 | 0x80 | 2 << 14 | 4 << 20));
static_assert(lds(Reg{1}, Reg{2}, 8) == w2(0xc1000000, 0x5 | 0x80 | 1 << 14 | 2 << 20 | 8u << 26));
static_assert(sts(Reg{2}, 0x100, Reg{1}) == w2(0xc9000000 | 4, 0x5 | 0x80 | 1 << 14 | 2 << 20));
static_assert(ldslk(Reg{1}, Pred{2}, Reg{3}, 0) == w2(0xc4000000 | 2 << 18, 0x5 | 0x80 | 1 << 14 | 3 << 20));
static_assert(stsul(Reg{3}, 0, Reg{1}) == w2(0xcc000000, 0x5 | 0x80 | 1 << 14 | 3 << 20));
static_assert(atomg(AtomHw::kAdd, Reg{1}, Reg{2}, 0, Reg{3}, true) == w2(0x507e0000 | 1 << 26 | 1 << 11, 0x5 | 3 << 14 | 2 << 20));
static_assert(atomg(AtomHw::kMin, Reg{1}, Reg{2}, 0, Reg{3}, false, true) == w2(0x587e0000 | 1 << 11, 0x225 | 3 << 14 | 2 << 20));
static_assert(atomg(AtomHw::kExch, Reg{1}, Reg{2}, 4, Reg{3}, false) == w2(0x507e0000 | 1 << 11, 0x105 | 3 << 14 | 2 << 20 | 4u << 26));
static_assert(atomg(AtomHw::kCas, Reg{1}, Reg{2}, 0, Reg{4}, false, false, Reg{5}) == w2(0x50000000 | 5 << 17 | 1 << 11, 0x125 | 4 << 14 | 2 << 20));
static_assert(atomg(AtomHw::kOr, Reg{1}, Reg{2}, 0x20000, Reg{3}, false) == w2(0x507e0000 | 1 << 11 | 0x20000 << 6, 0xc5 | 3 << 14 | 2 << 20)); // offset bit 17
static_assert(atomg(AtomHw::kCas, Reg{1}, Reg{2}, 0, Reg{4}, false, false, Reg{6}) == kBadInsn);
static_assert(bar_sync() == w2(0x50000000 | 7 << 21 | 0x8000 | 0x4000 | 7 << 17, 0x04 | 63 << 14));
static_assert(membar(1) == w2(0xe0000000, 0x25) && membar(0) == w2(0xe0000000, 0x05));
// Surface ops as emitSULDB / emitSUSTx / emitSULEA build them (code[0] = 5, slot << 26 with code[1] 0x4000, dim << 12);
// envydis -m gf100 -V gf100: "suldb b32 $r1 ca zero img[0x3] 2d $r2:$r3", "sustp wb zero img[0x3] e2d $r2:$r3:$r4
// $r4:$r5:$r6:$r7", "suleab 0x1 $r4d b32 zero img[0x3] 2d $r2:$r3" (0x1: no predicate output)
static_assert(suld_b(Reg{1}, MemType::kB32, 3, SuDim::k2d, Reg{2}) == w2(0xd4000000 | 0x4000 | 1 << 12, 0x5 | 0x80 | 1 << 14 | 2 << 20 | 3u << 26));
static_assert(suld_b(Reg{4}, MemType::kB128, 7, SuDim::k1d, Reg{2}) == w2(0xd4000000 | 0x4000, 0x5 | 0xc0 | 4 << 14 | 2 << 20 | 7u << 26));
static_assert(sust_p(Reg{4}, 0xf, 3, SuDim::kE2d, Reg{2}) == w2(0xdc000000 | 0xf << 17 | 0x4000 | 3 << 12, 0x5 | 4 << 14 | 2 << 20 | 3u << 26));
static_assert(sulea(Reg{4}, MemType::kB32, 3, SuDim::k2d, Reg{2}) == w2(0xf0000000 | 7 << 22 | 0x4000 | 1 << 12, 0x5 | 0x80 | 4 << 14 | 2 << 20 | 3u << 26));
static_assert(sulea(Reg{5}, MemType::kB32, 0, SuDim::k1d, Reg{2}) == kBadInsn && suld_b(Reg{1}, MemType::kB32, 8, SuDim::k1d, Reg{2}) == kBadInsn);
// emitCVT F32 <- F16 (sizes 2 << 20, 1 << 23) and SETP combining with a predicate (49..51)
static_assert(f2f_from_half(Reg{1}, Reg{2}) == w2(0x10000000, 0x4 | 1 << 14 | 2 << 20 | 1 << 23 | 2u << 26));
static_assert(isetp(P0, Cmp::kLt, Reg{1}, Reg{2}, false, Pred{3}) == (isetp(P0, Cmp::kLt, Reg{1}, Reg{2}, false) & ~(7ull << 49)) + (3ull << 49));

static void golden_runtime() {
    // emitTEX field layout: tic 32, tsc 40, mask 46, dim 51, p-mode 7..8 = 2; lod 57; shadow 56
    const Insn t = texop(TexOp::kTex, Reg{4}, Reg{8}, Reg{12}, 3, 5, 0x1, TexHwDim::kCube, true, TexLod::kBias);
    CHECK(((t >> 32) & 0xff) == 3 && ((t >> 40) & 0x1f) == 5 && ((t >> 46) & 0xf) == 1 && ((t >> 51) & 7) == 6, "tex fields");
    CHECK(((t >> 56) & 1) && ((t >> 57) & 3) == 2 && ((t >> 7) & 3) == 2 && (t >> 59) == 0x10, "tex mods");
    const Insn q = txq(Reg{0}, Reg{1}, 2, 2, 0xf);
    CHECK((q & 0x3ff) == 0x86 && (q >> 58) == 0x30 && ((q >> 26) & 63) == 63, "txq form %016llx", (unsigned long long)q);
    CHECK(iadd(Reg{0}, Reg{0}, IImm{0x12345678}) >> 58 == 0x02, "iadd32i");
    CHECK(((iadd(Reg{0}, Reg{0}, IImm{0xfffff}) >> 46) & 3) == 3 || iadd(Reg{0}, Reg{0}, IImm{0xfffff}) >> 58 == 0x02,
          "iadd imm20");
    CHECK(fadd(Reg{0}, Reg{1}, IImm{1}) == kBadInsn && mov(Reg{64}, Reg{0}) == kBadInsn, "invalid encodings rejected");
}

// --- fake sampler shared by both sides ---
struct TexIn {
    float c[3] = {};
    int32_t ic[3] = {};
    uint32_t layer = 0;
    float ref = 0, lod = 0, bias = 0, dx[3] = {}, dy[3] = {};
    int32_t ilod = 0;
    int32_t off[3] = {}; // texel offsets
    uint32_t sample = 0; // multisampled fetch
};

static void sample(unsigned unit, bool fetch, bool shadow, const TexIn& t, uint32_t out[4]) {
    if (fetch) {
        for (unsigned k = 0; k < 4; ++k)
            out[k] = uint32_t((t.ic[0] + t.off[0]) * 3 + (t.ic[1] + t.off[1]) * 5 + (t.ic[2] + t.off[2]) * 7 + int32_t(t.layer) * 11 +
                              t.ilod * 13 + int32_t(t.sample * 17) + int32_t(k + unit));
        return;
    }
    float g = 0;
    for (unsigned k = 0; k < 3; ++k) g += 0.11f * std::fabs(t.dx[k]) + 0.07f * std::fabs(t.dy[k]);
    const float base = 0.13f * t.c[2] + 0.5f * float(t.layer) + float(unit) + 0.3f * (t.lod + t.bias) + g +
                       0.017f * float(t.off[0]) + 0.029f * float(t.off[1]) + 0.041f * float(t.off[2]);
    for (unsigned k = 0; k < 4; ++k) out[k] = U(0.37f * t.c[0] * float(k + 1) + 0.21f * t.c[1] * float(k + 2) + base + 0.05f * k);
    if (shadow) {
        const float r = t.ref - 0.25f * (t.c[0] + t.c[1] + t.c[2]) - 0.1f * float(t.layer);
        out[0] = U(r < 0 ? 0.0f : r > 1 ? 1.0f : r);
    }
}

static void normalize3(float* c) {
    float m = std::fmax(std::fabs(c[0]), std::fmax(std::fabs(c[1]), std::fabs(c[2])));
    for (unsigned k = 0; k < 3; ++k) c[k] = c[k] * (1.0f / m);
}

struct TInfo {
    unsigned nc;
    bool array, cube, shadow;
};
static TInfo tinfo(TexTarget t) {
    switch (t) {
    case TexTarget::k1D:
    case TexTarget::kBuffer: return {1, false, false, false};
    case TexTarget::k2D:
    case TexTarget::k2DMS:
    case TexTarget::kRect: return {2, false, false, false};
    case TexTarget::k2DMSArray: return {2, true, false, false};
    case TexTarget::k3D: return {3, false, false, false};
    case TexTarget::kCube: return {3, false, true, false};
    case TexTarget::k1DArray: return {1, true, false, false};
    case TexTarget::k2DArray: return {2, true, false, false};
    case TexTarget::kCubeArray: return {3, true, true, false};
    case TexTarget::kShadow1D: return {1, false, false, true};
    case TexTarget::kShadow2D: return {2, false, false, true};
    case TexTarget::kShadowCube: return {3, false, true, true};
    case TexTarget::kShadow2DArray: return {2, true, false, true};
    case TexTarget::kShadowRect: return {2, false, false, true};
    case TexTarget::kShadow1DArray: return {1, true, false, true};
    }
    return {2, false, false, false};
}

static uint32_t layer_u16(float f) {
    if (!(f > 0)) return 0;
    const float r = std::nearbyint(f);
    return r > 65535.0f ? 65535 : uint32_t(r);
}

// IR side: TexReq with swizzled operands
static void ir_tex(void*, const ir::interp::TexReq& q) {
    const TInfo ti = tinfo(q.target);
    if (q.op == Op::kTxs) {
        for (unsigned l = 0; l < 4; ++l) {
            const uint32_t lod = q.target == TexTarget::k2DMS || q.target == TexTarget::k2DMSArray ? 0 : q.src[0]->v[0][l];
            const uint32_t v[4] = {64u >> (lod & 7), 32u >> (lod & 7), 4, 7};
            for (unsigned k = 0; k < 4; ++k) q.dst->v[k][l] = v[k];
        }
        return;
    }
    TexIn in[4];
    for (unsigned l = 0; l < 4; ++l) {
        TexIn& t = in[l];
        const auto* s0 = q.src[0];
        if (q.op == Op::kTxf) {
            unsigned nc = ti.nc;
            for (unsigned k = 0; k < nc; ++k) t.ic[k] = int32_t(s0->v[k][l]);
            if (ti.array) t.layer = s0->v[nc][l] < 0xffff ? s0->v[nc][l] : 0xffff;
            if (ti.cube) { // face addressed as layer
                t.layer = (ti.array ? t.layer * 6 : 0) + uint32_t(t.ic[2]);
                t.layer = t.layer < 0xffff ? t.layer : 0xffff, t.ic[2] = 0;
            }
            const bool ms = q.target == TexTarget::k2DMS || q.target == TexTarget::k2DMSArray;
            if (ms) t.sample = q.src[1]->v[0][l];
            t.ilod = q.target == TexTarget::kBuffer || ms ? 0 : int32_t(q.src[1]->v[0][l]); // buffers have one level
            continue;
        }
        const float w = q.op == Op::kTxp ? F(s0->v[3][l]) : 1.0f;
        for (unsigned k = 0; k < ti.nc; ++k) t.c[k] = F(s0->v[k][l]) * (1.0f / w);
        if (ti.array) t.layer = layer_u16(F(s0->v[ti.nc][l]));
        if (ti.shadow) {
            const unsigned rc = ti.nc + ti.array;
            t.ref = F(s0->v[rc][l]) * (rc == 3 ? 1.0f : 1.0f / w);
        }
        if (q.op == Op::kTxl) t.lod = F(q.src[1]->v[0][l]);
        if (q.op == Op::kTxb && q.quad) t.bias = F(q.src[1]->v[0][l]);
        if (q.op == Op::kTxb && !q.quad) t.lod = F(q.src[1]->v[0][l]);
        if (ti.cube) normalize3(t.c);
    }
    const bool manual = q.op == Op::kTxd && (ti.cube || ti.shadow || ti.nc == 3);
    for (unsigned l = 0; l < 4; ++l) {
        TexIn& t = in[l];
        if (manual && !q.quad) { // vertex stage: lod from the longer gradient in texels of level 0
            const bool rect = q.target == TexTarget::kRect || q.target == TexTarget::kShadowRect;
            float sc[3];
            for (unsigned k = 0; k < 3; ++k) sc[k] = rect ? 1.0f : float(ti.cube || k == 0 ? 64u : k == 1 ? 32u : 4u);
            if (ti.cube) {
                float ma = 0;
                for (unsigned k = 0; k < 3; ++k) ma = std::fmax(ma, std::fabs(F(q.src[0]->v[k][l])));
                for (float& x : sc) x *= 0.5f / ma;
            }
            float r[2] = {};
            for (unsigned g = 0; g < 2; ++g)
                for (unsigned k = 0; k < ti.nc; ++k) {
                    const float d = F(q.src[1 + g]->v[k][l]) * sc[k];
                    r[g] += d * d;
                }
            t.lod = 0.5f * std::log2(std::fmax(std::fmax(r[0], r[1]), 0x1p-60f));
        } else if (q.op == Op::kTxd && !manual) {
            for (unsigned k = 0; k < ti.nc; ++k) t.dx[k] = F(q.src[1]->v[k][l]), t.dy[k] = F(q.src[2]->v[k][l]);
        } else if (q.op == Op::kTxd) { // quad based: derivatives of the (normalised) offset coordinates
            float px[3] = {}, py[3] = {}, c0[3] = {};
            for (unsigned k = 0; k < ti.nc; ++k) {
                const float c = F(q.src[0]->v[k][l]);
                c0[k] = c, px[k] = c + F(q.src[1]->v[k][l]), py[k] = c + F(q.src[2]->v[k][l]);
            }
            if (ti.cube) normalize3(px), normalize3(py), normalize3(c0);
            for (unsigned k = 0; k < ti.nc; ++k) t.dx[k] = px[k] - c0[k], t.dy[k] = py[k] - c0[k];
        } else if (q.quad && q.op != Op::kTxl) {
            for (unsigned k = 0; k < ti.nc; ++k) t.dx[k] = in[1].c[k] - in[0].c[k], t.dy[k] = in[2].c[k] - in[0].c[k];
        }
    }
    for (unsigned l = 0; l < 4; ++l) {
        uint32_t o[4];
        if (q.offset)
            for (unsigned k = 0; k < 3; ++k) in[l].off[k] = q.offset[k];
        sample(q.unit, q.op == Op::kTxf, ti.shadow, in[l], o);
        if (ti.shadow && q.op != Op::kTxf) o[1] = o[2] = 0, o[3] = U(1.0f);
        for (unsigned k = 0; k < 4; ++k) q.dst->v[k][l] = o[k];
    }
}

// HW side: decoded TEX / TLD / TXD / TXQ
static void hw_tex(void*, const sim::TexOp& t, uint32_t out[4][4]) {
    const unsigned unit = t.tic;
    if (t.op == 0x30) {
        for (unsigned l = 0; l < 4; ++l) {
            const uint32_t lod = t.s0[0][l];
            const uint32_t v[4] = {64u >> (lod & 7), 32u >> (lod & 7), 4, 7};
            for (unsigned c = 0; c < 4; ++c) out[c][l] = v[c];
        }
        return;
    }
    const bool array = t.dim == 1 || t.dim == 3 || t.dim == 7;
    const bool cube = t.dim == 6 || t.dim == 7;
    const unsigned nc = cube || t.dim == 4 ? 3 : t.dim >= 2 ? 2 : 1;
    TexIn in[4];
    for (unsigned l = 0; l < 4; ++l) {
        TexIn& x = in[l];
        unsigned k0 = 0;
        if (array) x.layer = t.s0[k0++][l] & 0xffff;
        if (t.op == 0x24) {
            for (unsigned k = 0; k < nc; ++k) x.ic[k] = int32_t(t.s0[k0 + k][l]);
            x.ilod = t.lod_mode ? int32_t(t.s1[0][l]) : 0;
            x.sample = t.ms ? t.sample[l] : 0;
            continue;
        }
        for (unsigned k = 0; k < nc; ++k) x.c[k] = F(t.s0[k0 + k][l]);
        if (cube) normalize3(x.c);
        unsigned k1 = 0;
        if (t.op == 0x38) {
            for (unsigned k = 0; k < nc; ++k) x.dx[k] = F(t.s1[2 * k][l]), x.dy[k] = F(t.s1[2 * k + 1][l]);
        } else {
            if (t.lod_mode == 2) x.bias = F(t.s1[k1++][l]);
            if (t.lod_mode == 3) x.lod = F(t.s1[k1++][l]);
            if (t.shadow) x.ref = F(t.s1[k1++][l]);
        }
    }
    for (unsigned l = 0; l < 4; ++l)
        if (t.op == 0x20 && (t.lod_mode == 0 || t.lod_mode == 2))
            for (unsigned k = 0; k < nc; ++k) in[l].dx[k] = in[1].c[k] - in[0].c[k], in[l].dy[k] = in[2].c[k] - in[0].c[k];
    for (unsigned l = 0; l < 4; ++l) {
        uint32_t o[4];
        for (unsigned k = 0; k < 3; ++k) in[l].off[k] = t.off[k];
        sample(unit, t.op == 0x24, t.shadow, in[l], o);
        for (unsigned c = 0; c < 4; ++c) out[c][l] = o[c];
    }
}

// --- differential runner ---
struct Rng {
    uint64_t s;
    uint32_t next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return uint32_t(s);
    }
    float f(float lo, float hi) { return lo + (hi - lo) * float(next() & 0xffffff) / float(0x1000000); }
};

struct Inputs {
    // per input / component / lane raw IR values
    std::vector<uint32_t> v;
    float inv_w[4] = {1, 1, 1, 1};
    float frag_y_scale = 1, frag_y_off = 0, pc_scale = 1, pc_off = 0;
};

static bool close_bits(uint32_t a, uint32_t b, float rel, bool exact) {
    if (a == b) return true;
    const float x = F(a), y = F(b);
    if (exact || !std::isfinite(x) || !std::isfinite(y)) return false;
    return std::fabs(x - y) <= rel * std::fmax(1.0f, std::fmax(std::fabs(x), std::fabs(y)));
}

struct RunOpts {
    Sm20Options cg;
    float rel = 2e-4f;
    bool exact = false; // integer results
    uint32_t lanes = 0xf;
    bool quiet = false;
};

using Gen = void (*)(Rng&, const Module&, Inputs&);

static void gen_default(Rng& r, const Module& m, Inputs& in) {
    in.v.assign(m.inputs.size() * 16, 0);
    for (size_t i = 0; i < m.inputs.size(); ++i)
        for (unsigned c = 0; c < 4; ++c)
            for (unsigned l = 0; l < 4; ++l) {
                uint32_t& x = in.v[(i * 4 + c) * 4 + l];
                switch (m.inputs[i].sem) {
                case Sem::kVertexId:
                case Sem::kInstanceId: x = r.next() & 0xffff; break;
                case Sem::kFrontFace: x = (r.next() & 1) ? ~0u : 0u; break;
                default: x = U(r.f(-2.0f, 2.0f)); break;
                }
            }
    for (unsigned l = 0; l < 4; ++l) in.inv_w[l] = r.f(0.25f, 2.0f);
}

// Runs module m through the IR interpreter and through sm20_compile + simulator; compares outputs
static bool diff_run(const char* name, const Module& m, Gen gen, unsigned trials, const RunOpts& o,
                     const std::vector<uint8_t>* cbufs = nullptr, Sm20Program* out_prog = nullptr) {
    const char* err = nullptr;
    if (!ir::validate(m, &err)) {
        CHECK(false, "%s: invalid module: %s", name, err);
        return false;
    }
    Sm20Program prog;
    if (!sm20_compile(m, o.cg, prog, &err)) {
        CHECK(false, "%s: compile failed: %s", name, err);
        return false;
    }
    if (const char* dir = getenv("SM20_DUMP")) { // instructions only (SPH skipped) for envydis -m gf100 -i
        static unsigned seq;
        char path[512];
        snprintf(path, sizeof(path), "%s/%05u_", dir, seq++);
        size_t n = strlen(path);
        for (const char* c = name; *c && n + 5 < sizeof(path); ++c) path[n++] = (isalnum(*c) || *c == '_') ? *c : '-';
        snprintf(path + n, sizeof(path) - n, ".bin");
        if (FILE* f = fopen(path, "wb")) {
            fwrite(prog.code.data() + 20, 4, prog.code.size() - 20, f);
            fclose(f);
        }
    }
    ir::interp::Program* ip = ir::interp::create(m);
    ir::interp::Machine im;
    CHECK(ip && im.bind(ip), "%s: interp bind", name);
    if (!ip) return false;
    im.set_tex(ir_tex, nullptr);
    const bool fp = m.stage == Stage::kFragment;
    Rng rng{0x9e3779b97f4a7c15ull ^ uint64_t(std::strlen(name)) * 0x100000001b3ull};
    bool ok = true;
    for (unsigned trial = 0; trial < trials && ok; ++trial) {
        Inputs in;
        gen(rng, m, in);
        if (trial & 1) in.frag_y_scale = -1, in.frag_y_off = 480, in.pc_scale = -1, in.pc_off = 1;
        sim::Machine sm;
        sm.fragment = fp;
        sm.fallthrough_first = (trial >> 1) & 1;
        sm.tex = hw_tex;
        // c[0] driver constants and c[b + 1] module buffers
        sm.cbuf[0].assign(256, 0);
        const float c0[8] = {640, 480, 1.0f / 640, 1.0f / 480, in.frag_y_scale, in.frag_y_off, in.pc_scale, in.pc_off};
        std::memcpy(sm.cbuf[0].data(), c0, sizeof(c0));
        for (size_t b = 0; b < m.cbufs.size(); ++b) {
            const auto& cb = m.cbufs[b];
            std::vector<uint8_t> bytes(cb.vec4s * 16);
            if (cbufs && cbufs[b].size()) std::memcpy(bytes.data(), cbufs[b].data(), std::min(bytes.size(), cbufs[b].size()));
            sm.cbuf[cb.binding + 1] = bytes;
            im.set_cbuf(cb.binding, bytes.data(), bytes.size());
        }
        for (size_t i = 0; i < m.inputs.size(); ++i) {
            const ir::Io& io = m.inputs[i];
            const uint32_t base = sm20_attr_addr(m.stage, false, io.sem, io.index);
            for (unsigned c = 0; c < 4; ++c)
                for (unsigned l = 0; l < 4; ++l) {
                    uint32_t v = in.v[(i * 4 + c) * 4 + l];
                    uint32_t hw = v;
                    if (fp && io.sem == Sem::kFragCoord) {
                        if (c == 3) v = hw = U(in.inv_w[l]);
                        if (c == 1) v = U(F(hw) * in.frag_y_scale + in.frag_y_off);
                    } else if (fp && io.sem == Sem::kPointCoord) {
                        if (c == 1) v = U(F(hw) * in.pc_scale + in.pc_off);
                    } else if (fp && io.sem != Sem::kFrontFace && io.interp == Interp::kSmooth &&
                               !(io.sem == Sem::kColor && o.cg.flatshade)) {
                        hw = U(F(v) * in.inv_w[l]);
                        v = U(F(hw) * (1.0f / in.inv_w[l]));
                    }
                    im.in(uint32_t(i))->v[c][l] = v;
                    if (c * 4 + base < 0x400) sm.attr_in[l][base / 4 + c] = hw;
                }
        }
        if (fp)
            for (unsigned l = 0; l < 4; ++l) sm.attr_in[l][0x7c / 4] = U(in.inv_w[l]);
        const uint32_t done = im.run(o.lanes, fp);
        if (!sm.run(prog.code.data(), prog.code.size(), o.lanes)) {
            CHECK(false, "%s: sim error: %s at %04x: %016llx", name, sm.error, sm.last_pc, (unsigned long long)sm.last);
            ok = false;
            break;
        }
        const uint32_t hw_done = o.lanes & ~sm.killed;
        CHECK(done == hw_done, "%s trial %u: completed lanes ir %x hw %x", name, trial, done, hw_done);
        // FP output registers: colours in render target order, depth after them
        unsigned ncol = 0;
        for (unsigned rt = 0; rt < 8; ++rt)
            for (const auto& io : m.outputs) ncol += (io.sem == Sem::kColor && io.index == rt) || (io.sem == Sem::kColor1 && rt == 1);
        for (size_t oi = 0; oi < m.outputs.size(); ++oi) {
            const ir::Io& io = m.outputs[oi];
            unsigned rank = 0;
            const unsigned ci = io.sem == Sem::kColor1 ? 1 : io.index;
            if (fp && (io.sem == Sem::kColor || io.sem == Sem::kColor1))
                for (const auto& x : m.outputs) rank += (x.sem == Sem::kColor && x.index < ci) || (x.sem == Sem::kColor1 && 1 < ci);
            const unsigned ncomp = (io.sem == Sem::kDepth || io.sem == Sem::kPointSize || io.sem == Sem::kFog) ? 1 : 4;
            for (unsigned c = 0; c < ncomp; ++c)
                for (unsigned l = 0; l < 4; ++l) {
                    if (!((done >> l) & 1)) continue;
                    bool written = false;
                    for (const auto& ins : m.code) written |= ins.dst.file == File::kOutput && ins.dst.index == oi && ((ins.dst.mask >> c) & 1);
                    if (!written) continue;
                    const uint32_t want = im.out(uint32_t(oi))->v[c][l];
                    uint32_t got;
                    if (fp) got = sm.r[l][io.sem == Sem::kDepth ? 4 * ncol : 4 * rank + c];
                    else got = sm.attr_out[l][sm20_attr_addr(m.stage, true, io.sem, io.index) / 4 + c];
                    if (!close_bits(want, got, o.rel, o.exact)) {
                        CHECK(false, "%s trial %u: out %zu.%c lane %u: ir %08x (%g) hw %08x (%g)", name, trial, oi, "xyzw"[c], l,
                              want, double(F(want)), got, double(F(got)));
                        ok = false;
                    }
                }
        }
    }
    if (!o.quiet)
        std::printf("  %-24s insns %4u gprs %2u local %4u spills %u%s\n", name, prog.insns, prog.gprs, prog.local_bytes,
                    prog.spills, ok ? "" : "  MISMATCH");
    ir::interp::destroy(ip);
    if (out_prog) *out_prog = static_cast<Sm20Program&&>(prog);
    return ok;
}

#include "../glsl-test/glsl_cases.h"

// --- IR construction helpers ---
static ir::Src imm4(Module& m, float x, float y, float z, float w) { return ir::msrc(m.imm_f(x, y, z, w)); }
static ir::Src immu(Module& m, uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return ir::msrc(m.imm_u(x, y, z, w)); }
static ir::Src rep(ir::Src s, uint8_t c) { return ir::swizzled(s, ir::swz_rep(c)); }
static ir::Dst sat(ir::Dst d) { d.sat = true; return d; }

static Module vp_transform() {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t pos = m.input(Sem::kGeneric, 0), col = m.input(Sem::kGeneric, 3), tc = m.input(Sem::kGeneric, 1);
    const uint32_t vid = m.input(Sem::kVertexId);
    const uint32_t opos = m.output(Sem::kPosition), ocol = m.output(Sem::kColor), otc = m.output(Sem::kTexCoord, 2);
    const uint32_t ofog = m.output(Sem::kFog, 0, 1), ops = m.output(Sem::kPointSize, 0, 1), ocl = m.output(Sem::kClipDist);
    const uint32_t ogen = m.output(Sem::kGeneric, 5);
    m.cbuf(0, 8);
    const uint32_t t = m.temp(2);
    for (uint8_t r = 0; r < 4; ++r) m.emit(Op::kDp4, ir::rdst(t, uint8_t(1u << r)), ir::isrc(pos), ir::csrc(0, r));
    m.emit(Op::kMov, ir::odst(opos), ir::rsrc(t));
    m.emit(Op::kMov, sat(ir::odst(ocol)), ir::isrc(col, ir::swz(2, 1, 0, 3)));
    m.emit(Op::kMad, ir::odst(otc, 0x3), ir::isrc(tc), ir::csrc(0, 4), ir::csrc(0, 5));
    m.emit(Op::kMov, ir::odst(otc, 0xc), imm4(m, 0, 0, 0, 1));
    m.emit(Op::kMov, ir::odst(ofog, 1), ir::abs(rep(ir::rsrc(t), 2)));
    m.emit(Op::kMul, ir::odst(ops, 1), rep(ir::csrc(0, 6), 0), imm4(m, 3.3f, 0, 0, 0));
    m.emit(Op::kDp4, ir::odst(ocl, 0x3), ir::rsrc(t), ir::csrc(0, 7));
    m.emit(Op::kI2F, ir::rdst(t + 1, 1), ir::isrc(vid));
    m.emit(Op::kMov, ir::odst(ogen), rep(ir::rsrc(t + 1), 0));
    return m;
}

static Module vp_lighting() {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t nrm = m.input(Sem::kGeneric, 2), pos = m.input(Sem::kGeneric, 0);
    const uint32_t ocol = m.output(Sem::kColor), ocol1 = m.output(Sem::kColor, 1), opos = m.output(Sem::kPosition);
    m.cbuf(1, 4);
    const uint32_t n = m.temp(), l = m.temp(), d = m.temp(), s = m.temp();
    m.emit(Op::kDp3, ir::rdst(n, 1), ir::isrc(nrm), ir::isrc(nrm));
    m.emit(Op::kRsq, ir::rdst(n, 1), rep(ir::rsrc(n), 0));
    m.emit(Op::kMul, ir::rdst(n, 7), ir::isrc(nrm), rep(ir::rsrc(n), 0));
    m.emit(Op::kDp3, ir::rdst(l, 1), ir::rsrc(n), ir::csrc(1, 0));
    m.emit(Op::kMax, ir::rdst(d, 1), rep(ir::rsrc(l), 0), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kMax, ir::rdst(s, 1), rep(ir::rsrc(l), 0), imm4(m, 0.001f, 0, 0, 0));
    m.emit(Op::kPow, ir::rdst(s, 1), rep(ir::rsrc(s), 0), rep(ir::csrc(1, 3), 3));
    m.emit(Op::kMad, sat(ir::odst(ocol)), rep(ir::rsrc(d), 0), ir::csrc(1, 1), ir::csrc(1, 2));
    m.emit(Op::kMul, ir::odst(ocol1), rep(ir::rsrc(s), 0), ir::csrc(1, 3));
    m.emit(Op::kMov, ir::odst(opos), ir::isrc(pos));
    return m;
}

// Float ALU ops with modifiers, swizzles and immediates of both encodings
static Module fp_alu2(unsigned which) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1, Interp::kNoPerspective);
    const uint32_t pa = m.input(Sem::kTexCoord, 0);
    m.cbuf(0, 2);
    uint32_t o[8];
    for (uint8_t i = 0; i < 8; ++i) o[i] = m.output(Sem::kColor, i);
    const ir::Src A = ir::isrc(a), B = ir::isrc(b, ir::swz(1, 3, 0, 2)), P = ir::abs(ir::isrc(pa));
    const ir::Src I1 = imm4(m, 0.5f, -2.0f, 1.0f / 3.0f, 1e3f); // 1/3 needs the 32-bit form
    switch (which) {
    case 0:
        m.emit(Op::kAdd, ir::odst(o[0]), A, B);
        m.emit(Op::kAdd, ir::odst(o[1]), ir::neg(A), ir::abs(B));
        m.emit(Op::kMul, ir::odst(o[2]), ir::neg(A), I1);
        m.emit(Op::kMul, sat(ir::odst(o[3])), ir::abs(A), ir::csrc(0, 1));
        m.emit(Op::kMad, ir::odst(o[4]), A, B, I1);
        m.emit(Op::kMad, ir::odst(o[5]), ir::neg(A), ir::csrc(0, 0), ir::abs(B));
        m.emit(Op::kMad, ir::odst(o[6]), ir::abs(A), B, ir::csrc(0, 1));
        m.emit(Op::kDiv, ir::odst(o[7]), A, ir::isrc(pa));
        break;
    case 1:
        m.emit(Op::kMin, ir::odst(o[0]), A, ir::neg(B));
        m.emit(Op::kMax, sat(ir::odst(o[1])), ir::abs(A), I1);
        m.emit(Op::kDp2, ir::odst(o[2], 0x5), A, B);
        m.emit(Op::kDp3, ir::odst(o[3]), ir::neg(A), I1);
        m.emit(Op::kDp4, sat(ir::odst(o[4], 0x2)), A, ir::csrc(0, 0));
        m.emit(Op::kRcp, ir::odst(o[5]), P);
        m.emit(Op::kRsq, ir::odst(o[6]), P);
        m.emit(Op::kSqrt, ir::odst(o[7]), P);
        break;
    case 2:
        m.emit(Op::kLog2, ir::odst(o[0]), P);
        m.emit(Op::kExp2, ir::odst(o[1]), ir::neg(A));
        m.emit(Op::kPow, ir::odst(o[2]), P, B);
        m.emit(Op::kSin, ir::odst(o[3]), A);
        m.emit(Op::kCos, sat(ir::odst(o[4])), ir::neg(B));
        m.emit(Op::kFloor, ir::odst(o[5]), ir::neg(A));
        m.emit(Op::kCeil, ir::odst(o[6]), B);
        m.emit(Op::kFract, ir::odst(o[7]), ir::neg(ir::abs(A)));
        break;
    case 3:
        m.emit(Op::kTrunc, ir::odst(o[0]), A);
        m.emit(Op::kRound, ir::odst(o[1]), imm4(m, 0.5f, 1.5f, -2.5f, 2.4f));
        m.emit(Op::kRound, ir::odst(o[2]), ir::neg(B));
        m.emit(Op::kSign, ir::odst(o[3]), A);
        m.emit(Op::kSlt, ir::odst(o[4]), A, B);
        m.emit(Op::kSge, ir::odst(o[5]), I1, A);
        m.emit(Op::kSne, ir::odst(o[6]), A, ir::csrc(0, 0));
        m.emit(Op::kSel, ir::odst(o[7]), ir::Src{File::kOutput, ir::kSwzId, false, false, 0, 0, o[4], ir::kNoRel}, ir::neg(A), B);
        break;
    default: {
        const uint32_t t = m.temp(3);
        m.emit(Op::kSeq, ir::rdst(t), A, rep(A, 0));
        m.emit(Op::kSle, ir::rdst(t + 1), B, imm4(m, 0, 0.5f, -1, 2));
        m.emit(Op::kSgt, ir::rdst(t + 2), ir::abs(A), ir::csrc(0, 1));
        m.emit(Op::kSel, sat(ir::odst(o[0])), ir::rsrc(t), A, I1);
        m.emit(Op::kSel, ir::odst(o[1]), ir::rsrc(t + 1), ir::csrc(0, 0), ir::neg(B));
        m.emit(Op::kSel, ir::odst(o[2]), immu(m, 0, 1, 0, 1), A, B);
        m.emit(Op::kMov, ir::odst(o[3]), ir::rsrc(t + 2));
        m.emit(Op::kMov, sat(ir::odst(o[4])), ir::neg(B));
        m.emit(Op::kMov, ir::odst(o[5]), ir::abs(ir::csrc(0, 1, ir::swz(3, 2, 1, 0))));
        m.emit(Op::kAdd, ir::odst(o[6]), I1, imm4(m, 1, 2, 3, 4));
        m.emit(Op::kMov, ir::odst(o[7]), rep(I1, 2));
        break;
    }
    }
    return m;
}

static void gen_cbuf_alu(std::vector<uint8_t>* cb) {
    const float v[8] = {0.75f, -1.25f, 2.0f, 0.1f, -0.6f, 0.3f, 1.7f, -3.0f};
    cb[0].assign(32, 0);
    std::memcpy(cb[0].data(), v, sizeof(v));
}

static Module int_ops(unsigned which) {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1);
    uint32_t o[8];
    for (uint8_t i = 0; i < 8; ++i) o[i] = m.output(Sem::kGeneric, i);
    const ir::Src A = ir::isrc(a), B = ir::isrc(b, ir::swz(2, 0, 3, 1));
    const ir::Src K = immu(m, 7, 0xfffffff0u, 0x12345678u, 33);
    switch (which) {
    case 0:
        m.emit(Op::kIAdd, ir::odst(o[0]), A, B);
        m.emit(Op::kISub, ir::odst(o[1]), A, K);
        m.emit(Op::kIMul, ir::odst(o[2]), A, B);
        m.emit(Op::kINeg, ir::odst(o[3]), A);
        m.emit(Op::kIAbs, ir::odst(o[4]), B);
        m.emit(Op::kIMin, ir::odst(o[5]), A, B);
        m.emit(Op::kUMax, ir::odst(o[6]), A, K);
        m.emit(Op::kIMul, ir::odst(o[7]), K, A);
        break;
    case 1:
        m.emit(Op::kIDiv, ir::odst(o[0]), A, B);
        m.emit(Op::kUDiv, ir::odst(o[1]), A, B);
        m.emit(Op::kIMod, ir::odst(o[2]), A, B);
        m.emit(Op::kUMod, ir::odst(o[3]), A, B);
        m.emit(Op::kIDiv, ir::odst(o[4]), A, K);
        m.emit(Op::kUMod, ir::odst(o[5]), K, B);
        m.emit(Op::kIMax, ir::odst(o[6]), A, K);
        m.emit(Op::kUMin, ir::odst(o[7]), A, B);
        break;
    case 2:
        m.emit(Op::kShl, ir::odst(o[0]), A, B);
        m.emit(Op::kIShr, ir::odst(o[1]), A, B);
        m.emit(Op::kUShr, ir::odst(o[2]), A, K);
        m.emit(Op::kAnd, ir::odst(o[3]), A, K);
        m.emit(Op::kOr, ir::odst(o[4]), A, B);
        m.emit(Op::kXor, ir::odst(o[5]), K, B);
        m.emit(Op::kNot, ir::odst(o[6]), A);
        m.emit(Op::kShl, ir::odst(o[7]), K, A);
        break;
    case 3:
        m.emit(Op::kILt, ir::odst(o[0]), A, B);
        m.emit(Op::kIGe, ir::odst(o[1]), A, K);
        m.emit(Op::kIEq, ir::odst(o[2]), A, rep(A, 0));
        m.emit(Op::kINe, ir::odst(o[3]), K, B);
        m.emit(Op::kULt, ir::odst(o[4]), A, B);
        m.emit(Op::kUGe, ir::odst(o[5]), K, A);
        m.emit(Op::kI2F, ir::odst(o[6]), A);
        m.emit(Op::kU2F, ir::odst(o[7]), B);
        break;
    default: {
        const uint32_t t = m.temp();
        m.emit(Op::kI2F, ir::rdst(t), A);
        m.emit(Op::kMul, ir::rdst(t), ir::rsrc(t), imm4(m, 0.37f, -1.5f, 1e-3f, 3e9f));
        m.emit(Op::kF2I, ir::odst(o[0]), ir::rsrc(t));
        m.emit(Op::kF2U, ir::odst(o[1]), ir::rsrc(t));
        m.emit(Op::kF2I, ir::odst(o[2]), ir::neg(ir::rsrc(t)));
        m.emit(Op::kF2U, ir::odst(o[3]), imm4(m, -1.0f, 4294967296.0f, 65536.5f, 0.0f));
        m.emit(Op::kF2I, ir::odst(o[4]), imm4(m, 3e9f, -3e9f, 0.99f, -0.99f));
        m.emit(Op::kMov, ir::odst(o[5]), K);
        m.emit(Op::kSel, ir::odst(o[6]), A, K, B);
        m.emit(Op::kIAdd, ir::odst(o[7]), immu(m, 0x7ffff, 0xfff80000u, 0x80000, 1), A);
        break;
    }
    }
    return m;
}

static void gen_int(Rng& r, const Module& m, Inputs& in) {
    in.v.assign(m.inputs.size() * 16, 0);
    for (size_t i = 0; i < in.v.size(); ++i) {
        const uint32_t k = r.next();
        switch (k % 8) {
        case 0: in.v[i] = 0; break;
        case 1: in.v[i] = 0x80000000u; break;
        case 2: in.v[i] = 0xffffffffu; break;
        case 3: in.v[i] = r.next() % 64; break;
        case 4: in.v[i] = 0u - (r.next() % 1000); break;
        default: in.v[i] = r.next(); break;
        }
    }
}

// Divergent control flow: nested if/else, loops with break/continue, return and kill
static Module fp_flow(unsigned which) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1);
    const uint32_t o = m.output(Sem::kColor), o1 = m.output(Sem::kColor, 2);
    const uint32_t t = m.temp(4);
    const ir::Src A = ir::isrc(a), B = ir::isrc(b);
    m.emit(Op::kMov, ir::odst(o), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kMov, ir::odst(o1), A);
    switch (which) {
    case 0: // nested if / else
        m.emit(Op::kSlt, ir::rdst(t, 1), rep(A, 0), imm4(m, 0, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t), 0));
        m.emit(Op::kAdd, ir::odst(o, 1), rep(A, 1), imm4(m, 1, 0, 0, 0));
        m.emit(Op::kSlt, ir::rdst(t, 2), rep(A, 1), imm4(m, 0, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t), 1));
        m.emit(Op::kMov, ir::odst(o, 2), imm4(m, 5, 0, 0, 0));
        m.emit(Op::kElse);
        m.emit(Op::kMul, ir::odst(o, 2), rep(B, 2), rep(A, 1));
        m.emit(Op::kEndIf);
        m.emit(Op::kElse);
        m.emit(Op::kMul, ir::odst(o, 1), rep(B, 0), imm4(m, 2, 0, 0, 0));
        m.emit(Op::kSgt, ir::rdst(t, 2), rep(B, 1), imm4(m, 0.5f, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t), 1));
        m.emit(Op::kMov, ir::odst(o, 8), imm4(m, 7, 7, 7, 7));
        m.emit(Op::kEndIf);
        m.emit(Op::kEndIf);
        m.emit(Op::kAdd, ir::odst(o, 4), ir::Src{File::kOutput, ir::swz_rep(0), false, false, 0, 0, o, ir::kNoRel}, imm4(m, 1, 1, 1, 1));
        break;
    case 1: { // loop: i < n with continue on odd values and break on threshold
        m.emit(Op::kMov, ir::rdst(t, 1), immu(m, 0, 0, 0, 0));
        m.emit(Op::kMul, ir::rdst(t + 1, 1), rep(ir::abs(A), 0), imm4(m, 4, 0, 0, 0));
        m.emit(Op::kF2I, ir::rdst(t + 1, 1), rep(ir::rsrc(t + 1), 0));
        m.emit(Op::kLoop);
        m.emit(Op::kIGe, ir::rdst(t + 2, 1), rep(ir::rsrc(t), 0), rep(ir::rsrc(t + 1), 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kIAdd, ir::rdst(t, 1), rep(ir::rsrc(t), 0), immu(m, 1, 0, 0, 0));
        m.emit(Op::kAnd, ir::rdst(t + 2, 1), rep(ir::rsrc(t), 0), immu(m, 1, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
        m.emit(Op::kCont);
        m.emit(Op::kEndIf);
        m.emit(Op::kAdd, ir::odst(o, 1), ir::Src{File::kOutput, ir::swz_rep(0), false, false, 0, 0, o, ir::kNoRel}, rep(B, 1));
        m.emit(Op::kSgt, ir::rdst(t + 3, 1), ir::Src{File::kOutput, ir::swz_rep(0), false, false, 0, 0, o, ir::kNoRel},
               imm4(m, 3, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t + 3), 0));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kEndLoop);
        m.emit(Op::kI2F, ir::odst(o, 2), rep(ir::rsrc(t), 0));
        break;
    }
    case 2: { // nested loops, early return and kill
        m.emit(Op::kMov, ir::rdst(t, 3), immu(m, 0, 0, 0, 0));
        m.emit(Op::kLoop);
        m.emit(Op::kUGe, ir::rdst(t + 2, 1), rep(ir::rsrc(t), 0), immu(m, 3, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kMov, ir::rdst(t, 2), immu(m, 0, 0, 0, 0));
        m.emit(Op::kLoop);
        m.emit(Op::kUGe, ir::rdst(t + 2, 1), rep(ir::rsrc(t), 1), rep(ir::rsrc(t), 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kAdd, ir::odst(o, 1), ir::Src{File::kOutput, ir::swz_rep(0), false, false, 0, 0, o, ir::kNoRel}, rep(A, 2));
        m.emit(Op::kIAdd, ir::rdst(t, 2), rep(ir::rsrc(t), 1), immu(m, 1, 1, 1, 1));
        m.emit(Op::kEndLoop);
        m.emit(Op::kIAdd, ir::rdst(t, 1), rep(ir::rsrc(t), 0), immu(m, 1, 0, 0, 0));
        m.emit(Op::kEndLoop);
        m.emit(Op::kSgt, ir::rdst(t + 3, 1), rep(B, 0), imm4(m, 1.2f, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t + 3), 0));
        m.emit(Op::kMov, ir::odst(o, 2), imm4(m, 9, 9, 9, 9));
        m.emit(Op::kRet);
        m.emit(Op::kEndIf);
        m.emit(Op::kSlt, ir::rdst(t + 3, 1), rep(B, 1), imm4(m, -1.0f, 0, 0, 0));
        m.emit(Op::kKill, {}, rep(ir::rsrc(t + 3), 0));
        m.emit(Op::kMov, ir::odst(o, 4), rep(B, 2));
        break;
    }
    default: { // unconditional kill inside a branch, loop with only a break
        m.emit(Op::kSlt, ir::rdst(t, 1), rep(A, 3), imm4(m, -1.5f, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t), 0));
        m.emit(Op::kKill);
        m.emit(Op::kEndIf);
        m.emit(Op::kMov, ir::rdst(t + 1), A);
        m.emit(Op::kLoop);
        m.emit(Op::kMul, ir::rdst(t + 1), ir::rsrc(t + 1), imm4(m, 1.5f, 1.5f, 1.5f, 1.5f));
        m.emit(Op::kSgt, ir::rdst(t + 2, 1), rep(ir::abs(ir::rsrc(t + 1)), 0), imm4(m, 5, 0, 0, 0));
        m.emit(Op::kSlt, ir::rdst(t + 2, 2), rep(ir::abs(ir::rsrc(t + 1)), 0), imm4(m, 0.05f, 0, 0, 0));
        m.emit(Op::kOr, ir::rdst(t + 2, 1), rep(ir::rsrc(t + 2), 0), rep(ir::rsrc(t + 2), 1));
        m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kEndLoop);
        m.emit(Op::kMov, ir::odst(o), ir::rsrc(t + 1));
        break;
    }
    }
    return m;
}

// Temp arrays with relative indexing (local memory) and relative constant access
static Module vp_arrays() {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t a = m.input(Sem::kGeneric, 0), idx = m.input(Sem::kGeneric, 1);
    const uint32_t o = m.output(Sem::kGeneric, 0), o1 = m.output(Sem::kGeneric, 1), o2 = m.output(Sem::kGeneric, 2);
    m.cbuf(2, 16);
    const uint32_t arr = m.temp(8), t = m.temp(2);
    m.array(arr, 8);
    for (uint32_t k = 0; k < 8; ++k) m.emit(Op::kMul, ir::rdst(arr + k), ir::isrc(a), imm4(m, float(k), float(k) + 0.5f, -float(k), 1));
    m.emit(Op::kAnd, ir::rdst(t), ir::isrc(idx), immu(m, 7, 15, 0xffff, 3)); // .y may run out of range (8..15)
    ir::Dst d = ir::rdst(arr + 1, 0x5);
    d.rel = t, d.rel_comp = 3;
    m.emit(Op::kAdd, d, ir::isrc(a), imm4(m, 100, 100, 100, 100));
    ir::Src s = ir::rsrc(arr);
    s.rel = t, s.rel_comp = 0;
    m.emit(Op::kMov, ir::odst(o), s);
    s.rel_comp = 1;
    m.emit(Op::kAdd, ir::odst(o1), s, ir::rsrc(arr + 3));
    ir::Src c = ir::csrc(2, 4);
    c.rel = t, c.rel_comp = 0;
    m.emit(Op::kMov, ir::rdst(t + 1), c);
    m.emit(Op::kMad, ir::odst(o2), ir::rsrc(t + 1), rep(ir::rsrc(arr + 2), 1), ir::csrc(2, 0));
    return m;
}

static void gen_arrays(Rng& r, const Module& m, Inputs& in) {
    gen_default(r, m, in);
    for (unsigned c = 0; c < 4; ++c)
        for (unsigned l = 0; l < 4; ++l) in.v[(1 * 4 + c) * 4 + l] = r.next() % 64;
}

static Module fp_tex(TexTarget tt, Op op, uint8_t mask = 0xf, bool sat_ = false) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t uv = m.input(Sem::kTexCoord, 0), extra = m.input(Sem::kGeneric, 4), dd = m.input(Sem::kGeneric, 5);
    const uint32_t o = m.output(Sem::kColor, 1);
    const uint8_t unit = 3;
    m.sampler(unit, tt);
    const uint32_t t = m.temp(4);
    const TInfo ti = tinfo(tt);
    // coordinates: s0 = uv (xyz), array layer and reference from `extra`
    m.emit(Op::kMov, ir::rdst(t), ir::isrc(uv));
    if (ti.array) m.emit(Op::kMul, ir::rdst(t, uint8_t(1u << ti.nc)), rep(ir::abs(ir::isrc(extra)), 0), imm4(m, 3, 3, 3, 3));
    if (ti.shadow) m.emit(Op::kMov, ir::rdst(t, uint8_t(1u << (ti.nc + ti.array))), rep(ir::isrc(extra), 1));
    if (op == Op::kTxp) m.emit(Op::kAdd, ir::rdst(t, 8), rep(ir::abs(ir::isrc(extra)), 3), imm4(m, 0.5f, 0.5f, 0.5f, 0.5f));
    if (op == Op::kTxf) {
        m.emit(Op::kMul, ir::rdst(t), ir::isrc(uv), imm4(m, 8, 8, 2, 4));
        m.emit(Op::kF2I, ir::rdst(t), ir::rsrc(t));
        m.emit(Op::kAnd, ir::rdst(t + 1), ir::rsrc(t), immu(m, 3, 0, 0, 0));
        if (ti.cube) m.emit(Op::kAnd, ir::rdst(t, 4), ir::rsrc(t), immu(m, 0, 0, 5, 0));
        if (ti.array) m.emit(Op::kAnd, ir::rdst(t, uint8_t(1u << ti.nc)), ir::rsrc(t), immu(m, 3, 3, 3, 3));
    }
    ir::Dst d = ir::odst(o, mask);
    d.sat = sat_;
    ir::Inst* in = nullptr;
    switch (op) {
    case Op::kTex:
    case Op::kTxp: in = &m.emit(op, d, ir::rsrc(t)); break;
    case Op::kTxb: in = &m.emit(op, d, ir::rsrc(t), rep(ir::isrc(extra), 2)); break;
    case Op::kTxl: in = &m.emit(op, d, ir::rsrc(t), rep(ir::abs(ir::isrc(extra)), 2)); break;
    case Op::kTxd: in = &m.emit(op, d, ir::rsrc(t), ir::isrc(dd), ir::isrc(dd, ir::swz(2, 3, 0, 1))); break;
    case Op::kTxf: in = &m.emit(op, d, ir::rsrc(t), rep(ir::rsrc(t + 1), 0)); break;
    case Op::kTxs:
        m.emit(Op::kAnd, ir::rdst(t + 1), ir::isrc(uv), immu(m, 3, 3, 3, 3));
        in = &m.emit(op, d, rep(ir::rsrc(t + 1), 0));
        break;
    default: break;
    }
    in->unit = unit, in->target = tt;
    return m;
}

static void gen_tex(Rng& r, const Module& m, Inputs& in) {
    gen_default(r, m, in);
    for (unsigned c = 0; c < 4; ++c)
        for (unsigned l = 0; l < 4; ++l) {
            in.v[(0 * 4 + c) * 4 + l] = U(r.f(0.1f, 1.0f) * ((r.next() & 1) ? 1.0f : -1.0f)); // away from 0 (cube)
            in.v[(1 * 4 + c) * 4 + l] = U(r.f(0.0f, 1.2f));
        }
}

static Module fp_misc() {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t fc = m.input(Sem::kFragCoord), ff = m.input(Sem::kFrontFace, 0, Interp::kSmooth, 1);
    const uint32_t pc = m.input(Sem::kPointCoord, 0, Interp::kSmooth, 3);
    const uint32_t fl = m.input(Sem::kGeneric, 7, Interp::kFlat), np = m.input(Sem::kTexCoord, 3, Interp::kNoPerspective);
    const uint32_t cen = m.input(Sem::kColor, 1);
    m.inputs[cen].centroid = true;
    const uint32_t fog = m.input(Sem::kFog, 0, Interp::kSmooth, 1);
    const uint32_t o0 = m.output(Sem::kColor, 0), o3 = m.output(Sem::kColor, 3), od = m.output(Sem::kDepth, 0, 1);
    const uint32_t t = m.temp(2);
    m.emit(Op::kMov, ir::odst(o0), ir::isrc(fc));
    m.emit(Op::kSel, ir::rdst(t), rep(ir::isrc(ff), 0), ir::isrc(pc, ir::swz(0, 1, 0, 1)), ir::isrc(fl));
    m.emit(Op::kAdd, ir::odst(o3), ir::rsrc(t), ir::isrc(np));
    m.emit(Op::kMad, ir::odst(o3, 0x8), ir::isrc(cen), rep(ir::isrc(fog), 0), ir::isrc(fl));
    m.emit(Op::kDdx, ir::rdst(t + 1, 0x3), ir::isrc(np, ir::swz(0, 1, 0, 1)));
    m.emit(Op::kMul, ir::rdst(t + 1, 0x3), ir::rsrc(t + 1), ir::isrc(np));
    m.emit(Op::kDdy, ir::rdst(t + 1, 0x4), rep(ir::rsrc(t + 1), 0));
    m.emit(Op::kAdd, sat(ir::odst(od, 1)), rep(ir::rsrc(t + 1), 2), rep(ir::isrc(fc), 2));
    return m;
}

// Dual source blending: the second colour lands in the registers of render target 1
static Module fp_dual() {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t g = m.input(Sem::kGeneric, 0);
    const uint32_t o0 = m.output(Sem::kColor, 0), o1 = m.output(Sem::kColor1, 0);
    m.emit(Op::kMov, ir::odst(o1), ir::isrc(g, ir::swz(3, 2, 1, 0)));
    m.emit(Op::kAdd, ir::odst(o0), ir::isrc(g), imm4(m, 1, 2, 3, 4));
    return m;
}

static void gen_misc(Rng& r, const Module& m, Inputs& in) {
    gen_default(r, m, in);
    for (unsigned l = 0; l < 4; ++l) { // quad layout: lane = x + 2 y
        in.v[(0 * 4 + 0) * 4 + l] = U(100.5f + float(l & 1));
        in.v[(0 * 4 + 1) * 4 + l] = U(50.5f + float(l >> 1));
    }
}

// Many simultaneously live values: forces spilling with a lowered register limit
static Module vp_pressure(unsigned live) {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t a = m.input(Sem::kGeneric, 0), o = m.output(Sem::kGeneric, 0);
    const uint32_t t = m.temp(live + 1);
    for (uint32_t k = 0; k < live; ++k) m.emit(Op::kMad, ir::rdst(t + k), ir::isrc(a), imm4(m, float(k), 1, 2, 3), rep(ir::isrc(a), k & 3));
    m.emit(Op::kMov, ir::rdst(t + live), imm4(m, 0, 0, 0, 0));
    for (uint32_t k = 0; k < live; ++k)
        m.emit(Op::kMad, ir::rdst(t + live), ir::rsrc(t + k), ir::rsrc(t + (k * 7 + 3) % live), ir::rsrc(t + live));
    m.emit(Op::kMov, ir::odst(o), ir::rsrc(t + live));
    return m;
}

// Random structured programs: float data flow into outputs, control flow from inputs and integer counters only
struct RandProg {
    Module m;
    Rng r;
    uint32_t in0 = 0, in1 = 0, t0 = 0, nt = 0, cnt0 = 0, depth = 0, ncnt = 0;
    ir::Src fsrc() {
        const uint32_t k = r.next() % 8;
        ir::Src s = k < 5 ? ir::rsrc(t0 + r.next() % nt) : k < 7 ? ir::isrc(k == 5 ? in0 : in1)
                                                                 : imm4(m, r.f(-2, 2), r.f(-2, 2), 0.5f, -1.25f);
        s.swizzle = uint8_t(r.next());
        if (r.next() % 4 == 0) s.neg = true;
        if (r.next() % 6 == 0) s.abs = true;
        return s;
    }
    ir::Dst fdst() {
        ir::Dst d = ir::rdst(t0 + r.next() % nt, uint8_t(1 + r.next() % 15));
        d.sat = r.next() % 8 == 0;
        return d;
    }
    void ops(unsigned n) {
        static const Op kOps[] = {Op::kAdd, Op::kMul, Op::kMin, Op::kMax, Op::kMov, Op::kFloor, Op::kDp3, Op::kSel};
        for (unsigned i = 0; i < n; ++i) {
            const Op op = kOps[r.next() % 8];
            if (op == Op::kSel) {
                ir::Src c = ir::isrc(in1, uint8_t(r.next()));
                m.emit(op, fdst(), c, fsrc(), fsrc());
            } else if (ir::op_info(op).srcs == 1) {
                m.emit(op, fdst(), fsrc());
            } else {
                m.emit(op, fdst(), fsrc(), fsrc());
            }
        }
    }
    ir::Src cond() { // input sign test as an integer bool
        const uint32_t t = t0 + nt; // scratch temp outside the float set
        m.emit(r.next() & 1 ? Op::kSlt : Op::kSge, ir::rdst(t, 1), ir::isrc(r.next() & 1 ? in0 : in1, ir::swz_rep(uint8_t(r.next() % 4))),
               imm4(m, r.f(-1, 1), 0, 0, 0));
        return ir::rsrc(t, ir::swz_rep(0));
    }
    void block(unsigned budget) {
        while (budget > 0) {
            const uint32_t k = r.next() % 10;
            if (k < 5 || depth >= 3 || (k >= 8 && ncnt >= 32)) {
                ops(1 + r.next() % 3);
                budget = budget > 3 ? budget - 3 : 0;
            } else if (k < 8) {
                ++depth;
                m.emit(Op::kIf, {}, cond());
                block(budget / 2);
                if (r.next() & 1) {
                    m.emit(Op::kElse);
                    block(budget / 3);
                }
                m.emit(Op::kEndIf);
                --depth, budget /= 2;
            } else {
                const uint32_t c = cnt0 + ncnt++;
                const uint32_t lim = 1 + r.next() % 3;
                m.emit(Op::kMov, ir::rdst(c, 1), immu(m, 0, 0, 0, 0));
                ++depth;
                m.emit(Op::kLoop);
                m.emit(Op::kIGe, ir::rdst(c, 2), ir::rsrc(c, ir::swz_rep(0)), immu(m, lim, lim, lim, lim));
                m.emit(Op::kIf, {}, ir::rsrc(c, ir::swz_rep(1)));
                m.emit(Op::kBreak);
                m.emit(Op::kEndIf);
                m.emit(Op::kIAdd, ir::rdst(c, 1), ir::rsrc(c, ir::swz_rep(0)), immu(m, 1, 1, 1, 1));
                block(budget / 2);
                if (r.next() % 3 == 0) {
                    m.emit(Op::kIf, {}, cond());
                    m.emit(r.next() & 1 ? Op::kCont : Op::kBreak);
                    m.emit(Op::kEndIf);
                    block(budget / 4);
                }
                m.emit(Op::kEndLoop);
                --depth, budget /= 2;
            }
        }
    }
    Module build(uint64_t seed, bool fp) {
        r.s = seed;
        m.stage = fp ? Stage::kFragment : Stage::kVertex;
        in0 = m.input(Sem::kGeneric, 0), in1 = m.input(Sem::kGeneric, 1);
        nt = 4 + r.next() % 20;
        t0 = m.temp(nt + 1);
        cnt0 = m.temp(32);
        for (uint32_t k = 0; k < nt; ++k) m.emit(Op::kMul, ir::rdst(t0 + k), ir::isrc(k & 1 ? in1 : in0), imm4(m, r.f(-2, 2), 1, -1, 0.5f));
        block(20 + r.next() % 60);
        const uint32_t no = 1 + r.next() % 3;
        for (uint32_t k = 0; k < no; ++k) {
            const uint32_t o = m.output(fp ? Sem::kColor : Sem::kGeneric, uint8_t(k));
            m.emit(Op::kMov, ir::odst(o), ir::rsrc(t0 + r.next() % nt, uint8_t(r.next())));
        }
        return static_cast<Module&&>(m);
    }
};

static void random_programs(unsigned count) {
    unsigned bad = 0, total_insns = 0, spills = 0;
    for (unsigned i = 0; i < count; ++i) {
        RandProg g;
        const Module m = g.build(0x1234567ull + i * 0x9e3779b97f4a7c15ull, i & 1);
        for (uint32_t gp : {63u, 9u}) {
            RunOpts o;
            o.cg.max_gprs = gp;
            o.quiet = true;
            o.rel = 1e-5f;
            char n[48];
            std::snprintf(n, sizeof(n), "random%u_g%u", i, gp);
            Sm20Program p;
            if (!diff_run(n, m, gen_default, 4, o, nullptr, &p)) ++bad;
            total_insns += p.insns, spills += p.spills;
        }
    }
    std::printf("  %u random programs x 2 register limits: %u failing, %u instructions, %u spilled values\n", count, bad,
                total_insns, spills);
}

// --- SPH and API checks ---
static void sph_checks() {
    Sm20Program p;
    const char* err = nullptr;
    Module vp = vp_transform();
    CHECK(sm20_compile(vp, Sm20Options{}, p, &err), "vp compile: %s", err);
    const uint32_t* h = p.code.data();
    CHECK(h[0] == (0x20061u | 1u << 10) && h[4] == 0xff000, "vp sph header %08x %08x", h[0], h[4]);
    // inputs: generic 0 (a[0x80] -> hdr[6] bits 0..3), generic 1 .xy, generic 3, vertex id hdr[10] bit 31
    CHECK((h[6] & 0xf) == 0xf && (h[6] >> 4 & 0xf) == 0x3 && (h[6] >> 12 & 0xf) == 0xf && (h[10] >> 31) == 1, "vp sph inputs %08x %08x",
          h[6], h[10]);
    // outputs: position 0x70 -> bit (0x1c - 0x10) = 12 of hdr[13]; point size 0x6c -> bit 11; colour 0x280 -> hdr[17] bit 16
    CHECK((h[13] >> 12 & 0xf) == 0xf && (h[13] >> 11 & 1) && (h[17] >> 16 & 0xf) == 0xf, "vp sph outputs %08x %08x", h[13], h[17]);
    // fog 0x2e8 -> a = 0xba - 0x10 = 0xaa -> hdr[18] bit 10; clip 0x2c0 .xy -> hdr[18] bits 0, 1; texcoord 2 0x320 -> a = 0xb8 -> hdr[18] bits 24..27
    CHECK((h[18] >> 10 & 1) && (h[18] & 3) == 3 && (h[18] >> 24 & 0xf) == 0xf, "vp sph outputs2 %08x %08x", h[18], h[19]);
    CHECK(p.attr_mask == 0xb && p.vertex_id && p.point_size && p.clip_mask == 0x3, "vp program info");

    Module fp = fp_misc();
    CHECK(sm20_compile(fp, Sm20Options{}, p, &err), "fp compile: %s", err);
    h = p.code.data();
    CHECK(h[0] == (0x20062u | 5u << 10) && (h[5] >> 28) == 0xf, "fp sph header %08x %08x", h[0], h[5]);
    // generic 7 flat: a = 0xf0 / 4 * 2 = 0x78 -> hdr[4 + 3] = hdr[7] bits 24..31 = 0x55
    CHECK(((h[7] >> 24) & 0xff) == 0x55, "fp flat generic %08x", h[7]);
    // texcoord 3 noperspective: a = (0xcc * 2 - 32) = 0x178 -> hdr[15] bits 24..31 = 0xff (linear 3)
    CHECK(((h[15] >> 24) & 0xff) == 0xff, "fp linear texcoord %08x", h[15]);
    // colour 1 (.w read) perspective: a = 0xa7 * 2 = 0x14e -> hdr[14] bits 14..15 = 2; pointcoord .xy 0x2e0 -> bits 24, 25; fog -> bit 26
    CHECK(((h[14] >> 8) & 0xff) == 0x80 && (h[14] >> 25 & 1) && (h[14] >> 24 & 1) && (h[14] >> 26 & 1), "fp colour / pcoord / fog %08x", h[14]);
    CHECK(h[18] == 0xf00f && h[19] == 0x2 && p.writes_depth && p.color_mask == 0x9, "fp outputs %08x %08x", h[18], h[19]);
    CHECK(p.cbuf_mask == 1, "fp uses driver c0 for the y flip");

    Module fd = fp_dual();
    CHECK(sm20_compile(fd, Sm20Options{}, p, &err), "fp dual compile: %s", err);
    CHECK(p.code[18] == 0xff && p.dual_source && p.color_mask == 0x3, "fp dual outputs %08x", p.code[18]);
    Module fd2 = fp_dual();
    fd2.output(Sem::kColor, 1);
    CHECK(!sm20_compile(fd2, Sm20Options{}, p, &err), "second colour beside colour 1 refused");

    Module fk = fp_flow(2);
    CHECK(sm20_compile(fk, Sm20Options{}, p, &err) && (p.code[0] & 0x8000) && p.kills && !p.early_depth, "kill flag");
    Module va = vp_arrays();
    CHECK(sm20_compile(va, Sm20Options{}, p, &err) && (p.code[0] >> 26 & 1) && p.code[1] == p.local_bytes && p.local_bytes == 128,
          "local memory sph %08x %08x lb %u", p.code[0], p.code[1], p.local_bytes);

    Module bad = vp_transform();
    bad.cbuf(15, 1);
    ir::Inst& in = bad.emit(Op::kMov, ir::odst(0), ir::csrc(15, 0));
    (void)in;
    CHECK(!sm20_compile(bad, Sm20Options{}, p, &err) && err, "cbuf binding 15 rejected");
    Module none;
    none.stage = Stage::kFragment;
    CHECK(sm20_compile(none, Sm20Options{}, p, &err) && p.code[18] == 0xf, "empty fp runs with a colour mask");
    CHECK(sm20_attr_addr(Stage::kVertex, true, Sem::kFog, 0) == 0x2e8 && sm20_attr_addr(Stage::kFragment, false, Sem::kPointCoord, 0) == 0x2e0 &&
              sm20_attr_addr(Stage::kVertex, false, Sem::kInstanceId, 0) == 0x2f8 && sm20_attr_addr(Stage::kFragment, true, Sem::kColor, 0) == ~0u,
          "attribute addresses");
}

// RA invariants on LIR: tuple alignment and no overlapping registers for simultaneously live values
static void ra_checks(const Module& m, const char* name, uint32_t max_gprs) {
    Sm20Options o;
    o.max_gprs = max_gprs;
    cg::Lir L;
    Sm20Program p;
    cg::SphDesc sph;
    sph.in.resize(cg::kAttrWords), sph.out.resize(cg::kAttrWords);
    const char* e = cg::select(m, o, L, p, sph);
    gpu::Vec<uint8_t> phys;
    uint32_t gprs = 0, spills = 0;
    if (!e) e = cg::allocate(L, max_gprs, phys, gprs, spills);
    CHECK(!e, "%s: %s", name, e ? e : "");
    if (e) return;
    // Independent instruction level liveness: live[v] after each instruction by backward iteration over the CFG
    const size_t n = L.code.size(), nv = L.vregs.size();
    std::vector<uint32_t> lab(L.labels, 0);
    for (size_t i = 0; i < n; ++i)
        if (L.code[i].kind == cg::Kind::kLabel) lab[L.code[i].target] = uint32_t(i);
    std::vector<std::vector<bool>> live_in(n + 1, std::vector<bool>(nv, false));
    auto succs = [&](size_t i, size_t* s) -> unsigned {
        const cg::LInst& in = L.code[i];
        unsigned k = 0;
        switch (in.kind) {
        case cg::Kind::kBra:
        case cg::Kind::kBrk:
        case cg::Kind::kCont:
        case cg::Kind::kSync:
            s[k++] = lab[in.target];
            if (in.predicated()) s[k++] = i + 1;
            break;
        case cg::Kind::kExit: break;
        default: s[k++] = i + 1; break;
        }
        return k;
    };
    for (bool ch = true; ch;) {
        ch = false;
        for (size_t i = n; i-- > 0;) {
            const cg::LInst& in = L.code[i];
            std::vector<bool> out(nv, false);
            size_t s[2];
            for (unsigned k = 0, c = succs(i, s); k < c; ++k)
                if (s[k] < n)
                    for (size_t v = 0; v < nv; ++v) out[v] = out[v] || live_in[s[k]][v];
            for (unsigned sl = 0; sl < cg::kSlots; ++sl)
                if (in.slot[sl].v != cg::kNoV && ((in.defs >> sl) & 1) && !in.partial && !in.predicated()) out[in.slot[sl].v] = false;
            for (unsigned sl = 0; sl < cg::kSlots; ++sl)
                if (in.slot[sl].v != cg::kNoV && (!((in.defs >> sl) & 1) || in.partial || in.predicated())) out[in.slot[sl].v] = true;
            for (uint32_t k = 0; k < in.imp_n; ++k) out[L.imp[in.imp_off + k]] = true;
            if (out != live_in[i]) live_in[i] = out, ch = true;
        }
    }
    // At each instruction: registers of values live after it (and its defs) must not overlap
    auto regs = [&](uint32_t v, uint64_t& mask) {
        const uint32_t sz = L.vregs[v].size, base = phys[v];
        for (uint32_t k = 0; k < sz; ++k) mask |= 1ull << (base + k);
        return sz;
    };
    unsigned bad = 0;
    for (size_t v = 0; v < nv; ++v) {
        const uint32_t sz = L.vregs[v].size;
        if (sz > 1 && phys[v] % (sz > 2 ? 4 : sz)) ++bad;
    }
    CHECK(!bad, "%s: %u unaligned tuples", name, bad);
    unsigned conflicts = 0;
    for (size_t i = 0; i < n; ++i) {
        const cg::LInst& in = L.code[i];
        std::vector<bool> after(nv, false);
        size_t s[2];
        for (unsigned k = 0, c = succs(i, s); k < c; ++k)
            if (s[k] < n)
                for (size_t v = 0; v < nv; ++v) after[v] = after[v] || live_in[s[k]][v];
        for (unsigned sl = 0; sl < cg::kSlots; ++sl)
            if (in.slot[sl].v != cg::kNoV && ((in.defs >> sl) & 1)) after[in.slot[sl].v] = true;
        if (in.early_clobber)
            for (unsigned sl = 0; sl < cg::kSlots; ++sl)
                if (in.slot[sl].v != cg::kNoV) after[in.slot[sl].v] = true;
        uint64_t used = 0;
        for (size_t v = 0; v < nv; ++v) {
            if (!after[v]) continue;
            uint64_t mk = 0;
            regs(uint32_t(v), mk);
            if (used & mk) ++conflicts;
            used |= mk;
        }
    }
    CHECK(!conflicts, "%s: %u register conflicts", name, conflicts);
    std::printf("  ra %-21s vregs %5zu insts %5zu gprs %2u spills %u\n", name, nv, n, gprs, spills);
}

// ---- compute on the simulator: one block of four threads, storage buffers in one g[] arena ----
struct CsRun {
    sim::Machine sm;
    Sm20Program prog;
    std::vector<uint64_t> va;
    std::vector<uint32_t> bytes;
    bool ok = false;

    // Buffers back to back with 64 canary bytes between them, the first at va0; c[0] carries their info
    CsRun(const char* name, const Module& m, uint64_t va0, std::initializer_list<uint32_t> sizes) {
        const char* err = nullptr;
        if (!ir::validate(m, &err)) {
            CHECK(false, "%s: invalid module: %s", name, err);
            return;
        }
        if (!sm20_compile(m, Sm20Options{}, prog, &err)) {
            CHECK(false, "%s: compile failed: %s", name, err);
            return;
        }
        if (const char* dir = getenv("SM20_DUMP")) { // compute code has no SPH
            char path[512];
            snprintf(path, sizeof(path), "%s/cs_%s.bin", dir, name);
            if (FILE* f = fopen(path, "wb")) fwrite(prog.code.data(), 4, prog.code.size(), f), fclose(f);
        }
        sm.compute = true, sm.local_bytes = prog.local_bytes;
        sm.global_base = va0 - 64;
        uint64_t at = va0;
        for (uint32_t n : sizes) va.push_back(at), bytes.push_back(n), at += (n + 3) / 4 * 4 + 64;
        sm.global.assign(at - sm.global_base, 0xa5);
        sm.cbuf[0].assign(0x120, 0);
        for (size_t b = 0; b < va.size(); ++b) {
            const uint32_t w[3] = {uint32_t(va[b]), uint32_t(va[b] >> 32), bytes[b] & ~3u};
            std::memcpy(&sm.cbuf[0][kSm20BufInfo + 16 * b], w, sizeof(w));
            for (uint32_t i = 0; i < bytes[b]; ++i) sm.global[va[b] - sm.global_base + i] = 0;
        }
        sm.shared.assign((m.shared_bytes + 3) / 4 * 4, 0x5a);
        for (unsigned l = 0; l < 4; ++l) {
            const uint32_t* ls = m.local_size;
            sm.tid[l][0] = l % ls[0], sm.tid[l][1] = l / ls[0] % ls[1], sm.tid[l][2] = l / (ls[0] * ls[1]);
        }
        for (unsigned c = 0; c < 3; ++c) sm.ntid[c] = m.local_size[c];
        ok = true;
    }
    uint32_t word(size_t b, uint32_t i) const {
        uint32_t v;
        std::memcpy(&v, &sm.global[va[b] - sm.global_base + 4 * i], 4);
        return v;
    }
    void set(size_t b, uint32_t i, uint32_t v) { std::memcpy(&sm.global[va[b] - sm.global_base + 4 * i], &v, 4); }
    bool canaries() const { // nothing outside the buffers changed
        for (size_t i = 0; i < sm.global.size(); ++i) {
            const uint64_t a = sm.global_base + i;
            bool in = false;
            for (size_t b = 0; b < va.size(); ++b) in |= a >= va[b] && a < va[b] + bytes[b];
            if (!in && sm.global[i] != 0xa5) return std::printf("  canary at %llx: %02x\n", (unsigned long long)a, sm.global[i]), false;
        }
        return true;
    }
    bool run(const char* name, uint32_t lanes = 0xf) {
        if (!ok) return false;
        const bool r = sm.run(prog.code.data(), prog.code.size(), lanes);
        CHECK(r, "%s: sim: %s (pc %u, %016llx)", name, sm.error ? sm.error : "?", sm.last_pc, (unsigned long long)sm.last);
        return r;
    }
};

static ir::Inst& cs_store(Module& m, uint8_t buf, ir::Src addr, ir::Src v, uint8_t mask = 1) {
    ir::Dst d;
    d.mask = mask;
    ir::Inst& in = m.emit(Op::kStG, d, addr, v);
    in.unit = buf;
    return in;
}

// System values: global id, local id, group, group count and local index, five words per thread
static void cs_ids(uint32_t lx, uint32_t ly) {
    Module m;
    m.stage = Stage::kCompute;
    m.local_size[0] = lx, m.local_size[1] = ly;
    m.sbuf(0, true);
    const uint32_t gi = m.input(Sem::kGlobalId), li = m.input(Sem::kLocalId), gr = m.input(Sem::kGroupId);
    const uint32_t ng = m.input(Sem::kNumGroups), lx_ = m.input(Sem::kLocalIndex, 0, Interp::kSmooth, 1);
    const uint32_t t = m.temp(1);
    // slot = local index * 32 bytes; words: gid.x, gid.y, lid.x, lid.y, group.x, group.y, groups.y, local index
    m.emit(ir::Op::kShl, ir::rdst(t, 1), ir::isrc(lx_), ir::msrc(m.imm_u(5, 0, 0, 0)));
    const uint32_t k4 = m.imm_u(4, 8, 12, 16);
    const ir::Src vals[8] = {ir::isrc(gi, ir::swz_rep(0)), ir::isrc(gi, ir::swz_rep(1)), ir::isrc(li, ir::swz_rep(0)),
                             ir::isrc(li, ir::swz_rep(1)), ir::isrc(gr, ir::swz_rep(0)), ir::isrc(gr, ir::swz_rep(1)),
                             ir::isrc(ng, ir::swz_rep(1)), ir::isrc(lx_, ir::swz_rep(0))};
    const uint32_t a = m.temp(1);
    for (unsigned k = 0; k < 8; ++k) {
        if (k) m.emit(Op::kIAdd, ir::rdst(a, 1), ir::rsrc(t, ir::swz_rep(0)), ir::msrc(k4, ir::swz_rep(0)));
        if (k > 1) m.emit(Op::kIAdd, ir::rdst(a, 1), ir::rsrc(a, ir::swz_rep(0)), ir::msrc(m.imm_u(4 * (k - 1), 0, 0, 0)));
        cs_store(m, 0, k ? ir::rsrc(a, ir::swz_rep(0)) : ir::rsrc(t, ir::swz_rep(0)), vals[k]);
    }
    char name[32];
    std::snprintf(name, sizeof(name), "cs_ids_%ux%u", lx, ly);
    CsRun r(name, m, 0x100001000ull, {4 * 32});
    r.sm.ctaid[0] = 2, r.sm.ctaid[1] = 1, r.sm.nctaid[0] = 3, r.sm.nctaid[1] = 5;
    if (!r.run(name)) return;
    for (unsigned l = 0; l < 4; ++l) {
        const uint32_t x = l % lx, y = l / lx;
        const uint32_t want[8] = {2 * lx + x, ly + y, x, y, 2, 1, 5, l};
        for (unsigned k = 0; k < 8; ++k) CHECK(r.word(0, l * 8 + k) == want[k], "%s thread %u word %u: %u want %u", name, l, k, r.word(0, l * 8 + k), want[k]);
    }
    CHECK(r.canaries(), "%s: write outside the buffer", name);
    CHECK(r.prog.sbuf_mask == 1 && r.prog.code.size() == 2 * r.prog.insns, "%s: program info", name);
}

// vec4 loads and stores with bounds: buffer 0 holds 6 dwords (a partial vec4 at the end), buffer 1 gets copies;
// the 64-bit address carries out of the low word (buffer 0 at 0x1_ffff_fff8)
static void cs_bounds() {
    Module m;
    m.stage = Stage::kCompute;
    m.local_size[0] = 4;
    m.sbuf(0, false), m.sbuf(1, true);
    const uint32_t li = m.input(Sem::kLocalId, 0, Interp::kSmooth, 1);
    const uint32_t t = m.temp(2);
    m.emit(Op::kShl, ir::rdst(t, 1), ir::isrc(li, ir::swz_rep(0)), ir::msrc(m.imm_u(4, 0, 0, 0))); // 16 bytes per thread
    ir::Inst& ld = m.emit(Op::kLdG, ir::rdst(t + 1), ir::rsrc(t, ir::swz_rep(0)));
    ld.unit = 0;
    cs_store(m, 1, ir::rsrc(t, ir::swz_rep(0)), ir::rsrc(t + 1), 0xd); // .xzw
    CsRun r("cs_bounds", m, 0x1fffffff8ull, {22, 64});
    for (unsigned i = 0; i < 5; ++i) r.set(0, i, 0x100 + i);
    for (unsigned i = 0; i < 16; ++i) r.set(1, i, 0xeeee0000 + i);
    // thread 3 stores at 48..63 of buffer 1 but buffer 1 is 64 bytes: in range; shrink to 56 to drop .w
    r.sm.cbuf[0][kSm20BufInfo + 16 + 8] = 56;
    if (!r.run("cs_bounds")) return;
    for (unsigned l = 0; l < 4; ++l)
        for (unsigned c = 0; c < 4; ++c) {
            const unsigned i = 4 * l + c;
            uint32_t want = i < 5 ? 0x100 + i : 0; // 22 bytes: five whole dwords
            if (c == 1) want = 0xeeee0000 + i;     // not stored
            if (i >= 14) want = 0xeeee0000 + i;    // past the 56 accessible bytes: dropped
            CHECK(r.word(1, i) == want, "cs_bounds word %u: %08x want %08x", i, r.word(1, i), want);
        }
    CHECK(r.canaries(), "cs_bounds: write outside the buffers");
}

// Global atomics of every op from four threads in lane order: old values and the final word
static void cs_atomics_global() {
    using ir::AtomOp;
    const AtomOp ops[] = {AtomOp::kAdd, AtomOp::kIMin, AtomOp::kIMax, AtomOp::kUMin, AtomOp::kUMax,
                          AtomOp::kAnd, AtomOp::kOr, AtomOp::kXor, AtomOp::kXchg, AtomOp::kCmpXchg};
    const uint32_t vals[4] = {5, 0xfffffff0u, 0x30, 7};
    for (AtomOp op : ops) {
        Module m;
        m.stage = Stage::kCompute;
        m.local_size[0] = 4;
        m.sbuf(0, true);
        const uint32_t li = m.input(Sem::kLocalId, 0, Interp::kSmooth, 1);
        const uint32_t t = m.temp(3);
        const uint32_t kv = m.imm_u(vals[0], vals[1], vals[2], vals[3]);
        // operand: vals[tid] by selects; comparand 0x13 (thread 1's expected old for CAS below)
        m.emit(Op::kMov, ir::rdst(t, 1), ir::msrc(kv, ir::swz_rep(0)));
        for (unsigned k = 1; k < 4; ++k) {
            m.emit(Op::kIEq, ir::rdst(t + 1, 1), ir::isrc(li, ir::swz_rep(0)), ir::msrc(m.imm_u(k, 0, 0, 0)));
            m.emit(Op::kSel, ir::rdst(t, 1), ir::rsrc(t + 1, ir::swz_rep(0)), ir::msrc(kv, ir::swz_rep(k)), ir::rsrc(t, ir::swz_rep(0)));
        }
        ir::Inst& a = m.emit(Op::kAtomG, ir::rdst(t + 2, 1), ir::msrc(m.imm_u(0, 0, 0, 0)), ir::rsrc(t, ir::swz_rep(0)),
                             ir::msrc(m.imm_u(0x13, 0, 0, 0)));
        a.unit = 0, a.atom = op;
        m.emit(Op::kShl, ir::rdst(t + 1, 1), ir::isrc(li, ir::swz_rep(0)), ir::msrc(m.imm_u(2, 0, 0, 0)));
        m.emit(Op::kIAdd, ir::rdst(t + 1, 1), ir::rsrc(t + 1, ir::swz_rep(0)), ir::msrc(m.imm_u(4, 0, 0, 0)));
        cs_store(m, 0, ir::rsrc(t + 1, ir::swz_rep(0)), ir::rsrc(t + 2, ir::swz_rep(0)));
        char name[40];
        std::snprintf(name, sizeof(name), "cs_atom_g_%u", unsigned(op));
        CsRun r(name, m, 0x100000040ull, {20});
        r.set(0, 0, 0x13);
        if (!r.run(name)) continue;
        uint32_t cur = 0x13;
        for (unsigned l = 0; l < 4; ++l) {
            const uint32_t v = vals[l], old = cur;
            switch (op) {
            case AtomOp::kAdd: cur += v; break;
            case AtomOp::kIMin: cur = int32_t(v) < int32_t(cur) ? v : cur; break;
            case AtomOp::kIMax: cur = int32_t(v) > int32_t(cur) ? v : cur; break;
            case AtomOp::kUMin: cur = v < cur ? v : cur; break;
            case AtomOp::kUMax: cur = v > cur ? v : cur; break;
            case AtomOp::kAnd: cur &= v; break;
            case AtomOp::kOr: cur |= v; break;
            case AtomOp::kXor: cur ^= v; break;
            case AtomOp::kXchg: cur = v; break;
            case AtomOp::kCmpXchg: cur = cur == 0x13 ? v : cur; break;
            }
            CHECK(r.word(0, 1 + l) == old, "%s thread %u old %08x want %08x", name, l, r.word(0, 1 + l), old);
        }
        CHECK(r.word(0, 0) == cur, "%s final %08x want %08x", name, r.word(0, 0), cur);
        CHECK(r.canaries(), "%s: write outside the buffer", name);
    }
}

// Shared memory: threads store their id reversed, a barrier, then read their own slot back; shared atomics
// contend on one word through the lock loop
static void cs_shared() {
    using ir::AtomOp;
    for (AtomOp op : {AtomOp::kAdd, AtomOp::kUMax, AtomOp::kXchg, AtomOp::kCmpXchg, AtomOp::kXor}) {
        Module m;
        m.stage = Stage::kCompute;
        m.local_size[0] = 4;
        m.shared_bytes = 32;
        m.sbuf(0, true);
        const uint32_t li = m.input(Sem::kLocalId, 0, Interp::kSmooth, 1);
        const uint32_t t = m.temp(4);
        const ir::Src tid = ir::isrc(li, ir::swz_rep(0));
        ir::Dst nd;
        nd.mask = 1;
        // s[16 + 4 (3 - tid)] = tid + 100; s[0] = 0 by thread 0 (before the barrier)
        m.emit(Op::kISub, ir::rdst(t, 1), ir::msrc(m.imm_u(3, 0, 0, 0)), tid);
        m.emit(Op::kShl, ir::rdst(t, 1), ir::rsrc(t, ir::swz_rep(0)), ir::msrc(m.imm_u(2, 0, 0, 0)));
        m.emit(Op::kIAdd, ir::rdst(t, 1), ir::rsrc(t, ir::swz_rep(0)), ir::msrc(m.imm_u(16, 0, 0, 0)));
        m.emit(Op::kIAdd, ir::rdst(t + 1, 1), tid, ir::msrc(m.imm_u(100, 0, 0, 0)));
        m.emit(Op::kStS, nd, ir::rsrc(t, ir::swz_rep(0)), ir::rsrc(t + 1, ir::swz_rep(0)));
        m.emit(Op::kIEq, ir::rdst(t + 2, 1), tid, ir::msrc(m.imm_u(0, 0, 0, 0)));
        m.emit(Op::kIf, {}, ir::rsrc(t + 2, ir::swz_rep(0)));
        m.emit(Op::kStS, nd, ir::msrc(m.imm_u(0, 0, 0, 0)), ir::msrc(m.imm_u(9, 0, 0, 0)));
        m.emit(Op::kEndIf);
        m.emit(Op::kBarrier);
        // own slot back: 100 + (3 - tid); the atomic on s[0] with operand tid + 100
        m.emit(Op::kShl, ir::rdst(t, 1), tid, ir::msrc(m.imm_u(2, 0, 0, 0)));
        m.emit(Op::kIAdd, ir::rdst(t, 1), ir::rsrc(t, ir::swz_rep(0)), ir::msrc(m.imm_u(16, 0, 0, 0)));
        m.emit(Op::kLdS, ir::rdst(t + 2, 1), ir::rsrc(t, ir::swz_rep(0)));
        ir::Inst& a = m.emit(Op::kAtomS, ir::rdst(t + 3, 1), ir::msrc(m.imm_u(0, 0, 0, 0)), ir::rsrc(t + 1, ir::swz_rep(0)),
                             ir::msrc(m.imm_u(9, 0, 0, 0)));
        a.atom = op;
        m.emit(Op::kBarrier);
        // buffer: [tid] = slot value, [4 + tid] = old, [8] = final s[0]
        m.emit(Op::kShl, ir::rdst(t, 1), tid, ir::msrc(m.imm_u(2, 0, 0, 0)));
        cs_store(m, 0, ir::rsrc(t, ir::swz_rep(0)), ir::rsrc(t + 2, ir::swz_rep(0)));
        m.emit(Op::kIAdd, ir::rdst(t, 1), ir::rsrc(t, ir::swz_rep(0)), ir::msrc(m.imm_u(16, 0, 0, 0)));
        cs_store(m, 0, ir::rsrc(t, ir::swz_rep(0)), ir::rsrc(t + 3, ir::swz_rep(0)));
        m.emit(Op::kLdS, ir::rdst(t + 2, 1), ir::msrc(m.imm_u(0, 0, 0, 0)));
        cs_store(m, 0, ir::msrc(m.imm_u(32, 0, 0, 0)), ir::rsrc(t + 2, ir::swz_rep(0)));
        char name[40];
        std::snprintf(name, sizeof(name), "cs_shared_%u", unsigned(op));
        CsRun r(name, m, 0x100000100ull, {36});
        for (int ft = 0; ft < 2; ++ft) {
            r.sm.fallthrough_first = ft;
            if (!r.run(name)) break;
            // lanes take the lock in an order the simulator picks; the olds must chain from 9 in some order
            uint32_t olds[4], seen = 0, cur = 9;
            for (unsigned l = 0; l < 4; ++l) {
                CHECK(r.word(0, l) == 100 + (3 - l), "%s slot %u: %u", name, l, r.word(0, l));
                olds[l] = r.word(0, 4 + l);
            }
            for (unsigned step = 0; step < 4; ++step) {
                unsigned who = 4;
                for (unsigned l = 0; l < 4; ++l)
                    if (!(seen >> l & 1) && olds[l] == cur) who = l;
                CHECK(who < 4, "%s: no thread saw %u", name, cur);
                if (who >= 4) break;
                seen |= 1u << who;
                const uint32_t v = 100 + who;
                switch (op) {
                case AtomOp::kAdd: cur += v; break;
                case AtomOp::kUMax: cur = v > cur ? v : cur; break;
                case AtomOp::kXchg: cur = v; break;
                case AtomOp::kCmpXchg: cur = cur == 9 ? v : cur; break;
                case AtomOp::kXor: cur ^= v; break;
                default: break;
                }
                if (op == AtomOp::kUMax || op == AtomOp::kCmpXchg) break; // repeated olds: order is not unique
            }
            if (op != AtomOp::kUMax && op != AtomOp::kCmpXchg) CHECK(r.word(0, 8) == cur, "%s final %u want %u", name, r.word(0, 8), cur);
            if (op == AtomOp::kUMax) CHECK(r.word(0, 8) == 103, "%s final %u", name, r.word(0, 8));
            if (op == AtomOp::kCmpXchg) {
                unsigned winners = 0;
                for (unsigned l = 0; l < 4; ++l) winners += olds[l] == 9;
                const uint32_t fin = r.word(0, 8);
                unsigned others = 0;
                for (unsigned l = 0; l < 4; ++l) others += olds[l] == fin;
                CHECK(winners == 1 && others == 3 && fin >= 100 && fin <= 103 && olds[fin - 100] == 9, "%s: one exchange", name);
            }
            CHECK(r.sm.barriers == 2 * 1 + 0 || r.sm.barriers >= 2, "%s: barriers", name);
            r.sm.barriers = 0;
            for (unsigned i = 0; i < 9; ++i) r.set(0, i, 0);
            r.sm.shared.assign(r.sm.shared.size(), 0x5a);
        }
        CHECK(r.prog.barriers && r.prog.shared_bytes == 32, "%s: program info", name);
    }
}

#include "img_test.inc"
#include "gs_test.inc"

int main() {
    golden_runtime();
    cs_ids(4, 1);
    cs_ids(2, 2);
    cs_bounds();
    cs_atomics_global();
    cs_shared();
    cs_images();
    sph_checks();
    gs_checks();
    RunOpts o;
    std::vector<uint8_t> cb[16];

    std::printf("differential runs:\n");
    glsl_cases::run();
    gen_cbuf_alu(cb);
    std::vector<uint8_t> cbt[16];
    {
        float v[32];
        for (unsigned k = 0; k < 32; ++k) v[k] = 0.1f * float(k) - 1.0f;
        cbt[0].assign(sizeof(v), 0);
        std::memcpy(cbt[0].data(), v, sizeof(v));
    }
    diff_run("vp_transform", vp_transform(), gen_default, 24, o, cbt);
    {
        std::vector<uint8_t> cl[16];
        const float v[16] = {0.3f, 0.5f, 0.8f, 0, 0.2f, 0.3f, 0.4f, 1, 0.05f, 0.05f, 0.1f, 0, 0.9f, 0.8f, 0.7f, 12};
        cl[0].assign(sizeof(v), 0);
        std::memcpy(cl[0].data(), v, sizeof(v));
        RunOpts lo = o;
        lo.rel = 2e-3f;
        diff_run("vp_lighting", vp_lighting(), gen_default, 24, lo, cl);
    }
    for (unsigned k = 0; k < 5; ++k) {
        char n[32];
        std::snprintf(n, sizeof(n), "fp_alu%u", k);
        RunOpts ao = o;
        ao.rel = k == 2 ? 2e-3f : 2e-4f;
        diff_run(n, fp_alu2(k), gen_default, 24, ao, cb);
    }
    for (unsigned k = 0; k < 5; ++k) {
        char n[32];
        std::snprintf(n, sizeof(n), "int_ops%u", k);
        RunOpts io = o;
        io.exact = true;
        diff_run(n, int_ops(k), gen_int, 48, io);
    }
    for (unsigned k = 0; k < 4; ++k) {
        char n[32];
        std::snprintf(n, sizeof(n), "fp_flow%u", k);
        diff_run(n, fp_flow(k), gen_default, 64, o);
        RunOpts po = o;
        po.lanes = 0x6; // partially covered quad
        std::snprintf(n, sizeof(n), "fp_flow%u_partial", k);
        diff_run(n, fp_flow(k), gen_default, 16, po);
    }
    {
        std::vector<uint8_t> ca[16];
        float v[64];
        for (unsigned k = 0; k < 64; ++k) v[k] = float(k) * 0.25f;
        ca[0].assign(sizeof(v), 0);
        std::memcpy(ca[0].data(), v, sizeof(v));
        diff_run("vp_arrays", vp_arrays(), gen_arrays, 48, o, ca);
    }
    diff_run("fp_misc", fp_misc(), gen_misc, 24, o);
    diff_run("fp_dual", fp_dual(), gen_default, 8, o);
    {
        RunOpts fo = o;
        fo.cg.flatshade = true;
        diff_run("fp_misc_flatshade", fp_misc(), gen_misc, 8, fo);
    }

    struct TexCase {
        TexTarget t;
        Op op;
        uint8_t mask;
    };
    const TexCase tex_cases[] = {
        {TexTarget::k2D, Op::kTex, 0xf},        {TexTarget::k2D, Op::kTxp, 0xb},        {TexTarget::k2D, Op::kTxb, 0xf},
        {TexTarget::k2D, Op::kTxl, 0x6},        {TexTarget::k1D, Op::kTex, 0x9},        {TexTarget::k3D, Op::kTex, 0xf},
        {TexTarget::kRect, Op::kTex, 0x3},      {TexTarget::kCube, Op::kTex, 0xf},      {TexTarget::kCube, Op::kTxl, 0xf},
        {TexTarget::k1DArray, Op::kTex, 0xf},   {TexTarget::k2DArray, Op::kTxb, 0xf},   {TexTarget::kCubeArray, Op::kTex, 0xf},
        {TexTarget::kShadow1D, Op::kTex, 0xf},  {TexTarget::kShadow2D, Op::kTxp, 0x9},  {TexTarget::kShadow2D, Op::kTxl, 0x1},
        {TexTarget::kShadowCube, Op::kTex, 0xf}, {TexTarget::kShadow2DArray, Op::kTex, 0xf}, {TexTarget::k2D, Op::kTxd, 0xf},
        {TexTarget::k1DArray, Op::kTxd, 0x3},   {TexTarget::k3D, Op::kTxd, 0xf},        {TexTarget::kCube, Op::kTxd, 0x7},
        {TexTarget::kShadow2D, Op::kTxd, 0x1},  {TexTarget::k2D, Op::kTxf, 0xf},        {TexTarget::k2DArray, Op::kTxf, 0x5},
        {TexTarget::k3D, Op::kTxf, 0xf},        {TexTarget::k2D, Op::kTxs, 0xf},        {TexTarget::kCube, Op::kTxs, 0x3},
        {TexTarget::kBuffer, Op::kTxf, 0xf},    {TexTarget::kBuffer, Op::kTxs, 0x1},    {TexTarget::k2DMS, Op::kTxf, 0xf},
        {TexTarget::k2DMSArray, Op::kTxf, 0xb}, {TexTarget::k2DMS, Op::kTxs, 0x3},      {TexTarget::k2DMSArray, Op::kTxs, 0x7},
    };
    for (const TexCase& c : tex_cases) {
        char n[48];
        std::snprintf(n, sizeof(n), "tex_t%u_%s_m%x", unsigned(c.t), ir::op_info(c.op).name, c.mask);
        RunOpts to = o;
        to.rel = 1e-3f;
        to.exact = c.op == Op::kTxf || c.op == Op::kTxs;
        diff_run(n, fp_tex(c.t, c.op, c.mask, c.op == Op::kTex && c.t == TexTarget::k2D), gen_tex, 12, to);
    }
    {
        Module vt = fp_tex(TexTarget::k2DArray, Op::kTxb, 0xf); // vertex stage: bias treated as lod, implicit lod 0
        vt.stage = Stage::kVertex;
        vt.inputs.clear();
        vt.input(Sem::kGeneric, 0), vt.input(Sem::kGeneric, 4), vt.input(Sem::kGeneric, 5);
        vt.outputs[0].sem = Sem::kGeneric;
        RunOpts to = o;
        to.rel = 1e-3f;
        diff_run("vp_tex_2darray_txb", vt, gen_tex, 8, to);
    }

    std::printf("spilling:\n");
    for (uint32_t g : {63u, 24u, 12u}) {
        RunOpts so = o;
        so.cg.max_gprs = g;
        so.rel = 1e-3f;
        char n[32];
        std::snprintf(n, sizeof(n), "vp_pressure_g%u", g);
        diff_run(n, vp_pressure(48), gen_default, 8, so);
        std::snprintf(n, sizeof(n), "fp_flow2_g%u", g);
        diff_run(n, fp_flow(2), gen_default, 16, so);
        std::snprintf(n, sizeof(n), "cube_txd_g%u", g);
        so.rel = 1e-3f;
        diff_run(n, fp_tex(TexTarget::kCube, Op::kTxd, 0xf), gen_tex, 8, so);
    }

    std::printf("random programs:\n");
    random_programs(400);

    std::printf("register allocation invariants:\n");
    ra_checks(vp_transform(), "vp_transform", 63);
    ra_checks(fp_flow(1), "fp_flow1", 63);
    ra_checks(fp_flow(2), "fp_flow2", 63);
    ra_checks(vp_arrays(), "vp_arrays", 63);
    ra_checks(fp_tex(TexTarget::kCubeArray, Op::kTex), "tex_cube_array", 63);
    ra_checks(fp_tex(TexTarget::kShadowCube, Op::kTxd), "tex_shadow_cube_txd", 63);
    ra_checks(vp_pressure(48), "vp_pressure_g16", 16);
    ra_checks(int_ops(1), "int_div", 63);

    std::printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
