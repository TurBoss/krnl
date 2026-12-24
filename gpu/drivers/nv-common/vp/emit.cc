// NV40-format vertex program compiler: vector and scalar dual issue, branch targets and instruction words
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-common/vp/lir.h"

// A vector and a scalar operation (or a branch) share an instruction when they agree on the shared fields:
// the constant and attribute fetch, saturation, the export, the condition fields and source C. Both read their
// sources before either writes, so the later operation must not read what the earlier one writes. A scalar or
// vector operation moves up within its block past operations it does not depend on; a branch takes only the
// operation right before it.
namespace fb::nv::vp::lir {
namespace {

using gpu::Vec;

constexpr uint32_t kWindow = 16;

bool same(const Opnd& a, const Opnd& b) {
    return a.file == b.file && a.index == b.index && a.swz == b.swz && a.neg == b.neg && a.abs == b.abs && a.rel == b.rel;
}

struct Fx {
    uint8_t rd[kTemps] = {}, wr[kTemps] = {};
    uint8_t exp = isa::kNoExport, exp_mask = 0;
    bool cc_w = false, cc_r = false, a0_w = false, a0_r = false;
};

Fx effects(const Inst& x) {
    Fx f;
    for (uint32_t k = 0; k < 3; ++k) {
        const Opnd& o = x.s[k];
        const uint8_t nd = need(x, k);
        if (o.file == File::kReg && nd) f.rd[o.index] |= comps(o, nd);
        if (o.file == File::kConst && o.rel && nd) f.a0_r = true;
    }
    if (writes_reg(x)) {
        f.wr[x.dst] |= x.mask;
        if (x.partial || x.pred) f.rd[x.dst] |= x.mask;
    }
    if (x.exp != isa::kNoExport) f.exp = x.exp, f.exp_mask = x.mask;
    f.cc_w = x.cc_set;
    f.cc_r = x.pred || (x.kind == Kind::kBra && x.cond != isa::kTr);
    f.a0_w = x.kind == Kind::kVec && x.op == isa::kVArl;
    return f;
}

bool overlap(const uint8_t* a, const uint8_t* b) {
    for (uint32_t r = 0; r < kTemps; ++r)
        if (a[r] & b[r]) return true;
    return false;
}

// a and b may not swap places
bool depends(const Fx& a, const Fx& b) {
    if (overlap(a.wr, b.rd) || overlap(b.wr, a.rd) || overlap(a.wr, b.wr)) return true;
    if (a.exp != isa::kNoExport && a.exp == b.exp && (a.exp_mask & b.exp_mask)) return true;
    if ((a.cc_w && (b.cc_w || b.cc_r)) || (b.cc_w && a.cc_r)) return true;
    return (a.a0_w && (b.a0_w || b.a0_r)) || (b.a0_w && a.a0_r);
}

const Opnd* fetch(const Inst& x, File f) {
    for (uint32_t k = 0; k < 3; ++k)
        if (x.s[k].file == f && need(x, k)) return &x.s[k];
    return nullptr;
}

// Vector operation v and scalar operation or branch s in one instruction; e runs before l in program order
bool pairable(const Target& t, const Inst& v, const Inst& s, const Fx& fe, const Fx& fl) {
    if (v.kind != Kind::kVec || (s.kind != Kind::kSca && s.kind != Kind::kBra)) return false;
    // NV30: one temp destination, and the branch address in the output register field
    if (t.isa == Isa::kNv30 && writes_reg(s) && (v.op == isa::kVArl || (writes_reg(v) && v.dst != s.dst))) return false;
    if (t.isa == Isa::kNv30 && s.kind == Kind::kBra && (v.exp != isa::kNoExport || v.op == isa::kVArl)) return false;
    if (v.pred || v.cc_set) return false;
    if (s.kind == Kind::kSca && (s.pred || s.cc_set || s.sat != v.sat)) return false;
    if (s.kind == Kind::kBra && uses_c(v)) return false;
    if (v.exp != isa::kNoExport && s.exp != isa::kNoExport) return false;
    if (overlap(fe.wr, fl.rd) || overlap(fe.wr, fl.wr) || (fe.cc_w && fl.cc_r) || (fe.a0_w && fl.a0_r) || (fl.a0_w && fe.a0_r))
        return false;
    const Opnd *vc = fetch(v, File::kConst), *sc = fetch(s, File::kConst);
    if (vc && sc && (vc->index != sc->index || vc->rel != sc->rel)) return false;
    const Opnd *va = fetch(v, File::kAttr), *sa = fetch(s, File::kAttr);
    if (va && sa && va->index != sa->index) return false;
    if (uses_c(v) && s.kind == Kind::kSca && !same(v.s[2], s.s[2])) return false;
    return true;
}

bool self_move(const Inst& x) {
    if (x.kind != Kind::kVec || x.op != isa::kVMov || x.pred || x.cc_set || x.sat || x.exp != isa::kNoExport) return false;
    const Opnd& o = x.s[0];
    if (o.file != File::kReg || o.index != x.dst || o.neg || o.abs) return false;
    for (uint32_t c = 0; c < 4; ++c)
        if ((x.mask >> c & 1) && ((o.swz >> (2 * c)) & 3) != c) return false;
    return true;
}

isa::Src hw_src(const Opnd& o, isa::Insn& h) {
    isa::Src s;
    s.swz = o.swz, s.neg = o.neg, s.abs = o.abs;
    switch (o.file) {
    case File::kReg: s.type = isa::kTemp, s.reg = static_cast<uint8_t>(o.index); break;
    case File::kAttr: s.type = isa::kAttr, h.attr = static_cast<uint8_t>(o.index); break;
    case File::kConst:
        s.type = isa::kConst, h.cidx = static_cast<uint16_t>(o.index);
        if (o.rel) h.const_rel = true;
        break;
    default: s = isa::Src{}; break;
    }
    return s;
}

void put_vec(const Inst& v, isa::Insn& h) {
    h.vop = v.op;
    h.vmask = v.mask;
    h.vdst = v.op == isa::kVArl ? 0 : writes_reg(v) ? static_cast<uint8_t>(v.dst) : isa::kNoReg;
    const uint8_t used = v.op == isa::kVMov || v.op == isa::kVFrc || v.op == isa::kVFlr || v.op == isa::kVSsg || v.op == isa::kVArl ? 1
                       : v.op == isa::kVAdd ? 5 : v.op == isa::kVMad ? 7 : 3;
    for (uint32_t k = 0; k < 3; ++k)
        if (used >> k & 1) h.s[k] = hw_src(v.s[k], h);
    if (v.exp != isa::kNoExport) h.exp = v.exp, h.exp_vec = true;
    h.sat = v.sat, h.pred = v.pred, h.cc_set = v.cc_set, h.cond = v.cond, h.cc_swz = v.cc_swz;
}

void put_sca(const Inst& s, isa::Insn& h) {
    h.sop = s.op;
    if (s.kind == Kind::kBra) {
        h.cond = s.cond, h.cc_swz = s.cc_swz;
        return;
    }
    h.smask = s.mask;
    h.sdst = writes_reg(s) ? static_cast<uint8_t>(s.dst) : isa::kNoReg;
    h.s[2] = hw_src(s.s[2], h);
    if (s.exp != isa::kNoExport) h.exp = s.exp, h.exp_vec = false;
    h.sat = h.sat || s.sat;
    if (s.pred || s.cc_set) h.pred = s.pred, h.cc_set = s.cc_set, h.cond = s.cond, h.cc_swz = s.cc_swz;
}

} // namespace

bool emit(const Code& code, const Target& t, Program& out, const char** why) {
    const uint32_t ni = static_cast<uint32_t>(code.insts.size());
    Vec<isa::Insn> hw;
    Vec<uint32_t> at_label, branch_label; // instruction of each label, label of each instruction's branch
    Vec<uint8_t> done;
    if (!at_label.resize(code.labels) || !done.resize(ni)) return *why = "out of memory", false;
    for (uint32_t i = 0; i < ni; ++i) {
        const Inst& x = code.insts[i];
        if (done[i]) continue;
        if (x.kind == Kind::kLabel) {
            at_label[x.label] = static_cast<uint32_t>(hw.size());
            continue;
        }
        if (self_move(x)) continue;
        isa::Insn h;
        uint32_t lbl = kNone;
        if (x.kind == Kind::kBra) {
            put_sca(x, h);
            lbl = x.label;
        } else {
            const Fx fx = effects(x);
            int partner = -1;
            for (uint32_t j = i + 1; j < ni && j <= i + kWindow; ++j) {
                const Inst& y = code.insts[j];
                if (done[j] || self_move(y)) continue;
                if (y.kind == Kind::kLabel) break;
                const Fx fy = effects(y);
                if (y.kind == Kind::kBra) {
                    bool adjacent = true;
                    for (uint32_t k = i + 1; k < j; ++k) adjacent = adjacent && (done[k] || self_move(code.insts[k]));
                    if (adjacent && x.kind == Kind::kVec && pairable(t, x, y, fx, fy)) partner = static_cast<int>(j);
                    break;
                }
                if (y.kind == x.kind) continue;
                const bool ok = x.kind == Kind::kVec ? pairable(t, x, y, fx, fy) : pairable(t, y, x, fx, fy);
                if (!ok) continue;
                bool free = true;
                for (uint32_t k = i + 1; k < j && free; ++k)
                    if (!done[k] && !self_move(code.insts[k])) free = !depends(fy, effects(code.insts[k]));
                if (free) {
                    partner = static_cast<int>(j);
                    break;
                }
            }
            const Inst* v = &x;
            const Inst* s = nullptr;
            if (partner >= 0) {
                const Inst& y = code.insts[static_cast<uint32_t>(partner)];
                done[static_cast<uint32_t>(partner)] = 1;
                if (x.kind == Kind::kVec) s = &y;
                else v = &y, s = &x;
                if (y.kind == Kind::kBra) lbl = y.label;
            } else if (x.kind == Kind::kSca) {
                v = nullptr, s = &x;
            }
            if (v) put_vec(*v, h);
            if (s) put_sca(*s, h);
        }
        hw.push(h);
        branch_label.push(lbl);
    }
    bool end_nop = hw.empty() || hw.back().sop == isa::kSBra;
    for (uint32_t l = 0; l < code.labels; ++l)
        for (uint32_t i = 0; i < ni; ++i)
            if (code.insts[i].kind == Kind::kBra && code.insts[i].label == l && at_label[l] == hw.size()) end_nop = true;
    if (end_nop) {
        hw.push(isa::Insn{});
        branch_label.push(kNone);
    }
    hw.back().end = true;
    if (hw.size() > t.insns) return *why = "vertex program longer than the instruction memory", false;
    if (hw.failed() || !out.words.resize(hw.size() * 4)) return *why = "out of memory", false;
    for (uint32_t i = 0; i < hw.size(); ++i) {
        if (branch_label[i] != kNone) hw[i].target = static_cast<uint16_t>(at_label[branch_label[i]]);
        if (t.isa == Isa::kNv30) isa::encode_nv30(hw[i], &out.words[size_t(i) * 4]);
        else isa::encode(hw[i], t.branch_bits, &out.words[size_t(i) * 4]);
    }
    return true;
}

} // namespace fb::nv::vp::lir
