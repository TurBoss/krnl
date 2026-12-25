// Host checks for PowerVR Rogue USC encoders, fragment emitter and PDS wrappers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-rogue/usc.h"
#include "drivers/pvr-rogue/pds.h"
#include "drivers/pvr-rogue/target.h"
#include "abi/drm.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <array>
#include <cstring>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace {

using namespace pvr::rogue;

void expect_bytes(const uint8_t* got, const uint8_t* want, size_t n) {
    if (std::memcmp(got, want, n) != 0) {
        std::fprintf(stderr, "byte mismatch:\n got:");
        for (size_t i = 0; i < n; ++i) std::fprintf(stderr, " %02x", got[i]);
        std::fprintf(stderr, "\nwant:");
        for (size_t i = 0; i < n; ++i) std::fprintf(stderr, " %02x", want[i]);
        std::fprintf(stderr, "\n");
        std::abort();
    }
}

void test_encoders() {
    uint8_t b[16]{};
    {
        static const uint8_t w[] = {0x02, 0x80, 0x6a, 0xff};
        assert(usc::enc_wdf(b, 0) == 4);
        expect_bytes(b, w, 4);
        static const uint8_t w1[] = {0x02, 0x80, 0xea, 0xff};
        assert(usc::enc_wdf(b, 1) == 4);
        expect_bytes(b, w1, 4);
        // pco align padding folded into the group length (captured form).
        static const uint8_t wp[] = {0x03, 0x80, 0x6a, 0xff, 0xf1, 0xff};
        assert(usc::enc_wdf(b, 0, 2) == 6);
        expect_bytes(b, wp, 6);
        static const uint8_t wp6[] = {0x05, 0x80, 0x6a, 0xff, 0xf3, 0xff,
                                      0xff, 0xff, 0xff, 0xff};
        assert(usc::enc_wdf(b, 0, 6) == 10);
        expect_bytes(b, wp6, 10);
    }
    {
        // Captured vendor smp2d (nncoords, 2-channel) and derived normalized
        // 4-channel float form.
        static const uint8_t cap[] = {0x57, 0x20, 0xe4, 0x54, 0x08, 0x84, 0x60,
                                      0x80, 0x00, 0x88, 0x80, 0xa1, 0x00, 0xff};
        assert(usc::enc_smp2d(b, usc::temp(1), 0, usc::temp(0), usc::shared(4),
                              usc::shared(0), 2, false, true) == 14);
        expect_bytes(b, cap, 14);
        static const uint8_t nrm[] = {0x57, 0x20, 0xf4, 0x5c, 0x00, 0x84, 0x60,
                                      0x80, 0x00, 0x88, 0x80, 0xa1, 0x00, 0xff};
        assert(usc::enc_smp2d(b, usc::temp(1), 0, usc::temp(0), usc::shared(4),
                              usc::shared(0), 4, true, false) == 14);
        expect_bytes(b, nrm, 14);
        // Larger destination temp uses the 3-byte upper-source variant and
        // still totals 14 bytes.
        uint8_t big[14]{};
        assert(usc::enc_smp2d(big, usc::temp(40), 0, usc::temp(8), usc::shared(4),
                              usc::shared(0), 4, true, false) == 14);
        assert(big[0] == 0x57 && big[1] == 0x20 && big[11] == 0xe8 &&
               big[12] == 0x01 && big[13] == 0x00);
    }
    {
        static const uint8_t w[] = {0x68, 0x42, 0xd0, 0x3c, 0xfa, 0x10, 0x87, 0xc0,
                                    0xc0, 0x80, 0x10, 0x00, 0x32, 0xc1, 0x00, 0xff};
        assert(usc::enc_max(b, usc::temp(1), usc::temp(0), usc::const_reg(0)) == 16);
        expect_bytes(b, w, 16);
    }
    {
        static const uint8_t w[] = {0x68, 0x42, 0xd0, 0x3c, 0xf0, 0x11, 0x87, 0xc1,
                                    0xc0, 0x82, 0x10, 0x00, 0x32, 0xa4, 0x00, 0xff};
        assert(usc::enc_min(b, usc::internal(0), usc::temp(1), usc::const_reg(64)) == 16);
        expect_bytes(b, w, 16);
    }
    {
        static const uint8_t w[] = {0x58, 0x92, 0x06, 0x9c, 0x20, 0xa4, 0x00, 0x00,
                                    0x00, 0x2c, 0xc0, 0x00, 0xf2, 0xff, 0xff, 0xff};
        assert(usc::enc_pack_u8888(b, usc::temp(0), usc::internal(0)) == 16);
        expect_bytes(b, w, 16);
    }
    {
        // repeat-4 unpck.u8888.scale from PIXOUT o0 into r4..r7.
        static const uint8_t w[] = {0x38, 0x8a, 0x06, 0x9c, 0x20, 0x20, 0x00, 0x00,
                                    0x44, 0xff, 0xf3, 0xff, 0xff, 0xff, 0xff, 0xff};
        assert(usc::enc_unpck_u8888(b, usc::temp(4)) == 16);
        expect_bytes(b, w, 16);
        assert(usc::enc_unpck_u8888(b, usc::const_reg(0)) == 0);
        assert(usc::enc_unpck_u8888(b, usc::temp(64)) == 0);
    }
    {
        static const uint8_t w[] = {0x48, 0x4a, 0xd0, 0x3f, 0x87, 0xc0, 0x00, 0x00,
                                    0x00, 0x00, 0xa0, 0x00, 0xf2, 0xff, 0xff, 0xff};
        assert(usc::enc_mov(b, usc::pixout(0), usc::temp(0), true) == 16);
        expect_bytes(b, w, 16);
    }
    {
        static const uint8_t w[] = {0x88, 0x92, 0x40, 0x91, 0x80, 0x80, 0x40, 0xff,
                                    0x00, 0x00, 0xc0, 0x00, 0xf2, 0xff, 0xff, 0xff};
        assert(usc::enc_mov_imm(b, usc::temp(0), 0xff408080u) == 16);
        expect_bytes(b, w, 16);
    }
    {
        static const uint8_t w[] = {0x04, 0x80, 0xee, 0x00, 0xf2, 0xff, 0xff, 0xff};
        assert(usc::enc_end_frag(b) == 8);
        expect_bytes(b, w, 8);
    }
    {
        // Single-source sngl groups: compact 8-byte form and the extended
        // register form (3-byte source, 2-byte destination).
        static const uint8_t rcp[] = {0x24, 0x02, 0x80, 0x41, 0x00, 0x00, 0x40, 0xff};
        assert(usc::enc_sngl(b, usc::temp(0), usc::temp(1), usc::SnglOp::kRcp) == 8);
        expect_bytes(b, rcp, 8);
        static const uint8_t exp[] = {0x24, 0x02, 0x83, 0x41, 0x00, 0x00, 0x40, 0xff};
        assert(usc::enc_sngl(b, usc::temp(0), usc::temp(1), usc::SnglOp::kExp2) == 8);
        expect_bytes(b, exp, 8);
        static const uint8_t ext[] = {0x25, 0x02, 0x80, 0xc8, 0x03, 0x00, 0x00, 0x00,
                                      0xe4, 0x01};
        uint8_t ex[16]{};
        assert(usc::enc_sngl(ex, usc::temp(100), usc::temp(200), usc::SnglOp::kRcp) == 10);
        expect_bytes(ex, ext, 10);
        assert(usc::enc_sngl(b, usc::const_reg(3000), usc::temp(0), usc::SnglOp::kRcp) == 0);
    }
    {
        // FMA source 0 modifiers (bits extracted from the vendor disassembler).
        static const uint8_t w[] = {0x28, 0x02, 0xdc, 0x00, 0xc0, 0x60, 0x80, 0x40,
                                    0x00, 0x00, 0x00, 0xc0, 0x00, 0xff, 0xf1, 0xff};
        assert(usc::enc_fma(b, usc::temp(0), usc::temp(0), usc::temp(0),
                            usc::temp(0), false, true, true) == 16);
        expect_bytes(b, w, 16);
    }
}

void test_fragment_ir() {
    // Matches the fixed-function Gouraud fragment shader IR:
    //   r0 = in0; r1 = max(r0, 0); r0 = min(r1, 1); out0 = r0
    gpu::shader::Module m;
    m.stage = gpu::shader::Stage::kFragment;
    const uint32_t in = m.input(gpu::shader::Sem::kColor, 0);
    const uint32_t i0 = m.imm_f(0.0f, 0.0f, 0.0f, 0.0f);
    const uint32_t i1 = m.imm_f(1.0f, 1.0f, 1.0f, 1.0f);
    const uint32_t out = m.output(gpu::shader::Sem::kColor, 0);
    const uint32_t r0 = m.temp(), r1 = m.temp();
    m.emit(gpu::shader::Op::kMov, gpu::shader::rdst(r0), gpu::shader::isrc(in));
    m.emit(gpu::shader::Op::kMax, gpu::shader::rdst(r1), gpu::shader::rsrc(r0),
           gpu::shader::msrc(i0));
    m.emit(gpu::shader::Op::kMin, gpu::shader::rdst(r0), gpu::shader::rsrc(r1),
           gpu::shader::msrc(i1));
    m.emit(gpu::shader::Op::kMov, gpu::shader::odst(out), gpu::shader::rsrc(r0));
    assert(!m.failed());

    usc::FragProgram p{};
    assert(usc::compile_fragment(m, p));
    assert(p.uses_varying);
    assert(p.bytes() > 0 && (p.bytes() & 15u) == 0);
    assert(p.temps > 0 && p.temps <= 64);
    // Must contain BXE ditr varying fetches and end.frag.
    uint32_t ditr = 0;
    bool end = false, olchk = false;
    for (uint32_t i = 0; i + 8 <= p.bytes(); ++i) {
        if (p.code[i] == 0x04 && p.code[i + 1] == 0x80 && p.code[i + 2] == 0x78) ++ditr;
        if (p.code[i] == 0x04 && p.code[i + 1] == 0x80 && p.code[i + 2] == 0xee) end = true;
        if (p.code[i] == 0x48 && p.code[i + 1] == 0x4a) olchk = true;
    }
    assert(ditr == 4u && end && olchk);

    // Straight-line programs up to the seven code pages behind the pixel kick, declined beyond
    for (const uint32_t n : std::array<uint32_t, 2>{300u, 1000u}) {
        gpu::shader::Module ml;
        ml.stage = gpu::shader::Stage::kFragment;
        const uint32_t li = ml.input(gpu::shader::Sem::kColor, 0), lo = ml.output(gpu::shader::Sem::kColor, 0);
        const uint32_t acc = ml.temp();
        ml.emit(gpu::shader::Op::kMov, gpu::shader::rdst(acc), gpu::shader::isrc(li));
        for (uint32_t k = 0; k < n; ++k)
            ml.emit(gpu::shader::Op::kMad, gpu::shader::rdst(acc), gpu::shader::rsrc(acc), gpu::shader::isrc(li),
                    gpu::shader::isrc(li, gpu::shader::swz_rep(static_cast<uint8_t>(k & 3u))));
        ml.emit(gpu::shader::Op::kMov, gpu::shader::odst(lo), gpu::shader::rsrc(acc));
        usc::FragProgram pl{};
        const bool ok = usc::compile_fragment(ml, pl);
        if (n == 300u) assert(ok && pl.bytes() > 4096u && pl.bytes() <= usc::FragProgram::kMaxBytes);
        else assert(!ok && !std::strcmp(pl.why, "fragment code too large"));
    }

    // Lowest free run of temps, the rest of the pool kept in order
    {
        uint8_t pool[8] = {5, 3, 4, 9, 10, 1, 11};
        uint32_t n = 7;
        assert(usc::take_free_run(pool, n, 11u, 3u) == 3u && n == 4u);
        assert(pool[0] == 9 && pool[1] == 10 && pool[2] == 1 && pool[3] == 11);
        assert(usc::take_free_run(pool, n, 11u, 2u) == 9u && n == 2u && pool[0] == 1 && pool[1] == 11);
        assert(usc::take_free_run(pool, n, 11u, 2u) == 0xffu && n == 2u);
        assert(usc::take_free_run(pool, n, 11u, 1u) == 1u && n == 1u && pool[0] == 11);
        assert(usc::take_free_run(pool, n, 11u, 1u) == 0xffu && n == 1u);
        uint8_t low[3] = {2, 0, 1};
        n = 3;
        assert(usc::take_free_run(low, n, 3u, 2u) == 0u && n == 1u && low[0] == 2);
    }

    // Constant color shader.
    gpu::shader::Module mc;
    mc.stage = gpu::shader::Stage::kFragment;
    const uint32_t ci = mc.imm_f(1.0f, 0.5f, 0.25f, 1.0f);
    const uint32_t co = mc.output(gpu::shader::Sem::kColor, 0);
    mc.emit(gpu::shader::Op::kMov, gpu::shader::odst(co), gpu::shader::msrc(ci));
    usc::FragProgram pc{};
    assert(usc::compile_fragment(mc, pc));
    assert(!pc.uses_varying);
    assert(pc.bytes() > 0 && (pc.bytes() & 15u) == 0);

    // Fragment constant-buffer sources materialize exactly like immediates.
    {
        const float vals[4] = {0.25f, -0.5f, 2.0f, 1.0f};
        uint32_t words[4];
        std::memcpy(words, vals, sizeof(words));
        gpu::shader::Module mk;
        mk.stage = gpu::shader::Stage::kFragment;
        mk.cbuf(0, 1);
        const uint32_t ko = mk.output(gpu::shader::Sem::kColor, 0);
        mk.emit(gpu::shader::Op::kMov, gpu::shader::odst(ko),
                gpu::shader::csrc(0, 0));
        usc::FragConsts fc{};
        fc.data[0] = reinterpret_cast<const uint8_t*>(words);
        fc.bytes[0] = sizeof(words);
        usc::FragProgram pk{};
        assert(usc::compile_fragment(mk, pk, false, usc::FragBlend{}, &fc));
        assert(pk.bytes() > 0);

        gpu::shader::Module mi;
        mi.stage = gpu::shader::Stage::kFragment;
        const uint32_t io = mi.output(gpu::shader::Sem::kColor, 0);
        const uint32_t im = mi.imm_f(vals[0], vals[1], vals[2], vals[3]);
        mi.emit(gpu::shader::Op::kMov, gpu::shader::odst(io), gpu::shader::msrc(im));
        usc::FragProgram pi{};
        assert(usc::compile_fragment(mi, pi, false, usc::FragBlend{}, &fc));
        assert(pk.bytes() == pi.bytes() &&
               std::memcmp(pk.code.data(), pi.code.data(), pk.bytes()) == 0);

        // Absent or short buffers decline without emitting a program.
        usc::FragProgram pm{};
        assert(!usc::compile_fragment(mk, pm));
        assert(std::strcmp(pm.why, "unsupported source file") == 0);
        fc.bytes[0] = 8u;
        assert(!usc::compile_fragment(mk, pm, false, usc::FragBlend{}, &fc));
        assert(std::strcmp(pm.why, "constant buffer out of range") == 0);
    }

    // Negated and absolute source operands are lowered with an FMA modifier.
    {
        gpu::shader::Module mn;
        mn.stage = gpu::shader::Stage::kFragment;
        const uint32_t i = mn.input(gpu::shader::Sem::kColor, 0);
        const uint32_t o = mn.output(gpu::shader::Sem::kColor, 0);
        const uint32_t t = mn.temp();
        auto s = gpu::shader::isrc(i);
        s.neg = true;
        mn.emit(gpu::shader::Op::kMov, gpu::shader::rdst(t), s);
        auto a = gpu::shader::rsrc(t);
        a.abs = true;
        mn.emit(gpu::shader::Op::kMov, gpu::shader::odst(o), a);
        usc::FragProgram pn{};
        assert(usc::compile_fragment(mn, pn));
        assert(pn.bytes() > 0);
    }

    // Texture fragment: sampler + kTex + kMul by immediate + output.
    {
        gpu::shader::Module mt;
        mt.stage = gpu::shader::Stage::kFragment;
        const uint32_t uv = mt.input(gpu::shader::Sem::kTexCoord, 0);
        const uint32_t out = mt.output(gpu::shader::Sem::kColor, 0);
        mt.sampler(0, gpu::shader::TexTarget::k2D, gpu::shader::TexRet::kFloat);
        const uint32_t ts = mt.temp();
        auto& op = mt.emit(gpu::shader::Op::kTex, gpu::shader::rdst(ts),
                           gpu::shader::isrc(uv));
        op.unit = 0;
        op.target = gpu::shader::TexTarget::k2D;
        const uint32_t one = mt.imm_f(1.0f, 1.0f, 1.0f, 1.0f);
        const uint32_t tm = mt.temp();
        mt.emit(gpu::shader::Op::kMul, gpu::shader::rdst(tm),
                gpu::shader::rsrc(ts), gpu::shader::msrc(one));
        mt.emit(gpu::shader::Op::kMov, gpu::shader::odst(out),
                gpu::shader::rsrc(tm));
        assert(!mt.failed());
        usc::FragProgram pt{};
        assert(usc::compile_fragment(mt, pt, false));
        assert(pt.uses_texture && pt.texture_unit == 0u);
        assert(pt.input_count == 1u);
        assert(pt.bytes() > 0 && (pt.bytes() & 15u) == 0u);
        bool smp = false, wdf = false;
        for (uint32_t i = 0; i + 14u <= pt.bytes(); ++i) {
            if (pt.code[i] == 0x57 && pt.code[i + 1] == 0x20 &&
                pt.code[i + 2] == 0xf4 && pt.code[i + 3] == 0x5c &&
                pt.code[i + 4] == 0x00)
                smp = true;
        }
        for (uint32_t i = 0; i + 4u <= pt.bytes(); ++i)
            if ((pt.code[i] == 0x02 || pt.code[i] == 0x03 || pt.code[i] == 0x05) &&
                pt.code[i + 1] == 0x80 && pt.code[i + 2] == 0x6a &&
                pt.code[i + 3] == 0xff)
                wdf = true;
        assert(smp && wdf);
    }
    // Masked texture destination: only written components are defined and
    // the other components come from a separate write.
    {
        gpu::shader::Module mm;
        mm.stage = gpu::shader::Stage::kFragment;
        const uint32_t uv = mm.input(gpu::shader::Sem::kTexCoord, 0);
        const uint32_t out = mm.output(gpu::shader::Sem::kColor, 0);
        mm.sampler(0, gpu::shader::TexTarget::k2D, gpu::shader::TexRet::kFloat);
        const uint32_t t = mm.temp();
        auto& op = mm.emit(gpu::shader::Op::kTex, gpu::shader::rdst(t, 0x3u),
                           gpu::shader::isrc(uv));
        op.unit = 0; op.target = gpu::shader::TexTarget::k2D;
        const uint32_t z = mm.imm_f(0.0f, 0.0f, 1.0f, 1.0f);
        mm.emit(gpu::shader::Op::kMov, gpu::shader::odst(out, 0x3u),
                gpu::shader::rsrc(t));
        mm.emit(gpu::shader::Op::kMov, gpu::shader::odst(out, 0xcu),
                gpu::shader::msrc(z));
        assert(!mm.failed());
        usc::FragProgram pm{};
        assert(usc::compile_fragment(mm, pm, false));
        assert(pm.uses_texture && pm.texture_mask == 1u);
    }
    // Dot products lower to a mul + fma chain and replicate to the mask.
    {
        static constexpr gpu::shader::Op kDots[] = {gpu::shader::Op::kDp2,
                                                    gpu::shader::Op::kDp3,
                                                    gpu::shader::Op::kDp4};
        for (gpu::shader::Op op : kDots) {
            gpu::shader::Module md;
            md.stage = gpu::shader::Stage::kFragment;
            const uint32_t i0 = md.input(gpu::shader::Sem::kColor, 0);
            const uint32_t i1 = md.input(gpu::shader::Sem::kTexCoord, 0);
            const uint32_t o = md.output(gpu::shader::Sem::kColor, 0);
            md.emit(op, gpu::shader::odst(o), gpu::shader::isrc(i0, gpu::shader::swz(0, 1, 2, 3)),
                    gpu::shader::isrc(i1, gpu::shader::swz(0, 1, 2, 3)));
            assert(!md.failed());
            usc::FragProgram pd{};
            assert(usc::compile_fragment(md, pd, false));
            assert(pd.bytes() > 0 && pd.input_count == 2u);
        }
    }
    // Single-source, divide, power, floor/fract and projective texture ops.
    {
        static const gpu::shader::Op kUnary[] = {
            gpu::shader::Op::kRcp, gpu::shader::Op::kRsq,
            gpu::shader::Op::kSqrt, gpu::shader::Op::kLog2,
            gpu::shader::Op::kExp2, gpu::shader::Op::kFloor,
            gpu::shader::Op::kFract};
        for (gpu::shader::Op op : kUnary) {
            gpu::shader::Module mu;
            mu.stage = gpu::shader::Stage::kFragment;
            const uint32_t i = mu.input(gpu::shader::Sem::kColor, 0);
            const uint32_t o = mu.output(gpu::shader::Sem::kColor, 0);
            const uint32_t t = mu.temp();
            mu.emit(op, gpu::shader::rdst(t), gpu::shader::isrc(i));
            mu.emit(gpu::shader::Op::kMov, gpu::shader::odst(o), gpu::shader::rsrc(t));
            assert(!mu.failed());
            usc::FragProgram p{};
            assert(usc::compile_fragment(mu, p, false));
            assert(p.bytes() > 0 && (p.bytes() & 15u) == 0u);
        }
        static const gpu::shader::Op kBinary[] = {gpu::shader::Op::kDiv,
                                                   gpu::shader::Op::kPow};
        for (gpu::shader::Op op : kBinary) {
            gpu::shader::Module mb;
            mb.stage = gpu::shader::Stage::kFragment;
            const uint32_t i0 = mb.input(gpu::shader::Sem::kColor, 0);
            const uint32_t i1 = mb.input(gpu::shader::Sem::kTexCoord, 0);
            const uint32_t o = mb.output(gpu::shader::Sem::kColor, 0);
            const uint32_t t = mb.temp();
            mb.emit(op, gpu::shader::rdst(t), gpu::shader::isrc(i0), gpu::shader::isrc(i1));
            mb.emit(gpu::shader::Op::kMov, gpu::shader::odst(o), gpu::shader::rsrc(t));
            assert(!mb.failed());
            usc::FragProgram p{};
            assert(usc::compile_fragment(mb, p, false));
            assert(p.bytes() > 0 && (p.bytes() & 15u) == 0u);
        }
        // Projective 2D texture: Txp divides by coord.w before sampling.
        gpu::shader::Module mp;
        mp.stage = gpu::shader::Stage::kFragment;
        const uint32_t uv = mp.input(gpu::shader::Sem::kTexCoord, 0);
        const uint32_t o = mp.output(gpu::shader::Sem::kColor, 0);
        mp.sampler(0, gpu::shader::TexTarget::k2D, gpu::shader::TexRet::kFloat);
        const uint32_t t = mp.temp();
        auto& op = mp.emit(gpu::shader::Op::kTxp, gpu::shader::rdst(t),
                           gpu::shader::isrc(uv));
        op.unit = 0; op.target = gpu::shader::TexTarget::k2D;
        mp.emit(gpu::shader::Op::kMov, gpu::shader::odst(o), gpu::shader::rsrc(t));
        assert(!mp.failed());
        usc::FragProgram pp{};
        assert(usc::compile_fragment(mp, pp, false));
        assert(pp.uses_texture && pp.texture_mask == 1u && pp.input_count == 1u);
        assert(pp.bytes() > 0 && (pp.bytes() & 15u) == 0u);
    }
    // Rectangle sampler: unnormalized coordinates set nncoords in the
    // smp2d group while sharing the 2D sampling path.
    {
        gpu::shader::Module mr;
        mr.stage = gpu::shader::Stage::kFragment;
        const uint32_t uv = mr.input(gpu::shader::Sem::kTexCoord, 0);
        const uint32_t o = mr.output(gpu::shader::Sem::kColor, 0);
        mr.sampler(0, gpu::shader::TexTarget::kRect, gpu::shader::TexRet::kFloat);
        const uint32_t t = mr.temp();
        auto& op = mr.emit(gpu::shader::Op::kTex, gpu::shader::rdst(t),
                           gpu::shader::isrc(uv));
        op.unit = 0; op.target = gpu::shader::TexTarget::kRect;
        mr.emit(gpu::shader::Op::kMov, gpu::shader::odst(o), gpu::shader::rsrc(t));
        assert(!mr.failed());
        usc::FragProgram pr{};
        assert(usc::compile_fragment(mr, pr, false));
        bool nn = false;
        for (uint32_t i = 0; i + 5u <= pr.bytes(); ++i)
            if (pr.code[i] == 0x57 && pr.code[i + 1] == 0x20 &&
                pr.code[i + 2] == 0xf4 && pr.code[i + 3] == 0x5c &&
                pr.code[i + 4] == 0x08)
                nn = true;
        assert(pr.uses_texture && nn);
    }
    // Texture result written directly to the colour output with saturated
    // destination (lower_color_clamp folds mov.sat into the tex op).
    {
        gpu::shader::Module mo;
        mo.stage = gpu::shader::Stage::kFragment;
        const uint32_t uv = mo.input(gpu::shader::Sem::kTexCoord, 0);
        const uint32_t o = mo.output(gpu::shader::Sem::kColor, 0);
        mo.sampler(0, gpu::shader::TexTarget::k2D, gpu::shader::TexRet::kFloat);
        auto d = gpu::shader::odst(o);
        d.sat = true;
        auto& op = mo.emit(gpu::shader::Op::kTex, d, gpu::shader::isrc(uv));
        op.unit = 0; op.target = gpu::shader::TexTarget::k2D;
        assert(!mo.failed());
        usc::FragProgram po{};
        assert(usc::compile_fragment(mo, po, false));
        assert(po.uses_texture && po.input_count == 1u);
        assert(po.bytes() > 0 && (po.bytes() & 15u) == 0u);
    }
    // Constant fragment shader with no varying inputs compiles to the
    // 12-byte immediate moves + pack/output path with input_count 0.
    {
        gpu::shader::Module m0;
        m0.stage = gpu::shader::Stage::kFragment;
        const uint32_t o = m0.output(gpu::shader::Sem::kColor, 0);
        const uint32_t c = m0.imm_f(0.25f, 0.5f, 0.75f, 1.0f);
        m0.emit(gpu::shader::Op::kMov, gpu::shader::odst(o), gpu::shader::msrc(c));
        assert(!m0.failed());
        usc::FragProgram p0{};
        assert(usc::compile_fragment(m0, p0, false));
        assert(p0.input_count == 0u && p0.bytes() > 0 && (p0.bytes() & 15u) == 0u);
        assert(!p0.uses_texture && p0.texture_mask == 0u);
    }
    // Two 2D float samplers sample through shared state units 0 and 1.
    {
        gpu::shader::Module m2;
        m2.stage = gpu::shader::Stage::kFragment;
        const uint32_t uv = m2.input(gpu::shader::Sem::kTexCoord, 0);
        const uint32_t o = m2.output(gpu::shader::Sem::kColor, 0);
        m2.sampler(0, gpu::shader::TexTarget::k2D, gpu::shader::TexRet::kFloat);
        m2.sampler(1, gpu::shader::TexTarget::k2D, gpu::shader::TexRet::kFloat);
        const uint32_t t0 = m2.temp(), t1 = m2.temp(), tm = m2.temp();
        auto& op0 = m2.emit(gpu::shader::Op::kTex, gpu::shader::rdst(t0), gpu::shader::isrc(uv));
        op0.unit = 0; op0.target = gpu::shader::TexTarget::k2D;
        auto& op1 = m2.emit(gpu::shader::Op::kTex, gpu::shader::rdst(t1), gpu::shader::isrc(uv));
        op1.unit = 1; op1.target = gpu::shader::TexTarget::k2D;
        m2.emit(gpu::shader::Op::kMul, gpu::shader::rdst(tm),
                gpu::shader::rsrc(t0), gpu::shader::rsrc(t1));
        m2.emit(gpu::shader::Op::kMov, gpu::shader::odst(o), gpu::shader::rsrc(tm));
        assert(!m2.failed());
        usc::FragProgram p2{};
        assert(usc::compile_fragment(m2, p2, false));
        assert(p2.uses_texture && p2.texture_mask == 0x3u && p2.input_count == 1u);
        assert(p2.bytes() > 0 && (p2.bytes() & 15u) == 0u);
        uint32_t smp = 0;
        for (uint32_t i = 0; i + 14u <= p2.bytes(); ++i)
            if (p2.code[i] == 0x57 && p2.code[i + 1] == 0x20 &&
                p2.code[i + 2] == 0xf4 && p2.code[i + 3] == 0x5c)
                ++smp;
        assert(smp == 2u);
    }
    // Unsupported sampler target and multiple samplers are declined.
    {
        gpu::shader::Module mb;
        mb.stage = gpu::shader::Stage::kFragment;
        const uint32_t uv = mb.input(gpu::shader::Sem::kTexCoord, 0);
        const uint32_t out = mb.output(gpu::shader::Sem::kColor, 0);
        mb.sampler(0, gpu::shader::TexTarget::kCube, gpu::shader::TexRet::kFloat);
        const uint32_t t = mb.temp();
        auto& op = mb.emit(gpu::shader::Op::kTex, gpu::shader::rdst(t),
                           gpu::shader::isrc(uv));
        op.unit = 0;
        op.target = gpu::shader::TexTarget::kCube;
        // Cube maps go to smp with three coordinates, the TPU selects the face
        mb.emit(gpu::shader::Op::kMov, gpu::shader::odst(out), gpu::shader::rsrc(t));
        usc::FragProgram pb{};
        assert(usc::compile_fragment(mb, pb));
        assert(pb.uses_texture && pb.bytes() > 0u);
        // projective: the direction divided by q, one more reciprocal and three multiplies; gradients and fetches
        // of cube maps refused
        mb.code[0].op = gpu::shader::Op::kTxp;
        usc::FragProgram pp{};
        assert(usc::compile_fragment(mb, pp) && pp.bytes() > pb.bytes());
        for (const auto o : {gpu::shader::Op::kTxd, gpu::shader::Op::kTxf}) {
            mb.code[0].op = o;
            assert(!usc::compile_fragment(mb, pp) && pp.why && !std::strcmp(pp.why, "unsupported texture op for the target"));
        }
    }
    // Integer samplers: the same program with fcnorm clear in the smp (0xf4 -> 0xe4), for 2D and 3D lookups
    for (const auto target : {gpu::shader::TexTarget::k2D, gpu::shader::TexTarget::k3D}) {
        usc::FragProgram pr[3]{};
        const gpu::shader::TexRet rets[3] = {gpu::shader::TexRet::kFloat, gpu::shader::TexRet::kInt, gpu::shader::TexRet::kUint};
        for (uint32_t r = 0; r < 3u; ++r) {
            gpu::shader::Module mi;
            mi.stage = gpu::shader::Stage::kFragment;
            const uint32_t uv = mi.input(gpu::shader::Sem::kTexCoord, 0);
            const uint32_t out = mi.output(gpu::shader::Sem::kColor, 0);
            mi.sampler(0, target, rets[r]);
            const uint32_t t = mi.temp();
            auto& op = mi.emit(gpu::shader::Op::kTex, gpu::shader::rdst(t), gpu::shader::isrc(uv));
            op.unit = 0; op.target = target;
            mi.emit(gpu::shader::Op::kMov, gpu::shader::odst(out), gpu::shader::rsrc(t));
            assert(usc::compile_fragment(mi, pr[r]));
        }
        for (uint32_t r = 1; r < 3u; ++r) {
            assert(pr[r].bytes() == pr[0].bytes());
            uint32_t diff = 0;
            for (uint32_t i = 0; i < pr[0].bytes(); ++i)
                if (pr[r].code[i] != pr[0].code[i]) diff += pr[0].code[i] == 0xf4u && pr[r].code[i] == 0xe4u ? 1u : 100u;
            assert(diff == 1u);
        }
    }

    // Fixed-function blend and colour mask are lowered into the fragment
    // program: unpck the destination from PIXOUT, compute per component and
    // pack through the normal kColor0 output.
    {
        gpu::shader::Module mbl;
        mbl.stage = gpu::shader::Stage::kFragment;
        const uint32_t bi = mbl.input(gpu::shader::Sem::kColor, 0);
        const uint32_t bo = mbl.output(gpu::shader::Sem::kColor, 0);
        mbl.emit(gpu::shader::Op::kMov, gpu::shader::odst(bo), gpu::shader::isrc(bi));
        assert(!mbl.failed());
        usc::FragBlend fb{};
        fb.enable = true;
        fb.src_rgb = 6; fb.dst_rgb = 7; fb.eq_rgb = 0; // SRC_ALPHA / 1-SRC_ALPHA / ADD
        fb.src_a = 6; fb.dst_a = 7; fb.eq_a = 0;
        fb.color_mask = 0xfu;
        usc::FragProgram pb{};
        assert(usc::compile_fragment(mbl, pb, false, fb));
        assert(pb.bytes() > 32u && (pb.bytes() & 15u) == 0u && pb.temps <= 64u);
        bool unp = false;
        for (uint32_t i = 0; i + 4u <= pb.bytes(); ++i)
            if (pb.code[i] == 0x38 && pb.code[i + 1] == 0x8a &&
                pb.code[i + 2] == 0x06 && pb.code[i + 3] == 0x9c)
                unp = true;
        assert(unp);

        // Subtract / reverse subtract, min/max, const factors and masks.
        const uint8_t eqs[5] = {0, 1, 2, 3, 4};
        for (uint8_t e : eqs) {
            usc::FragBlend f2 = fb;
            f2.eq_rgb = e; f2.eq_a = e;
            if (e >= 3) {
                f2.src_rgb = 0; f2.dst_rgb = 0; f2.src_a = 1; f2.dst_a = 1;
            }
            usc::FragProgram p2{};
            assert(usc::compile_fragment(mbl, p2, false, f2));
            assert(p2.bytes() > 0 && (p2.bytes() & 15u) == 0u);
        }
        {
            usc::FragBlend f3{};
            f3.color_mask = 0x5; // keep R and B from destination, write G/A
            usc::FragProgram p3{};
            assert(usc::compile_fragment(mbl, p3, false, f3));
            bool unp = false;
            for (uint32_t i = 0; i + 4u <= p3.bytes(); ++i)
                if (p3.code[i] == 0x38 && p3.code[i + 1] == 0x8a &&
                    p3.code[i + 2] == 0x06 && p3.code[i + 3] == 0x9c)
                    unp = true;
            assert(unp);
        }
        {
            usc::FragBlend f4 = fb;
            f4.src_rgb = 10; f4.dst_rgb = 11; f4.src_a = 12; f4.dst_a = 13;
            f4.color[0] = 0.25f; f4.color[1] = 0.5f;
            f4.color[2] = 0.75f; f4.color[3] = 0.6f;
            usc::FragProgram p4{};
            assert(usc::compile_fragment(mbl, p4, false, f4));
            assert(p4.bytes() > 0 && (p4.bytes() & 15u) == 0u);
        }
        {
            usc::FragBlend bad = fb;
            bad.src_rgb = 15; // dual-source factor is not supported
            usc::FragProgram pbad{};
            assert(!usc::compile_fragment(mbl, pbad, false, bad));
            assert(pbad.why != nullptr);
        }
    }

    // Unsupported op is declined cleanly.
    gpu::shader::Module mu;
    mu.stage = gpu::shader::Stage::kFragment;
    const uint32_t uo = mu.output(gpu::shader::Sem::kColor, 0);
    const uint32_t ui = mu.input(gpu::shader::Sem::kColor, 0);
    const uint32_t ut = mu.temp();
    mu.emit(gpu::shader::Op::kSin, gpu::shader::rdst(ut), gpu::shader::isrc(ui));
    mu.emit(gpu::shader::Op::kMov, gpu::shader::odst(uo), gpu::shader::rsrc(ut));
    usc::FragProgram pu{};
    assert(!usc::compile_fragment(mu, pu));
    assert(pu.why != nullptr && std::strcmp(pu.why, "unsupported shader op") == 0);
}

void test_pds() {
    // Captured vertex PDS (A04 +0x400).
    {
        const auto p = pds::vertex_passthrough(0x18000u, 0x200006000ULL, 8u);
        static const uint32_t dw[] = {0x00018000u, 0x00000000u, 0x00000020u, 0x00000000u,
                                      0x00006000u, 0x00000002u, 0x80000008u, 0x00000000u};
        static const uint32_t cw[] = {0xe0080083u, 0xfc000002u, 0xd3000000u};
        assert(p.data_words() == 8u && p.code_words() == 3u);
        for (uint32_t i = 0; i < 8u; ++i) assert(p.data[i] == dw[i]);
        for (uint32_t i = 0; i < 3u; ++i) assert(p.code[i] == cw[i]);
    }
    // Captured triangle pixel kick (A04 +0xa0).
    {
        const auto p = pds::pixel_kick(0x18560u, 8u);
        assert(p.data[0] == 0x00018560u && p.data[1] == 0x00000010u && p.data_words() == 8u);
        assert(p.code[0] == 0xf4000002u && p.code_words() == 1u);
        const auto p4 = pds::pixel_kick(0x184d0u, 4u);
        assert(p4.data[1] == 0x00000008u);
    }
    // Captured pixel event PDS (A04 +0x000) and PBE state words.
    {
        const auto p = pds::pixel_event(0x18480u, 0x200000000ULL);
        static const uint32_t dw[] = {0x00018480u, 0x00000008u, 0x80000000u, 0x00082000u, 0x90000002u};
        assert(p.data_words() == 8u && p.code_words() == 2u);
        for (uint32_t i = 0; i < 5u; ++i) assert(p.data[i] == dw[i]);
        for (uint32_t i = 5u; i < 8u; ++i) assert(p.data[i] == 0u);
        assert(p.code[0] == 0xf0040101u && p.code[1] == 0xf4000002u);
        const auto s = pds::pixel_event(0x18480u, 0x4000000000ULL);
        assert(s.data[2] == 0u && s.data[3] == 0x00082010u);
    }
    // Captured flat coefficient program and perspective W+vec4 variant.
    {
        const auto f = pds::coeff_flat_vec4();
        static const uint32_t fw[] = {0x000c0000u, 0x80000000u, 0u, 0u};
        for (uint32_t i = 0; i < 4u; ++i) assert(f.data[i] == fw[i]);
        assert(f.code[0] == 0xf4000004u && f.code_words() == 1u);
        const auto p = pds::coeff_perspective_vec4();
        static const uint32_t pw[] = {0x03000000u, 0u, 0x030d0202u, 0x80400000u};
        for (uint32_t i = 0; i < 4u; ++i) assert(p.data[i] == pw[i]);
        assert(p.code[0] == 0xf0000004u && p.code[1] == 0xf4000104u && p.code_words() == 2u);
        const auto n = pds::coeff_noperspective_vec4();
        assert(n.data[0] == 0x030c0000u && n.data[1] == 0x80000000u);
        assert(n.code[0] == 0xf4000004u && n.code_words() == 1u);
    }
    // Texture state PDS data block and UniTex code (1..8 units).
    {
        const auto d = pds::texture_state_data(0x200017200ULL);
        assert(d.data_words() == 4u && d.code_words() == 0u);
        assert(d.data[0] == 0x00017200u && d.data[1] == 0x00000002u);
        assert(d.data[2] == 0x90000010u && d.data[3] == 0u);
        const auto d8 = pds::texture_state_data(0x200017200ULL, 8u);
        assert(d8.data_words() == 4u && (d8.data[2] & 0xfffu) == 64u);
        const auto c = pds::texture_unitex_code();
        assert(c.data_words() == 0u && c.code_words() == 2u);
        assert(c.code[0] == 0xf4020000u && c.code[1] == 0xd3000000u);
    }
    // Multi-RT pixel event PDS and CDM compute kick / shared update PDS.
    {
        const uint64_t vas[3] = {0x200000000ULL, 0x200010000ULL, 0x200020000ULL};
        const auto mrt = pds::pixel_event_mrt(0x18480u, vas, 3u);
        assert(mrt.data_words() == 12u && mrt.code_words() == 2u);
        assert(mrt.data[0] == 0x00018480u);
        assert(mrt.data[2] == pbe_state_word0(vas[0]));
        assert(mrt.data[4] == pbe_state_word0(vas[1]));
        assert(mrt.data[6] == pbe_state_word0(vas[2]));

        const auto ck = pds::compute_kick(0x20000u, 12u, 4u);
        assert(ck.data_words() == 4u && ck.code_words() == 1u);
        assert(ck.data[0] == 0x00020000u && ck.code[0] == 0xf4000002u);

        const auto su = pds::compute_shared_update(0x200080000ULL, 16u);
        assert(su.data_words() == 4u && su.code_words() == 2u);
        assert(su.data[0] == 0x00080000u && su.data[1] == 0x00000002u);
        assert((su.data[2] & 0x3fu) == 16u);
    }
}

void test_modern_usc_and_compute() {
    // Load-op of 1..4 colour targets (prim_test runs it on the model); none, five or outputs beyond the four output
    // registers or overlapping refused
    {
        gpu::Vec<uint8_t> bg;
        usc::FragOut outs[5]{};
        assert(!usc::compile_background(0u, outs, bg) && !usc::compile_background(5u, outs, bg));
        for (uint32_t n = 1, last = 0; n <= 4u; last = static_cast<uint32_t>(bg.size()), ++n)
            assert(usc::compile_background(n, outs, bg) && bg.size() % 16u == 0u && bg.size() > last &&
                   bg.size() <= usc::kBackgroundMaxBytes);
        usc::FragOut h{usc::OutFmt::kF16, 4u, 0u}, f{usc::OutFmt::kF32, 1u, 2u}, g{usc::OutFmt::kF16, 2u, 3u};
        const usc::FragOut ok[] = {h, f, g};
        uint8_t reg[4];
        assert(usc::compile_background(3u, ok, bg) && usc::out_regs(ok, 3u, reg) && reg[0] == 0u && reg[1] == 2u && reg[2] == 3u);
        h.reg = 3u;
        assert(!usc::compile_background(1u, &h, bg)); // two registers from the last
        f.reg = 1u;
        const usc::FragOut overlap[] = {usc::FragOut{usc::OutFmt::kF16, 4u, 0u}, f};
        assert(!usc::compile_background(2u, overlap, bg));
        f.reg = 0u, f.chans = 2u;
        assert(!usc::compile_background(1u, &f, bg)); // raw F32 of one channel only
        // a one channel F16 or a U8 target takes its register, four F16 channels two
        const usc::FragOut r16[] = {usc::FragOut{usc::OutFmt::kF16, 1u, 0u}, usc::FragOut{usc::OutFmt::kU8, 4u, 0u}};
        const usc::FragOut u8h[] = {usc::FragOut{usc::OutFmt::kU8, 4u, 0u}, usc::FragOut{usc::OutFmt::kF16, 4u, 0u}};
        const usc::FragOut u8u8[] = {usc::FragOut{usc::OutFmt::kU8, 4u, 1u}, usc::FragOut{usc::OutFmt::kU8, 4u, 0u}};
        assert(!usc::out_regs(r16, 2u, reg) && !usc::out_regs(u8h, 2u, reg) && usc::out_regs(u8u8, 2u, reg));
        // integer fields: 8 bits per register four, 16 two, 32 one, 10, 10, 10, 2 one register; other widths refused
        using O = usc::OutFmt;
        const auto io = [](uint8_t chans, uint8_t bits, uint8_t r) { return usc::FragOut{O::kInt, chans, r, false, false, bits}; };
        const usc::FragOut i8[] = {io(4, 8, 0), io(4, 10, 1), io(2, 16, 2), io(1, 32, 3)};
        assert(usc::out_regs(i8, 4u, reg) && usc::compile_background(4u, i8, bg));
        const usc::FragOut i16[] = {io(4, 16, 0), io(3, 16, 2)}, i32[] = {io(4, 32, 0)}, i32b[] = {io(2, 32, 0), io(1, 8, 1)};
        assert(usc::out_regs(i16, 2u, reg) && usc::out_regs(i32, 1u, reg) && !usc::out_regs(i32b, 2u, reg));
        const usc::FragOut bad[] = {io(4, 12, 0), io(2, 10, 0), io(4, 32, 1), io(4, 16, 3), io(0, 8, 0)};
        for (const usc::FragOut& o : bad) assert(!usc::out_regs(&o, 1u, reg) && !usc::compile_background(1u, &o, bg));
        // the load-op moves the raw words of every register: one more mov per register
        gpu::Vec<uint8_t> b1, b4;
        assert(usc::compile_background(1u, &i8[3], b1) && usc::compile_background(1u, i32, b4) && b4.size() > b1.size());
    }
    // Integer targets: fields packed with and, shift and or, the logic op on the packed words, no blending
    {
        gpu::shader::Module m;
        m.stage = gpu::shader::Stage::kFragment;
        const uint32_t in = m.input(gpu::shader::Sem::kColor, 0), o = m.output(gpu::shader::Sem::kColor, 0), t = m.temp();
        m.emit(gpu::shader::Op::kF2I, gpu::shader::rdst(t), gpu::shader::isrc(in));
        m.emit(gpu::shader::Op::kMov, gpu::shader::odst(o), gpu::shader::rsrc(t));
        usc::FragBlend fb{};
        usc::FragProgram p8{}, p16{}, p32{}, plog{}, pmask{}, pbl{};
        fb.out = usc::FragOut{usc::OutFmt::kInt, 4u, 0u, false, false, 8u};
        assert(usc::compile_fragment(m, p8, false, fb));
        fb.out.bits = 16u;
        assert(usc::compile_fragment(m, p16, false, fb));
        fb.out.bits = 32u;
        assert(usc::compile_fragment(m, p32, false, fb) && p32.bytes() < p16.bytes());
        fb.out.bits = 8u, fb.logic = true, fb.logic_op = static_cast<uint8_t>(abi::PipeLogicOp::kXor);
        assert(usc::compile_fragment(m, plog, false, fb) && plog.bytes() > p8.bytes());
        fb.logic = false, fb.color_mask = 0x5u;
        assert(usc::compile_fragment(m, pmask, false, fb) && pmask.bytes() > p8.bytes());
        fb.color_mask = 0xfu, fb.enable = true, fb.src_rgb = fb.src_a = 1u;
        assert(!usc::compile_fragment(m, pbl, false, fb) && pbl.why && !std::strcmp(pbl.why, "blending on an integer target"));
    }

    // MRT fragment shader (3 colour targets) + kCeil + kKill (discard).
    {
        gpu::shader::Module m;
        m.stage = gpu::shader::Stage::kFragment;
        const uint32_t in = m.input(gpu::shader::Sem::kColor, 0);
        const uint32_t o0 = m.output(gpu::shader::Sem::kColor, 0);
        const uint32_t o1 = m.output(gpu::shader::Sem::kColor, 1);
        const uint32_t o2 = m.output(gpu::shader::Sem::kColor, 2);
        const uint32_t t0 = m.temp();
        const uint32_t half = m.imm_f(0.5f, 0.5f, 0.5f, 0.5f);
        m.emit(gpu::shader::Op::kCeil, gpu::shader::rdst(t0), gpu::shader::isrc(in));
        m.emit(gpu::shader::Op::kKill, gpu::shader::Dst{}, gpu::shader::rsrc(t0));
        m.emit(gpu::shader::Op::kMov, gpu::shader::odst(o0), gpu::shader::rsrc(t0));
        m.emit(gpu::shader::Op::kMov, gpu::shader::odst(o1), gpu::shader::msrc(half));
        m.emit(gpu::shader::Op::kMov, gpu::shader::odst(o2), gpu::shader::isrc(in));
        assert(!m.failed());

        usc::FragProgram p{};
        assert(usc::compile_fragment(m, p));
        assert(p.num_targets == 3u && p.uses_discard);
        assert(p.bytes() > 0u && (p.bytes() & 15u) == 0u);
        // outputs beyond the four registers and logic ops on F16 outputs refused
        usc::FragBlend b[usc::kMaxColorTargets]{};
        b[0].out = {usc::OutFmt::kF16, 4u, 0u}, b[1].out = {usc::OutFmt::kF16, 4u, 2u}, b[2].out = {usc::OutFmt::kU8, 4u, 3u};
        assert(!usc::compile_fragment(m, p, false, b));
        b[1].out = {usc::OutFmt::kF32, 1u, 2u};
        assert(usc::compile_fragment(m, p, false, b) && p.num_targets == 3u);
        b[0].logic = true;
        assert(!usc::compile_fragment(m, p, false, b));
    }
    // Dual-source blending: the second colour with one target; refused without it, with two targets, for a second
    // kColor1 or a repeated target
    {
        namespace S = gpu::shader;
        auto make = [](S::Module& m, bool c1, bool c1_twice, bool two, bool rep) {
            m.stage = S::Stage::kFragment;
            const uint32_t in = m.input(S::Sem::kColor, 0);
            m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor, 0)), S::isrc(in));
            if (c1) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor1, 0)), S::isrc(in, S::swz(3, 2, 1, 0)));
            if (two) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor, 1)), S::isrc(in));
            // a repeated declaration, written through its own slot
            if (c1_twice || rep) {
                m.outputs.push(m.outputs[c1_twice ? 1u : 0u]);
                m.emit(S::Op::kMov, S::odst(static_cast<uint32_t>(m.outputs.size() - 1u)), S::isrc(in));
            }
        };
        usc::FragBlend b[usc::kMaxColorTargets]{};
        b[0].enable = true, b[0].src_rgb = b[0].src_a = 15u, b[0].dst_rgb = b[0].dst_a = 18u;
        b[0].eq_rgb = b[0].eq_a = 0u, b[0].color_mask = 0xfu;
        usc::FragProgram p{};
        S::Module ok, none, twice, two, rep;
        make(ok, true, false, false, false), make(none, false, false, false, false), make(twice, true, true, false, false);
        make(two, true, false, true, false), make(rep, false, false, false, true);
        assert(usc::compile_fragment(ok, p, false, b) && p.num_targets == 1u);
        assert(!usc::compile_fragment(none, p, false, b) && !usc::compile_fragment(two, p, false, b));
        assert(!usc::compile_fragment(twice, p, false, b) && !usc::compile_fragment(rep, p));
        b[0].src_rgb = b[0].src_a = 1u, b[0].dst_rgb = b[0].dst_a = 0u;
        assert(usc::compile_fragment(ok, p, false, b) && !b[0].dual_source());
    }
    // Register recycling keeps temp count bounded across a long chain of dead temps.
    {
        gpu::shader::Module m;
        m.stage = gpu::shader::Stage::kFragment;
        const uint32_t in = m.input(gpu::shader::Sem::kColor, 0);
        const uint32_t out = m.output(gpu::shader::Sem::kColor, 0);
        const uint32_t one = m.imm_f(1.0f, 1.0f, 1.0f, 1.0f);
        uint32_t cur = m.temp();
        m.emit(gpu::shader::Op::kMov, gpu::shader::rdst(cur), gpu::shader::isrc(in));
        for (uint32_t i = 0; i < 12u; ++i) {
            const uint32_t nxt = m.temp();
            m.emit(gpu::shader::Op::kAdd, gpu::shader::rdst(nxt),
                   gpu::shader::rsrc(cur), gpu::shader::msrc(one));
            cur = nxt;
        }
        m.emit(gpu::shader::Op::kMov, gpu::shader::odst(out), gpu::shader::rsrc(cur));
        usc::FragProgram p{};
        assert(usc::compile_fragment(m, p));
        assert(p.temps <= 24u); // without recycling, 13 vec4 temps would exceed 52 regs
    }
    // Compute shader compilation (kMov / kAdd / kBarrier / kStG / kLdG).
    {
        gpu::shader::Module cs;
        cs.stage = gpu::shader::Stage::kCompute;
        cs.local_size[0] = 64u;
        cs.local_size[1] = 1u;
        cs.local_size[2] = 1u;
        const uint32_t addr = cs.imm_u(0u, 0u, 0u, 0u);
        const uint32_t val = cs.imm_f(2.0f, 3.0f, 4.0f, 5.0f);
        const uint32_t r0 = cs.temp(), r1 = cs.temp();
        cs.emit(gpu::shader::Op::kLdG, gpu::shader::rdst(r0), gpu::shader::msrc(addr));
        cs.emit(gpu::shader::Op::kAdd, gpu::shader::rdst(r1),
                gpu::shader::rsrc(r0), gpu::shader::msrc(val));
        cs.emit(gpu::shader::Op::kBarrier, gpu::shader::Dst{});
        cs.emit(gpu::shader::Op::kStG, gpu::shader::Dst{},
                gpu::shader::msrc(addr), gpu::shader::rsrc(r1));
        assert(!cs.failed());

        // A barrier across more instances than one task holds is declined
        usc::ComputeProgram cp{};
        assert(!usc::compile_compute(cs, cp) && cp.why);
        cs.local_size[0] = 32u;
        assert(usc::compile_compute(cs, cp));
        assert(cp.local_size[0] == 32u && cp.local_size[1] == 1u && cp.local_size[2] == 1u);
        assert(cp.sbuf_mask == 1u && cp.shared_dwords == 2u);
        assert(cp.bytes() > 0u && (cp.bytes() & 15u) == 0u);
    }
    // Extended USC ISA: control flow (if/else/loop/break), int ALU, cmp/sel,
    // derivatives (ddx/ddy), explicit LOD texture (txl), and storage images.
    {
        gpu::shader::Module mx;
        mx.stage = gpu::shader::Stage::kFragment;
        const uint32_t uv = mx.input(gpu::shader::Sem::kTexCoord, 0);
        const uint32_t out = mx.output(gpu::shader::Sem::kColor, 0);
        mx.sampler(0, gpu::shader::TexTarget::k3D, gpu::shader::TexRet::kFloat);
        const uint32_t c0 = mx.imm_f(0.5f, 0.5f, 0.5f, 0.5f);
        const uint32_t i1 = mx.imm_u(1u, 1u, 1u, 1u);
        const uint32_t t0 = mx.temp(), t1 = mx.temp(), t2 = mx.temp(), cmp = mx.temp();
        mx.emit(gpu::shader::Op::kDdx, gpu::shader::rdst(t0), gpu::shader::isrc(uv));
        mx.emit(gpu::shader::Op::kDdy, gpu::shader::rdst(t1), gpu::shader::isrc(uv));
        mx.emit(gpu::shader::Op::kSlt, gpu::shader::rdst(cmp), gpu::shader::rsrc(t0), gpu::shader::msrc(c0));
        mx.emit(gpu::shader::Op::kIf, gpu::shader::Dst{}, gpu::shader::rsrc(cmp));
        auto& txl = mx.emit(gpu::shader::Op::kTxl, gpu::shader::rdst(t2), gpu::shader::isrc(uv), gpu::shader::msrc(c0));
        txl.unit = 0; txl.target = gpu::shader::TexTarget::k3D;
        mx.emit(gpu::shader::Op::kElse, gpu::shader::Dst{});
        mx.emit(gpu::shader::Op::kIAdd, gpu::shader::rdst(t2), gpu::shader::rsrc(t0), gpu::shader::msrc(i1));
        mx.emit(gpu::shader::Op::kEndIf, gpu::shader::Dst{});
        mx.emit(gpu::shader::Op::kLoop, gpu::shader::Dst{});
        mx.emit(gpu::shader::Op::kBreak, gpu::shader::Dst{});
        mx.emit(gpu::shader::Op::kEndLoop, gpu::shader::Dst{});
        mx.emit(gpu::shader::Op::kSel, gpu::shader::odst(out), gpu::shader::rsrc(cmp), gpu::shader::rsrc(t2), gpu::shader::rsrc(t1));
        assert(!mx.failed());

        usc::FragProgram px{};
        assert(usc::compile_fragment(mx, px));
        assert(px.uses_control_flow && px.uses_texture);
        assert(px.bytes() > 0u && (px.bytes() & 15u) == 0u);
    }
    // Fragment storage images are declined with a reason
    {
        gpu::shader::Module mi;
        mi.stage = gpu::shader::Stage::kFragment;
        const uint32_t uv = mi.input(gpu::shader::Sem::kTexCoord, 0);
        const uint32_t out = mi.output(gpu::shader::Sem::kColor, 0);
        mi.image(0, gpu::shader::TexTarget::k2D, gpu::shader::TexRet::kFloat, true);
        auto& st = mi.emit(gpu::shader::Op::kStImg, gpu::shader::Dst{}, gpu::shader::isrc(uv), gpu::shader::isrc(uv));
        st.unit = 0;
        mi.emit(gpu::shader::Op::kMov, gpu::shader::odst(out), gpu::shader::isrc(uv));
        assert(!mi.failed());
        usc::FragProgram pi{};
        assert(!usc::compile_fragment(mi, pi) && pi.why);
    }
    // Hardware vertex shader compilation + multi-stream PDS vertex fetch & stream-out.
    {
        gpu::shader::Module vs;
        vs.stage = gpu::shader::Stage::kVertex;
        const uint32_t pos_in = vs.input(gpu::shader::Sem::kGeneric, 0);
        const uint32_t col_in = vs.input(gpu::shader::Sem::kGeneric, 1);
        const uint32_t pos_out = vs.output(gpu::shader::Sem::kPosition, 0);
        const uint32_t col_out = vs.output(gpu::shader::Sem::kColor, 0);
        const uint32_t scale = vs.imm_f(2.0f, 2.0f, 1.0f, 1.0f);
        vs.emit(gpu::shader::Op::kMul, gpu::shader::odst(pos_out), gpu::shader::isrc(pos_in), gpu::shader::msrc(scale));
        vs.emit(gpu::shader::Op::kMov, gpu::shader::odst(col_out), gpu::shader::isrc(col_in));
        assert(!vs.failed());

        usc::VertProgram vp{};
        assert(usc::compile_vertex(vs, vp));
        assert(vp.input_dwords == 8u && vp.output_dwords == 8u);
        assert(vp.bytes() > 0u && (vp.bytes() & 15u) == 0u);

        pds::VertexAttr attrs[2]{};
        attrs[0] = {0x4000010000ULL, 32u, 0u, 4u, 0u, 0u};
        attrs[1] = {0x4000010000ULL, 32u, 16u, 4u, 4u, 0u};
        const auto vf = pds::vertex_attrib_fetch(0x18000u, attrs, 2u, vp.temps);
        assert(vf.data_words() >= 10u && vf.code_words() == 6u);
        // Streams up to the 6-bit data operand of the last DOUTD, none dropped
        pds::VertexAttr many[17]{};
        for (uint32_t i = 0; i < 17u; ++i) many[i] = {0x4000010000ULL, 16u, 0u, 4u, 4u * i, 0u};
        const auto v16 = pds::vertex_attrib_fetch(0x18000u, many, 16u, vp.temps);
        assert(v16.code_words() == 34u && v16.data_words() == 68u && (v16.code[31] & 0x3fu) == 63u);
        assert(pds::vertex_attrib_fetch(0x18000u, many, 17u, vp.temps).empty());
        assert(pds::coeff_program(5u, true).code_words() == 6u && pds::coeff_program(33u, false).empty());

        const auto so = pds::stream_out_program(0x4000020000ULL, 4096u, 8u);
        assert(so.data_words() == 4u && so.code_words() == 2u);
        assert(so.data[2] == 4096u && so.data[3] == 8u);
    }
    // Each memory access is waited for at once (Mesa pco_schedule.c), a barrier within one task costs nothing
    {
        gpu::shader::Module cs;
        cs.stage = gpu::shader::Stage::kCompute;
        cs.local_size[0] = 32u; cs.local_size[1] = 1u; cs.local_size[2] = 1u;
        const uint32_t addr = cs.imm_u(0u, 0u, 0u, 0u);
        const uint32_t r0 = cs.temp(), r1 = cs.temp(), r2 = cs.temp();
        auto& l0 = cs.emit(gpu::shader::Op::kLdG, gpu::shader::rdst(r0), gpu::shader::msrc(addr));
        l0.unit = 0;
        auto& l1 = cs.emit(gpu::shader::Op::kLdG, gpu::shader::rdst(r1), gpu::shader::msrc(addr));
        l1.unit = 1;
        cs.emit(gpu::shader::Op::kAdd, gpu::shader::rdst(r2), gpu::shader::rsrc(r0), gpu::shader::rsrc(r1));
        cs.emit(gpu::shader::Op::kBarrier, gpu::shader::Dst{});
        usc::ComputeProgram cp{};
        assert(usc::compile_compute(cs, cp));
        uint32_t wdf_count = 0u;
        for (uint32_t i = 0; i + 4u <= cp.bytes(); ++i)
            if (cp.code[i] == 0x02 && cp.code[i + 1] == 0x80 && cp.code[i + 2] == 0x6a && cp.code[i + 3] == 0xff)
                ++wdf_count;
        assert(wdf_count == 2u);
    }
}

} // namespace

int main() {
    test_encoders();
    test_fragment_ir();
    test_pds();
    test_modern_usc_and_compute();
    std::puts("pvr-rogue usc/pds: ok");
    return 0;
}
