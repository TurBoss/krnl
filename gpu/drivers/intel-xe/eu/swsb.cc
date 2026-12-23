// Intel software scoreboard from Gen12 on: RegDist / SBID annotation of EU programs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// After Mesa brw_fs_scoreboard.cpp and brw_lower_scoreboard.cpp. Gfx12.0 has one in-order ALU pipe for RegDist; Gfx12.5 has
// float, integer and long pipes that run independently, Xe2 a math pipe as well. Everything else is out of order and uses SBIDs.

#include "gen.h"

namespace fb::xe::eu {

namespace {

using gpu::Vec;

constexpr const char kNoMem[] = "out of memory";
constexpr int kNoJp = -0x7fffffff - 1;
constexpr uint8_t kRdSrc = 1, kRdDst = 2;
constexpr uint32_t kPipes = 4; // kPipeFloat .. kPipeMath

// In-order dependencies further back are complete
constexpr uint32_t max_dist(uint32_t pipe) { return pipe == kPipeLong - kPipeFloat ? 14 : 10; }

bool is_float(Type t) { return t == Type::kF || t == Type::kHF || t == Type::kDF || t == Type::kVF || t == Type::kBF; }

// The ALU pipe an instruction executes on; kPipeNone when it is out of order, and for branches from Gfx12.5 on: theirs is
// not documented, so they wait for every pipe and are not counted by RegDist, which at worst waits too long.
Pipe exec_pipe(const Inst& i, const Gen& g) {
    if (is_unordered(i, g)) return kPipeNone;
    if (g.swsb == SwsbModel::kGfx12) return kPipeFloat;
    if (is_flow(i.op)) return kPipeNone;
    const bool xe2 = g.swsb == SwsbModel::kXe2;
    const bool wide = type_size(i.dst.type) >= 8;
    if (xe2) {
        if (i.op == Op::kMath) return kPipeMath;
        if (wide && is_float(i.dst.type)) return kPipeLong;
    } else {
        bool wide_src = false;
        for (const Reg& r : i.src) wide_src |= r.file != File::kArf && type_size(r.type) >= 8;
        auto dwords = [&](uint32_t a, uint32_t b) {
            return !is_float(i.src[a].type) && type_size(i.src[a].type) >= 4 && type_size(i.src[b].type) >= 4;
        };
        if (wide || wide_src || (i.op == Op::kMul && dwords(0, 1)) || (i.op == Op::kMad && dwords(1, 2))) return kPipeLong;
    }
    return is_float(i.dst.type) ? kPipeFloat : kPipeInt;
}

// The pipe an annotation without one refers to: the hardware goes by the source types.
Pipe sync_pipe(const Inst& i, const Gen& g) {
    if (g.swsb == SwsbModel::kGfx12) return kPipeFloat;
    if (is_send(i.op)) return kPipeNone;
    bool wide = false, integer = false;
    for (const Reg& r : i.src) {
        if (r.file == File::kArf && r.nr == kArfNull) continue;
        wide |= type_size(r.type) >= 8, integer |= !is_float(r.type);
    }
    if (wide && g.df_math) return kPipeNone; // not documented: such instructions are out of order there anyway
    return wide ? kPipeLong : integer ? kPipeInt : kPipeFloat;
}

// RegDist counts in-order instructions of a pipe.
uint32_t ordered_unit(const Inst& i, uint32_t pipe, const Gen& g) {
    if (i.op == Op::kSync || is_pseudo(i.op, g) || is_unordered(i, g)) return 0;
    return exec_pipe(i, g) == kPipeFloat + pipe;
}

// Position in the instruction stream of every pipe
struct Jp {
    int v[kPipes] = {kNoJp, kNoJp, kNoJp, kNoJp};
    bool operator==(const Jp& o) const {
        for (uint32_t p = 0; p < kPipes; ++p)
            if (v[p] != o.v[p]) return false;
        return true;
    }
    void max(const Jp& o) {
        for (uint32_t p = 0; p < kPipes; ++p) v[p] = v[p] > o.v[p] ? v[p] : o.v[p];
    }
    bool only(Pipe pipe) const { // nothing to wait for on another pipe
        for (uint32_t p = 0; p < kPipes; ++p)
            if (v[p] != kNoJp && pipe != kPipeFloat + p) return false;
        return true;
    }
};

struct Dep {
    uint8_t ordered = 0;   // kRd* mode of an in-order dependency
    uint8_t unordered = 0; // kSbid* mode of an out-of-order dependency
    bool exec_all = false;
    Jp jp;
    uint32_t id = 0;
    bool valid() const { return ordered || unordered; }
    bool operator==(const Dep& o) const {
        return ordered == o.ordered && jp == o.jp && unordered == o.unordered && id == o.id && exec_all == o.exec_all;
    }
};

Dep ordered_dep(uint8_t mode, const Jp& jp, bool exec_all) {
    Dep d;
    d.ordered = mode, d.jp = jp, d.exec_all = exec_all;
    return d;
}
Dep unordered_dep(uint8_t mode, uint32_t id, bool exec_all) {
    Dep d;
    d.unordered = mode, d.id = id, d.exec_all = exec_all;
    return d;
}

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
        if (a.ordered) d.jp = a.jp;
        if (b.ordered) d.jp.max(b.jp);
    }
    if (a.unordered || b.unordered) {
        d.unordered = a.unordered | b.unordered;
        d.id = eq.link(a.unordered ? a.id : b.id, b.unordered ? b.id : a.id);
    }
    d.exec_all = a.exec_all || b.exec_all;
    return d;
}
// A later access replaces an earlier one it has waited for. In-order reads do not wait for each other, so that a write has
// to wait for all of them.
Dep shadow(const Dep& a, const Dep& b) {
    if (!b.valid()) return a;
    if (!(a.ordered & kRdSrc) || (b.unordered & kSbidDst) || (b.ordered & kRdDst)) return b;
    Dep d = b;
    d.ordered |= kRdSrc, d.jp.max(a.jp), d.exec_all |= a.exec_all;
    return d;
}
Dep transport(Dep d, const int delta[kPipes]) {
    if (d.ordered)
        for (uint32_t p = 0; p < kPipes; ++p)
            if (d.jp.v[p] > kNoJp) d.jp.v[p] += delta[p];
    return d;
}
Dep for_read(Dep d) {
    d.ordered &= kRdDst;
    return d;
}
// Writes cannot pass earlier reads of the same in-order pipe.
Dep for_write(Dep d, Pipe pipe) {
    if (pipe && d.jp.only(pipe)) d.ordered &= kRdDst;
    return d;
}

// Scoreboard slots: the register file, then the special registers
struct Slots {
    uint32_t grfs, addr, accum, flag, n;
    explicit Slots(const Gen& g) : grfs(g.large_grfs > g.grfs ? g.large_grfs : g.grfs), addr(grfs), accum(grfs + 1), flag(grfs + 2), n(grfs + 6) {}
};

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

// Flag register (f0 .. f3) read or written, or -1; only tracked where several pipes use them
bool flag_arf(const Reg& r) { return r.file == File::kArf && (r.nr & 0xf0) == kArfFlag; }
int flag_read(const Inst& i, const Gen& g) {
    if (g.swsb == SwsbModel::kGfx12) return -1;
    if (i.pred) return i.flag / 2;
    for (const Reg& r : i.src)
        if (flag_arf(r)) return r.nr & 3;
    return -1;
}
int flag_written(const Inst& i, const Gen& g) {
    if (g.swsb == SwsbModel::kGfx12) return -1;
    if (flag_arf(i.dst)) return i.dst.nr & 3;
    const bool other = i.op == Op::kMath || i.op == Op::kSync || i.op == Op::kSel || i.op == Op::kCsel || is_send(i.op) || is_flow(i.op);
    return i.cmod && !other ? i.flag / 2 : -1;
}

template <class F> void for_src_grfs(const Inst& i, const Gen& g, uint32_t grfs, F f) {
    for (uint32_t s = 0; s < 3; ++s) {
        uint32_t first, n;
        if (!src_grfs(i, s, first, n, g)) continue;
        for (uint32_t r = first; r < first + n && r < grfs; ++r) f(s, r);
    }
}
template <class F> void for_dst_grfs(const Inst& i, const Gen& g, uint32_t grfs, F f) {
    uint32_t first, n;
    if (!dst_grfs(i, first, n, g)) return;
    for (uint32_t r = first; r < first + n && r < grfs; ++r) f(r);
}

// Accounts for the execution of an instruction in the scoreboard sb.
void update(const Inst& i, uint32_t ip, const Jp& at, Dep* sb, const Slots& sl, const Gen& g) {
    const bool ex = i.nomask;
    const Pipe pipe = exec_pipe(i, g);
    const bool async = is_unordered(i, g);
    bool ordered = false;
    for (uint32_t p = 0; p < kPipes; ++p) ordered |= ordered_unit(i, p, g) != 0;
    Jp jp;
    if (pipe) jp.v[pipe - kPipeFloat] = at.v[pipe - kPipeFloat];
    const Dep rd = ordered_dep(kRdSrc, ordered ? jp : Jp(), ordered && ex);
    auto see = [&](uint32_t slot, const Dep& d) { sb[slot] = shadow(sb[slot], d); };
    // Flags and accumulators: an access from the same pipe has not waited for a NoMask one it replaces
    auto interlocked = [&](uint32_t slot, Dep d) {
        if (d.ordered && sb[slot].ordered && pipe && sb[slot].jp.only(pipe)) d.exec_all |= sb[slot].exec_all;
        sb[slot] = d.valid() ? d : sb[slot];
    };
    for_src_grfs(i, g, sl.grfs, [&](uint32_t s, uint32_t r) {
        see(r, async && (!is_send(i.op) || s < 2) ? unordered_dep(kSbidSrc, ip, ex) : rd);
    });
    if (reads_addr(i)) see(sl.addr, is_send(i.op) ? unordered_dep(kSbidSrc, ip, ex) : rd);
    if (reads_acc(i)) interlocked(sl.accum, rd);
    if (const int f = flag_read(i, g); f >= 0) interlocked(sl.flag + f, rd);
    const Dep wr = async ? unordered_dep(kSbidDst, ip, ex) : ordered ? ordered_dep(kRdDst, jp, ex) : Dep();
    if (!wr.valid()) return;
    if (writes_acc(i)) interlocked(sl.accum, wr);
    if (writes_addr(i)) sb[sl.addr] = wr;
    if (const int f = flag_written(i, g); f >= 0) interlocked(sl.flag + f, wr);
    for_dst_grfs(i, g, sl.grfs, [&](uint32_t r) { sb[r] = wr; });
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

// Adds dep to the list being built (the tail of l from `from`), combined with what is there already.
void add_dep(const uint32_t* ids, Vec<Dep>& l, uint32_t from, Dep dep) {
    if (!dep.valid()) return;
    if (dep.unordered) dep.id = ids[dep.id];
    for (uint32_t k = from; k < l.size(); ++k) {
        Dep& e = l[k];
        if (e.exec_all != dep.exec_all && (!e.exec_all || (dep.unordered & kSbidSet)) &&
            (!dep.exec_all || (e.unordered & kSbidSet)))
            continue;
        if (dep.ordered && e.ordered) {
            e.jp.max(dep.jp);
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

// What one instruction's annotation can express, given its dependencies
struct Baker {
    const Inst& i;
    const DepList l;
    const Jp& jp;
    const Gen& g;
    // Wa_1407528679: before Xe2 an instruction without enabled channels does not wait for NoMask ones
    const bool ex = i.nomask || g.swsb == SwsbModel::kXe2;

    // Smallest distance and the pipe it is on, kPipeAll when several have to be waited for
    Swsb distance(bool exec_all) const {
        uint32_t min = ~0u;
        Pipe pipe = kPipeNone;
        for (const Dep& d : l) {
            if (!d.ordered || exec_all < d.exec_all) continue;
            for (uint32_t p = 0; p < kPipes; ++p) {
                if (d.jp.v[p] == kNoJp) continue;
                const int64_t dist = static_cast<int64_t>(jp.v[p]) - d.jp.v[p];
                if (dist < 1 || dist > max_dist(p)) continue;
                pipe = pipe && pipe != kPipeFloat + p ? kPipeAll : static_cast<Pipe>(kPipeFloat + p);
                min = static_cast<uint32_t>(dist) < min ? static_cast<uint32_t>(dist) : min;
            }
        }
        Swsb s;
        if (pipe) s.regdist = static_cast<uint8_t>(min < 7 ? min : 7), s.pipe = pipe;
        return s;
    }
    uint8_t find(uint8_t mode) const {
        for (const Dep& d : l)
            if ((mode & d.unordered) && ex >= d.exec_all) return d.unordered;
        return 0;
    }
    // A distance next to an SBID has no room for a pipe: the one the sources imply, or all pipes on Xe2
    bool implied(uint8_t pipe) const { return (pipe == kPipeFloat || pipe == kPipeInt) && pipe == sync_pipe(i, g); }

    uint8_t unordered() const {
        const bool xe2 = g.swsb == SwsbModel::kXe2;
        const Swsb o = distance(ex);
        if (const uint8_t m = find(kSbidSet)) return m;
        if (o.regdist && is_unordered(i, g)) return 0;
        if (xe2 && is_send(i.op)) return 0;
        const uint8_t dst = find(kSbidDst);
        if (dst && (!o.regdist || implied(o.pipe) || (xe2 && o.pipe == kPipeAll))) return dst;
        if (!o.regdist || (xe2 && implied(o.pipe))) return find(kSbidSrc);
        return 0;
    }
    bool ordered() const {
        const Swsb o = distance(ex);
        if (!o.regdist) return false;
        const uint8_t m = unordered();
        if (!m) return true;
        if (g.swsb != SwsbModel::kXe2) return implied(o.pipe) && m == (is_unordered(i, g) ? kSbidSet : kSbidDst);
        if (is_send(i.op)) return m == kSbidSet && (o.pipe == kPipeFloat || o.pipe == kPipeInt || o.pipe == kPipeAll);
        if (i.op == Op::kDpas) return implied(o.pipe);
        return implied(o.pipe) || (o.pipe == kPipeAll && (m & kSbidDst));
    }
};

Inst sync_nop() {
    Inst s;
    s.op = Op::kSync, s.exec = 1, s.nomask = true, s.cmod = kSyncNop;
    s.dst = null_reg(), s.src[0] = null_reg();
    return s;
}

} // namespace

const char* lower_scoreboard(Vec<Inst>& p, const Gen& g) {
    const uint32_t n = static_cast<uint32_t>(p.size());
    if (!n || g.swsb == SwsbModel::kNone) return nullptr;
    const Slots sl(g);
    for (Inst& i : p) i.swsb = Swsb{};
    Vec<Jp> jps;
    if (!jps.resize(n)) return kNoMem;
    Jp at;
    for (int& v : at.v) v = 0;
    for (uint32_t ip = 0; ip < n; ++ip) {
        jps[ip] = at;
        for (uint32_t q = 0; q < kPipes; ++q) at.v[q] += static_cast<int>(ordered_unit(p[ip], q, g));
    }
    Vec<CfgBlock> bl;
    Vec<CfgEdge> edges;
    Vec<uint32_t> block_of;
    if (const char* e = build_cfg(p, bl, edges, block_of)) return e;
    const uint32_t nb = static_cast<uint32_t>(bl.size());

    // Dependencies pending at the start of every block, to a fixed point
    Vec<Dep> boards;
    if (!boards.resize(size_t{sl.n} * nb * 3)) return kNoMem;
    for (Dep& d : boards) d = Dep();
    Dep *delta = boards.data(), *in = delta + size_t{sl.n} * nb, *out = in + size_t{sl.n} * nb;
    for (uint32_t ip = 0; ip < n; ++ip) update(p[ip], ip, jps[ip], delta + size_t{sl.n} * block_of[ip], sl, g);
    Equiv eq;
    if (!eq.init(n)) return kNoMem;
    for (bool progress = true; progress;) {
        progress = false;
        for (uint32_t b = 0; b < nb; ++b) {
            Dep *bi = in + size_t{sl.n} * b, *bo = out + size_t{sl.n} * b, *bd = delta + size_t{sl.n} * b;
            bool same = true;
            for (uint32_t r = 0; r < sl.n; ++r) {
                const Dep d = shadow(bi[r], bd[r]);
                if (d == bo[r]) continue;
                bo[r] = d, same = false;
            }
            if (same) continue;
            progress = true;
            for (const CfgEdge& ed : edges) {
                if (ed.from != b) continue;
                int d[kPipes];
                for (uint32_t q = 0; q < kPipes; ++q)
                    d[q] = jps[bl[ed.to].start].v[q] - jps[bl[b].end].v[q] - static_cast<int>(ordered_unit(p[bl[b].end], q, g));
                Dep* ci = in + size_t{sl.n} * ed.to;
                for (uint32_t r = 0; r < sl.n; ++r) ci[r] = merge(eq, ci[r], transport(bo[r], d));
            }
        }
    }

    // Dependencies of every instruction; blocks are in program order so lists fill instruction by instruction.
    DepLists deps0, deps1;
    Vec<uint32_t> ids, hw;
    Vec<uint8_t> waited[2]; // per id: modes waited for in this block, by masked and by NoMask instructions
    Vec<uint32_t> touched;
    if (!deps0.start.resize(n + 1) || !deps1.start.resize(n + 1) || !ids.resize(n) || !hw.resize(n) || !waited[0].resize(n) ||
        !waited[1].resize(n))
        return kNoMem;
    for (uint32_t k = 0; k < n; ++k) ids[k] = eq.lookup(k), hw[k] = ~0u;
    uint32_t next_id = 0;
    for (uint32_t b = 0; b < nb; ++b) {
        Dep* sb = in + size_t{sl.n} * b;
        for (const uint32_t id : touched) waited[0][id] = waited[1][id] = 0;
        touched.clear();
        for (uint32_t ip = bl[b].start; ip <= bl[b].end; ++ip) {
            const Inst& i = p[ip];
            const Pipe pipe = exec_pipe(i, g);
            const bool ex = i.nomask || g.swsb == SwsbModel::kXe2;
            Vec<Dep>& l = deps0.d;
            const uint32_t from = deps0.start[ip] = static_cast<uint32_t>(l.size());
            auto add = [&](const Dep& d) { add_dep(ids.data(), l, from, d); };
            // Flags and accumulators are interlocked within a pipe, not between pipes (Wa_22012725308).
            auto cross = [&](uint32_t slot) {
                Dep d = sb[slot];
                d.unordered = 0;
                if (d.ordered && g.swsb != SwsbModel::kGfx12 && !d.jp.only(pipe)) add(d);
            };
            for_src_grfs(i, g, sl.grfs, [&](uint32_t, uint32_t r) { add(for_read(sb[r])); });
            if (reads_addr(i)) add(for_read(sb[sl.addr]));
            if (reads_acc(i)) cross(sl.accum);
            if (const int f = flag_read(i, g); f >= 0) cross(sl.flag + f);
            if (is_unordered(i, g) && !(i.eot && g.swsb != SwsbModel::kGfx12)) add(unordered_dep(kSbidSet, ip, i.nomask));
            for_dst_grfs(i, g, sl.grfs, [&](uint32_t r) { add(for_write(sb[r], pipe)); });
            if (writes_addr(i)) add(for_write(sb[sl.addr], pipe));
            if (writes_acc(i)) cross(sl.accum);
            if (const int f = flag_written(i, g); f >= 0) cross(sl.flag + f);
            update(i, ip, jps[ip], sb, sl, g);

            // Drop what an earlier instruction of the block has waited for, then give out hardware SBIDs round robin.
            const uint32_t to = deps1.start[ip] = static_cast<uint32_t>(deps1.d.size());
            for (uint32_t k = from; k < l.size(); ++k) {
                Dep d = l[k];
                if (d.unordered & (kSbidSrc | kSbidDst)) d.unordered &= static_cast<uint8_t>(~waited[ex || d.exec_all][d.id]);
                if (d.unordered && hw[d.id] == ~0u) hw[d.id] = next_id++ & (g.sbids - 1u);
                l[k] = d;
                add_dep(hw.data(), deps1.d, to, d);
            }
            for (uint32_t k = from; k < l.size(); ++k) {
                const Dep& d = l[k];
                if (!d.unordered || ex < d.exec_all) continue;
                const uint8_t m = d.unordered & kSbidDst ? kSbidDst | kSbidSrc : kSbidSrc;
                waited[0][d.id] |= m;
                if (ex) waited[1][d.id] |= m;
                touched.push(d.id);
            }
            for (uint32_t k = from; k < l.size(); ++k) // a token given to this instruction is pending again
                if (l[k].unordered & kSbidSet) waited[0][l[k].id] = waited[1][l[k].id] = 0;
        }
    }
    deps0.start[n] = static_cast<uint32_t>(deps0.d.size()), deps1.start[n] = static_cast<uint32_t>(deps1.d.size());
    if (deps0.d.failed() || deps1.d.failed() || touched.failed()) return kNoMem;

    // What an instruction cannot express goes to SYNC.NOPs before it.
    Vec<Inst> res;
    if (!res.reserve(n)) return kNoMem;
    for (uint32_t ip = 0; ip < n; ++ip) {
        Inst i = p[ip];
        const Baker k{p[ip], deps1.at(ip), jps[ip], g};
        const bool om = k.ordered();
        const uint8_t um = k.unordered();
        Swsb sw;
        if (om) sw = k.distance(k.ex);
        for (const Dep& d : k.l) {
            if (!d.unordered) continue;
            if (um == d.unordered && k.ex >= d.exec_all && !sw.mode) {
                sw.sbid = static_cast<uint8_t>(d.id), sw.mode = d.unordered;
            } else {
                if (d.unordered & kSbidSet) return "SBID allocation conflict";
                Inst s = sync_nop();
                s.swsb.sbid = static_cast<uint8_t>(d.id), s.swsb.mode = d.unordered;
                res.push(s);
            }
        }
        const Swsb all = k.distance(true);
        for (const Dep& d : k.l) {
            if (d.ordered && all.regdist && (!om || d.exec_all > k.ex)) {
                Inst s = sync_nop();
                s.swsb = all;
                if (g.swsb == SwsbModel::kGfx12) s.swsb.pipe = kPipeNone;
                res.push(s);
                break;
            }
        }
        // the pipe is implied on Gfx12.0 and next to an SBID, except for sends and kPipeAll on Xe2
        if (g.swsb == SwsbModel::kGfx12 || (sw.mode && !is_send(i.op) && sw.pipe != kPipeAll)) sw.pipe = kPipeNone;
        i.swsb = sw;
        res.push(i);
    }
    if (res.failed()) return kNoMem;
    p = static_cast<Vec<Inst>&&>(res);
    return nullptr;
}

} // namespace fb::xe::eu
