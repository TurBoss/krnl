// Host tool: rivr IR instructions and blocks the shader JIT emits, and the machine code bytes, for a few shaders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/jit.cc"
#include <cstdio>

namespace gpu::shader::jit {
static void measure(const char* name, const Module& m) {
    IRModule M;
    Target* T = targetByName(hostTarget());
    enableHostExts(*T, false);
    M.wordBits = T->wordBits(), M.cc = T->cc;
    HelperIds H{};
#include "helper_ids.inc"
    const bool use_vec = (T->features & FT_VEC) && T->vec.width(IT_VF32) == 16;
    if (!emit_shader(M, use_vec, T->vec.partial, (T->features & FT_FROUND) != 0, (T->features & FT_FMA) != 0, T->wordBits() == 64, m,
                     nullptr, nullptr, nullptr, 0, 1, H)) {
        std::printf("%s: emit failed\n", name);
        return;
    }
    uint32_t insts = 0, blocks = 0;
    for (Block* b : M.funcs[M.funcs.n - 1]->blocks) ++blocks, insts += b->insts.n;
    Compiled* c = compile(m, nullptr, nullptr, nullptr, 0, 1);
    std::printf("%-12s IR %5u insts %3u blocks, state regs %u\n", name, insts, blocks,
                state_regs(m));
    (void)c;
}
} // namespace gpu::shader::jit

// kind 0: plain arithmetic, 1: with an if, 2: with a vote
static void shader(gpu::shader::Module& m, int kind) {
    using namespace gpu::shader;
    using Op = gpu::shader::Op;
    m.stage = Stage::kFragment;
    const uint32_t o = m.output(Sem::kColor), a = m.input(Sem::kGeneric, 0), t = m.temp();
    if (kind == 1) m.emit(Op::kIf, {}, swizzled(isrc(a), swz_rep(0)));
    m.emit(Op::kMul, rdst(t), isrc(a), msrc(m.imm_f(0.5f, 2, 3, 4)));
    m.emit(Op::kAdd, rdst(t), rsrc(t), isrc(a));
    m.emit(Op::kRsq, rdst(t, 1), swizzled(rsrc(t), swz_rep(0)));
    if (kind == 1) m.emit(Op::kEndIf);
    if (kind == 2) m.emit(Op::kVoteAny, rdst(t, 2), swizzled(isrc(a), swz_rep(0)));
    m.emit(Op::kMov, odst(o), rsrc(t));
}

int main() {
    const char* const names[] = {"plain fs", "fs with if", "fs with vote"};
    for (int k = 0; k < 3; ++k) {
        gpu::shader::Module m;
        shader(m, k);
        gpu::shader::jit::measure(names[k], m);
    }
    return 0;
}
