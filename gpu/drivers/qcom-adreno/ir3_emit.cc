// Adreno ir3 code generator: delays, sync flags, reconvergence and encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// The delay and sync rules are those of Mesa's ir3_legalize.c: ALU results are ready a fixed number of
// counted cycles later, SFU and local memory results need (ss), other memory and texture results (sy),
// and sources of those instructions must not be overwritten before the same flags. State is merged at
// labels from every edge that can lead there; with the min-PC divergence of ir3 that includes forward
// edges that jump over the label, as the wave resumes at the lowest parked point.

#include "drivers/qcom-adreno/ir3_cg_int.h"

namespace fb::adreno::ir3::cg {

namespace {

constexpr uint32_t kRegs = 256; // r0.x .. r63.w; a0 and p0 included
constexpr uint32_t kSharedLo = 48 * 4, kSharedHi = 56 * 4;

struct Bits {
    uint64_t w[kRegs / 64] = {};
    void set(uint32_t r) { w[r / 64] |= uint64_t{1} << (r % 64); }
    bool get(uint32_t r) const { return w[r / 64] >> (r % 64) & 1; }
    void clear() {
        for (uint64_t& x : w) x = 0;
    }
    bool subset_of(const Bits& o) const {
        for (uint32_t i = 0; i < kRegs / 64; ++i)
            if (w[i] & ~o.w[i]) return false;
        return true;
    }
    void merge(const Bits& o) {
        for (uint32_t i = 0; i < kRegs / 64; ++i) w[i] |= o.w[i];
    }
};

// Remaining cycles until the registers are ready, relative to the point the snapshot was taken
struct Snap {
    uint8_t alu[kRegs], non_alu[kRegs];
    Bits ss, sy, war_ss, war_any;
    bool force_ss, force_sy;
    void merge(const Snap& o) {
        for (uint32_t r = 0; r < kRegs; ++r) {
            if (o.alu[r] > alu[r]) alu[r] = o.alu[r];
            if (o.non_alu[r] > non_alu[r]) non_alu[r] = o.non_alu[r];
        }
        ss.merge(o.ss), sy.merge(o.sy), war_ss.merge(o.war_ss), war_any.merge(o.war_any);
        force_ss |= o.force_ss, force_sy |= o.force_sy;
    }
};

struct Edge {
    uint32_t label;
    Snap s;
};

struct Fixup {
    uint32_t at, label;
};

// Registers an instruction reads and writes, in scalars
struct Access {
    uint32_t rd[24], rd_delay[24], nrd = 0;
    uint32_t wr[8], nwr = 0;
    uint32_t rel_lo = 0, rel_n = 0; // relative GPR range, read or written
    bool rel_write = false;
    void read(uint32_t r, uint32_t delay = 0) {
        if (r >= kSharedLo && r < kSharedHi) return;
        if (nrd < 24) rd[nrd] = r, rd_delay[nrd++] = delay;
    }
    void write(uint32_t r) {
        if (r >= kSharedLo && r < kSharedHi) return;
        if (nwr < 8) wr[nwr++] = r;
    }
};

bool is_mad(Op op) { return op >= Op::kMadU16 && op <= Op::kMadF32; }
bool alu_op(Op op) {
    const uint32_t c = category(op);
    return c >= 1 && c <= 3;
}
uint32_t scalar_of(const Reg& r) { return r.half ? r.num / 2 : r.num; }

class Emit {
public:
    Emit(const Prog& p, Compiled& out) : p_(p), out_(out), d_(delays(p.gen)) {}
    bool run(const char** err);

private:
    const Prog& p_;
    Compiled& out_;
    Delays d_;
    gpu::Vec<Instr> code_;
    gpu::Vec<Fixup> fix_;
    gpu::Vec<uint32_t> label_at_;
    gpu::Vec<Snap> header_; // state at each bound label
    gpu::Vec<Edge> pending_;
    uint32_t cycle_ = 0;
    uint32_t ready_alu_[kRegs] = {}, ready_na_[kRegs] = {};
    Bits ss_, sy_, war_ss_, war_any_;
    bool force_ss_ = false, force_sy_ = false;
    bool jp_ = false;
    bool mergeable_ = false; // the last instruction may take (nopN)
    bool oom_ = false;

    Reg phys(const Opnd& o, Access* acc, bool write) const;
    Instr lower(const VInst& v, Access& acc) const;
    void snap(Snap& s) const;
    void restore(const Snap& s);
    void push(const Instr& in) {
        oom_ |= !code_.push(in);
    }
    void nops(uint32_t delay);
    void sync_nop(bool ss, bool sy);
    void apply(bool ss, bool sy);
    void place(Instr in, const Access& acc, const Snap* back = nullptr, bool glue = false);
    bool branchstack(uint32_t& out, const char** err) const;
    // A point fibers can be parked at: reached by every pending forward edge, as the wave resumes there
    void join(uint32_t label) {
        snap(here_);
        for (size_t i = 0; i < pending_.size();) {
            here_.merge(pending_[i].s);
            if (pending_[i].label == label) {
                pending_[i] = pending_.back();
                pending_.pop();
            } else {
                ++i;
            }
        }
        restore(here_);
        jp_ = true;
        mergeable_ = false;
    }
    Snap here_;
};

Reg Emit::phys(const Opnd& o, Access* acc, bool write) const {
    Reg r;
    switch (o.k) {
    case K::kNone: return r;
    case K::kV: {
        const uint32_t s = p_.vregs[o.n].phys + o.off;
        r = o.half ? hgpr(0) : gpr(0);
        r.num = static_cast<uint16_t>(o.half ? 2 * s : s);
        break;
    }
    case K::kR: r = gpr(0), r.num = static_cast<uint16_t>(o.n); break;
    case K::kC: r = cnst(0), r.num = static_cast<uint16_t>(o.n); break;
    case K::kI: r = imm(o.imm); break;
    case K::kRelC:
        r = rel_const(o.imm);
        if (acc) acc->read(kRegA0);
        break;
    case K::kRelV: {
        const VReg& v = p_.vregs[o.n];
        r = rel_gpr(static_cast<int32_t>(v.phys + o.off));
        if (acc) {
            acc->read(kRegA0);
            acc->rel_lo = v.phys, acc->rel_n = v.width, acc->rel_write = write;
        }
        break;
    }
    }
    r.neg = o.neg, r.abs = o.abs;
    return r;
}

Instr Emit::lower(const VInst& v, Access& acc) const {
    Instr in = v.in;
    in.dst[0] = phys(v.d, &acc, true);
    for (uint32_t k = 0; k < 4; ++k) in.src[k] = phys(v.s[k], &acc, false);
    if (in.op == Op::kBr) in.src[0] = p0(0, v.s[0].neg);
    const bool mad = is_mad(in.op);
    for (uint32_t k = 0; k < 4; ++k) {
        const Reg& s = in.src[k];
        if (s.kind != Kind::kGpr) continue;
        for (uint32_t i = 0; i < v.sn[k]; ++i) acc.read(scalar_of(s) + i, mad && k == 2 ? d_.cat3_src2 : 0);
        // a7xx ldg.a/stg.a: a 64-bit base pair
        if ((in.op == Op::kLdg || in.op == Op::kStg) && k == 0) acc.read(scalar_of(s) + 1);
    }
    if (in.dst[0].kind == Kind::kGpr)
        for (uint32_t c = 0; c < 8; ++c)
            if (v.dmask >> c & 1) acc.write(scalar_of(in.dst[0]) + c);
    return in;
}

void Emit::snap(Snap& s) const {
    for (uint32_t r = 0; r < kRegs; ++r) {
        s.alu[r] = static_cast<uint8_t>(ready_alu_[r] > cycle_ ? ready_alu_[r] - cycle_ : 0);
        s.non_alu[r] = static_cast<uint8_t>(ready_na_[r] > cycle_ ? ready_na_[r] - cycle_ : 0);
    }
    s.ss = ss_, s.sy = sy_, s.war_ss = war_ss_, s.war_any = war_any_;
    s.force_ss = force_ss_, s.force_sy = force_sy_;
}

void Emit::restore(const Snap& s) {
    for (uint32_t r = 0; r < kRegs; ++r) ready_alu_[r] = cycle_ + s.alu[r], ready_na_[r] = cycle_ + s.non_alu[r];
    ss_ = s.ss, sy_ = s.sy, war_ss_ = s.war_ss, war_any_ = s.war_any;
    force_ss_ = s.force_ss, force_sy_ = s.force_sy;
}

void Emit::apply(bool ss, bool sy) {
    if (ss) ss_.clear(), war_ss_.clear(), war_any_.clear();
    if (sy) sy_.clear(), war_any_.clear();
}

// Waits delay cycles: (nopN) on the previous cat2/cat3, then nops of up to 6 cycles ((rpt5)nop)
void Emit::nops(uint32_t delay) {
    if (!delay) return;
    if (mergeable_ && !code_.empty()) {
        Instr& last = code_.back();
        const uint32_t t = delay < 3u - last.nop ? delay : 3u - last.nop;
        last.nop = static_cast<uint8_t>(last.nop + t);
        delay -= t, cycle_ += t;
    }
    while (delay) {
        Instr n;
        n.op = Op::kNop;
        const uint32_t t = delay < 6 ? delay : 6;
        n.repeat = static_cast<uint8_t>(t - 1);
        n.jp = jp_, jp_ = false;
        push(n);
        delay -= t, cycle_ += t;
        mergeable_ = false;
    }
}

void Emit::sync_nop(bool ss, bool sy) {
    Instr n;
    n.op = Op::kNop;
    n.ss = ss, n.sy = sy;
    n.jp = jp_, jp_ = false;
    apply(ss, sy);
    force_ss_ = force_sy_ = false;
    push(n);
    cycle_ += 1;
    mergeable_ = false;
}

void Emit::place(Instr in, const Access& acc, const Snap* back, bool glue) {
    const Op op = in.op;
    const uint32_t cat = category(op);
    bool ss = force_ss_, sy = force_sy_;
    // The second half of a pair waits for nothing (Mesa applies such macros after legalization)
    if (glue) {
        ss = sy = false;
        in.jp = false;
    }
    auto touched = [&](uint32_t r, bool write) {
        if (ss_.get(r)) ss = true;
        if (sy_.get(r)) sy = true;
        if (write) {
            if (war_ss_.get(r)) ss = true;
            if (war_any_.get(r) && !sy) ss = true;
        }
    };
    if (!glue) {
        for (uint32_t i = 0; i < acc.nrd; ++i) touched(acc.rd[i], false);
        for (uint32_t i = 0; i < acc.nwr; ++i) touched(acc.wr[i], true);
        for (uint32_t i = 0; i < acc.rel_n; ++i) touched(acc.rel_lo + i, acc.rel_write);
    }
    // cat5 and cat6 have no (ss) bit (Mesa supports_ss())
    if (ss && (cat == 5 || cat == 6)) {
        sync_nop(true, false);
        ss = false;
    }
    apply(ss, sy);
    // A backward edge must not bring more pending state to the loop header than it was legalized for
    if (back) {
        const bool ess = !ss_.subset_of(back->ss) || !war_ss_.subset_of(back->war_ss) || !war_any_.subset_of(back->war_any) ||
                         (force_ss_ && !back->force_ss);
        const bool esy = !sy_.subset_of(back->sy) || (force_sy_ && !back->force_sy);
        apply(ess, esy);
        ss |= ess, sy |= esy;
    }
    in.ss |= ss, in.sy |= sy;
    if (op != Op::kEnd && op != Op::kChmask && !glue) {
        const bool alu = alu_op(op);
        uint32_t delay = 0;
        auto need = [&](uint32_t r, uint32_t rd) {
            const uint32_t ready = alu ? ready_alu_[r] : ready_na_[r];
            const uint32_t at = cycle_ + rd;
            if (ready > at && ready - at > delay) delay = ready - at;
        };
        for (uint32_t i = 0; i < acc.nrd; ++i) need(acc.rd[i], acc.rd_delay[i]);
        if (!acc.rel_write)
            for (uint32_t i = 0; i < acc.rel_n; ++i) need(acc.rel_lo + i, 0);
        if (back)
            for (uint32_t r = 0; r < kRegs; ++r) {
                const uint32_t a = cycle_ + back->alu[r], na = cycle_ + back->non_alu[r];
                if (ready_alu_[r] > a && ready_alu_[r] - a > delay) delay = ready_alu_[r] - a;
                if (ready_na_[r] > na && ready_na_[r] - na > delay) delay = ready_na_[r] - na;
            }
        nops(delay);
    }
    if (!glue) in.jp |= jp_, jp_ = false;
    const bool barrier = cat == 7 && op != Op::kAlias;
    force_ss_ = force_sy_ = barrier;
    if (ss_producer(op))
        for (uint32_t i = 0; i < acc.nwr; ++i) ss_.set(acc.wr[i]);
    if (sy_producer(op))
        for (uint32_t i = 0; i < acc.nwr; ++i) sy_.set(acc.wr[i]);
    // Mesa is_war_hazard_producer(): texture, memory and (ss) producers may read their sources late
    if (cat == 5 || (cat == 6 && op != Op::kGetfiberid) || ss_producer(op)) {
        Bits& w = ss_producer(op) || is_store(op) ? war_ss_ : war_any_;
        for (uint32_t i = 0; i < acc.nrd; ++i)
            if (acc.rd[i] != kRegA0) w.set(acc.rd[i]);
    }
    const bool count = counts_cycle(op);
    if (count) cycle_ += 1;
    auto wrote = [&](uint32_t r) {
        if (!alu_op(op)) {
            ready_alu_[r] = ready_na_[r] = 0;
            return;
        }
        const bool special = r == kRegA0 || (r >= kRegP0 && r < kRegP0 + 4);
        const uint32_t a = cycle_ + (special ? d_.non_alu : d_.alu_to_alu), n = cycle_ + d_.non_alu;
        if (a > ready_alu_[r]) ready_alu_[r] = a;
        if (n > ready_na_[r]) ready_na_[r] = n;
    };
    for (uint32_t i = 0; i < acc.nwr; ++i) wrote(acc.wr[i]);
    if (acc.rel_write)
        for (uint32_t i = 0; i < acc.rel_n; ++i) wrote(acc.rel_lo + i);
    if (count) cycle_ += in.repeat + in.nop;
    push(in);
    mergeable_ = (cat == 2 || cat == 3) && in.repeat == 0;
}

bool Emit::run(const char** err) {
    if (!label_at_.resize(p_.labels) || !header_.resize(p_.labels)) {
        *err = "ir3: out of memory";
        return false;
    }
    for (uint32_t& l : label_at_) l = kNoV;
    for (const VInst& v : p_.code) {
        Access acc;
        switch (v.kind) {
        case VInst::kLabel:
            join(v.label);
            header_[v.label] = here_;
            label_at_[v.label] = static_cast<uint32_t>(code_.size());
            break;
        case VInst::kBr: case VInst::kJump: {
            Instr in = lower(v, acc);
            const bool back = label_at_[v.label] != kNoV;
            if (back) {
                place(in, acc, &header_[v.label]);
            } else {
                place(in, acc);
                Edge e;
                e.label = v.label;
                snap(e.s);
                oom_ |= !pending_.push(e);
            }
            oom_ |= !fix_.push({static_cast<uint32_t>(code_.size() - 1), v.label});
            // A divergent backward branch parks the fibers that do not take it at the next instruction
            if (back && v.kind == VInst::kBr) join(kNoV);
            mergeable_ = false;
            break;
        }
        case VInst::kEnd: {
            Instr in = lower(v, acc);
            place(in, acc);
            break;
        }
        case VInst::kOp: {
            Instr in = lower(v, acc);
            // Copies the allocator coalesced
            const Reg& d = in.dst[0];
            const Reg& a = in.src[0];
            if (in.op == Op::kMov && in.type == in.src_type && !in.round && !in.sat && !in.repeat && d.kind == Kind::kGpr &&
                a.kind == Kind::kGpr && d.half == a.half && d.num == a.num && !a.neg && !a.abs)
                break;
            place(in, acc, nullptr, v.glue);
            break;
        }
        case VInst::kKeep: break;
        }
        if (oom_) break;
    }
    if (oom_) {
        *err = "ir3: out of memory";
        return false;
    }
    for (const Fixup& f : fix_) code_[f.at].imm = static_cast<int32_t>(label_at_[f.label]) - static_cast<int32_t>(f.at);
    uint32_t bs = 0;
    if (!branchstack(bs, err)) return false;
    out_.instrs = static_cast<uint32_t>(code_.size());
    const uint32_t units = (out_.instrs + cs::kInstrUnit - 1) / cs::kInstrUnit;
    if (units > cs::kInstrCacheUnits) {
        *err = "ir3: program too large for the instruction cache";
        return false;
    }
    out_.words.clear();
    if (!out_.words.reserve(size_t{units} * cs::kInstrUnit * 2)) {
        *err = "ir3: out of memory";
        return false;
    }
    for (uint32_t i = 0; i < units * cs::kInstrUnit; ++i) {
        uint32_t w[2] = {0, 0};
        const Instr nop;
        if (!encode(i < out_.instrs ? code_[i] : nop, p_.gen, w, err)) return false;
        if (!out_.words.push(w[0]) || !out_.words.push(w[1])) {
            *err = "ir3: out of memory";
            return false;
        }
    }
    out_.prog.instrlen = units;
    out_.prog.branchstack = bs;
    return true;
}

// Largest number of distinct points fibers can be parked at. The wave runs at the lowest pc of its fibers:
// a divergent forward branch parks the taken fibers at its target, a divergent backward branch the others
// at the next instruction, and a jump past a parked point parks the jumping fibers at its target.
bool Emit::branchstack(uint32_t& out, const char** err) const {
    const uint32_t n = static_cast<uint32_t>(code_.size());
    // Park points get ids in pc order, so the lowest set bit is the lowest parked pc
    gpu::Vec<uint8_t> is_park;
    if (!is_park.resize(n + 1)) return *err = "ir3: out of memory", false;
    for (uint8_t& x : is_park) x = 0;
    for (uint32_t pc : label_at_)
        if (pc != kNoV) is_park[pc] = 1;
    for (uint32_t pc = 0; pc < n; ++pc)
        if (code_[pc].op == Op::kBr && code_[pc].imm <= 0) is_park[pc + 1] = 1;
    gpu::Vec<uint32_t> id, park_pc;
    if (!id.resize(n + 1)) return *err = "ir3: out of memory", false;
    for (uint32_t pc = 0; pc <= n; ++pc) {
        id[pc] = is_park[pc] ? static_cast<uint32_t>(park_pc.size()) : kNoV;
        if (is_park[pc] && !park_pc.push(pc)) return *err = "ir3: out of memory", false;
    }
    const uint32_t words = static_cast<uint32_t>((park_pc.size() + 63) / 64) + 1;
    gpu::Vec<uint64_t> st, cur, tmp;
    gpu::Vec<uint8_t> seen, queued;
    gpu::Vec<uint32_t> work;
    if (!st.resize(size_t{n} * words) || !cur.resize(words) || !tmp.resize(words) || !seen.resize(n) || !queued.resize(n) ||
        !work.reserve(n))
        return *err = "ir3: out of memory", false;
    for (uint64_t& x : st) x = 0;
    for (uint32_t i = 0; i < n; ++i) seen[i] = queued[i] = 0;
    uint32_t best = 0;
    bool oom = false;
    auto count = [&](const uint64_t* x) {
        uint32_t c = 0;
        for (uint32_t w = 0; w < words; ++w) c += static_cast<uint32_t>(__builtin_popcountll(x[w]));
        return c;
    };
    auto lowest = [&](const uint64_t* x) {
        for (uint32_t w = 0; w < words; ++w)
            if (x[w]) return park_pc[w * 64 + static_cast<uint32_t>(__builtin_ctzll(x[w]))];
        return kNoV;
    };
    auto merge = [&](uint32_t pc, const uint64_t* x) {
        if (pc >= n) return;
        uint64_t* d = st.data() + size_t{pc} * words;
        bool changed = !seen[pc];
        seen[pc] = 1;
        for (uint32_t w = 0; w < words; ++w) {
            changed |= (x[w] & ~d[w]) != 0;
            d[w] |= x[w];
        }
        const uint32_t c = count(d);
        if (c > best) best = c;
        if (changed && !queued[pc]) queued[pc] = 1, oom |= !work.push(pc);
    };
    // Fibers continue at dst with parked set x: when one is parked below dst, they park at dst and the
    // wave goes to the lowest one
    auto edge = [&](uint32_t dst, const uint64_t* x) {
        const uint32_t low = lowest(x);
        if (low != kNoV && low < dst && id[dst] != kNoV) {
            for (uint32_t w = 0; w < words; ++w) tmp[w] = x[w];
            tmp[id[dst] / 64] |= uint64_t{1} << (id[dst] % 64);
            merge(low, tmp.data());
        } else {
            merge(dst, x);
        }
    };
    auto plus = [&](uint32_t pc, uint64_t* x) {
        if (id[pc] != kNoV) x[id[pc] / 64] |= uint64_t{1} << (id[pc] % 64);
    };
    for (uint32_t w = 0; w < words; ++w) cur[w] = 0;
    merge(0, cur.data());
    gpu::Vec<uint64_t> div;
    if (!div.resize(words)) return *err = "ir3: out of memory", false;
    while (!work.empty() && !oom) {
        const uint32_t pc = work.back();
        work.pop();
        queued[pc] = 0;
        for (uint32_t w = 0; w < words; ++w) cur[w] = st[size_t{pc} * words + w];
        if (id[pc] != kNoV) cur[id[pc] / 64] &= ~(uint64_t{1} << (id[pc] % 64));
        const Instr& i = code_[pc];
        const uint32_t target = static_cast<uint32_t>(static_cast<int32_t>(pc) + i.imm);
        if (i.op == Op::kEnd) {
            const uint32_t low = lowest(cur.data());
            if (low != kNoV) merge(low, cur.data());
        } else if (i.op == Op::kJump) {
            edge(target, cur.data());
        } else if (i.op == Op::kBr) {
            edge(target, cur.data());
            edge(pc + 1, cur.data());
            for (uint32_t w = 0; w < words; ++w) div[w] = cur[w];
            if (target > pc) plus(target, div.data()), edge(pc + 1, div.data());
            else plus(pc + 1, div.data()), edge(target, div.data());
        } else {
            edge(pc + 1, cur.data());
        }
    }
    if (oom) return *err = "ir3: out of memory", false;
    if (best > 64) return *err = "ir3: control flow nested too deeply for the branch stack", false;
    out = best;
    return true;
}

} // namespace

bool emit(const Prog& p, Compiled& out, const char** err) {
    Emit e(p, out);
    return e.run(err);
}

} // namespace fb::adreno::ir3::cg
