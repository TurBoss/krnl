// SM20 register allocation: block liveness, linear scan over live hulls, aligned tuples, spill to l[]
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-common/cg_ra.h"
#include "drivers/nv-fermi/cg/lir.h"

namespace fb::nvf::cg {
namespace {

bool ends_block(Kind k) { return k == Kind::kBra || k == Kind::kSync || k == Kind::kBrk || k == Kind::kCont || k == Kind::kExit; }

} // namespace

const char* allocate(Lir& L, uint32_t max_gprs, Vec<uint8_t>& phys, uint32_t& gprs, uint32_t& spills) {
    Vec<Interval> iv;
    return nv_cg::run_ra(
        L, max_gprs, 63, 0, phys, gprs, spills,
        [&]() -> const char* {
            Live lv;
            if (const char* e = nv_cg::compute_liveness(
                    L, lv, ends_block,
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
            return nv_cg::compute_intervals(L, lv, iv);
        },
        [&](uint32_t lim, Vec<uint32_t>& spill, uint32_t& top) {
            return nv_cg::linear_scan(L, iv, lim, phys, spill, top);
        },
        [&](const Vec<uint32_t>& spill) {
            return nv_cg::rewrite_spills(
                L, spill,
                [](uint32_t off) { return ldl(Reg{0}, RZ, off); },
                [](uint32_t off) { return stl(RZ, off, Reg{0}); });
        },
        [](const char*, uint32_t) { return false; });
}

} // namespace fb::nvf::cg
