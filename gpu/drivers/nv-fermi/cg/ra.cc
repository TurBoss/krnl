// SM20 register allocation: block liveness, linear scan over live hulls, aligned tuples, spill to l[]
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-fermi/cg/lir.h"

namespace fb::nvf::cg {
namespace {

constexpr uint32_t kNone = kNoV;

bool ends_block(Kind k) { return k == Kind::kBra || k == Kind::kSync || k == Kind::kBrk || k == Kind::kCont || k == Kind::kExit; }

class Ra {
public:
    Ra(Lir& L, uint32_t max_gprs, Vec<uint8_t>& phys) : L_(L), max_(max_gprs), phys_(phys) {}
    const char* run(uint32_t& gprs, uint32_t& spills);

private:
    Lir& L_;
    uint32_t max_;
    Vec<uint8_t>& phys_;
    Vec<Interval> iv_;

    const char* intervals();
    const char* scan(Vec<uint32_t>& spill, uint32_t& top);
    const char* rewrite(const Vec<uint32_t>& spill);
};

const char* Ra::intervals() {
    Live lv;
    if (const char* e = nv_cg::compute_liveness(
            L_, lv, ends_block,
            [](const LInst& last, const Vec<uint32_t>& lblock, uint32_t fall, uint32_t& s0, uint32_t& s1) {
                switch (last.kind) {
                case Kind::kBra:
                case Kind::kBrk:
                case Kind::kCont:
                case Kind::kSync:
                    s0 = lblock[last.target];
                    if (last.predicated()) s1 = fall;
                    break;
                case Kind::kExit:
                    if (last.predicated()) s0 = fall;
                    break;
                default: s0 = fall; break;
                }
            }))
        return e;
    return nv_cg::compute_intervals(L_, lv, iv_);
}

const char* Ra::scan(Vec<uint32_t>& spill, uint32_t& top) {
    const size_t nv = L_.vregs.size();
    Vec<uint32_t> order;
    for (uint32_t v = 0; v < nv; ++v)
        if (iv_[v].start != kNone && L_.vregs[v].fixed < 0) order.push(v);
    if (order.failed()) return "out of memory";
    sort_idx(order.data(), order.size(), [&](uint32_t v) { return uint64_t(iv_[v].start) << 32 | v; });

    // Precolored values: per register list of hulls
    struct Fixed {
        uint8_t reg;
        uint32_t v;
    };
    Vec<Fixed> fixed;
    for (uint32_t v = 0; v < nv; ++v)
        if (iv_[v].start != kNone && L_.vregs[v].fixed >= 0) {
            fixed.push({static_cast<uint8_t>(L_.vregs[v].fixed), v});
            phys_[v] = static_cast<uint8_t>(L_.vregs[v].fixed);
            if (uint32_t(L_.vregs[v].fixed) + 1 > top) top = L_.vregs[v].fixed + 1u;
        }
    if (fixed.failed()) return "out of memory";
    auto fixed_hit = [&](uint32_t r, const Interval& x) {
        for (const Fixed& f : fixed)
            if (f.reg == r && iv_[f.v].start <= x.end && x.start <= iv_[f.v].end) return true;
        return false;
    };

    // owner[r] = vreg occupying r (its hull ends last among those assigned to r)
    Vec<uint32_t> owner;
    if (!owner.resize(max_)) return "out of memory";
    for (uint32_t& o : owner) o = kNone;
    auto busy = [&](uint32_t r, uint32_t at) { return owner[r] != kNone && iv_[owner[r]].end >= at; };

    for (uint32_t v : order) {
        const Interval x = iv_[v];
        const uint32_t sz = L_.vregs[v].size, al = sz > 2 ? 4 : sz;
        uint32_t found = kNone;
        for (uint32_t b = 0; b + sz <= max_ && found == kNone; b += al) {
            bool ok = true;
            for (uint32_t k = 0; k < sz && ok; ++k) ok = !busy(b + k, x.start) && !fixed_hit(b + k, x);
            if (ok) found = b;
        }
        if (found == kNone) {
            // Window whose spillable scalar occupants end last (spill everywhere frees them for good)
            uint32_t best_end = 0;
            for (uint32_t b = 0; b + sz <= max_; b += al) {
                uint32_t lo = kNone;
                bool ok = true;
                for (uint32_t k = 0; k < sz && ok; ++k) {
                    const uint32_t r = b + k, o = owner[r];
                    if (fixed_hit(r, x)) ok = false;
                    else if (busy(r, x.start)) {
                        ok = !L_.vregs[o].nospill && L_.vregs[o].size == 1;
                        if (iv_[o].end < lo) lo = iv_[o].end;
                    }
                }
                if (ok && lo != kNone && (found == kNone || lo > best_end)) found = b, best_end = lo;
            }
            if (!L_.vregs[v].nospill && (found == kNone || x.end > best_end)) {
                if (!spill.push(v)) return "out of memory";
                continue;
            }
            if (found == kNone) return "register allocation failed: too many unspillable values (texture tuples) live at once for max_gprs";
            for (uint32_t k = 0; k < sz; ++k)
                if (busy(found + k, x.start) && !spill.push(owner[found + k])) return "out of memory";
        }
        for (uint32_t k = 0; k < sz; ++k) owner[found + k] = v;
        phys_[v] = static_cast<uint8_t>(found);
        if (found + sz > top) top = found + sz;
    }
    return nullptr;
}

// Spill everywhere: reload before each use, store after each def, through fresh short-lived vregs
const char* Ra::rewrite(const Vec<uint32_t>& spill) {
    Vec<uint32_t> slot;
    if (!slot.resize(L_.vregs.size())) return "out of memory";
    for (uint32_t& s : slot) s = kNone;
    for (uint32_t v : spill) {
        slot[v] = L_.local_bytes;
        L_.local_bytes += 4u * L_.vregs[v].size;
    }
    Vec<LInst> out;
    if (!out.reserve(L_.code.size() + spill.size() * 4)) return "out of memory";
    for (size_t i = 0; i < L_.code.size(); ++i) {
        LInst in = L_.code[i];
        uint32_t tmp[kSlots] = {kNone, kNone, kNone, kNone};
        uint32_t store[kSlots], store_v[kSlots]; // temporaries stored after the instruction, their spilled vreg
        unsigned nstore = 0;
        for (unsigned s = 0; s < kSlots; ++s) {
            const uint32_t v = in.slot[s].v;
            if (v == kNoV || slot[v] == kNone) continue;
            uint32_t t = kNone;
            for (unsigned k = 0; k < s; ++k)
                if (in.slot[k].v == v) t = tmp[k];
            const bool def = (in.defs >> s) & 1;
            if (t == kNone) {
                const uint8_t sz = L_.vregs[v].size;
                t = L_.vreg(sz);
                L_.vregs[t].nospill = true;
                bool used = sz > 1; // an instruction may write only some tuple components: keep the others
                for (unsigned k = s; k < kSlots; ++k)
                    if (in.slot[k].v == v && (!((in.defs >> k) & 1) || in.partial || in.predicated())) used = true;
                for (uint8_t k = 0; used && k < sz; ++k) {
                    LInst ld;
                    ld.bits = ldl(Reg{0}, RZ, slot[v] + 4u * k);
                    ld.slot[0] = Ref{t, k};
                    ld.defs = 1;
                    out.push(ld);
                }
            }
            tmp[s] = t;
            if (def) {
                bool dup = false;
                for (unsigned k = 0; k < nstore; ++k) dup |= store[k] == t;
                if (!dup) store[nstore] = t, store_v[nstore++] = v;
            }
            in.slot[s].v = t;
        }
        out.push(in);
        for (unsigned j = 0; j < nstore; ++j) {
            const uint32_t sv = store_v[j];
            for (uint8_t k = 0; k < L_.vregs[sv].size; ++k) {
                LInst st;
                st.bits = stl(RZ, slot[sv] + 4u * k, Reg{0});
                st.slot[0] = Ref{store[j], k};
                out.push(st);
            }
        }
    }
    if (out.failed() || L_.vregs.failed()) return "out of memory";
    L_.code = static_cast<Vec<LInst>&&>(out);
    return nullptr;
}

const char* Ra::run(uint32_t& gprs, uint32_t& spills) {
    if (max_ > 63) max_ = 63;
    for (const VReg& r : L_.vregs) // the FP output map needs its registers whatever the limit
        if (r.fixed >= 0 && uint32_t(r.fixed) + 1 > max_) max_ = uint32_t(r.fixed) + 1;
    spills = 0;
    // Every round spills at least one spillable vreg for good (its temporaries are not spillable)
    const size_t max_rounds = L_.vregs.size() + 1;
    for (uint32_t iter = 0;; ++iter) {
        if (const char* e = intervals()) return e;
        if (!phys_.resize(L_.vregs.size())) return "out of memory";
        for (uint8_t& p : phys_) p = 0;
        Vec<uint32_t> spill;
        uint32_t top = 0;
        if (const char* e = scan(spill, top)) return e;
        if (spill.empty()) {
            gprs = top < 4 ? 4 : top;
            return nullptr;
        }
        if (iter >= max_rounds) return "internal: register allocation does not converge";
        spills += static_cast<uint32_t>(spill.size());
        if (const char* e = rewrite(spill)) return e;
    }
}

} // namespace

const char* allocate(Lir& L, uint32_t max_gprs, Vec<uint8_t>& phys, uint32_t& gprs, uint32_t& spills) {
    Ra ra(L, max_gprs, phys);
    return ra.run(gprs, spills);
}

} // namespace fb::nvf::cg
