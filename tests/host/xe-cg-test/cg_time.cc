// Compile time of recorded shaders (tmp/piglit-host/ir_dump.cc) with the Intel compiler: cg_time [-n rounds] file.ird...
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/ir.h"
#include "drivers/intel-xe/eu/cg.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

int main(int argc, char** argv) {
    using Clock = std::chrono::steady_clock;
    int rounds = 20, bad = 0;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-n")) { rounds = std::atoi(argv[++i]); continue; }
        std::vector<uint8_t> b;
        if (FILE* f = std::fopen(argv[i], "rb")) {
            uint8_t t[4096];
            for (size_t n; (n = std::fread(t, 1, sizeof(t), f)) > 0;) b.insert(b.end(), t, t + n);
            std::fclose(f);
        }
        uint32_t bytes = 0;
        if (b.size() > 12) std::memcpy(&bytes, &b[8], 4);
        gpu::shader::Module m;
        if (!bytes || 12u + bytes > b.size() || !gpu::shader::deserialize(b.data() + 12, bytes, m)) { std::printf("%s: not read\n", argv[i]); ++bad; continue; }
        const char* err = nullptr;
        fb::xe::eu::Program p;
        double ms = 0;
        for (int r = 0; r < rounds && !err; ++r) {
            fb::xe::eu::Program q;
            const auto t = Clock::now();
            (void)fb::xe::eu::compile(m, {}, q, &err);
            ms += std::chrono::duration<double, std::milli>(Clock::now() - t).count();
            if (r + 1 == rounds) p = static_cast<fb::xe::eu::Program&&>(q);
        }
        std::printf("%-60s stage %u ir %zu insts %u grfs %u spilled %u: %.3f ms %s\n", argv[i], unsigned(m.stage), m.code.size(), p.insts, p.grfs, p.spilled, ms / rounds, err ? err : "");
    }
    return bad;
}
