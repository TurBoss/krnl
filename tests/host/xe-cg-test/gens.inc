// IR test modules shared with tests/host/sm20-test/sm20_test.cc (copied verbatim)
// --- IR construction helpers ---
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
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

static Module fp_tex(TexTarget tt, Op op, uint8_t mask = 0xf, bool sat_ = false, uint8_t unit = 3, const int8_t* off = nullptr) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t uv = m.input(Sem::kTexCoord, 0), extra = m.input(Sem::kGeneric, 4), dd = m.input(Sem::kGeneric, 5);
    const uint32_t o = m.output(Sem::kColor, 1);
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
    case Op::kTg4: in = &m.emit(op, d, ir::rsrc(t), rep(immu(m, 0, 1, 2, 3), unit & 3)); break;
    case Op::kLodq: in = &m.emit(op, d, ir::rsrc(t)); break;
    case Op::kTxs:
        m.emit(Op::kAnd, ir::rdst(t + 1), ir::isrc(uv), immu(m, 3, 3, 3, 3));
        in = &m.emit(op, d, rep(ir::rsrc(t + 1), 0));
        break;
    default: break;
    }
    in->unit = unit, in->target = tt;
    for (unsigned k = 0; off && k < ir::offset_axes(tt); ++k) in->offset[k] = off[k];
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

// Two source colours for target 0, also with depth and kill; with a second target the second source is dropped
static Module fp_dual(bool depth, bool kill, bool second) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1);
    const uint32_t o1 = m.output(Sem::kColor1), o0 = m.output(Sem::kColor, 0);
    const uint32_t t = m.temp();
    m.emit(Op::kMul, ir::rdst(t), ir::isrc(a), ir::isrc(b));
    m.emit(Op::kAdd, ir::odst(o0), ir::rsrc(t), ir::isrc(b));
    m.emit(Op::kMad, ir::odst(o1), ir::rsrc(t), ir::isrc(a, ir::swz(3, 2, 1, 0)), ir::isrc(a));
    if (second) m.emit(Op::kMov, ir::odst(m.output(Sem::kColor, 1)), ir::isrc(b));
    if (depth) m.emit(Op::kMov, sat(ir::odst(m.output(Sem::kDepth, 0, 1), 1)), rep(ir::rsrc(t), 2));
    if (kill) {
        const uint32_t k = m.temp();
        m.emit(Op::kSlt, ir::rdst(k, 1), rep(ir::isrc(a), 0), rep(ir::isrc(b), 0));
        m.emit(Op::kKill, ir::Dst{}, rep(ir::rsrc(k), 0));
    }
    return m;
}

// Only the second source colour is written, the first one is undefined
static Module fp_dual_only(bool depth, bool kill) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1);
    m.emit(Op::kMad, ir::odst(m.output(Sem::kColor1)), ir::isrc(a), ir::isrc(b, ir::swz(3, 2, 1, 0)), ir::isrc(b));
    if (depth) m.emit(Op::kMov, sat(ir::odst(m.output(Sem::kDepth, 0, 1), 1)), rep(ir::isrc(a), 2));
    if (kill) {
        const uint32_t k = m.temp();
        m.emit(Op::kSlt, ir::rdst(k, 1), rep(ir::isrc(a), 0), rep(ir::isrc(b), 0));
        m.emit(Op::kKill, ir::Dst{}, rep(ir::rsrc(k), 0));
    }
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

// Texture operands that need messages of their own: pulled constants and scratch array elements
static Module fp_tex_operands(Op op, bool scratch) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t uv = m.input(Sem::kTexCoord, 0), o = m.output(Sem::kColor);
    m.cbuf(0, 4);
    const uint32_t t = m.temp(2), arr = m.temp(3);
    m.array(arr, 3);
    m.sampler(3, op == Op::kTxf ? TexTarget::k3D : TexTarget::k2D);
    for (uint32_t k = 0; k < 3; ++k) m.emit(op == Op::kTxf ? Op::kF2I : Op::kMov, ir::rdst(arr + k), ir::isrc(uv, ir::swz(k, 3, 1, 0)));
    m.emit(Op::kMov, ir::rdst(t), ir::isrc(uv));
    if (op == Op::kTxf) m.emit(Op::kF2I, ir::rdst(t), ir::rsrc(t));
    auto operand = [&](uint32_t k) { return scratch ? ir::rsrc(arr + k) : ir::csrc(0, k); };
    ir::Inst& in = op == Op::kTxd ? m.emit(op, ir::odst(o), ir::rsrc(t), operand(1), operand(2))
                                  : m.emit(op, ir::odst(o), operand(0), operand(1));
    in.unit = 3, in.target = op == Op::kTxf ? TexTarget::k3D : TexTarget::k2D;
    return m;
}

// The same integer program as a fragment shader with flat inputs
static Module as_fragment(Module m) {
    m.stage = Stage::kFragment;
    for (auto& i : m.inputs) i.interp = Interp::kFlat;
    uint8_t k = 0;
    for (auto& o : m.outputs) o.sem = Sem::kColor, o.index = k++;
    return m;
}

// Values kept by the lanes outside a branch that sends messages with unmasked headers and then replaces the values
static Module masked_header(bool loop, uint32_t live) {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1), o = m.output(Sem::kColor);
    const uint32_t arr = m.temp(8), t = m.temp(live), x = m.temp(2);
    m.array(arr, 8);
    for (uint32_t k = 0; k < 8; ++k) m.emit(Op::kMov, ir::rdst(arr + k), imm4(m, 1.0f * k, 2, 3, 4));
    m.emit(Op::kF2I, ir::rdst(x, 1), rep(ir::isrc(b), 0));
    m.emit(Op::kMov, ir::rdst(x + 1), imm4(m, 0, 0, 0, 0));
    for (uint32_t k = 0; k < live; ++k) m.emit(Op::kMul, ir::rdst(t + k), ir::isrc(a, ir::swz(k & 3, (k + 1) & 3, 2, 0)), imm4(m, 1.0f * k, 2, 3, 4));
    if (loop) m.emit(Op::kLoop);
    m.emit(Op::kSgt, ir::rdst(x + 1, 1), rep(ir::isrc(b), 1), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(x + 1), 0));
    ir::Dst d = ir::rdst(arr, 1);
    d.rel = x;
    m.emit(Op::kMov, d, ir::isrc(b));
    m.emit(Op::kMov, ir::rdst(x + 1, 2), rep(ir::rsrc(arr + 1), 0));
    if (loop) m.emit(Op::kBreak), m.emit(Op::kEndIf);
    for (uint32_t k = 0; k < live; ++k) m.emit(Op::kAdd, ir::rdst(t + k), ir::isrc(b, ir::swz_rep(k & 3)), rep(ir::rsrc(x + 1), 1));
    if (loop) {
        m.emit(Op::kMov, d, ir::isrc(a));
        m.emit(Op::kIAdd, ir::rdst(x, 1), rep(ir::rsrc(x), 0), immu(m, 1, 0, 0, 0));
        m.emit(Op::kIGe, ir::rdst(x + 1, 1), rep(ir::rsrc(x), 0), immu(m, 4, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(x + 1), 0));
        m.emit(Op::kBreak), m.emit(Op::kEndIf), m.emit(Op::kEndLoop);
    } else {
        m.emit(Op::kEndIf);
    }
    m.emit(Op::kMov, ir::odst(o), ir::rsrc(t));
    for (uint32_t k = 1; k < live; ++k)
        m.emit(Op::kAdd, ir::odst(o), ir::Src{File::kOutput, ir::kSwzId, false, false, 0, 0, o, ir::kNoRel}, ir::rsrc(t + k));
    return m;
}

// Shift and mask sequences that become bit field instructions
static Module bit_fields() {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1);
    const uint32_t t = m.temp(6);
    uint8_t n = 0;
    auto out = [&](ir::Src s) { m.emit(Op::kMov, ir::odst(m.output(Sem::kGeneric, n++)), s); };
    struct { uint32_t shift, mask; } const ex[] = {{5, 0xff}, {30, 0xff}, {0, 0xf}, {3, 0x1fffffff}, {8, 0xffffffff}, {4, 0xf0}, {31, 1}};
    for (const auto& e : ex) {
        m.emit(Op::kUShr, ir::rdst(t), ir::isrc(a), immu(m, e.shift, e.shift, e.shift, e.shift));
        m.emit(Op::kAnd, ir::rdst(t + 1), ir::rsrc(t), immu(m, e.mask, e.mask, e.mask, e.mask));
        out(ir::rsrc(t + 1));
    }
    struct { uint32_t l, r; } const sx[] = {{24, 24}, {8, 20}, {20, 8}, {31, 31}, {0, 4}};
    for (const auto& e : sx) {
        m.emit(Op::kShl, ir::rdst(t), ir::isrc(a), immu(m, e.l, e.l, e.l, e.l));
        m.emit(Op::kIShr, ir::rdst(t + 1), ir::rsrc(t), immu(m, e.r, e.r, e.r, e.r));
        out(ir::rsrc(t + 1));
    }
    const uint32_t masks[] = {0xff00ff00, 1, 0xfffffffe, 0x00ffff00};
    for (const uint32_t k : masks) {
        m.emit(Op::kAnd, ir::rdst(t), ir::isrc(a), immu(m, k, k, k, k));
        m.emit(Op::kAnd, ir::rdst(t + 1), ir::isrc(b), immu(m, ~k, ~k, ~k, k)); // w: not complementary
        m.emit(Op::kOr, ir::rdst(t + 2), ir::rsrc(t), ir::rsrc(t + 1));
        out(ir::rsrc(t + 2));
    }
    // the shifted value changes between shift and mask
    m.emit(Op::kMov, ir::rdst(t), ir::isrc(a));
    m.emit(Op::kUShr, ir::rdst(t + 1), ir::rsrc(t), immu(m, 7, 7, 7, 7));
    m.emit(Op::kMov, ir::rdst(t), ir::isrc(b));
    m.emit(Op::kAnd, ir::rdst(t + 2), ir::rsrc(t + 1), immu(m, 63, 63, 63, 63));
    m.emit(Op::kIAdd, ir::rdst(t + 2), ir::rsrc(t + 2), ir::rsrc(t));
    out(ir::rsrc(t + 2));
    // selection on a mask used twice, inverted and against itself
    m.emit(Op::kULt, ir::rdst(t), ir::isrc(a), ir::isrc(b));
    m.emit(Op::kIEq, ir::rdst(t + 3), ir::rsrc(t), immu(m, 0, 0, 0, 0));
    m.emit(Op::kIAdd, ir::rdst(t + 4), ir::isrc(a), ir::isrc(b));
    m.emit(Op::kSel, ir::rdst(t + 4), ir::rsrc(t + 3), ir::rsrc(t + 4), ir::isrc(b));
    m.emit(Op::kSel, ir::rdst(t), ir::rsrc(t), immu(m, 1, 2, 3, 4), ir::rsrc(t + 4));
    m.emit(Op::kSel, ir::rdst(t + 5), ir::rsrc(t), ir::rsrc(t), ir::isrc(a));
    out(ir::rsrc(t + 5));
    return m;
}

// Reads and writes of one array element in turn; the write after the first read starts the longest chain
static Module scratch_order() {
    Module m;
    m.stage = Stage::kFragment;
    const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1), o = m.output(Sem::kColor);
    const uint32_t arr = m.temp(8), t = m.temp(3), x = m.temp(2);
    m.array(arr, 8);
    for (uint32_t k = 0; k < 8; ++k) m.emit(Op::kMov, ir::rdst(arr + k), imm4(m, 1.0f * k, 2, 3, 4));
    m.emit(Op::kF2I, ir::rdst(x, 1), rep(ir::isrc(b), 0));
    ir::Dst d = ir::rdst(arr);
    ir::Src e = ir::rsrc(arr);
    d.rel = x, e.rel = x;
    m.emit(Op::kF2I, ir::rdst(x + 1), ir::isrc(a)); // the first read takes a long way to the same index
    m.emit(Op::kIAdd, ir::rdst(x, 2), rep(ir::rsrc(x), 0), rep(ir::rsrc(x + 1), 1));
    for (uint32_t k = 0; k < 6; ++k) m.emit(Op::kXor, ir::rdst(x, 2), rep(ir::rsrc(x), 1), rep(ir::rsrc(x + 1), 1 + (k / 2)));
    m.emit(Op::kINeg, ir::rdst(x + 1), ir::rsrc(x + 1));
    m.emit(Op::kIAdd, ir::rdst(x, 2), rep(ir::rsrc(x), 1), rep(ir::rsrc(x + 1), 1));
    ir::Src late = e;
    late.rel_comp = 1;
    m.emit(Op::kMov, ir::rdst(t), late);
    m.emit(Op::kMov, d, ir::isrc(a));
    m.emit(Op::kMov, ir::rdst(t + 1), e);
    for (uint32_t k = 0; k < 12; ++k) m.emit(Op::kAdd, ir::rdst(t + 1), ir::rsrc(t + 1), rep(ir::rsrc(t + 1), k & 3));
    m.emit(Op::kMov, d, ir::isrc(b));
    m.emit(Op::kMov, ir::rdst(t + 2), e);
    m.emit(Op::kAdd, ir::rdst(t), ir::rsrc(t), ir::rsrc(t + 2));
    m.emit(Op::kAdd, ir::odst(o), ir::rsrc(t), ir::rsrc(t + 1));
    return m;
}
