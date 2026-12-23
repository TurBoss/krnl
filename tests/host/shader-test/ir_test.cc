// Host test: IR builder, validator, wire round trip and malformed input rejection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/ir.h"
#include <cstdio>
#include <cstring>
using namespace gpu::shader;
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static void build_vs(Module& m) {
    m.stage = Stage::kVertex;
    const uint32_t pos = m.input(Sem::kGeneric, 0), col = m.input(Sem::kGeneric, 3);
    const uint32_t opos = m.output(Sem::kPosition), ocol = m.output(Sem::kColor);
    m.cbuf(0, 4);
    const uint32_t t = m.temp();
    m.emit(Op::kMul, rdst(t), csrc(0, 0), isrc(pos, swz_rep(0)));
    m.emit(Op::kMad, rdst(t), csrc(0, 1), isrc(pos, swz_rep(1)), rsrc(t));
    m.emit(Op::kMad, rdst(t), csrc(0, 2), isrc(pos, swz_rep(2)), rsrc(t));
    m.emit(Op::kMad, odst(opos), csrc(0, 3), isrc(pos, swz_rep(3)), rsrc(t));
    m.emit(Op::kMov, odst(ocol), isrc(col));
}

int main() {
    Module vs;
    build_vs(vs);
    const char* err = nullptr;
    CHECK(validate(vs, &err));
    gpu::Vec<uint8_t> wire;
    CHECK(serialize(vs, wire));
    Module back;
    CHECK(deserialize(wire.data(), wire.size(), back, &err));
    gpu::Vec<uint8_t> wire2;
    CHECK(serialize(back, wire2) && wire2.size() == wire.size() && !memcmp(wire.data(), wire2.data(), wire.size()));
    char buf[2048];
    dump(back, buf, sizeof buf);
    printf("%s", buf);

    // Every truncation and every single-byte corruption must be rejected or still validate.
    for (size_t n = 0; n < wire.size(); ++n) { Module m; CHECK(!deserialize(wire.data(), n, m)); }
    size_t accepted = 0;
    for (size_t i = 0; i < wire.size(); ++i)
        for (int b = 0; b < 8; ++b) {
            gpu::Vec<uint8_t> w; w.append(wire.data(), wire.size());
            w[i] ^= static_cast<uint8_t>(1u << b);
            Module m;
            if (deserialize(w.data(), w.size(), m)) { ++accepted; CHECK(validate(m)); }
        }
    printf("corruptions accepted (still valid): %zu of %zu\n", accepted, wire.size() * 8);

    // Structural errors
    { Module m; build_vs(m); m.emit(Op::kIf, {}, rsrc(0)); CHECK(!validate(m)); }
    { Module m; build_vs(m); m.emit(Op::kBreak); CHECK(!validate(m)); }
    { Module m; build_vs(m); m.emit(Op::kMov, rdst(0), csrc(0, 4)); CHECK(!validate(m)); }
    { Module m; build_vs(m); m.emit(Op::kDdx, rdst(0), rsrc(0)); CHECK(!validate(m)); }
    { Module m; build_vs(m); m.emit(Op::kTex, rdst(0), rsrc(0)); CHECK(!validate(m)); }
    { Module m; build_vs(m); Src s = rsrc(0); s.rel = 0; m.emit(Op::kMov, rdst(0), s); CHECK(!validate(m)); }
    { Module m; build_vs(m); m.array(0, 1); Src s = rsrc(0); s.rel = 0; m.emit(Op::kMov, rdst(0), s); CHECK(validate(m)); }
    { Module m; build_vs(m); m.emit(Op::kLoop); m.emit(Op::kBreak); m.emit(Op::kEndLoop); CHECK(validate(m)); }

    // Wire numbers are frozen: ops, texture targets and semantics may only be appended (kWireVersion also changes)
    static const char* const kFrozenOps[] = {
        "Nop", "Mov", "Sel", "Add", "Mul", "Mad", "Div", "Dp2", "Dp3", "Dp4", "Min", "Max", "Rcp", "Rsq", "Sqrt", "Exp2",
        "Log2", "Pow", "Sin", "Cos", "Floor", "Ceil", "Fract", "Trunc", "Round", "Sign", "Ddx", "Ddy", "Slt", "Sle", "Seq",
        "Sne", "Sge", "Sgt", "IAdd", "ISub", "IMul", "INeg", "IAbs", "IMin", "IMax", "UMin", "UMax", "IDiv", "UDiv", "IMod",
        "UMod", "Shl", "IShr", "UShr", "And", "Or", "Xor", "Not", "ILt", "IGe", "IEq", "INe", "ULt", "UGe", "I2F", "U2F",
        "F2I", "F2U", "Tex", "Txb", "Txl", "Txp", "Txd", "Txf", "Txs", "If", "Else", "EndIf", "Loop", "EndLoop", "Break",
        "Cont", "Kill", "Ret", "Tg4", "Lodq", "LdG", "StG", "LdS", "StS", "AtomG", "AtomS", "LdImg", "StImg", "AtomImg",
        "Barrier", "MemBar", "Emit", "EndPrim", "InterpC", "InterpS", "InterpO", "VoteAny", "DAdd", "DMul", "DMad", "DFma",
        "DDiv", "DRcp", "DSqrt", "DRsq", "DMin", "DMax", "DFloor", "DCeil", "DTrunc", "DRound", "DFract", "DSign", "F2D",
        "I2D", "U2D", "DLt", "DGe", "DEq", "DNe", "D2F", "D2I", "D2U"};
    const size_t nfrozen = sizeof kFrozenOps / sizeof kFrozenOps[0];
    CHECK(static_cast<size_t>(Op::kCount) >= nfrozen);
    for (size_t i = 0; i < nfrozen && i < static_cast<size_t>(Op::kCount); ++i)
        if (strcmp(op_info(static_cast<Op>(i)).name, kFrozenOps[i])) printf("FAIL opcode %zu is %s, frozen %s\n", i, op_info(static_cast<Op>(i)).name, kFrozenOps[i]), ++fails;
    static_assert(uint8_t(TexTarget::k1D) == 0 && uint8_t(TexTarget::kCubeArray) == 6 && uint8_t(TexTarget::kShadowRect) == 12 &&
                  uint8_t(TexTarget::kShadow1DArray) == 13 && uint8_t(TexTarget::kShadowCubeArray) == 14);
    static_assert(uint8_t(Sem::kPosition) == 1 && uint8_t(Sem::kClipDist) == 7 && uint8_t(Sem::kInstanceId) == 13);
    static_assert(uint8_t(File::kImm) == 5 && uint8_t(Interp::kNoPerspective) == 2 && uint8_t(TexRet::kUint) == 2 &&
                  uint8_t(Stage::kFragment) == 1);
    // the header carries kWireVersion; another version is refused with its own error
    {
        uint32_t v;
        memcpy(&v, wire.data() + 4, 4);
        CHECK(v == kWireVersion && kWireVersion != 1);
        gpu::Vec<uint8_t> w;
        w.append(wire.data(), wire.size());
        const uint32_t old = 1;
        memcpy(w.data() + 4, &old, 4);
        Module m;
        const char* e = nullptr;
        CHECK(!deserialize(w.data(), w.size(), m, &e) && e && strstr(e, "wire version"));
    }
    // compact_temps: a temp written under an if and read after it inside a loop keeps its value around the back
    // edge, so a temp written later in the iteration must not share its register; one used inside an iteration may.
    {
        Module m;
        m.stage = Stage::kFragment;
        const uint32_t c = m.temp(), t1 = m.temp(), t2 = m.temp(), t3 = m.temp(), t4 = m.temp();
        const uint32_t one = m.imm_f(1, 1, 1, 1);
        m.emit(Op::kMov, rdst(c), msrc(one));
        m.emit(Op::kMov, rdst(t1), msrc(one));
        m.emit(Op::kLoop);
        m.emit(Op::kIf, {}, rsrc(c));
        m.emit(Op::kMov, rdst(t2), msrc(one));
        m.emit(Op::kEndIf);
        m.emit(Op::kAdd, rdst(t1), rsrc(t1), rsrc(t2));
        m.emit(Op::kMov, rdst(t3), rsrc(t1));
        m.emit(Op::kAdd, rdst(t1), rsrc(t3), rsrc(t3));
        m.emit(Op::kMov, rdst(t4), rsrc(t1));
        m.emit(Op::kAdd, rdst(c), rsrc(c), neg(rsrc(t4)));
        m.emit(Op::kEndLoop);
        CHECK(compact_temps(m, nullptr, &err) && validate(m, &err));
        const Inst& w2 = m.code[4];
        const Inst& w3 = m.code[7];
        const Inst& w4 = m.code[9];
        CHECK(w2.op == Op::kMov && w3.op == Op::kMov && w4.op == Op::kMov);
        CHECK(w3.dst.index != w2.dst.index && w4.dst.index != w2.dst.index);
        CHECK(w4.dst.index == w3.dst.index); // t3 and t4 live within one iteration
    }
    // Texel offsets survive the wire (spare half word of src[0]) and are limited to -8..7 on the offset axes
    {
        auto offs_module = [](Op op, TexTarget tt, int8_t x, int8_t y, int8_t z, Module& m) {
            m = Module{};
            m.stage = Stage::kFragment;
            const uint32_t in = m.input(Sem::kGeneric, 0), o = m.output(Sem::kColor), t = m.temp();
            m.sampler(3, tt, TexRet::kFloat);
            Inst& i = m.emit(op, rdst(t), isrc(in), op == Op::kTex ? Src{} : isrc(in, swz_rep(3)));
            i.unit = 3, i.target = tt, i.offset[0] = x, i.offset[1] = y, i.offset[2] = z;
            m.emit(Op::kMov, odst(o), rsrc(t));
        };
        Module m, b;
        gpu::Vec<uint8_t> w;
        offs_module(Op::kTxl, TexTarget::k3D, -8, 7, -1, m);
        const char* e = nullptr;
        CHECK(validate(m, &e) && serialize(m, w) && deserialize(w.data(), w.size(), b, &e));
        CHECK(b.code.size() == 2 && b.code[0].offset[0] == -8 && b.code[0].offset[1] == 7 && b.code[0].offset[2] == -1);
        offs_module(Op::kTex, TexTarget::k2D, 8, 0, 0, m);
        CHECK(!validate(m));
        offs_module(Op::kTex, TexTarget::k2D, 1, 1, 1, m);
        CHECK(!validate(m));
        offs_module(Op::kTex, TexTarget::kCube, 1, 0, 0, m);
        CHECK(!validate(m));
        offs_module(Op::kTxs, TexTarget::k2D, 1, 0, 0, m);
        CHECK(!validate(m));
        offs_module(Op::kTxf, TexTarget::k2DArray, -3, 2, 0, m);
        CHECK(validate(m));
    }
    // Doubles: every op passes the wire; masks, swizzles and modifiers that mean nothing are refused
    {
        static_assert(double_words(1) == 0x3 && double_words(2) == 0xc && double_words(3) == 0xf);
        static_assert(double_swizzle(swz(1, 0, 2, 3)) == swz(2, 3, 0, 1) && double_swizzle(kSwzId) == kSwzId);
        Module all;
        all.stage = Stage::kFragment;
        const uint32_t o = all.output(Sem::kColor), one = all.imm_u(0, 0x3ff00000, 0, 0xbff00000), r = all.temp();
        all.emit(Op::kMov, rdst(r), msrc(one));
        uint32_t n = 0;
        for (uint32_t k = static_cast<uint32_t>(Op::kDAdd); k <= static_cast<uint32_t>(Op::kD2U); ++k, ++n) {
            const Op op = static_cast<Op>(k);
            CHECK(op_info(op).cls == OpClass::kD && is_double(op));
            auto with = [&](auto change, bool ok) {
                Module m;
                m.copy_header(all);
                m.emit(Op::kMov, rdst(r), msrc(one));
                const uint8_t s = op_info(op).srcs;
                Inst& i = m.emit(op, rdst(r, 3), rsrc(r, swz(1, 0, 3, 3)), s > 1 ? msrc(one) : Src{}, s > 2 ? rsrc(r) : Src{});
                change(i);
                m.emit(Op::kMov, odst(o), rsrc(r));
                const char* e = nullptr;
                if (validate(m, &e) != ok) printf("FAIL %s: %s\n", op_info(op).name, e ? e : "accepted"), ++fails;
                gpu::Vec<uint8_t> w, w2;
                Module b;
                CHECK(serialize(m, w) && deserialize(w.data(), w.size(), b) == ok);
                CHECK(!ok || (serialize(b, w2) && w2.size() == w.size() && !memcmp(w.data(), w2.data(), w.size())));
                CHECK(double_ops(m) == double_bit(op));
            };
            with([](Inst&) {}, true);
            with([](Inst& i) { i.dst.mask = 1; }, true);
            with([](Inst& i) { i.dst.mask = 2; }, true);
            with([](Inst& i) { i.dst.mask = 4; }, false);
            with([](Inst& i) { i.dst.mask = 0xf; }, false);
            with([](Inst& i) { i.src[0].swizzle = swz(0, 2, 0, 0); }, !double_sources(op));
            with([](Inst& i) { i.src[0].swizzle = swz(3, 0, 0, 0); }, !double_sources(op));
            with([](Inst& i) { i.src[0].neg = true; }, double_sources(op));
            with([](Inst& i) { i.src[0].abs = true; }, double_sources(op));
            with([](Inst& i) { i.dst.sat = true; }, double_result(op));
            if (op_info(op).srcs > 1) with([](Inst& i) { i.src[1].swizzle = swz(0, 3, 0, 0); }, false);
            if (op_info(op).srcs > 2) with([](Inst& i) { i.src[2].swizzle = swz(2, 1, 0, 0); }, false);
            all.emit(op, rdst(r, 1), rsrc(r), op_info(op).srcs > 1 ? msrc(one) : Src{}, op_info(op).srcs > 2 ? rsrc(r) : Src{});
        }
        CHECK(n == 26 && validate(all) && double_ops(all) == (1u << 26) - 1);
        gpu::Vec<uint8_t> w, w2;
        Module b;
        CHECK(serialize(all, w) && deserialize(w.data(), w.size(), b) && serialize(b, w2) && w.size() == w2.size() && !memcmp(w.data(), w2.data(), w.size()));
        for (size_t i = 0; i < w.size(); ++i)
            for (int k = 0; k < 8; ++k) {
                gpu::Vec<uint8_t> x;
                x.append(w.data(), w.size());
                x[i] ^= static_cast<uint8_t>(1u << k);
                Module m;
                if (deserialize(x.data(), x.size(), m)) CHECK(validate(m));
            }
        CHECK(!double_ops(vs));
    }
    printf(fails ? "IR TEST FAILED (%d)\n" : "IR TEST PASS\n", fails);
    return fails != 0;
}
