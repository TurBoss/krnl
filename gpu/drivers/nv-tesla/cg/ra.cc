// G80 register allocation: block liveness, linear scan over live hulls, aligned tuples, spill to l[]
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-common/cg_ra.h"
#include "drivers/nv-tesla/cg/lir.h"

namespace fb::nvt::cg {

const char* liveness(const Lir& L, Live& lv) {
    return nv_cg::compute_liveness(
        L, lv, ends_block,
        [](const LInst& last, const Vec<uint32_t>& lblock, uint32_t fall, uint32_t& s0, uint32_t& s1) {
            switch (last.kind) {
            case Kind::kBra:
            case Kind::kBrk:
                s0 = lblock[last.target];
                if (last.predicated()) s1 = fall;
                break;
            case Kind::kExit: break;
            default: s0 = fall; break;
            }
        });
}

namespace {

constexpr uint32_t kNone = kNoV;
constexpr uint8_t kNoReg = 0xff;

class Ra {
public:
    Ra(Lir& L, uint32_t max_gprs, Vec<uint8_t>& phys) : L_(L), max_(max_gprs), phys_(phys) {}
    const char* run(uint32_t& gprs, uint32_t& spills);

private:
    Lir& L_;
    uint32_t max_;
    Vec<uint8_t>& phys_;
    Vec<Interval> iv_;
    Vec<uint8_t> quad_;     // defined between quadon and quadpop
    Vec<uint32_t> partner_; // scalar move partner: its register is preferred
    uint32_t reserved_ = 0; // top registers kept for quadon region values once other values took all the rest

    const char* intervals();
    const char* scan(uint32_t lim, Vec<uint32_t>& spill, uint32_t& top);
    uint32_t quad_demand() const;
};

const char* Ra::intervals() {
    const size_t n = L_.code.size(), nv = L_.vregs.size();
    Live lv;
    if (const char* e = liveness(L_, lv)) return e;

    // quadon also runs lanes waiting on other paths: what it writes gets registers no other value uses
    if (!quad_.resize(nv)) return "out of memory";
    for (uint8_t& q : quad_) q = 0;
    bool in_quad = false;
    for (size_t i = 0; i < n; ++i) {
        const LInst& in = L_.code[i];
        if (in.bits == g80::flow(g80::kQuadOn, false)) in_quad = true;
        else if (in.bits == g80::flow(g80::kQuadPop, false)) in_quad = false;
        else if (in_quad) for_defs(in, [&](uint32_t v) { quad_[v] = 1; });
    }

    if (!partner_.resize(nv)) return "out of memory";
    for (uint32_t& p : partner_) p = kNone;
    for (const LInst& in : L_.code) {
        const Ref d = in.slot[0], s = in.slot[1];
        if (in.kind != Kind::kNormal || in.bits != g80::mov(0, 0) || d.v == kNoV || s.v == kNoV || d.sub || s.sub ||
            d.half || s.half || L_.vregs[d.v].size != 1 || L_.vregs[s.v].size != 1)
            continue;
        if (partner_[d.v] == kNone) partner_[d.v] = s.v;
        if (partner_[s.v] == kNone || L_.vregs[d.v].fixed >= 0) partner_[s.v] = d.v;
    }

    return nv_cg::compute_intervals(L_, lv, iv_);
}

struct ScanPolicy {
    const Lir& L;
    const Vec<Interval>& iv;
    const Vec<uint8_t>& phys;
    const Vec<uint8_t>& quad;
    const Vec<uint32_t>& partner;
    uint32_t reserved;
    Vec<uint8_t> cls; // per register: 0 unused, 1 other values, 2 quadon region values

    const char* init(const Vec<nv_cg::FixedReg>& fixed, uint32_t max_gprs) {
        if (!cls.resize(max_gprs)) return "out of memory";
        for (uint8_t& c : cls) c = 0;
        for (const nv_cg::FixedReg& f : fixed)
            if (f.reg < max_gprs) cls[f.reg] = 1;
        for (uint32_t r = max_gprs - reserved; r < max_gprs; ++r)
            if (!cls[r]) cls[r] = 2;
        return nullptr;
    }
    bool allow_reg(uint32_t v, uint32_t r) const {
        const uint8_t want = quad[v] ? 2 : 1;
        return !cls[r] || cls[r] == want;
    }
    bool can_spill_self(uint32_t v, uint32_t sz) const { return !(sz > 1 && quad[v]); }
    void on_assign(uint32_t v, uint32_t found, uint32_t sz) {
        const uint8_t want = quad[v] ? 2 : 1;
        for (uint32_t k = 0; k < sz; ++k) cls[found + k] = want;
    }
    template <class Busy, class FixedHit>
    uint32_t find_free(uint32_t v, const Interval& x, uint32_t sz, uint32_t al, uint32_t max_gprs, uint32_t top,
                       Busy&& busy, FixedHit&& fixed_hit) const {
        auto fits = [&](uint32_t b) {
            for (uint32_t k = 0; k < sz; ++k)
                if (busy(b + k, x.start) || fixed_hit(b + k, x) || !allow_reg(v, b + k)) return false;
            return true;
        };
        // a move partner's register makes the move an identity (dropped at encoding)
        const uint32_t pv = partner[v];
        if (pv != kNone && (L.vregs[pv].fixed >= 0 || (iv[pv].start < x.start && phys[pv] != kNoReg))) {
            const uint32_t pr = L.vregs[pv].fixed >= 0 ? uint32_t(L.vregs[pv].fixed) : phys[pv];
            if (pr < max_gprs && fits(pr)) return pr;
        }
        // scalars and pairs fill partly used aligned quads below the top first: whole quads stay free for tuples
        uint32_t found = kNone;
        for (uint32_t b = 0, best = 0; b + sz <= max_gprs && (found == kNone || sz < 3); b += al) {
            if (!fits(b)) continue;
            uint32_t score = 1 + (b + sz <= top ? 8 : 0);
            for (uint32_t r = b & ~3u; r < (b & ~3u) + 4 && r < max_gprs && sz < 3; ++r)
                score += (r < b || r >= b + sz) && busy(r, x.start);
            if (found == kNone || score > best) best = score, found = b;
        }
        return found;
    }
};

const char* Ra::scan(uint32_t lim, Vec<uint32_t>& spill, uint32_t& top) {
    ScanPolicy policy{L_, iv_, phys_, quad_, partner_, reserved_, {}};
    return nv_cg::linear_scan(L_, iv_, lim, phys_, spill, top, policy);
}

// Copy coalescing: scalar moves whose source and destination live ranges (exact, with holes) do not overlap
// share one vreg
class Coalescer {
public:
    Coalescer(Lir& L, bool into_fixed) : L_(L), into_fixed_(into_fixed) {}
    const char* run();

private:
    Lir& L_;
    bool into_fixed_;
    Vec<uint32_t> rep_, head_, ss_, se_, next_;

    uint32_t find(uint32_t v) {
        while (rep_[v] != v) v = rep_[v] = rep_[rep_[v]];
        return v;
    }
    bool add_seg(uint32_t v, uint32_t a, uint32_t b) {
        if (!ss_.push(a) || !se_.push(b) || !next_.push(head_[v])) return false;
        head_[v] = static_cast<uint32_t>(ss_.size() - 1);
        return true;
    }
    bool interfere(uint32_t a, uint32_t b) const {
        for (uint32_t x = head_[a], y = head_[b]; x != kNone && y != kNone;) {
            if (se_[x] < ss_[y]) x = next_[x];
            else if (se_[y] < ss_[x]) y = next_[y];
            else return true;
        }
        return false;
    }
    // b's segments into a's sorted list, b joins a's class
    void merge(uint32_t a, uint32_t b) {
        uint32_t h = kNone, *tail = &h;
        for (uint32_t x = head_[a], y = head_[b]; x != kNone || y != kNone;) {
            uint32_t& pick = y == kNone || (x != kNone && ss_[x] <= ss_[y]) ? x : y;
            *tail = pick, tail = &next_[pick], pick = next_[pick];
        }
        *tail = kNone;
        head_[a] = h, head_[b] = kNone, rep_[b] = a;
        L_.vregs[a].nospill = L_.vregs[a].nospill || L_.vregs[b].nospill;
    }
    const char* segments();
};

// Live segments per vreg: use at 2i, def at 2i + 1 (as the allocator's hulls), built backwards so each list ascends
const char* Coalescer::segments() {
    Live lv;
    if (const char* e = liveness(L_, lv)) return e;
    const size_t nv = L_.vregs.size();
    Vec<uint32_t> open, opened;
    if (!open.resize(nv) || !head_.resize(nv)) return "out of memory";
    for (size_t v = 0; v < nv; ++v) open[v] = head_[v] = kNone;
    bool ok = true;
    for (size_t b = lv.nb; b-- > 0;) {
        auto touch = [&](uint32_t v, uint32_t p) {
            if (open[v] == kNone) open[v] = p, ok &= opened.push(v);
        };
        for (size_t w = 0; w < lv.words; ++w)
            for (uint32_t m = lv.lout[b * lv.words + w]; m; m &= m - 1)
                touch(static_cast<uint32_t>(w * 32 + __builtin_ctz(m)), 2 * lv.bstart[b + 1] - 1);
        for (uint32_t i = lv.bstart[b + 1]; i-- > lv.bstart[b];) {
            const LInst& in = L_.code[i];
            for_defs(in, [&](uint32_t v) {
                touch(v, 2 * i + 1);
                if (!in.partial && !in.predicated()) ok &= add_seg(v, 2 * i + 1, open[v]), open[v] = kNone;
            });
            for_uses(L_, in, [&](uint32_t v) { touch(v, 2 * i); });
        }
        for (const uint32_t v : opened)
            if (open[v] != kNone) ok &= add_seg(v, 2 * lv.bstart[b], open[v]), open[v] = kNone;
        opened.clear();
    }
    return ok && !opened.failed() ? nullptr : "out of memory";
}

const char* Coalescer::run() {
    const size_t nv = L_.vregs.size();
    if (!rep_.resize(nv)) return "out of memory";
    for (uint32_t v = 0; v < nv; ++v) rep_[v] = v;
    if (const char* e = segments()) return e;
    // Values written between quadon and quadpop keep registers of their own: no mixing with others
    Vec<uint8_t> quad;
    if (!quad.resize(nv)) return "out of memory";
    for (uint8_t& q : quad) q = 0;
    bool in_quad = false;
    for (const LInst& in : L_.code) {
        if (in.bits == g80::flow(g80::kQuadOn, false)) in_quad = true;
        else if (in.bits == g80::flow(g80::kQuadPop, false)) in_quad = false;
        else if (in_quad) for_defs(in, [&](uint32_t v) { quad[v] = 1; });
    }
    const g80::Insn kMov = g80::mov(0, 0);
    bool any = false;
    for (const LInst& in : L_.code) {
        if (in.kind != Kind::kNormal || in.bits != kMov || in.partial || in.defs != 1) continue;
        const Ref d = in.slot[0], s = in.slot[1];
        if (d.v == kNoV || s.v == kNoV || d.sub || s.sub || d.half || s.half) continue;
        uint32_t a = find(s.v), b = find(d.v);
        if (a == b || L_.vregs[a].size != 1 || L_.vregs[b].size != 1 || quad[s.v] != quad[d.v]) continue;
        // a value copied into a precolored register (FP result) becomes that register where they do not overlap
        const bool xa = L_.vregs[a].fixed >= 0, xb = L_.vregs[b].fixed >= 0;
        if ((xa && xb) || ((xa || xb) && !into_fixed_) || interfere(a, b)) continue;
        if (L_.vregs[b].fixed >= 0) {
            const uint32_t t = a;
            a = b, b = t;
        }
        merge(a, b);
        any = true;
    }
    if (!any) return nullptr;
    for (uint32_t& v : L_.imp) v = find(v);
    size_t w = 0;
    for (size_t i = 0; i < L_.code.size(); ++i) {
        LInst in = L_.code[i];
        for (Ref& r : in.slot)
            if (r.v != kNoV) r.v = find(r.v);
        const bool ident = in.kind == Kind::kNormal && in.bits == kMov && in.slot[0].v == in.slot[1].v &&
                           in.slot[0].sub == in.slot[1].sub && in.slot[0].half == in.slot[1].half;
        if (!ident) L_.code[w++] = in;
    }
    return L_.code.resize(w) ? nullptr : "out of memory";
}

// Registers that quadon region values need at once, tuples aligned to 4
uint32_t Ra::quad_demand() const {
    uint32_t most = 0;
    for (uint32_t v = 0; v < quad_.size(); ++v) {
        if (!quad_[v] || iv_[v].start == kNone) continue;
        uint32_t n = 0;
        for (uint32_t w = 0; w < quad_.size(); ++w)
            if (quad_[w] && iv_[w].start <= iv_[v].start && iv_[v].start <= iv_[w].end)
                n += L_.vregs[w].size > 2 ? 4 : L_.vregs[w].size;
        most = n > most ? n : most;
    }
    return most;
}

const char* Ra::run(uint32_t& gprs, uint32_t& spills) {
    for (const LInst& in : L_.code) // exit uses are precolored, labels keep values alive
        for (uint32_t k = 0; k < in.imp_n && in.kind != Kind::kLabel; ++k)
            if (L_.vregs[L_.imp[in.imp_off + k]].fixed < 0) return "internal: implicit use of an unfixed register";
    return nv_cg::run_ra(
        L_, max_, g80::kMaxGpr, kNoReg, phys_, gprs, spills,
        [&]() { return intervals(); },
        [&](uint32_t lim, Vec<uint32_t>& spill, uint32_t& top) { return scan(lim, spill, top); },
        [&](const Vec<uint32_t>& spill) {
            return nv_cg::rewrite_spills(
                L_, spill,
                [](uint32_t off) { return g80::ld_l(0, off); },
                [](uint32_t off) { return g80::st_l(off, 0); },
                0x10000);
        },
        [&](const char* e, uint32_t lim) {
            // other values took the registers the region tuples need (the class stays with a register for the
            // whole program): keep the top ones for the region values, the others spill instead
            const uint32_t want = (quad_demand() + lim % 4 + 3) & ~3u;
            if (e != nv_cg::kTupleFail || reserved_ >= want || want + 8 > lim) return false;
            reserved_ = want;
            return true;
        });
}

} // namespace

const char* coalesce(Lir& L, bool into_fixed) {
    Coalescer co(L, into_fixed);
    return co.run();
}

const char* allocate(Lir& L, uint32_t max_gprs, Vec<uint8_t>& phys, uint32_t& gprs, uint32_t& spills) {
    Ra ra(L, max_gprs, phys);
    return ra.run(gprs, spills);
}

} // namespace fb::nvt::cg
