// Op::kVoteAny, which the reference runs over all channels of the thread at once, and Sem::kHelper
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static Module vote_prog(bool fs, bool flow, bool kill, bool loop) {
    Module m;
    m.stage = fs ? ir::Stage::kFragment : ir::Stage::kVertex;
    const uint32_t o = m.output(fs ? Sem::kColor : Sem::kPosition), a = m.input(Sem::kGeneric, 0), t = m.temp(), x = m.temp(), v = m.temp(), n = m.temp(), s = m.temp();
    m.emit(Op::kMov, ir::rdst(t), imm4(m, 0, 0, 0, 0));
    if (kill) {
        m.emit(Op::kSgt, ir::rdst(x, 1), ir::isrc(a), imm4(m, 0.3f, 0, 0, 0));
        m.emit(Op::kKill, {}, rep(ir::rsrc(x), 0));
    }
    if (flow) {
        m.emit(Op::kSlt, ir::rdst(x, 1), ir::isrc(a), imm4(m, 0.4f, 0, 0, 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(x), 0));
    }
    // Around the thresholds some, all or none of the channels agree; the compare also serves a select
    const float at[4] = {-1.5f, -0.5f, 0.2f, 1.2f};
    for (uint32_t k = 0; k < 4; ++k) {
        m.emit(Op::kSgt, ir::rdst(x, 1), ir::swizzled(ir::isrc(a), ir::swz_rep(uint8_t(k))), imm4(m, at[k], 0, 0, 0));
        m.emit(Op::kVoteAny, ir::rdst(v, k & 1 ? 0xf : 0x2), rep(ir::rsrc(x), 0));
        m.emit(Op::kSel, ir::rdst(s), rep(ir::rsrc(x), 0), imm4(m, 1, 2, 3, 4), imm4(m, 0.5f, 0.25f, 0.125f, 8));
        m.emit(Op::kSel, ir::rdst(n), rep(ir::rsrc(v), 1), imm4(m, 16, 32, 64, 128), imm4(m, 0, 0, 0, 0));
        m.emit(Op::kMad, ir::rdst(t), ir::rsrc(t), imm4(m, 3, 3, 3, 3), ir::rsrc(s));
        m.emit(Op::kAdd, ir::rdst(t), ir::rsrc(t), ir::rsrc(n));
        m.emit(Op::kNot, ir::rdst(x, 1), ir::rsrc(x));
        m.emit(Op::kVoteAny, ir::rdst(v, 1), rep(ir::rsrc(x), 0));
        m.emit(Op::kSel, ir::rdst(n), rep(ir::rsrc(v), 0), imm4(m, 0.5f, 0, 0.5f, 0), imm4(m, 0, 0.5f, 0, 0.5f));
        m.emit(Op::kAdd, ir::rdst(t), ir::rsrc(t), ir::rsrc(n));
    }
    m.emit(Op::kVoteAny, ir::rdst(v, 4), ir::msrc(m.imm_u(~0u, 0, 0, 0)));
    m.emit(Op::kVoteAny, ir::rdst(v, 8), ir::msrc(m.imm_u(0, 0, 0, 0)));
    m.emit(Op::kSel, ir::rdst(n), ir::rsrc(v), imm4(m, 1, 2, 4, 8), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kAdd, ir::rdst(t), ir::rsrc(t), ir::rsrc(n));
    if (flow) m.emit(Op::kEndIf);
    if (loop) { // each channel counts on its own, all stop with the first one at the end
        m.emit(Op::kMov, ir::rdst(n), ir::isrc(a));
        m.emit(Op::kMov, ir::rdst(s), imm4(m, 0, 0, 0, 0));
        m.emit(Op::kLoop);
        m.emit(Op::kAdd, ir::rdst(n), ir::rsrc(n), imm4(m, 0.25f, 0.25f, 0.25f, 0.25f));
        m.emit(Op::kAdd, ir::rdst(s), ir::rsrc(s), imm4(m, 1, 1, 1, 1));
        m.emit(Op::kSgt, ir::rdst(x, 1), ir::rsrc(n), imm4(m, 4, 0, 0, 0)); // channels leave one by one
        m.emit(Op::kIf, {}, rep(ir::rsrc(x), 0));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kSgt, ir::rdst(x, 1), rep(ir::rsrc(n), 1), imm4(m, 3, 0, 0, 0));
        m.emit(Op::kVoteAny, ir::rdst(v, 1), rep(ir::rsrc(x), 0));
        m.emit(Op::kIf, {}, rep(ir::rsrc(v), 0));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kEndLoop);
        m.emit(Op::kAdd, ir::rdst(t), ir::rsrc(t), ir::rsrc(s));
    }
    m.emit(Op::kMov, ir::odst(o), ir::rsrc(t));
    return m;
}

// Lit pixels see their unlit neighbours through derivatives
static Module helper_prog(bool kill, bool frag_coord) {
    Module m;
    m.stage = ir::Stage::kFragment;
    const uint32_t o = m.output(Sem::kColor), a = m.input(Sem::kGeneric, 0), h = m.input(Sem::kHelper, 0, ir::Interp::kFlat), t = m.temp(), x = m.temp(), s = m.temp();
    m.emit(Op::kSel, ir::rdst(t), rep(ir::isrc(h), 0), imm4(m, 1, 2, 4, 8), imm4(m, 0, 0, 0, 0));
    m.emit(Op::kDdx, ir::rdst(x, 3), ir::rsrc(t));
    m.emit(Op::kDdy, ir::rdst(x, 12), ir::rsrc(t));
    if (kill) { // derivatives are undefined after it
        m.emit(Op::kSgt, ir::rdst(s, 1), ir::isrc(a), imm4(m, 0.5f, 0, 0, 0));
        m.emit(Op::kKill, {}, rep(ir::rsrc(s), 0));
    }
    if (frag_coord) m.emit(Op::kAdd, ir::rdst(x, 1), ir::rsrc(x), ir::isrc(m.input(Sem::kFragCoord)));
    m.emit(Op::kAdd, ir::odst(o), ir::rsrc(x), ir::rsrc(t));
    return m;
}

static void helpers(const RunOpts& base) {
    char name[64];
    for (const uint32_t lit : {0xffffu, 0x5b1eu, 0x10u, 0xe7e7u})
        for (uint32_t k = 0; k < 4; ++k) {
            RunOpts o = base;
            o.lit = lit;
            std::snprintf(name, sizeof(name), "helper_%x_%u", lit, k);
            diff_run(name, helper_prog(k & 1, k & 2), gen_default, 8, o);
        }
}

static void votes(const RunOpts& base) {
    char name[64];
    for (const uint32_t lanes : {0xffu, 0x5bu, 0x10u})
        for (uint32_t k = 0; k < 16; ++k) {
            const bool fs = k & 1, kill = k & 4;
            if (kill && !fs) continue;
            RunOpts o = base;
            o.lanes = lanes;
            std::snprintf(name, sizeof(name), "vote_%x_%u", lanes, k);
            diff_run(name, vote_prog(fs, k & 2, kill, k & 8), gen_default, 40, o);
        }
}

// t = which of the thresholds this and any invocation of the group passes
static void vote_body(Module& m, ir::Src a, uint32_t t) {
    const uint32_t x = m.temp(), v = m.temp(), n = m.temp();
    m.emit(Op::kMov, ir::rdst(t), imm4(m, 0, 0, 0, 0));
    const float at[4] = {-1.5f, -0.5f, 0.2f, 1.2f};
    for (uint32_t k = 0; k < 4; ++k) {
        m.emit(Op::kSgt, ir::rdst(x), a, imm4(m, at[k], at[k], at[k], at[k]));
        m.emit(Op::kVoteAny, ir::rdst(v, 5), rep(ir::rsrc(x), 0));
        m.emit(Op::kVoteAny, ir::rdst(v, 10), rep(ir::rsrc(x), 1));
        m.emit(Op::kSel, ir::rdst(n), ir::rsrc(v), imm4(m, 1, 2, 3, 4), imm4(m, 0.5f, 0.25f, 0.125f, 8));
        m.emit(Op::kMad, ir::rdst(t), ir::rsrc(t), imm4(m, 3, 3, 3, 3), ir::rsrc(n));
        m.emit(Op::kIf, {}, rep(ir::rsrc(x), 2));
        m.emit(Op::kVoteAny, ir::rdst(v), rep(ir::rsrc(x), 3));
        m.emit(Op::kSel, ir::rdst(n), ir::rsrc(v), imm4(m, 16, 32, 64, 128), imm4(m, 1, 0, 1, 0));
        m.emit(Op::kAdd, ir::rdst(t), ir::rsrc(t), ir::rsrc(n));
        m.emit(Op::kElse); // the flags of the others are still set
        m.emit(Op::kVoteAny, ir::rdst(v), rep(ir::rsrc(x), 0));
        m.emit(Op::kSel, ir::rdst(n), ir::rsrc(v), imm4(m, 5, 6, 7, 9), imm4(m, 0, 1, 0, 1));
        m.emit(Op::kAdd, ir::rdst(t), ir::rsrc(t), ir::rsrc(n));
        m.emit(Op::kEndIf);
    }
}
