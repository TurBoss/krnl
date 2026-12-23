// V3D shader compiler: list scheduling with add/mul/signal pairing, QPU hazards, layout and encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "cg_lir.h"

// Hazards and pairing rules (Broadcom published no ISA manual; Mesa src/broadcom/compiler is the source):
//   ALU, ldunifrf, ldtmu results are readable in the next instruction    qpu_schedule.c instruction_latency
//   SFU (recip, rsqrt, exp, log, sin) results two instructions later     qpu_schedule.c instruction_latency
//   ldvary writes C (r5 / rf0) for the instruction after next; its
//     destination is taken as late as C (not documented)                 qpu_schedule.c reads_too_soon
//   flags are readable in the next instruction, a read and a push of
//     them are not combined                                              qpu_schedule.c last_sf dependency
//   one of TMU write, SFU, VPM, TLB, 4.2 ldtmu per instruction           qpu_validate.c
//   one uniform consumer per instruction (ldunifrf, wrtmuc, tlbu, tmuau) vir_to_qpu.c, one uniform each
//   two writes of one register in an instruction are not allowed         qpu_validate.c
//   TMU writes, wrtmuc and ldtmu keep their order, ldtmu after the
//     thread switch; VPM and TLB accesses and MSF keep their order       qpu_schedule.c last_tmu_*, last_vpm, last_tlb
//   multop leaves rtop for the next umul24                               qpu_schedule.c last_rtop
//   thrsw has two delay slots, no thrsw within three of another except
//     the second of a last-thrsw pair; no SFU or (4.2) ldvary, (7.1)
//     ldvary in slot 2, no multop in the slots                           qpu_validate.c, qpu_schedule.c delay slots
//   accumulators and flags do not survive a thread switch                qpu_schedule.c (allocator keeps rf)
//   branches have three delay slots (nops here), come three or more
//     after a thrsw, and consume a uniform with ub set                   qpu_validate.c, vir_to_qpu.c
//   program end: thrsw then two instructions, here nops (4.2 forbids
//     register file writes there, 7.1 rf2-3 writes)                      qpu_validate.c
namespace fb::v3d::cg {
namespace {

using gpu::Vec;
using qpu::Instr;
namespace S = qpu::sig;
namespace W = qpu::waddr;

constexpr uint32_t kResAcc = 64, kResFlags = 70, kResRtop = 71, kResTmu = 72, kResVpm = 73, kResTlb = 74,
                   kResVary = 75, kResCount = 76;

// Properties of an emitted instruction for the thrsw placement
enum Prop : uint8_t { kPSfu = 1, kPLdvary = 2, kPRtop = 4, kPRegion = 8 };

struct Out {
    Instr in;
    bool unif = false;
    Uniform u;
    uint32_t target = kNone;
    uint8_t props = 0;
};

struct Edge {
    uint32_t to;
    int32_t lat;
};

struct Sched {
    const Func& f;
    const Vec<Loc>& loc;
    bool v71;
    Vec<Out> o;
    int32_t last_thrsw = -16;
    const char* why = nullptr;
    bool oom = false;

    Sched(const Func& fn, const Vec<Loc>& l) : f(fn), loc(l), v71(fn.ver == qpu::kVer71) {}

    bool fail(const char* w) {
        if (!why) why = w;
        return false;
    }
    void push(const Out& x) {
        if (!o.push(x)) oom = true;
    }
    void nop() { push(Out{}); }

    uint32_t res(uint32_t v) const { return loc[v].acc ? kResAcc + loc[v].n : loc[v].n; }
    uint32_t coef_res() const { return v71 ? 0 : kResAcc + 5; }
    qpu::Src src_of(const Opd& s) const {
        if (s.k == Opd::K::kImm) return qpu::imm(uint8_t(s.v));
        if (s.k == Opd::K::kC) return v71 ? qpu::rf(0) : qpu::acc(5);
        return loc[s.v].acc ? qpu::acc(loc[s.v].n) : qpu::rf(loc[s.v].n);
    }
    void dst_of(const Dst& d, uint8_t& waddr, bool& magic) const {
        if (d.k == Dst::K::kV) waddr = loc[d.v].n, magic = loc[d.v].acc;
        else if (d.k == Dst::K::kMagic) waddr = uint8_t(d.v), magic = true;
        else waddr = W::kNop, magic = true;
    }

    // Reads and writes of physical resources
    struct Acc {
        uint32_t r[6], nr = 0;
        uint32_t w[4], nw = 0;
        int32_t wl[4];
        uint32_t chain[3], nc = 0;
    };
    // a move onto its own register after allocation emits nothing
    bool self_move(const Inst& i) const {
        return i.kind == Inst::Kind::kAlu && i.unit == Unit::kMov && i.dst.k == Dst::K::kV && i.src[0].k == Opd::K::kV &&
               i.src[0].up == qpu::Unpack::kNone && i.pack == qpu::Pack::kNone && i.pf == qpu::PushFlag::kNone &&
               i.uf == qpu::UpdateFlag::kNone && !i.flags && res(i.dst.v) == res(i.src[0].v);
    }
    Acc access(const Inst& i) const {
        Acc a;
        if (self_move(i)) return a;
        for (int s = 0; s < num_src(i); ++s) {
            if (i.src[s].k == Opd::K::kV) a.r[a.nr++] = res(i.src[s].v);
            else if (i.src[s].k == Opd::K::kC) a.r[a.nr++] = coef_res();
        }
        const int32_t lat = (i.flags & kSfu) ? 2 : 1;
        if (i.kind == Inst::Kind::kAlu) {
            if (i.dst.k == Dst::K::kV) {
                a.w[a.nw] = res(i.dst.v), a.wl[a.nw++] = lat;
                if (cond_write(i)) a.r[a.nr++] = res(i.dst.v);
            }
            if (i.cond != qpu::Cond::kNone) a.r[a.nr++] = kResFlags;
            if (i.uf != qpu::UpdateFlag::kNone) a.r[a.nr++] = kResFlags;
            if (i.pf != qpu::PushFlag::kNone || i.uf != qpu::UpdateFlag::kNone) a.w[a.nw] = kResFlags, a.wl[a.nw++] = 1;
        } else if (i.kind == Inst::Kind::kSig) {
            const int32_t sl = (i.sig & S::kLdvary) ? 2 : 1;
            if (i.sig_dst.k == Dst::K::kV) a.w[a.nw] = res(i.sig_dst.v), a.wl[a.nw++] = sl;
            if (i.sig & S::kLdvary) {
                a.w[a.nw] = coef_res(), a.wl[a.nw++] = 2;
                a.chain[a.nc++] = kResVary;
            }
        }
        if (i.flags & kTmu) a.chain[a.nc++] = kResTmu;
        if (i.flags & kVpm) a.chain[a.nc++] = kResVpm;
        if (i.flags & kTlb) a.chain[a.nc++] = kResTlb;
        if ((i.flags & kRtop) && a.nc < 3) a.chain[a.nc++] = kResRtop;
        return a;
    }

    // One QPU instruction being filled: an add, a mul and signal instructions of the LIR
    struct Slot {
        int32_t add = -1, mul = -1;
        int32_t sig[3] = {-1, -1, -1};
        int nsig = 0;
        bool empty() const { return add < 0 && mul < 0 && !nsig; }
    };

    bool build(const Slot& s, Instr& in, Out& x) const {
        in = Instr{};
        x = Out{};
        x.props = kPRegion;
        int unifs = 0, periph = 0;
        uint32_t written[3];
        int nwr = 0;
        auto wrote = [&](const Dst& d) {
            if (d.k != Dst::K::kV) return true;
            const uint32_t r = res(d.v);
            for (int k = 0; k < nwr; ++k)
                if (written[k] == r) return false;
            written[nwr++] = r;
            return true;
        };
        auto note = [&](const Inst& i) {
            if (i.unif) {
                ++unifs;
                x.unif = true, x.u = i.u;
            }
            // ldtmu is a peripheral access on 4.2 only (counted below)
            if ((i.flags & (kTmu | kVpm | kTlb | kSfu)) && !(i.kind == Inst::Kind::kSig && (i.sig & S::kLdtmu))) ++periph;
            if (i.flags & kSfu) x.props |= kPSfu;
            if (i.flags & kRtop) x.props |= kPRtop;
        };
        if (s.add >= 0) {
            const Inst& i = f.code[uint32_t(s.add)];
            AddOp op = i.aop;
            if (i.unit == Unit::kMov) op = v71 ? AddOp::kMov : AddOp::kOr;
            in.add.op = op;
            dst_of(i.dst, in.add.waddr, in.add.magic);
            in.add.pack = i.pack, in.add.cond = i.cond, in.add.pf = i.pf, in.add.uf = i.uf;
            if (!wrote(i.dst)) return false;
            note(i);
        }
        if (s.mul >= 0) {
            const Inst& i = f.code[uint32_t(s.mul)];
            in.mul.op = i.unit == Unit::kMov ? MulOp::kMov : i.mop;
            dst_of(i.dst, in.mul.waddr, in.mul.magic);
            in.mul.pack = i.pack, in.mul.cond = i.cond, in.mul.pf = i.pf, in.mul.uf = i.uf;
            if (!wrote(i.dst)) return false;
            note(i);
        }
        bool sig_dst = false;
        for (int k = 0; k < s.nsig; ++k) {
            const Inst& i = f.code[uint32_t(s.sig[k])];
            in.sig |= i.sig;
            if (i.sig & S::kWritesAddr) {
                if (sig_dst) return false;
                sig_dst = true;
                dst_of(i.sig_dst, in.sig_addr, in.sig_magic);
                if (!wrote(i.sig_dst)) return false;
            }
            if (i.sig & S::kLdvary) x.props |= kPLdvary;
            if (!v71 && (i.sig & S::kLdtmu)) ++periph;
            note(i);
        }
        if (unifs > 1 || periph > 1) return false;
        if (s.add >= 0) {
            const Inst& i = f.code[uint32_t(s.add)];
            const int n = i.unit == Unit::kMov ? 1 : qpu::num_src(in.add.op);
            for (int k = 0; k < n; ++k) {
                if (!qpu::set_src(f.ver, in, k ? qpu::Operand::kAddB : qpu::Operand::kAddA, src_of(i.src[k]))) return false;
                (k ? in.add.b : in.add.a).unpack = i.src[k].up;
            }
            if (i.unit == Unit::kMov && !v71) {
                if (!qpu::set_src(f.ver, in, qpu::Operand::kAddB, src_of(i.src[0]))) return false;
            }
        }
        if (s.mul >= 0) {
            const Inst& i = f.code[uint32_t(s.mul)];
            const int n = qpu::num_src(in.mul.op);
            for (int k = 0; k < n; ++k) {
                if (!qpu::set_src(f.ver, in, k ? qpu::Operand::kMulB : qpu::Operand::kMulA, src_of(i.src[k]))) return false;
                (k ? in.mul.b : in.mul.a).unpack = i.src[k].up;
            }
        }
        uint64_t w;
        if (!qpu::encode(f.ver, in, w)) return false;
        x.in = in;
        return true;
    }

    bool region(uint32_t a, uint32_t b, int32_t& land);
    bool thrsw(const Inst& t);
    bool run(Program& out);
};

bool Sched::region(uint32_t a, uint32_t b, int32_t& land) {
    const uint32_t n = b - a;
    if (!n) return true;
    Vec<uint32_t> e_from, e_to;
    Vec<int32_t> e_lat;
    int32_t last_w[kResCount];
    int32_t last_wl[kResCount];
    // per resource: last writer and the readers since
    Vec<uint32_t> rd_list;
    Vec<int32_t> rd_next;
    int32_t rd_head[kResCount];
    for (uint32_t r = 0; r < kResCount; ++r) last_w[r] = -1, last_wl[r] = 1, rd_head[r] = -1;
    auto edge = [&](uint32_t from, uint32_t to, int32_t lat) {
        if (!e_from.push(from) || !e_to.push(to) || !e_lat.push(lat)) oom = true;
    };
    for (uint32_t k = 0; k < n; ++k) {
        const Acc ac = access(f.code[a + k]);
        for (uint32_t j = 0; j < ac.nr; ++j) {
            const uint32_t r = ac.r[j];
            if (last_w[r] >= 0) edge(uint32_t(last_w[r]), k, last_wl[r]);
            if (!rd_list.push(k) || !rd_next.push(rd_head[r])) oom = true;
            rd_head[r] = int32_t(rd_list.size() - 1);
        }
        for (uint32_t j = 0; j < ac.nc; ++j) {
            const uint32_t r = ac.chain[j];
            if (last_w[r] >= 0) edge(uint32_t(last_w[r]), k, 1);
            last_w[r] = int32_t(k), last_wl[r] = 1;
        }
        for (uint32_t j = 0; j < ac.nw; ++j) {
            const uint32_t r = ac.w[j];
            const int32_t l = ac.wl[j];
            if (last_w[r] >= 0) {
                const int32_t d = last_wl[r] - l + 1;
                edge(uint32_t(last_w[r]), k, d > 1 ? d : 1);
            }
            for (int32_t x = rd_head[r]; x >= 0; x = rd_next[uint32_t(x)])
                if (rd_list[uint32_t(x)] != k) edge(rd_list[uint32_t(x)], k, r == kResFlags ? 1 : 0);
            rd_head[r] = -1;
            last_w[r] = int32_t(k), last_wl[r] = l;
        }
    }
    if (oom) return false;
    // CSR successors, priorities from the longest latency path to the region end
    Vec<uint32_t> sstart, succ, npred;
    Vec<int32_t> slat, prio, earliest, time;
    if (!sstart.resize(n + 1) || !succ.resize(e_from.size()) || !slat.resize(e_from.size()) || !npred.resize(n) ||
        !prio.resize(n) || !earliest.resize(n) || !time.resize(n))
        return oom = true, false;
    for (uint32_t e = 0; e < e_from.size(); ++e) ++sstart[e_from[e] + 1], ++npred[e_to[e]];
    for (uint32_t k = 0; k < n; ++k) sstart[k + 1] += sstart[k];
    {
        Vec<uint32_t> fill;
        if (!fill.resize(n)) return oom = true, false;
        for (uint32_t e = 0; e < e_from.size(); ++e) {
            const uint32_t p = sstart[e_from[e]] + fill[e_from[e]]++;
            succ[p] = e_to[e], slat[p] = e_lat[e];
        }
    }
    for (uint32_t k = n; k-- > 0;) {
        int32_t p = 1;
        for (uint32_t e = sstart[k]; e < sstart[k + 1]; ++e) {
            const int32_t q = prio[succ[e]] + slat[e];
            if (q > p) p = q;
        }
        prio[k] = p;
        time[k] = -1;
    }
    Vec<uint32_t> ready;
    const int32_t base = int32_t(o.size());
    uint32_t done = 0;
    for (uint32_t k = 0; k < n; ++k) {
        if (self_move(f.code[a + k])) ++done;
        else if (!npred[k] && !ready.push(k)) return oom = true, false;
    }
    for (int32_t t = 0; done < n; ++t) {
        Slot s;
        Out x;
        Instr in;
        for (;;) {
            int32_t best = -1;
            Slot bs;
            for (uint32_t r = 0; r < ready.size(); ++r) {
                const uint32_t k = ready[r];
                if (earliest[k] > t || (best >= 0 && prio[k] <= prio[ready[uint32_t(best)]])) continue;
                const Inst& i = f.code[a + k];
                Slot c = s;
                bool ok = false;
                if (i.kind == Inst::Kind::kSig) {
                    if (c.nsig < 3) {
                        c.sig[c.nsig++] = int32_t(a + k);
                        ok = build(c, in, x);
                    }
                } else {
                    const bool on_add = i.unit == Unit::kAdd || i.unit == Unit::kMov || i.unit == Unit::kAddSub;
                    const bool on_mul = i.unit == Unit::kMul || i.unit == Unit::kMov || i.unit == Unit::kAddSub;
                    if (on_add && c.add < 0) {
                        c.add = int32_t(a + k);
                        ok = build(c, in, x);
                        if (!ok) c.add = -1;
                    }
                    if (!ok && on_mul && c.mul < 0) {
                        c.mul = int32_t(a + k);
                        ok = build(c, in, x);
                    }
                }
                if (ok) best = int32_t(r), bs = c;
            }
            if (best < 0) break;
            const uint32_t k = ready[uint32_t(best)];
            s = bs;
            time[k] = t;
            ready[uint32_t(best)] = ready.back();
            ready.pop();
            ++done;
            for (uint32_t e = sstart[k]; e < sstart[k + 1]; ++e) {
                const uint32_t q = succ[e];
                if (earliest[q] < t + slat[e]) earliest[q] = t + slat[e];
                if (!--npred[q] && !ready.push(q)) return oom = true, false;
            }
        }
        if (s.empty()) {
            // nothing fits at this cycle: an instruction that cannot be encoded alone ends here
            bool waiting = false;
            for (uint32_t k : ready) waiting |= earliest[k] > t;
            if (!waiting) return fail("instruction not encodable");
            nop();
            continue;
        }
        if (!build(s, in, x)) return fail("instruction not encodable");
        push(x);
    }
    for (uint32_t k = 0; k < n; ++k) {
        const Inst& i = f.code[a + k];
        if (time[k] < 0) continue;
        const int32_t l = (i.flags & kSfu) || (i.kind == Inst::Kind::kSig && (i.sig & S::kLdvary)) ? 2 : 1;
        if (base + time[k] + l > land) land = base + time[k] + l;
    }
    return true;
}

// Thread switch after a region: the signal goes back onto up to two instructions of the region whose
// placement in the delay slots is valid, padding fills the rest
bool Sched::thrsw(const Inst& t) {
    const bool last = t.flags & kLastThrsw, end = t.flags & kThrend;
    const int32_t size = int32_t(o.size());
    int32_t p = size;
    if (!end) {
        for (int32_t s = 2; s >= 1; --s) {
            const int32_t q = size - s;
            if (q < 0 || q < last_thrsw + 3) continue;
            bool ok = true;
            for (int32_t i = q; i < size && ok; ++i) {
                const Out& x = o[uint32_t(i)];
                const int32_t slot = i - q;
                if (!(x.props & kPRegion) || x.in.is_branch) ok = false;
                if (slot > 0 && (x.props & (kPSfu | kPRtop))) ok = false;
                if ((x.props & kPLdvary) && (v71 ? slot == 2 : slot > 0)) ok = false;
                if (slot == 0 || (last && slot == 1)) {
                    Instr in = x.in;
                    in.sig |= S::kThrsw;
                    uint64_t w;
                    if (!qpu::encode(f.ver, in, w)) ok = false;
                }
            }
            if (ok) {
                p = q;
                break;
            }
        }
    }
    while (p == int32_t(o.size()) && int32_t(o.size()) < last_thrsw + 3) nop(), p = int32_t(o.size());
    if (p == int32_t(o.size())) nop();
    o[uint32_t(p)].in.sig |= S::kThrsw;
    if (last) {
        if (p + 1 == int32_t(o.size())) nop();
        o[uint32_t(p + 1)].in.sig |= S::kThrsw;
    }
    while (int32_t(o.size()) < p + 3) nop();
    for (int32_t i = p; i < int32_t(o.size()); ++i) o[uint32_t(i)].props &= ~kPRegion;
    last_thrsw = p;
    return true;
}

bool Sched::run(Program& out) {
    const uint32_t nb = f.blocks();
    Vec<uint32_t> pos;
    if (!pos.resize(nb)) return oom = true, false;
    bool ended = false;
    for (uint32_t b = 0; b < nb; ++b) {
        pos[b] = uint32_t(o.size());
        const uint32_t start = f.block_start[b], end = f.block_end(b);
        const bool br = end > start && f.code[end - 1].kind == Inst::Kind::kBranch;
        const uint32_t body = br ? end - 1 : end;
        int32_t land = int32_t(o.size());
        uint32_t i = start;
        for (;;) {
            uint32_t j = i;
            while (j < body && !(f.code[j].kind == Inst::Kind::kSig && (f.code[j].sig & S::kThrsw))) ++j;
            if (!region(i, j, land)) return false;
            if (j == body) break;
            // regions end at the thread switch: their instructions lose the delay slot candidacy after it
            if (!thrsw(f.code[j])) return false;
            if (f.code[j].flags & kThrend) ended = true;
            land = int32_t(o.size());
            i = j + 1;
        }
        for (uint32_t k = pos[b]; k < o.size(); ++k) o[k].props &= ~kPRegion;
        if (br) {
            while (int32_t(o.size()) < last_thrsw + 3) nop();
            const Inst& bi = f.code[end - 1];
            Out x;
            x.in.is_branch = true;
            x.in.br.cond = bi.bcond, x.in.br.msfign = bi.msfign;
            x.in.br.bdi = qpu::BranchDest::kRel, x.in.br.bdu = qpu::BranchDest::kRel, x.in.br.ub = true;
            x.unif = true, x.target = bi.target;
            push(x);
            nop(), nop(), nop();
        } else {
            while (int32_t(o.size()) < land) nop();
        }
    }
    if (!ended) return fail("program has no end");
    if (oom) return false;
    // uniform stream in instruction order; branches point the uniform address at their target's first
    Vec<uint32_t> upos;
    if (!upos.resize(nb)) return oom = true, false;
    {
        uint32_t u = 0;
        uint32_t b = 0;
        for (uint32_t i = 0; i <= o.size(); ++i) {
            while (b < nb && pos[b] == i) upos[b++] = u;
            if (i < o.size() && o[i].unif) ++u;
        }
        while (b < nb) upos[b++] = u;
    }
    uint32_t u = 0;
    for (uint32_t i = 0; i < o.size(); ++i) {
        Out& x = o[i];
        if (x.in.is_branch) {
            x.in.br.offset = (int32_t(pos[x.target]) - int32_t(i + 4)) * 8;
            x.u = Uniform{};
            x.u.value = uint32_t((int32_t(upos[x.target]) - int32_t(u + 1)) * 4);
        }
        if (x.unif && !out.uniforms.push(x.u)) return oom = true, false;
        if (x.unif) ++u;
        uint64_t w;
        const char* err = nullptr;
        if (!qpu::encode(f.ver, x.in, w, &err)) return fail(err ? err : "encode failed");
        if (!out.code.push(w)) return oom = true, false;
    }
    return true;
}

} // namespace

bool schedule(const Func& f, const Vec<Loc>& loc, uint32_t threads, Program& out, const char** why) {
    (void)threads;
    Sched s(f, loc);
    out.code.clear(), out.uniforms.clear();
    if (!s.run(out)) {
        *why = s.why ? s.why : "out of memory";
        return false;
    }
    return true;
}

} // namespace fb::v3d::cg
