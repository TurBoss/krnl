// Intel Gen12 software scoreboard: RegDist / SBID annotation of EU programs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Port of Mesa 21.3.9 brw_fs_scoreboard.cpp (lower_scoreboard) restricted to Gfx12.0, which has a single
// in-order ALU pipe (TGL_PIPE_FLOAT) for RegDist; sends and extended math are out-of-order and use SBIDs.

#include "eu.h"

namespace fb::xe::eu {

namespace {

using gpu::Vec;

constexpr int kNoJp = -0x7fffffff - 1;
constexpr uint8_t kRdSrc = 1, kRdDst = 2;
constexpr uint32_t kMaxDist = 10; // in-order dependencies further back are complete

// ordered_unit(): in-order instructions advance the RegDist counter; SYNC, pseudo and unordered ones do not.
uint32_t ordered_unit(const Inst& i) { return i.op == Op::kSync || is_pseudo(i.op) || is_unordered(i) ? 0 : 1; }

struct Dep {
    uint8_t ordered = 0;   // kRd* mode of an in-order dependency
    uint8_t unordered = 0; // kSbid* mode of an out-of-order dependency
    bool exec_all = false;
    int jp = kNoJp;
    uint32_t id = 0;
    bool valid() const { return ordered || unordered; }
    bool operator==(const Dep& o) const {
        return ordered == o.ordered && jp == o.jp && unordered == o.unordered && id == o.id && exec_all == o.exec_all;
    }
};

Dep ordered_dep(uint8_t mode, int jp, bool exec_all) {
    Dep d;
    d.ordered = mode, d.jp = jp, d.exec_all = exec_all;
    return d;
}
Dep unordered_dep(uint8_t mode, uint32_t id, bool exec_all) {
    Dep d;
    d.unordered = mode, d.id = id, d.exec_all = exec_all;
    return d;
}
const Dep kDone = ordered_dep(kRdSrc, kNoJp, false);

// Union-find of out-of-order dependency ids that must share one hardware SBID.
struct Equiv {
    Vec<uint32_t> is;
    bool init(uint32_t n) {
        if (!is.resize(n)) return false;
        for (uint32_t i = 0; i < n; ++i) is[i] = i;
        return true;
    }
    uint32_t lookup(uint32_t i) const {
        while (i < is.size() && is[i] != i) i = is[i];
        return i;
    }
    void assign(uint32_t from, uint32_t to) {
        while (from != to) {
            const uint32_t next = is[from];
            is[from] = to;
            if (next == from) break;
            from = next;
        }
    }
    uint32_t link(uint32_t i, uint32_t j) {
        const uint32_t k = lookup(i);
        assign(i, k);
        assign(j, k);
        return k;
    }
};

Dep merge(Equiv& eq, const Dep& a, const Dep& b) {
    Dep d;
    if (a.ordered || b.ordered) {
        d.ordered = a.ordered | b.ordered;
        d.jp = a.jp > b.jp ? a.jp : b.jp;
    }
    if (a.unordered || b.unordered) {
        d.unordered = a.unordered | b.unordered;
        d.id = eq.link(a.unordered ? a.id : b.id, b.unordered ? b.id : a.id);
    }
    d.exec_all = a.exec_all || b.exec_all;
    return d;
}
Dep shadow(const Dep& a, const Dep& b) { return b.valid() ? b : a; }
Dep transport(Dep d, int delta) {
    if (d.ordered && d.jp > kNoJp) d.jp += delta;
    return d;
}
Dep for_read(Dep d) {
    d.ordered &= kRdDst;
    return d;
}
// Writes from the single in-order pipe cannot race earlier in-order reads (dependency_for_write).
Dep for_write(const Inst& i, Dep d) {
    if (!is_unordered(i)) d.ordered &= kRdDst;
    return d;
}

// GRF granular scoreboard plus the address and accumulator registers.
struct Board {
    Dep grf[kGrfs];
    Dep addr, accum;
    bool operator==(const Board& o) const {
        for (uint32_t r = 0; r < kGrfs; ++r)
            if (!(grf[r] == o.grf[r])) return false;
        return addr == o.addr && accum == o.accum;
    }
};

Board merge(Equiv& eq, const Board& a, const Board& b) {
    Board s;
    for (uint32_t r = 0; r < kGrfs; ++r) s.grf[r] = merge(eq, a.grf[r], b.grf[r]);
    s.addr = merge(eq, a.addr, b.addr);
    s.accum = merge(eq, a.accum, b.accum);
    return s;
}
Board shadow(const Board& a, const Board& b) {
    Board s;
    for (uint32_t r = 0; r < kGrfs; ++r) s.grf[r] = shadow(a.grf[r], b.grf[r]);
    s.addr = shadow(a.addr, b.addr);
    s.accum = shadow(a.accum, b.accum);
    return s;
}
Board transport(const Board& a, int delta) {
    Board s;
    for (uint32_t r = 0; r < kGrfs; ++r) s.grf[r] = transport(a.grf[r], delta);
    s.addr = transport(a.addr, delta);
    s.accum = transport(a.accum, delta);
    return s;
}

bool reads_acc(const Inst& i) {
    if (i.op == Op::kMac || i.op == Op::kMach || i.op == Op::kSada2) return true;
    for (uint32_t s = 0; s < 3; ++s)
        if (i.src[s].file == File::kArf && i.src[s].nr == kArfAcc) return true;
    return false;
}
bool writes_acc(const Inst& i) {
    return i.acc_wr || i.op == Op::kMach || i.op == Op::kAddc || i.op == Op::kSubb ||
           (i.dst.file == File::kArf && i.dst.nr == kArfAcc);
}
bool reads_addr(const Inst& i) {
    return i.dst.indirect || i.src[0].indirect || i.src[1].indirect || i.desc_reg || i.ex_desc_reg;
}
bool writes_addr(const Inst& i) { return i.dst.file == File::kArf && i.dst.nr == kArfAddr; }

template <class F> void for_src_grfs(const Inst& i, F f) {
    for (uint32_t s = 0; s < 3; ++s) {
        uint32_t first, n;
        if (!src_grfs(i, s, first, n)) continue;
        for (uint32_t r = first; r < first + n && r < kGrfs; ++r) f(s, r);
    }
}
template <class F> void for_dst_grfs(const Inst& i, F f) {
    uint32_t first, n;
    if (!dst_grfs(i, first, n)) return;
    for (uint32_t r = first; r < first + n && r < kGrfs; ++r) f(r);
}

// update_inst_scoreboard()
void update(const Inst& i, uint32_t ip, int jp_ip, Board& sb) {
    const bool ex = i.nomask, ordered = ordered_unit(i) != 0;
    const int jp = is_unordered(i) ? kNoJp : jp_ip;
    for_src_grfs(i, [&](uint32_t s, uint32_t r) {
        const bool async = (is_send(i.op) && s < 2) || i.op == Op::kMath;
        sb.grf[r] = async ? unordered_dep(kSbidSrc, ip, ex) : ordered ? ordered_dep(kRdSrc, jp, ex) : kDone;
    });
    if (reads_addr(i)) sb.addr = ordered ? ordered_dep(kRdSrc, jp, ex) : kDone;
    if (reads_acc(i)) sb.accum = ordered_dep(kRdSrc, jp, ex);
    const Dep wr = is_unordered(i) ? unordered_dep(kSbidDst, ip, ex) : ordered ? ordered_dep(kRdDst, jp, ex) : Dep();
    if (writes_acc(i)) sb.accum = wr;
    if (!wr.valid()) return;
    if (writes_addr(i)) sb.addr = wr;
    for_dst_grfs(i, [&](uint32_t r) { sb.grf[r] = wr; });
}

uint32_t new_block(Vec<CfgBlock>& bl) {
    bl.push(CfgBlock{});
    return static_cast<uint32_t>(bl.size() - 1);
}

} // namespace

// brw_cfg.cpp cfg_t::cfg_t() including the physical edges; blocks are created in program order. HALT and label branches
// split blocks at every place control can arrive and get edges to all of them.
const char* build_cfg(const Vec<Inst>& p, Vec<CfgBlock>& bl, Vec<CfgEdge>& edges, Vec<uint32_t>& block_of) {
    constexpr uint32_t kNone = ~0u;
    struct Frame {
        uint32_t a, b, c;
    };
    Vec<Frame> if_stk, do_stk;
    uint32_t cur = new_block(bl), cur_if = kNone, cur_else = kNone;
    uint32_t cur_do = kNone, cur_do_next = kNone, cur_while = kNone;
    bool ok = true;
    auto set_next = [&](uint32_t b, uint32_t ip) {
        bl[cur].end = ip - 1;
        cur = b;
        bl[cur].start = ip;
    };
    auto add = [&](uint32_t from, uint32_t to) { ok &= edges.push(CfgEdge{from, to}); };
    uint32_t last_halt = kNone;
    bool jumps = false;
    for (uint32_t ip = 0; ip < p.size(); ++ip) {
        if (p[ip].op == Op::kHalt) last_halt = ip;
        jumps |= p[ip].op == Op::kHalt || is_jump(p[ip].op);
    }
    Vec<uint32_t> branches;  // blocks ending in HALT or a label branch
    Vec<uint32_t> joins;     // blocks starting at ELSE, ENDIF, WHILE, a label or after a CALL or the last HALT
    auto split = [&](uint32_t ip) {
        if (ip != bl[cur].start) {
            const uint32_t next = new_block(bl);
            add(cur, next);
            set_next(next, ip);
        }
        ok &= joins.push(cur);
    };
    // The block after a loop is created when the loop closes so that numbering follows program order.
    Vec<uint32_t> while_preds;
    for (uint32_t ip = 0; ip < p.size() && ok; ++ip) {
        const Op op = p[ip].op;
        if (jumps && (op == Op::kElse || op == Op::kEndif || op == Op::kWhile || op == Op::kLabel ||
                      (ip && (ip - 1 == last_halt || p[ip - 1].op == Op::kCall || p[ip - 1].op == Op::kCalla))))
            split(ip);
        const bool empty = ip == bl[cur].start;
        if (op == Op::kHalt || (is_jump(op) && op != Op::kJoin)) {
            ok &= branches.push(cur);
            const uint32_t next = new_block(bl);
            add(cur, next);
            set_next(next, ip + 1);
            continue;
        }
        switch (op) {
        case Op::kIf: {
            ok &= if_stk.push({cur_if, cur_else, 0});
            cur_if = cur, cur_else = kNone;
            const uint32_t next = new_block(bl);
            add(cur_if, next);
            set_next(next, ip + 1);
            break;
        }
        case Op::kElse: {
            if (cur_if == kNone) return "ELSE without IF";
            cur_else = cur;
            const uint32_t next = new_block(bl);
            add(cur_if, next);
            add(cur_else, next);
            set_next(next, ip + 1);
            break;
        }
        case Op::kEndif: {
            if (cur_if == kNone || if_stk.empty()) return "ENDIF without IF";
            uint32_t endif = cur;
            if (!empty) {
                endif = new_block(bl);
                add(cur, endif);
                set_next(endif, ip);
            }
            add(cur_else != kNone ? cur_else : cur_if, endif);
            cur_if = if_stk.back().a, cur_else = if_stk.back().b;
            if_stk.pop();
            break;
        }
        case Op::kDo: {
            ok &= do_stk.push({cur_do, cur_do_next, cur_while});
            if (empty) {
                cur_do = cur;
            } else {
                cur_do = new_block(bl);
                add(cur, cur_do);
                set_next(cur_do, ip);
            }
            cur_while = kNone; // created at the WHILE; DO's physical edge is added then
            cur_do_next = new_block(bl);
            add(cur, cur_do_next);
            set_next(cur_do_next, ip + 1);
            break;
        }
        case Op::kCont:
        case Op::kBreak: {
            if (cur_do == kNone) return "BREAK/CONT outside a loop";
            if (p[ip].op == Op::kCont) {
                add(cur, cur_do_next);
            } else {
                add(cur, cur_do);
                ok &= while_preds.push(cur);  // edge to the block after WHILE
                ok &= while_preds.push(cur_do);
            }
            const uint32_t next = new_block(bl);
            add(cur, next);
            set_next(next, ip + 1);
            break;
        }
        case Op::kWhile: {
            if (cur_do == kNone || do_stk.empty()) return "WHILE without DO";
            add(cur, p[ip].pred ? cur_do : cur_do_next);
            cur_while = new_block(bl);
            add(cur_do, cur_while);
            set_next(cur_while, ip + 1);
            // BREAKs of this loop recorded (break block, its DO block) pairs
            for (uint32_t k = 0; k + 1 < while_preds.size();) {
                if (while_preds[k + 1] == cur_do) {
                    add(while_preds[k], cur_while);
                    while_preds[k] = while_preds[while_preds.size() - 2];
                    while_preds[k + 1] = while_preds.back();
                    while_preds.pop();
                    while_preds.pop();
                } else {
                    k += 2;
                }
            }
            cur_do = do_stk.back().a, cur_do_next = do_stk.back().b, cur_while = do_stk.back().c;
            do_stk.pop();
            break;
        }
        default: break;
        }
    }
    (void)cur_while;
    if (!ok || bl.failed()) return "out of memory";
    if (!if_stk.empty() || !do_stk.empty()) return "unterminated IF or DO";
    bl[cur].end = static_cast<uint32_t>(p.size()) - 1;
    // A branch reaches any later or earlier join: precise targets would only shorten waits.
    for (const uint32_t b : branches)
        for (const uint32_t j : joins)
            if (j > b || p[bl[b].end].op != Op::kHalt) add(b, j);
    if (!ok || !block_of.resize(p.size())) return "out of memory";
    for (uint32_t b = 0; b < bl.size(); ++b) {
        if (bl[b].end + 1 <= bl[b].start) return "empty basic block (program ends in flow control)";
        for (uint32_t ip = bl[b].start; ip <= bl[b].end; ++ip) block_of[ip] = b;
    }
    return nullptr;
}

namespace {

using Block = CfgBlock;
using Edge = CfgEdge;

// Per instruction dependency lists, filled in instruction order into one array.
struct DepList {
    Dep* b;
    Dep* e;
    const Dep* begin() const { return b; }
    const Dep* end() const { return e; }
};
struct DepLists {
    Vec<Dep> d;
    Vec<uint32_t> start; // list ip is [start[ip], start[ip + 1])
    DepList at(uint32_t ip) { return {d.data() + start[ip], d.data() + start[ip + 1]}; }
};

// add_dependency() into the list currently being built (the tail of l.d from `from`)
void add_dep(const uint32_t* ids, Vec<Dep>& l, uint32_t from, Dep dep) {
    if (!dep.valid()) return;
    if (dep.unordered) dep.id = ids[dep.id];
    for (uint32_t k = from; k < l.size(); ++k) {
        Dep& e = l[k];
        if (e.exec_all != dep.exec_all && (!e.exec_all || (dep.unordered & kSbidSet)) &&
            (!dep.exec_all || (e.unordered & kSbidSet)))
            continue;
        if (dep.ordered && e.ordered) {
            e.jp = e.jp > dep.jp ? e.jp : dep.jp;
            e.ordered |= dep.ordered;
            e.exec_all |= dep.exec_all;
            dep.ordered = 0;
        }
        if (dep.unordered && e.unordered && e.id == dep.id) {
            e.unordered |= dep.unordered;
            e.exec_all |= dep.exec_all;
            dep.unordered = 0;
        }
    }
    if (dep.valid()) l.push(dep);
}

// ordered_dependency_swsb(): smallest RegDist within the in-order pipe depth.
uint8_t ordered_regdist(const DepList& l, int jp, bool exec_all) {
    uint32_t min = ~0u;
    for (const Dep& d : l) {
        if (!d.ordered || exec_all < d.exec_all || d.jp == kNoJp) continue;
        const int64_t dist = static_cast<int64_t>(jp) - d.jp;
        if (dist >= 1 && dist <= kMaxDist) min = static_cast<uint32_t>(dist) < min ? static_cast<uint32_t>(dist) : min;
    }
    return min == ~0u ? 0 : static_cast<uint8_t>(min < 7 ? min : 7);
}

uint8_t find_unordered(const DepList& l, uint8_t mode, bool exec_all) {
    for (const Dep& d : l)
        if ((mode & d.unordered) && exec_all >= d.exec_all) return d.unordered;
    return 0;
}

// baked_unordered_dependency_mode() with a single RegDist pipe.
uint8_t baked_unordered(const Inst& i, const DepList& l, int jp) {
    const bool ex = i.nomask, has_ordered = ordered_regdist(l, jp, ex) != 0;
    if (uint8_t m = find_unordered(l, kSbidSet, ex)) return m;
    if (has_ordered && is_unordered(i)) return 0;
    if (uint8_t m = find_unordered(l, kSbidDst, ex)) return m;
    if (!has_ordered) return find_unordered(l, kSbidSrc, ex);
    return 0;
}

bool baked_ordered(const Inst& i, const DepList& l, int jp) {
    if (!ordered_regdist(l, jp, i.nomask)) return false;
    const uint8_t um = baked_unordered(i, l, jp);
    return !um || um == (is_unordered(i) ? kSbidSet : kSbidDst);
}

Inst sync_nop() {
    Inst s;
    s.op = Op::kSync, s.exec = 1, s.nomask = true, s.cmod = kSyncNop;
    s.dst = null_reg(), s.src[0] = null_reg();
    return s;
}

} // namespace

const char* lower_scoreboard(Vec<Inst>& p) {
    const uint32_t n = static_cast<uint32_t>(p.size());
    if (!n) return nullptr;
    for (Inst& i : p) i.swsb = Swsb{};
    // ordered_inst_addresses()
    Vec<int> jps;
    if (!jps.resize(n)) return "out of memory";
    int jp = 0;
    for (uint32_t ip = 0; ip < n; ++ip) {
        jps[ip] = jp;
        jp += static_cast<int>(ordered_unit(p[ip]));
    }
    Vec<Block> bl;
    Vec<Edge> edges;
    Vec<uint32_t> block_of;
    if (const char* e = build_cfg(p, bl, edges, block_of)) return e;
    const uint32_t nb = static_cast<uint32_t>(bl.size());

    // gather_block_scoreboards() and propagate_block_scoreboards() to a fixed point.
    Board* delta = static_cast<Board*>(usr::malloc(sizeof(Board) * nb * 3));
    if (!delta) return "out of memory";
    Board *in = delta + nb, *out = in + nb;
    for (uint32_t k = 0; k < 3 * nb; ++k) delta[k] = Board();
    for (uint32_t ip = 0; ip < n; ++ip) update(p[ip], ip, jps[ip], delta[block_of[ip]]);
    Equiv eq;
    const char* err = eq.init(n) ? nullptr : "out of memory";
    for (bool progress = !err; progress;) {
        progress = false;
        for (uint32_t b = 0; b < nb; ++b) {
            const Board sb = shadow(in[b], delta[b]);
            if (sb == out[b]) continue;
            for (const Edge& ed : edges) {
                if (ed.from != b) continue;
                const uint32_t c = ed.to;
                const int d = jps[bl[c].start] - jps[bl[b].end] - static_cast<int>(ordered_unit(p[bl[b].end]));
                in[c] = merge(eq, in[c], transport(sb, d));
            }
            out[b] = sb;
            progress = true;
        }
    }

    // gather_inst_dependencies(); blocks are in program order so lists fill instruction by instruction.
    DepLists deps0, deps1;
    Vec<uint32_t> ids;
    if (err || !deps0.start.resize(n + 1) || !deps1.start.resize(n + 1) || !ids.resize(n)) err = "out of memory";
    if (!err) {
        for (uint32_t k = 0; k < n; ++k) ids[k] = eq.lookup(k);
        for (uint32_t b = 0; b < nb; ++b) {
            Board& sb = in[b];
            for (uint32_t ip = bl[b].start; ip <= bl[b].end; ++ip) {
                const Inst& i = p[ip];
                const bool ex = i.nomask;
                Vec<Dep>& l = deps0.d;
                const uint32_t from = deps0.start[ip] = static_cast<uint32_t>(l.size());
                for_src_grfs(i, [&](uint32_t, uint32_t r) { add_dep(ids.data(), l, from, for_read(sb.grf[r])); });
                if (reads_addr(i)) add_dep(ids.data(), l, from, for_read(sb.addr));
                // Wa_22012725308 only matters across pipes; Gfx12.0 has one in-order pipe.
                if (is_unordered(i)) add_dep(ids.data(), l, from, unordered_dep(kSbidSet, ip, ex));
                for_dst_grfs(i, [&](uint32_t r) { add_dep(ids.data(), l, from, for_write(i, sb.grf[r])); });
                if (writes_addr(i)) add_dep(ids.data(), l, from, for_write(i, sb.addr));
                update(i, ip, jps[ip], sb);
            }
        }
        deps0.start[n] = static_cast<uint32_t>(deps0.d.size());
        // allocate_inst_dependencies(): round-robin hardware SBIDs.
        for (uint32_t k = 0; k < n; ++k) ids[k] = ~0u;
        uint32_t next_id = 0;
        for (uint32_t ip = 0; ip < n && !deps0.d.failed(); ++ip) {
            const uint32_t from = deps1.start[ip] = static_cast<uint32_t>(deps1.d.size());
            for (const Dep& d : deps0.at(ip)) {
                if (d.unordered && ids[d.id] == ~0u) ids[d.id] = (next_id++) & 0xf;
                add_dep(ids.data(), deps1.d, from, d);
            }
        }
        deps1.start[n] = static_cast<uint32_t>(deps1.d.size());
    }
    usr::free(delta);
    if (err) return err;
    if (deps0.d.failed() || deps1.d.failed()) return "out of memory";

    // emit_inst_dependencies()
    Vec<Inst> res;
    if (!res.reserve(n)) return "out of memory";
    for (uint32_t ip = 0; ip < n; ++ip) {
        Inst i = p[ip];
        const DepList l = deps1.at(ip);
        const bool ex = i.nomask;
        const bool om = baked_ordered(i, l, jps[ip]);
        const uint8_t um = baked_unordered(i, l, jps[ip]);
        Swsb sw;
        if (om) sw.regdist = ordered_regdist(l, jps[ip], ex);
        for (const Dep& d : l) {
            if (!d.unordered) continue;
            if (um == d.unordered && ex >= d.exec_all && !sw.mode) {
                sw.sbid = static_cast<uint8_t>(d.id), sw.mode = d.unordered;
            } else {
                if (d.unordered & kSbidSet) return "SBID allocation conflict";
                Inst s = sync_nop();
                s.swsb.sbid = static_cast<uint8_t>(d.id), s.swsb.mode = d.unordered;
                res.push(s);
            }
        }
        for (const Dep& d : l) {
            if (d.ordered && ordered_regdist(l, jps[ip], true) && (!om || d.exec_all > ex)) {
                Inst s = sync_nop();
                s.swsb.regdist = ordered_regdist(l, jps[ip], true);
                res.push(s);
                break;
            }
        }
        i.swsb = sw;
        res.push(i);
    }
    if (res.failed()) return "out of memory";
    p = static_cast<Vec<Inst>&&>(res);
    return nullptr;
}

} // namespace fb::xe::eu
