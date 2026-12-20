// Shared NVIDIA code-generator linear-scan register allocator, spill rewriter, and convergence driver
// Shared by SM20 (Fermi) and G80 (Tesla) shader code generators.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/cg_lir.h"

namespace fb::nv_cg {

inline constexpr const char* kTupleFail =
    "register allocation failed: too many unspillable values (texture tuples) live at once for max_gprs";

struct FixedReg {
    uint8_t reg;
    uint32_t v;
};

struct DefaultScanPolicy {
    const char* init(const Vec<FixedReg>&, uint32_t) { return nullptr; }
    bool allow_reg(uint32_t, uint32_t) const { return true; }
    bool can_spill_self(uint32_t, uint32_t) const { return true; }
    void on_assign(uint32_t, uint32_t, uint32_t) {}

    template <class Busy, class FixedHit>
    uint32_t find_free(uint32_t, const Interval& x, uint32_t sz, uint32_t al, uint32_t max_gprs, uint32_t,
                       Busy&& busy, FixedHit&& fixed_hit) const {
        for (uint32_t b = 0; b + sz <= max_gprs; b += al) {
            bool ok = true;
            for (uint32_t k = 0; k < sz && ok; ++k) ok = !busy(b + k, x.start) && !fixed_hit(b + k, x);
            if (ok) return b;
        }
        return kNoV;
    }
};

// Linear scan over live hulls with aligned tuple allocation and spill selection.
template <class Lir, class Policy = DefaultScanPolicy>
inline const char* linear_scan(const Lir& L, const Vec<Interval>& iv, uint32_t max_gprs, Vec<uint8_t>& phys,
                               Vec<uint32_t>& spill, uint32_t& top, Policy&& policy = DefaultScanPolicy{}) {
    const size_t nv = L.vregs.size();
    Vec<uint32_t> order;
    for (uint32_t v = 0; v < nv; ++v)
        if (iv[v].start != kNoV && L.vregs[v].fixed < 0) order.push(v);
    if (order.failed()) return "out of memory";
    sort_idx(order.data(), order.size(), [&](uint32_t v) { return uint64_t(iv[v].start) << 32 | v; });

    // Precolored values: per register list of hulls
    Vec<FixedReg> fixed;
    for (uint32_t v = 0; v < nv; ++v)
        if (iv[v].start != kNoV && L.vregs[v].fixed >= 0) {
            fixed.push({static_cast<uint8_t>(L.vregs[v].fixed), v});
            phys[v] = static_cast<uint8_t>(L.vregs[v].fixed);
            if (uint32_t(L.vregs[v].fixed) + 1 > top) top = L.vregs[v].fixed + 1u;
        }
    if (fixed.failed()) return "out of memory";
    auto fixed_hit = [&](uint32_t r, const Interval& x) {
        for (const FixedReg& f : fixed)
            if (f.reg == r && iv[f.v].start <= x.end && x.start <= iv[f.v].end) return true;
        return false;
    };

    // owner[r] = vreg occupying r (its hull ends last among those assigned to r)
    Vec<uint32_t> owner;
    if (!owner.resize(max_gprs)) return "out of memory";
    for (uint32_t& o : owner) o = kNoV;
    if (const char* e = policy.init(fixed, max_gprs)) return e;
    auto busy = [&](uint32_t r, uint32_t at) { return owner[r] != kNoV && iv[owner[r]].end >= at; };

    for (uint32_t v : order) {
        const Interval x = iv[v];
        const uint32_t sz = L.vregs[v].size, al = sz > 2 ? 4 : sz;
        uint32_t found = policy.find_free(v, x, sz, al, max_gprs, top, busy, fixed_hit);
        if (found == kNoV) {
            // Window whose spillable scalar occupants end last (spill everywhere frees them for good)
            uint32_t best_end = 0;
            for (uint32_t b = 0; b + sz <= max_gprs; b += al) {
                uint32_t lo = kNoV;
                bool ok = true;
                for (uint32_t k = 0; k < sz && ok; ++k) {
                    const uint32_t r = b + k, o = owner[r];
                    if (fixed_hit(r, x) || !policy.allow_reg(v, r)) ok = false;
                    else if (busy(r, x.start)) {
                        ok = !L.vregs[o].nospill && L.vregs[o].size == 1;
                        if (iv[o].end < lo) lo = iv[o].end;
                    }
                }
                if (ok && lo != kNoV && (found == kNoV || lo > best_end)) found = b, best_end = lo;
            }
            if (!L.vregs[v].nospill && policy.can_spill_self(v, sz) && (found == kNoV || x.end > best_end)) {
                if (!spill.push(v)) return "out of memory";
                continue;
            }
            if (found == kNoV) return kTupleFail;
            for (uint32_t k = 0; k < sz; ++k)
                if (busy(found + k, x.start) && !spill.push(owner[found + k])) return "out of memory";
        }
        for (uint32_t k = 0; k < sz; ++k) owner[found + k] = v;
        policy.on_assign(v, found, sz);
        phys[v] = static_cast<uint8_t>(found);
        if (found + sz > top) top = found + sz;
    }
    return nullptr;
}

template <class T> struct StripRef { using type = T; };
template <class T> struct StripRef<T&> { using type = T; };
template <class T> struct StripRef<const T&> { using type = T; };

// Spill everywhere: reload before each use, store after each def, through fresh short-lived vregs.
template <class Lir, class EmitLd, class EmitSt>
inline const char* rewrite_spills(Lir& L, const Vec<uint32_t>& spill, EmitLd&& emit_ld, EmitSt&& emit_st,
                                  uint32_t max_local_bytes = 0) {
    using LInst = typename StripRef<decltype(L.code[0])>::type;
    using Kind = typename StripRef<decltype(L.code[0].kind)>::type;
    using Ref = typename StripRef<decltype(L.code[0].slot[0])>::type;
    Vec<uint32_t> slot;
    if (!slot.resize(L.vregs.size())) return "out of memory";
    for (uint32_t& s : slot) s = kNoV;
    for (uint32_t v : spill) {
        slot[v] = L.local_bytes;
        L.local_bytes += 4u * L.vregs[v].size;
    }
    if (max_local_bytes && L.local_bytes > max_local_bytes) return "local memory exceeds the 64 KiB l[] window";
    Vec<LInst> out;
    if (!out.reserve(L.code.size() + spill.size() * 4)) return "out of memory";
    for (size_t i = 0; i < L.code.size(); ++i) {
        LInst in = L.code[i];
        if (in.kind == Kind::kLabel && in.imp_n) { // keep alive uses: a spilled value stays in l[] of every lane
            uint32_t n = 0;
            for (uint32_t k = 0; k < in.imp_n; ++k)
                if (slot[L.imp[in.imp_off + k]] == kNoV) L.imp[in.imp_off + n++] = L.imp[in.imp_off + k];
            in.imp_n = n;
        }
        uint32_t tmp[kSlots] = {kNoV, kNoV, kNoV, kNoV};
        uint32_t store[kSlots], store_v[kSlots]; // temporaries stored after the instruction, their spilled vreg
        unsigned nstore = 0;
        for (unsigned s = 0; s < kSlots; ++s) {
            const uint32_t v = in.slot[s].v;
            if (v == kNoV || slot[v] == kNoV) continue;
            uint32_t t = kNoV;
            for (unsigned k = 0; k < s; ++k)
                if (in.slot[k].v == v) t = tmp[k];
            const bool def = (in.defs >> s) & 1;
            if (t == kNoV) {
                const uint8_t sz = L.vregs[v].size;
                t = L.vreg(sz);
                L.vregs[t].nospill = true;
                bool used = sz > 1; // an instruction may write only some tuple components: keep the others
                for (unsigned k = s; k < kSlots; ++k)
                    if (in.slot[k].v == v && (!((in.defs >> k) & 1) || in.partial || in.predicated())) used = true;
                for (uint32_t k = 0; k < in.imp_n; ++k) used |= L.imp[in.imp_off + k] == v;
                for (uint8_t k = 0; used && k < sz; ++k) {
                    LInst ld;
                    ld.bits = emit_ld(slot[v] + 4u * k);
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
            for (uint8_t k = 0; k < L.vregs[sv].size; ++k) {
                LInst st;
                st.bits = emit_st(slot[sv] + 4u * k);
                st.slot[0] = Ref{store[j], k};
                out.push(st);
            }
        }
    }
    if (out.failed() || L.vregs.failed()) return "out of memory";
    L.code = static_cast<Vec<LInst>&&>(out);
    return nullptr;
}

// Convergence loop: iteratively compute intervals, scan, and rewrite spills until none remain.
template <class Lir, class BuildIntervals, class ScanFn, class RewriteFn, class OnScanError>
inline const char* run_ra(Lir& L, uint32_t max_gprs, uint32_t hw_max_gprs, uint8_t init_phys, Vec<uint8_t>& phys,
                          uint32_t& gprs, uint32_t& spills, BuildIntervals&& build_intervals, ScanFn&& scan_fn,
                          RewriteFn&& rewrite_fn, OnScanError&& on_scan_error) {
    if (max_gprs > hw_max_gprs) max_gprs = hw_max_gprs;
    for (const VReg& r : L.vregs) // the FP output registers are needed whatever the limit
        if (r.fixed >= 0 && uint32_t(r.fixed) + 1 > max_gprs) max_gprs = uint32_t(r.fixed) + 1;
    spills = 0;
    // Every round spills at least one spillable vreg for good (its temporaries are not spillable)
    const size_t max_rounds = L.vregs.size() + 1;
    for (uint32_t iter = 0;; ++iter) {
        if (const char* e = build_intervals()) return e;
        if (!phys.resize(L.vregs.size())) return "out of memory";
        for (uint8_t& p : phys) p = init_phys;
        Vec<uint32_t> spill;
        uint32_t top = 0;
        if (const char* e = scan_fn(max_gprs, spill, top)) {
            if (on_scan_error(e, max_gprs)) continue;
            return e;
        }
        if (spill.empty()) {
            gprs = top < 4 ? 4 : top;
            return nullptr;
        }
        if (iter >= max_rounds) return "internal: register allocation does not converge";
        spills += static_cast<uint32_t>(spill.size());
        if (const char* e = rewrite_fn(spill)) return e;
    }
}

} // namespace fb::nv_cg
