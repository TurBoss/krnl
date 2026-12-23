// Independent Gen12 SWSB hazard model for host tests (shared by eu_test and xe-cg-test)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/intel-xe/eu/eu.h"

#include <algorithm>
#include <string>
#include <vector>

namespace xe_hazard {
using namespace fb::xe::eu;

// Independent check of straight-line code: every RAW/WAW, and every WAR involving an asynchronous access, must be
// covered by RegDist or SBID waits (SET on a busy token waits for it; in-order results older than 10 are complete).
struct Pending {
    bool inorder;
    int jp;      // in-order instructions
    int token;   // SBID for out-of-order instructions
    uint32_t serial;
};

static inline bool hazard_check(const gpu::Vec<fb::xe::eu::Inst>& p, std::string& why) {
    struct RegState {
        std::vector<Pending> writers, readers;
    };
    std::vector<RegState> rs(kGrfs);
    int jp = 0, done_jp = -1;               // in-order instructions with jp <= done_jp completed
    bool tok_busy_dst[16] = {}, tok_busy_src[16] = {};
    uint32_t tok_serial[16] = {}, serial = 0;
    auto covered = [&](const Pending& q, bool want_src_only) {
        if (q.inorder) return q.jp <= done_jp || jp - q.jp > 10;
        if (tok_serial[q.token] != q.serial) return true; // token was re-set: the hardware waited for it
        return want_src_only ? !tok_busy_src[q.token] : !tok_busy_dst[q.token];
    };
    for (size_t k = 0; k < p.size(); ++k) {
        const Inst& i = p[k];
        // apply waits
        if (i.swsb.regdist) done_jp = std::max(done_jp, jp - i.swsb.regdist);
        if (i.swsb.mode & kSbidDst || (i.swsb.mode & kSbidSet)) tok_busy_dst[i.swsb.sbid] = tok_busy_src[i.swsb.sbid] = false;
        if (i.swsb.mode & kSbidSrc) tok_busy_src[i.swsb.sbid] = false;
        if (i.op == Op::kSync) continue;
        const bool unord = is_unordered(i);
        for (uint32_t s = 0; s < 3; ++s) {
            uint32_t f, n;
            if (!src_grfs(i, s, f, n)) continue;
            for (uint32_t r = f; r < f + n; ++r)
                for (const Pending& w : rs[r].writers)
                    if (!covered(w, false)) return why = "RAW on g" + std::to_string(r) + " at " + std::to_string(k), false;
        }
        uint32_t f, n;
        if (dst_grfs(i, f, n))
            for (uint32_t r = f; r < f + n; ++r) {
                for (const Pending& w : rs[r].writers)
                    if (!covered(w, false)) return why = "WAW on g" + std::to_string(r) + " at " + std::to_string(k), false;
                const std::vector<Pending>& rd = rs[r].readers;
                for (size_t a = 0; a < rd.size(); ++a) {
                    if ((rd[a].inorder && !unord) || covered(rd[a], true)) continue;
                    // Mesa convention: a completed asynchronous read issued later covers earlier in-order reads
                    bool later = false;
                    for (size_t b = a + 1; b < rd.size() && !later; ++b)
                        later = rd[a].inorder && !rd[b].inorder && covered(rd[b], true);
                    if (!later) return why = "WAR on g" + std::to_string(r) + " at " + std::to_string(k), false;
                }
            }
        // issue
        Pending me{!unord, jp, unord ? i.swsb.sbid : -1, 0};
        if (unord) {
            if (!(i.swsb.mode & kSbidSet)) return why = "out-of-order instruction without SBID set", false;
            me.serial = tok_serial[i.swsb.sbid] = ++serial;
            tok_busy_dst[i.swsb.sbid] = tok_busy_src[i.swsb.sbid] = true;
        }
        for (uint32_t s = 0; s < 3; ++s) {
            uint32_t f2, n2;
            if (!src_grfs(i, s, f2, n2)) continue;
            for (uint32_t r = f2; r < f2 + n2; ++r) rs[r].readers.push_back(me);
        }
        if (dst_grfs(i, f, n))
            for (uint32_t r = f; r < f + n; ++r) {
                rs[r].writers.assign(1, me);
                rs[r].readers.clear();
            }
        if (!unord) ++jp;
    }
    return true;
}

} // namespace xe_hazard

using xe_hazard::hazard_check;
