// Doubles in programs of the DG1, which has no such type: the software pipeline computes the same with the host's doubles
// (part of xe_test.cc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static void test_doubles(sim::Sim& s, FbDev* fb) {
    section("doubles");
    Device& d = dev(fb);
    abi::PipeCaps caps{};
    fb->pipe_caps(fb, caps);
    CHECK((caps.features2 & abi::kPipeFeat2Doubles) && !(caps.features2 & abi::kPipeFeat2DoubleFma));
    if (const char* path = std::getenv("XE_CAPS")) { // for gl_version.cc
        FILE* f = std::fopen(path, "wb");
        CHECK(f != nullptr);
        if (f) {
            std::fwrite(&caps, sizeof(caps), 1, f);
            for (uint32_t i = 0; i < uint32_t(abi::PipeFmt::kCount); ++i) {
                const uint32_t c = fb->pipe_fmt_caps(fb, abi::PipeFmt(i));
                std::fwrite(&c, 4, 1, f);
            }
            std::fclose(f);
        }
    }
    constexpr uint64_t kA = 64u << 20, kB = kA + 65536, kLimit = kB + 65536;
    constexpr uint32_t kN = 48;
    const uint8_t id2 = S::swz(0, 1, 0, 0);
    auto at = [](uint32_t t, uint32_t c) { return S::swizzled(S::rsrc(t), S::swz_rep(c)); };
    const S::Dst none = {S::File::kNone, S::kMaskAll, false, 0, 0, S::kNoRel};
    for (const uint32_t kOut : {6u, 1u}) { // more results than registers for 16 channels, and one
        S::Module m;
        m.stage = S::Stage::kCompute, m.local_size[0] = 16, m.sbuf(0, false), m.sbuf(1, true);
        const uint32_t id = m.input(S::Sem::kGlobalId), a = m.temp(), x = m.temp(2), r = m.temp(kOut);
        m.emit(S::Op::kIMul, S::rdst(a), S::swizzled(S::isrc(id), S::swz_rep(0)), S::msrc(m.imm_u(32, 16 * kOut, 0, 0)));
        m.emit(S::Op::kIAdd, S::rdst(a, 4), at(a, 0), S::msrc(m.imm_u(16, 16, 16, 16)));
        m.emit(S::Op::kLdG, S::rdst(x), at(a, 0)), m.emit(S::Op::kLdG, S::rdst(x + 1), at(a, 2));
        const S::Src p = S::rsrc(x, id2), q = S::rsrc(x + 1, id2);
        m.emit(S::Op::kDAdd, S::rdst(r, 3), p, q);
        if (kOut > 1) {
            m.emit(S::Op::kDMul, S::rdst(r + 1, 3), p, q);
            m.emit(S::Op::kDDiv, S::rdst(r + 2, 3), p, q);
            m.emit(S::Op::kDSqrt, S::rdst(r + 3, 3), S::abs(p));
            m.emit(S::Op::kDMad, S::rdst(r + 4, 3), p, p, S::neg(q));
            m.emit(S::Op::kDFloor, S::rdst(r + 5, 3), q);
        }
        for (uint32_t k = 0; k < kOut; ++k) {
            m.emit(S::Op::kStG, none, at(a, 1), S::rsrc(r + k)).unit = 1;
            m.emit(S::Op::kIAdd, S::rdst(a, 2), at(a, 1), S::msrc(m.imm_u(16, 16, 16, 16)));
        }
        std::mt19937_64 rng(5);
        uint8_t* lm = s.lmem + d.scanout.lmem;
        double in[kN * 4];
        for (double& v : in) v = std::ldexp(1.0 + double(rng() >> 12) * 0x1p-52, int(rng() % 80) - 40) * (rng() & 1 ? -1 : 1);
        std::memcpy(lm + kA, in, sizeof(in));
        gpu::pipe::State st;
        ComputeRun run;
        st.cs = fb->pipe_shader_create(fb, m), st.sbuf[0] = {kA, sizeof(in)}, st.sbuf[1] = {kB, kN * 16 * kOut};
        CHECK(st.cs);
        CHECK(check_compute(s, fb, m, st, gpu::pipe::Dispatch{{kN / 16, 1, 1}, {}}, kLimit, run, __LINE__));
        CHECK_EQ(run.simd, kOut > 1 ? 8u : 16u);
        double out[12];
        for (uint32_t k = 0; k < kN; ++k) { // and against the compiler of this test
            std::memcpy(out, lm + kB + k * 16 * kOut, 16 * kOut);
            for (uint32_t c = 0; c < 2; ++c) {
                const double u = in[k * 4 + c], v = in[k * 4 + 2 + c];
                CHECK(out[c] == u + v);
                if (kOut > 1) CHECK(out[2 + c] == u * v && out[4 + c] == u / v && out[6 + c] == std::sqrt(std::fabs(u)) && out[10 + c] == std::floor(v));
            }
        }
        fb->pipe_shader_destroy(fb, st.cs);
    }
    // the stages of a draw, through the entry point all of them take
    for (const S::Stage stage : {S::Stage::kVertex, S::Stage::kFragment}) {
        S::Module g;
        g.stage = stage;
        const uint32_t i = g.input(S::Sem::kGeneric, 0), o = g.output(stage == S::Stage::kVertex ? S::Sem::kPosition : S::Sem::kColor), t = g.temp();
        g.emit(S::Op::kF2D, S::rdst(t, 3), S::isrc(i));
        g.emit(S::Op::kDDiv, S::rdst(t, 3), S::rsrc(t, id2), S::rsrc(t, S::swz(1, 0, 0, 0)));
        g.emit(S::Op::kD2F, S::odst(o), S::rsrc(t, id2));
        gpu::pipe::Shader* sh = fb->pipe_shader_create(fb, g);
        CHECK(sh != nullptr);
        if (sh) fb->pipe_shader_destroy(fb, sh);
    }
}
