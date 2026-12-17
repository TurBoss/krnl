// Host test: the BO handle index finds what a search of the table finds, over creates and closes in any order
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gpu-srv/bo_index.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace {

int g_checks, g_failed;
void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) ++g_failed, std::printf("FAIL %s\n", what);
}

} // namespace

int main() {
    gpusrv::BoIndex ix;
    check(ix.find(1) == gpusrv::BoIndex::kNone && !ix.put(0, 3), "empty index, handle 0");
    // handles in creation order as gpu-srv hands them out, slots reused; closes at random
    std::map<uint32_t, size_t> ref;
    std::mt19937 rng(7);
    uint32_t next = 1, wrong = 0, misses = 0;
    size_t peak = 0;
    for (int step = 0; step < 200000; ++step) {
        const bool create = ref.empty() || rng() % 100u < (step < 100000 ? 55u : 45u);
        if (create) {
            const uint32_t h = next++;
            const size_t slot = rng() % 4096u;
            check(ix.reserve_one() && ix.put(h, slot), "put");
            ref[h] = slot;
        } else {
            auto it = ref.begin();
            std::advance(it, rng() % ref.size());
            ix.erase(it->first);
            ref.erase(it);
        }
        peak = ref.size() > peak ? ref.size() : peak;
        if (step % 97 == 0)
            for (uint32_t h = next > 600u ? next - 600u : 1u; h < next + 4u; ++h) {
                const auto r = ref.find(h);
                const size_t want = r == ref.end() ? gpusrv::BoIndex::kNone : r->second;
                wrong += ix.find(h) != want, misses += r == ref.end();
            }
    }
    check(wrong == 0 && ix.size() == ref.size(), "lookups agree with the table");
    check(peak > 1000u && misses > 1000u, "the run grew the index and asked for closed handles");
    ix.erase(next + 10u); // absent handles leave it alone
    for (const auto& [h, slot] : ref) wrong += ix.find(h) != slot;
    check(wrong == 0, "every live handle after all closes");
    std::printf("bo_index_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
