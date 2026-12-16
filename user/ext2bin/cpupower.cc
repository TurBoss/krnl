// cpupower: shows and sets how the CPUs choose their speed
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"
#include "power/cpu/perf.h"
#include "usr/usr.h"

extern "C" int main(int argc, char** argv) {
    static constexpr struct {
        const char* name;
        uint8_t value;
    } kNames[] = {{"performance", power::kPerformance}, {"balanced", power::kBalanced}, {"powersave", power::kPowerSave}};
    abi::IoRing ring;
    usr::ring_init(ring);
    const power::CpuPerf perf(ring);
    if (argc > 2) {
        fprintf(stderr, "usage: cpupower [performance | balanced | powersave | 0..255]\n");
        return 2;
    }
    if (perf.method() == power::Method::kNone) {
        printf("The firmware controls the speed: no HWP or CPPC\n");
        return argc > 1;
    }
    if (argc > 1) {
        char* end = nullptr;
        unsigned long v = strtoul(argv[1], &end, 0);
        bool ok = argv[1][0] && !*end && v < 256;
        for (const auto& k : kNames) if (!strcmp(argv[1], k.name)) v = k.value, ok = true;
        if (!ok) return fprintf(stderr, "cpupower: unknown preference %s\n", argv[1]), 2;
        for (uint32_t c = 0; c < perf.cpus(); ++c) if (!perf.set(c, static_cast<uint8_t>(v))) return fprintf(stderr, "cpupower: cannot set cpu%u\n", c), 1;
    }
    for (uint32_t c = 0; c < perf.cpus(); ++c) {
        power::PerfRange r;
        uint8_t pref = 0;
        uint64_t a0 = 0, m0 = 0, a1 = 0, m1 = 0;
        if (!perf.range(c, r) || !perf.preference(c, pref)) {
            printf("cpu%u %s off\n", c, perf.name());
            continue;
        }
        const char* name = "";
        for (const auto& k : kNames) if (k.value == pref) name = k.name;
        printf("cpu%u %s lowest=%u efficient=%u nominal=%u highest=%u preference=%u %s", c, perf.name(), r.lowest, r.efficient, r.nominal, r.highest, pref, name);
        if (perf.counters(c, a0, m0) && (usleep(50000), perf.counters(c, a1, m1)) && m1 > m0) printf(" speed=%llu%%", static_cast<unsigned long long>((a1 - a0) * 100 / (m1 - m0)));
        printf("\n");
    }
    return 0;
}
