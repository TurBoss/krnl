// Host test of gpu/drivers/pvr-sgx on a register model: the SGX535's register writes, cache maintenance and command
// memory against the recorded ones, and the scenes themselves
// Usage: sgx_test [dump <directory>]
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "scenes.h"

namespace {

using namespace rig;

// Hash of every scene's trace on an SGX535 1.2.1, from the driver before it knew another core. "dump" writes the
// traces, to compare two versions of the driver line by line.
struct Recorded { const char* name; uint64_t hash; };
const std::vector<Recorded> kSgx535 = {
#include "sgx535_trace.inc"
};

uint64_t hash(const std::vector<std::string>& t) {
    uint64_t h = 14695981039346656037ull;
    for (const auto& l : t)
        for (char c : l + "\n") h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
    return h;
}

void sgx540(const Scene& s) {
    Rig r(540, 0x00010300);
    s.run(r);
}

std::vector<std::string> trace(const Scene& s) {
    Rig r(535, 0x00010201);
    s.run(r);
    r.dev.stop();
    return r.m.trace;
}

} // namespace

int main(int argc, char** argv) {
    const std::string dir = argc == 3 && !std::strcmp(argv[1], "dump") ? argv[2] : "";
    if (argc != 1 && dir.empty()) return std::fprintf(stderr, "usage: sgx_test [dump <directory>]\n"), 2;
    for (const Scene& s : scenes()) {
        const auto t = trace(s);
        const uint64_t h = hash(t);
        if (!dir.empty()) {
            FILE* f = std::fopen((dir + "/" + s.name).c_str(), "w");
            if (!f) return std::perror("dump"), 1;
            for (const auto& l : t) std::fprintf(f, "%s\n", l.c_str());
            std::fclose(f);
            std::printf("{\"%s\", 0x%016llxull},\n", s.name, static_cast<unsigned long long>(h));
            continue;
        }
        const Recorded* want = nullptr;
        for (const auto& k : kSgx535)
            if (!std::strcmp(k.name, s.name)) want = &k;
        check(want && want->hash == h, "SGX535 trace of %s: %016llx of %zu lines", s.name, static_cast<unsigned long long>(h), t.size());
        sgx540(s);
    }
    if (dir.empty()) words540(), checks540(), attach540();
    std::printf("%d checks, %d failures\n", checks, fails);
    return fails != 0;
}
