// SPIR-V frontend: structured control flow, phi copies and function inlining
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/spirv/front.h"

// Constructs map to IR If/Loop. Loops with several branches to their continue block run the body in an
// inner one-shot loop so "continue" becomes Break; exits the IR cannot express directly (switch break,
// return from an inlined call) set a flag and guard the remaining code of the enclosing sequences.
namespace gpu::shader::spv {

uint32_t Front::block_of(uint32_t label) {
    if (label >= ids_.size() || ids_[label].kind != kIdLabel) {
        fail("bad block label", label);
        return 0;
    }
    return ids_[label].a;
}

int Front::scope_func() const {
    for (size_t i = scopes_.size(); i-- > 0;)
        if (scopes_[i].kind == kSFunc) return static_cast<int>(i);
    return 0;
}

bool Front::inside_loop() const {
    for (size_t i = scopes_.size(); i-- > 0;) {
        if (scopes_[i].kind == kSFunc) return false;
        if (scopes_[i].kind == kSLoop || scopes_[i].kind == kSCont) return true;
    }
    return false;
}

bool Front::case_top() const { return !scopes_.empty() && scopes_.back().kind == kSSwitch; }

uint32_t Front::phi_val(uint32_t pid) {
    Id& x = id(pid);
    if (!ok()) return 0;
    if (x.kind == kIdNone) {
        const Type* t = ty(x.type);
        if (!t || !t->slots || t->slots == kNo) {
            fail("bad phi type");
            return 0;
        }
        val_temps(pid, x.type, t->slots, 1);
    }
    if (x.kind != kIdVal || x.a >= srcs_.size()) {
        fail("bad phi");
        return 0;
    }
    return srcs_[x.a].index;
}

bool Front::phi_copies(uint32_t from_label, uint32_t to_blk) {
    const Block& b = blocks_[to_blk];
    if (b.body == b.begin) return true;
    bool two = false;
    for (uint32_t off = b.begin; off < b.body;) {
        const In in = fetch(off);
        if (!in.wc) return fail("bad instruction length");
        if (in.op == OpPhi) {
            bool found = false;
            for (uint32_t i = 3; i + 1 < in.wc; i += 2) {
                if (in[i + 1] != from_label) continue;
                found = true;
                const uint32_t src = in[i];
                if (src < ids_.size() && ids_[src].phi && ids_[src].blk == to_blk) two = true;
            }
            if (!found) return fail("phi without entry for predecessor", from_label);
        }
        off += in.wc;
    }
    // Parallel copy semantics when a phi reads another phi of the same block.
    for (int pass = two ? 0 : 1; pass < 2; ++pass) {
        for (uint32_t off = b.begin; off < b.body && ok();) {
            const In in = fetch(off);
            off += in.wc;
            if (in.op != OpPhi) continue;
            uint32_t src = kNo;
            for (uint32_t i = 3; i + 1 < in.wc; i += 2)
                if (in[i + 1] == from_label) src = in[i];
            const Type* t = ty(in[1]);
            if (!t || !t->slots || t->slots == kNo) return fail("bad phi type");
            const uint32_t n = t->slots;
            if (pass == 0) {
                // Stage the incoming value in fresh temps keyed by the phi's own slot list.
                const uint32_t tmp = temp(n);
                copy_slots(tmp, src, in[1], n);
                staged_.push(tmp);
            } else if (two) {
                const uint32_t dst = phi_val(in[2]);
                const uint32_t tmp = staged_[staged_pos_++];
                for (uint32_t s = 0; s < n; ++s) emit(Op::kMov, rdst(dst + s, slot_mask(in[1], s)), rsrc(tmp + s));
            } else {
                const uint32_t dst = phi_val(in[2]);
                if (!ok()) return false;
                copy_slots(dst, src, in[1], n);
            }
        }
    }
    if (two) staged_.clear(), staged_pos_ = 0;
    return ok() && !staged_.failed();
}

int Front::transfer(uint32_t from, uint32_t to_label, uint32_t stop, bool copies, uint8_t& pend) {
    const uint32_t x = block_of(to_label);
    if (!ok()) return 1;
    if (copies && !phi_copies(blocks_[from].label, x)) return 1;
    if (x == stop) return 1;
    const size_t top = scopes_.size() - 1;
    for (size_t i = scopes_.size(); i-- > 0;) {
        Scope& s = scopes_[i];
        if (s.kind == kSFunc) break;
        if (s.kind == kSSel) {
            if (x == s.merge) return fail("branch to enclosing selection merge"), 1;
            continue;
        }
        if (s.kind == kSSwitch) {
            if (x == s.merge) {
                emit(Op::kMov, rdst(s.flag, 1), imm_s(~0u));
                pend |= kPendSw;
                return 1;
            }
            if (x == s.next_case) {
                emit(Op::kMov, rdst(s.fall, 1), imm_s(~0u));
                if (i != top) emit(Op::kMov, rdst(s.flag, 1), imm_s(~0u)), pend |= kPendSw;
                return 1;
            }
            continue;
        }
        if (s.kind == kSLoop) {
            if (x == s.merge) {
                if (s.mode == kLoopOnce) emit(Op::kMov, rdst(s.flag, 1), imm_s(~0u)), pend |= kLoopBrk;
                emit(Op::kBreak);
                return 1;
            }
            if (x == s.cont && s.cont != s.header) {
                if (s.mode == kLoopOnce) {
                    emit(Op::kBreak);
                    return 1;
                }
                Scope c;
                c.kind = kSCont, c.merge = s.merge, c.header = s.header;
                scopes_.push(c);
                pend |= emit_seq(x, kNo, false);
                scopes_.pop();
                return 1;
            }
            if (x == s.header) {
                if (s.mode == kLoopOnce) return fail("back edge from loop body"), 1;
                emit(Op::kCont);
                return 1;
            }
            break;
        }
        if (s.kind == kSCont) {
            if (x == s.header) {
                emit(Op::kCont);
                return 1;
            }
            if (x == s.merge) {
                emit(Op::kBreak);
                return 1;
            }
            break;
        }
    }
    for (const Scope& s : scopes_)
        if (x == s.merge || x == s.cont || x == s.header) return fail("unstructured branch", to_label), 1;
    if (blocks_[x].emitted) return fail("unstructured control flow (block reached twice)", to_label), 1;
    return 0;
}

void Front::after_nested(uint8_t& p, uint32_t& guards) {
    if (!p || !ok()) return;
    const int fi = scope_func();
    if ((p & kPendRet) && inside_loop()) {
        emit(Op::kIf, {}, rsrc(scopes_[fi].flag, swz_rep(0)));
        emit(Op::kBreak);
        emit(Op::kEndIf);
        p = static_cast<uint8_t>((p & ~kPendRet) | kLoopRet);
    }
    if (!(p & (kPendSw | kPendRet))) return;
    Src c;
    bool have = false;
    if (p & kPendSw) {
        uint32_t f = kNo;
        for (size_t i = scopes_.size(); i-- > 0 && f == kNo;) {
            if (scopes_[i].kind == kSSwitch) f = scopes_[i].flag;
            else if (scopes_[i].kind != kSSel) break;
        }
        if (f == kNo) {
            fail("switch break outside switch");
            return;
        }
        c = rsrc(f, swz_rep(0)), have = true;
    }
    if (p & kPendRet) {
        const Src r = rsrc(scopes_[fi].flag, swz_rep(0));
        c = have ? op2(Op::kOr, 1, c, r) : r;
    }
    emit(Op::kIf, {}, op1(Op::kNot, 1, c));
    ++guards;
}

uint8_t Front::arm(uint32_t from, uint32_t to_label, uint32_t merge) {
    uint8_t p = 0;
    if (transfer(from, to_label, merge, true, p) == 0) p |= emit_seq(block_of(to_label), merge, false);
    return p;
}

uint8_t Front::ret_exit(const In& in) {
    const int fi = scope_func();
    Scope& f = scopes_[fi];
    if (in.op == OpReturnValue) {
        const Type* t = in.wc >= 2 ? val_type(in[1]) : nullptr;
        if (f.main || f.ret == kNo || !t || id(in[1]).type != f.ret_type) {
            const Type* rt = ty(f.ret_type);
            if (f.main || !t || !rt || rt->slots != t->slots || rt->kind != t->kind) return fail("bad return value"), 0;
        }
        copy_slots(f.ret, in[1], f.ret_type, t->slots);
    } else if (!f.main && f.ret != kNo) {
        return fail("missing return value"), 0;
    }
    if (f.main) {
        if (m_.stage != Stage::kGeometry) emit(Op::kNop).unit = 1;
        emit(Op::kRet);
        return 0;
    }
    if (static_cast<size_t>(fi) == scopes_.size() - 1) return 0;
    emit(Op::kMov, rdst(f.flag, 1), imm_s(~0u));
    if (inside_loop()) {
        emit(Op::kBreak);
        return kLoopRet;
    }
    return kPendRet;
}

uint8_t Front::cond_branch(uint32_t from, const In& t, uint32_t merge, uint32_t stop, bool& end, uint32_t& next) {
    end = true;
    if (t.wc < 4) return fail("short branch"), 0;
    const Type* ct = val_type(t[1]);
    if (!ct || ct->kind != kTBool) return fail("branch condition is not a boolean"), 0;
    const Src c = comp(vsrc(t[1]), 0);
    const uint32_t tl = t[2], fl = t[3];
    uint8_t pend = 0;
    if (merge != kNo) {
        Scope s;
        s.kind = kSSel, s.merge = merge;
        scopes_.push(s);
        emit(Op::kIf, {}, tl == fl ? imm_s(~0u) : c); // equal labels: one arm, always taken
        uint8_t p = arm(from, tl, merge);
        if (tl != fl && (fl != blocks_[merge].label || blocks_[merge].body != blocks_[merge].begin)) {
            emit(Op::kElse);
            p |= arm(from, fl, merge);
        }
        emit(Op::kEndIf);
        scopes_.pop();
        next = merge, end = false;
        return p;
    }
    if (tl == fl) {
        next = block_of(tl), end = false;
        return pend;
    }
    auto exitish = [&](uint32_t lab) {
        const uint32_t x = block_of(lab);
        if (x == stop) return true;
        for (const Scope& s : scopes_)
            if (s.kind != kSFunc && s.kind != kSSel && (x == s.merge || x == s.cont || x == s.header || x == s.next_case)) return true;
        return false;
    };
    const bool te = exitish(tl), fe = exitish(fl);
    if (!te && !fe) return fail("unstructured conditional branch"), 0;
    if (te && fe) {
        emit(Op::kIf, {}, c);
        transfer(from, tl, stop, true, pend);
        emit(Op::kElse);
        transfer(from, fl, stop, true, pend);
        emit(Op::kEndIf);
        return pend;
    }
    const uint32_t el = te ? tl : fl, nl = te ? fl : tl;
    const Src ec = te ? c : op1(Op::kNot, 1, c);
    if (block_of(el) == stop) {
        emit(Op::kIf, {}, ec);
        phi_copies(blocks_[from].label, stop);
        emit(Op::kElse);
        if (transfer(from, nl, stop, true, pend) == 0) pend |= emit_seq(block_of(nl), stop, false);
        emit(Op::kEndIf);
        return pend;
    }
    emit(Op::kIf, {}, ec);
    transfer(from, el, stop, true, pend);
    emit(Op::kEndIf);
    next = block_of(nl), end = false;
    return pend;
}

// Sorts the entries of a switch by target: in the order of the module, where nothing falls through, else one that does
// comes before the one it falls into
bool Front::case_order(Vec<uint32_t>& ent, const In& t, uint32_t merge) {
    const uint32_t ncase = (t.wc - 3) / 2, base = marks_;
    auto tgt = [&](uint32_t e) { return block_of(e == ncase ? t[2] : t[4 + 2 * e]); };
    if (!sort_idx(ent, [&](uint32_t a, uint32_t b) { return blocks_[tgt(a)].order < blocks_[tgt(b)].order; })) return fail("out of memory");
    Vec<uint32_t> to, into, todo; // targets without repetition, the one each falls into
    for (uint32_t e : ent)
        if (const uint32_t b = tgt(e); b != merge && (to.empty() || to.back() != b)) to.push(b), into.push(kNo), blocks_[b].mark = ++marks_;
    Vec<uint8_t> fallen;
    if (!fallen.resize(to.size())) return fail("out of memory");
    const auto ways_out = [&](uint32_t mark) {
        if (merge != kNo) blocks_[merge].mark = mark;
        for (const Scope& s : scopes_) {
            const uint32_t out[] = {s.merge, s.cont, s.header, s.next_case};
            for (uint32_t x : out)
                if (x != kNo) blocks_[x].mark = mark;
        }
    };
    ways_out(kNo);
    const uint32_t done = base + static_cast<uint32_t>(to.size()) + 1;
    marks_ = done;
    for (uint32_t i = 0; i < to.size(); ++i) {
        for (todo.push(to[i]); !todo.empty();) {
            const In b = fetch(blocks_[todo.back()].term);
            todo.pop();
            const uint32_t first = b.op == OpBranch ? 1 : 2, last = b.op == OpBranch ? 2 : b.op == OpBranchConditional ? 4 : b.op == OpSwitch ? b.wc : 0;
            for (uint32_t k = first; k < last; k += b.op == OpSwitch ? 2 : 1) {
                Block& x = blocks_[block_of(b[k])];
                if (x.mark == kNo || x.mark == done) continue;
                if (x.mark <= base) {
                    x.mark = done, todo.push(block_of(b[k]));
                } else if (const uint32_t j = x.mark - base - 1; j != i) {
                    into[i] = j, fallen[j] = 1; // reaches it
                }
            }
        }
    }
    ways_out(0);
    uint32_t n = 0;
    for (uint32_t i = 0; i < to.size(); ++i)
        for (uint32_t j = fallen[i] & 1 ? kNo : i; j != kNo && !(fallen[j] & 2); j = into[j]) blocks_[to[j]].rank = n++, fallen[j] |= 2;
    if (n != to.size()) return fail("switch cases that fall into each other");
    if (merge != kNo) blocks_[merge].rank = kNo;
    if (todo.failed() || to.failed() || into.failed()) return fail("out of memory");
    return sort_idx(ent, [&](uint32_t a, uint32_t b) { return blocks_[tgt(a)].rank < blocks_[tgt(b)].rank; }) || fail("out of memory");
}

uint8_t Front::switch_branch(uint32_t from, const In& t, uint32_t merge) {
    const Type* st = val_type(t[1]);
    if (!st || st->kind != kTInt) return fail("switch selector is not an integer"), 0;
    const Src sel = comp(vsrc(t[1]), 0);
    const uint32_t ncase = (t.wc - 3) / 2, from_label = blocks_[from].label;
    const uint32_t dflt = block_of(t[2]);
    Scope s;
    s.kind = kSSwitch, s.merge = merge, s.flag = temp(1, 1), s.fall = temp(1, 1);
    emit(Op::kMov, rdst(s.flag, 1), imm_s(0));
    emit(Op::kMov, rdst(s.fall, 1), imm_s(0));
    // Entries: case literal indices plus ncase for the default
    Vec<uint32_t> ent;
    for (uint32_t i = 0; i <= ncase; ++i) ent.push(i);
    if (ent.failed()) return fail("out of memory"), 0;
    auto tgt = [&](uint32_t e) { return e == ncase ? dflt : block_of(t[4 + 2 * e]); };
    if (!ok() || !case_order(ent, t, merge)) return 0;
    // Phi copies for every edge leaving the switch block happen up front: phi temps are only read in their block.
    for (uint32_t i = 0; i < ent.size(); ++i)
        if ((!i || tgt(ent[i]) != tgt(ent[i - 1])) && !phi_copies(from_label, tgt(ent[i]))) return 0;
    // Compare four literals per instruction.
    const uint32_t neq = (ncase + 3) / 4;
    const uint32_t eq = neq ? temp(neq) : 0;
    for (uint32_t j = 0; j < neq && ok(); ++j) {
        uint32_t l[4];
        for (uint32_t k = 0; k < 4; ++k) l[k] = t[3 + 2 * (4 * j + k < ncase ? 4 * j + k : 4 * j)];
        emit(Op::kIEq, rdst(eq + j), swizzled(sel, swz_rep(0)), imm4(l[0], l[1], l[2], l[3]));
    }
    Src any;
    if (dflt != merge && neq) {
        uint32_t acc = eq;
        for (uint32_t j = 1; j < neq; ++j) {
            const Src o = op2(Op::kOr, 4, rsrc(acc), rsrc(eq + j));
            acc = o.index;
        }
        any = op2(Op::kOr, 1, op2(Op::kOr, 1, rsrc(acc, swz_rep(0)), rsrc(acc, swz_rep(1))),
                  op2(Op::kOr, 1, rsrc(acc, swz_rep(2)), rsrc(acc, swz_rep(3))));
    }
    scopes_.push(s);
    const size_t si = scopes_.size() - 1;
    uint8_t pend = 0;
    for (uint32_t i = 0; i < ent.size() && ok();) {
        const uint32_t b = tgt(ent[i]);
        Src c = rsrc(s.fall, swz_rep(0));
        bool is_default = false;
        uint32_t j = i;
        for (; j < ent.size() && tgt(ent[j]) == b; ++j) {
            const uint32_t k = ent[j];
            if (k == ncase) is_default = true;
            else c = op2(Op::kOr, 1, c, rsrc(eq + k / 4, swz_rep(static_cast<uint8_t>(k % 4))));
        }
        uint32_t nb = kNo;
        for (uint32_t k = j; k < ent.size() && nb == kNo; ++k)
            if (tgt(ent[k]) != merge) nb = tgt(ent[k]);
        i = j;
        if (b == merge) continue;
        if (is_default) c = op2(Op::kOr, 1, c, any.file == File::kNone ? imm_s(~0u) : op1(Op::kNot, 1, any));
        emit(Op::kIf, {}, c);
        emit(Op::kMov, rdst(s.fall, 1), imm_s(0));
        emit(Op::kMov, rdst(s.flag, 1), imm_s(0));
        scopes_[si].next_case = nb;
        uint8_t p = 0;
        if (transfer(from, blocks_[b].label, merge, false, p) == 0) p |= emit_seq(b, merge, false);
        pend |= static_cast<uint8_t>(p & ~kPendSw);
        emit(Op::kEndIf);
    }
    scopes_.pop();
    return pend;
}

uint8_t Front::emit_loop(uint32_t blk) {
    const In mi = fetch(blocks_[blk].merge);
    const uint32_t merge = block_of(mi[1]), cont = block_of(mi[2]);
    if (!ok()) return 0;
    Scope s;
    s.kind = kSLoop, s.merge = merge, s.cont = cont, s.header = blk;
    s.mode = cont == blk ? kLoopPlain : blocks_[cont].preds == 1 ? kLoopInline : kLoopOnce;
    if (s.mode == kLoopOnce) {
        s.flag = temp(1, 1);
        emit(Op::kMov, rdst(s.flag, 1), imm_s(0));
    }
    scopes_.push(s);
    emit(Op::kLoop);
    if (s.mode == kLoopOnce) emit(Op::kLoop);
    uint8_t p = emit_seq(blk, kNo, true);
    if (s.mode == kLoopOnce && ok()) {
        if (out_->empty() || out_->back().op != Op::kBreak) emit(Op::kBreak);
        emit(Op::kEndLoop);
        if (p & kLoopBrk) {
            emit(Op::kIf, {}, rsrc(s.flag, swz_rep(0)));
            emit(Op::kBreak);
            emit(Op::kEndIf);
        }
        if (p & kLoopRet) {
            emit(Op::kIf, {}, rsrc(scopes_[scope_func()].flag, swz_rep(0)));
            emit(Op::kBreak);
            emit(Op::kEndIf);
        }
        scopes_.back().kind = kSCont;
        p |= emit_seq(cont, kNo, false);
    }
    if (!out_->empty() && out_->back().op == Op::kCont) out_->pop();
    emit(Op::kEndLoop);
    scopes_.pop();
    return (p & (kLoopRet | kPendRet)) ? kPendRet : 0;
}

uint8_t Front::emit_seq(uint32_t blk, uint32_t stop, bool entered) {
    if (++depth_ > kMaxDepth) {
        fail("control flow nesting too deep");
        --depth_;
        return 0;
    }
    uint8_t pend = 0;
    uint32_t guards = 0, cur = blk;
    bool first = true;
    while (ok() && cur != stop) {
        Block& b = blocks_[cur];
        const In mi = b.merge ? fetch(b.merge) : In{};
        if (mi.op == OpLoopMerge && !(entered && first)) {
            if (b.emitted) {
                fail("loop header reached twice");
                break;
            }
            uint8_t p = emit_loop(cur);
            after_nested(p, guards);
            pend |= p;
            if (transfer(cur, mi[1], stop, false, pend)) break;
            cur = block_of(mi[1]);
            first = false;
            continue;
        }
        first = false;
        if (b.emitted) {
            fail("block reached twice");
            break;
        }
        b.emitted = 1;
        if (!emit_block(b)) break;
        const In t = fetch(b.term);
        cur_ = b.term;
        const uint32_t from = cur;
        if (t.op == OpBranch) {
            if (transfer(from, t[1], stop, true, pend)) break;
            cur = block_of(t[1]);
        } else if (t.op == OpBranchConditional) {
            const uint32_t merge = mi.op == OpSelectionMerge ? block_of(mi[1]) : kNo;
            bool end = true;
            uint32_t next = kNo;
            uint8_t p = cond_branch(from, t, merge, stop, end, next);
            after_nested(p, guards);
            pend |= p;
            if (end || !ok()) break;
            if (transfer(from, blocks_[next].label, stop, merge == kNo, pend)) break;
            cur = next;
        } else if (t.op == OpSwitch) {
            if (mi.op != OpSelectionMerge) {
                fail("switch without OpSelectionMerge");
                break;
            }
            const uint32_t merge = block_of(mi[1]);
            uint8_t p = switch_branch(from, t, merge);
            after_nested(p, guards);
            pend |= p;
            if (transfer(from, mi[1], stop, false, pend)) break;
            cur = merge;
        } else if (t.op == OpReturn || t.op == OpReturnValue) {
            pend |= ret_exit(t);
            break;
        } else if (t.op == OpKill || t.op == OpTerminateInvocation) {
            if (m_.stage != Stage::kFragment) {
                fail("OpKill outside fragment shader");
                break;
            }
            discard_ = true;
            emit(Op::kKill);
            emit(Op::kRet);
            break;
        } else {
            break; // OpUnreachable
        }
    }
    while (guards--) emit(Op::kEndIf);
    --depth_;
    return pend;
}

bool Front::reset_locals(const Func& f) {
    for (uint32_t off = f.begin; off < f.end;) {
        const In in = fetch(off);
        if (!in.wc) return fail("bad instruction length");
        if ((has_result(in.op) || in.op == OpPhi || in.op == OpFunctionParameter) && in.wc >= 3) {
            const uint32_t r = in[2];
            if (r < ids_.size() && ids_[r].local) ids_[r].kind = kIdNone;
        }
        off += in.wc;
    }
    work_ += f.end - f.begin;
    for (uint32_t i = 0; i < f.nblocks; ++i) blocks_[f.first_block + i].emitted = 0;
    return work_ <= work_max_ || fail("shader too complex (inlining budget)");
}

bool Front::call(const In& in) {
    if (in.wc < 4) return fail("short instruction", in.op);
    const Id& fx = id(in[3]);
    if (!ok() || fx.kind != kIdFunc) return fail("call target is not a function", in[3]);
    const uint32_t fi = fx.a;
    if (funcs_[fi].active) return fail("recursive function call");
    if (!funcs_[fi].nblocks || funcs_[fi].nparams != in.wc - 4u) return fail("bad function call");
    if (funcs_[fi].ret != in[1]) return fail("call result type mismatch");
    // Arguments are read before the callee's ids are reset (a callee id may not alias caller values).
    const Func f = funcs_[fi];
    uint32_t poff = f.params;
    Vec<Id> args;
    for (uint32_t i = 0; i < f.nparams; ++i) {
        const Id a = id(in[4 + i]);
        if (!ok() || a.kind == kIdNone || a.kind == kIdType || a.kind == kIdLabel || a.kind == kIdFunc) return fail("bad call argument", in[4 + i]);
        args.push(a);
    }
    if (args.failed() || !reset_locals(f)) return fail("out of memory");
    for (uint32_t i = 0; i < f.nparams; ++i) {
        const In p = fetch(poff);
        if (p.op != OpFunctionParameter) return fail("bad function parameters");
        Id& x = ids_[p[2]];
        x.kind = args[i].kind, x.a = args[i].a, x.type = p[1];
        poff += p.wc;
    }
    const Type* rt = ty(f.ret);
    if (!rt) return false;
    Scope s;
    s.kind = kSFunc, s.ret_type = f.ret;
    if (rt->kind != kTVoid) {
        if (!rt->slots || rt->slots == kNo) return fail("bad return type");
        s.ret = temp(rt->slots, 1);
    }
    s.flag = temp(1, 1);
    emit(Op::kMov, rdst(s.flag, 1), imm_s(0));
    const uint32_t nret = rt->kind != kTVoid ? rt->slots : 0;
    funcs_[fi].active = 1;
    scopes_.push(s);
    emit_seq(f.first_block, kNo, false);
    scopes_.pop();
    funcs_[fi].active = 0;
    if (!ok()) return false;
    if (nret) {
        const uint32_t b = srcs_alloc(nret);
        if (!ok()) return false;
        for (uint32_t i = 0; i < nret; ++i) srcs_[b + i] = rsrc(s.ret + i);
        set_val(in[2], in[1], b);
    }
    return ok();
}

} // namespace gpu::shader::spv
