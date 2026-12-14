// Virtual memory demand-zero, CoW fork, and PMM leak invariant benchmark
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bench/bench_util.h"
#include "libc/stdlib.h"
#include "libc/sys/wait.h"

namespace {

constexpr size_t kPageSize = 4096;

bool bench_demand_zero() {
    abi::IoRing ring;
    usr::ring_init(ring);

#if __SIZEOF_POINTER__ == 8
    constexpr uint32_t kPages = 1024; // 4 MiB
#else
    constexpr uint32_t kPages = 256;  // 1 MiB
#endif
    constexpr size_t kBytes = static_cast<size_t>(kPages) * kPageSize;

    bench::PerfSnap p0, p1;
    bench::read_perf(p0);
    const uint64_t t0 = bench::now_us();

    uint8_t* mem = static_cast<uint8_t*>(
        bench::kmap_anon(ring, kBytes, abi::kProtRead | abi::kProtWrite | abi::kMapLazy));
    if (!mem) {
        printf("[bench_vm] demand_zero kMapLazy failed\n");
        return false;
    }

    bool zero_ok = true;
    for (uint32_t p = 0; p < kPages; ++p) {
        volatile uint8_t* pg = mem + static_cast<size_t>(p) * kPageSize;
        if (*pg != 0) {
            zero_ok = false;
            break;
        }
        *pg = static_cast<uint8_t>((p ^ 0x5Au) & 0xFFu);
    }

    const uint64_t dt_us = bench::now_us() - t0;
    bench::read_perf(p1);
    const bool unmap_ok = bench::kunmap_anon(ring, mem, kBytes);

    const bench::PerfSnap pd = bench::diff_perf(p0, p1);
    printf("[bench_vm] demand_zero: pages=%u us=%llu ns/pg=%llu pg/s=%llu dem=%llu\n",
           kPages,
           static_cast<unsigned long long>(dt_us),
           static_cast<unsigned long long>(bench::ns_per_op(dt_us, kPages)),
           static_cast<unsigned long long>(bench::rate_per_sec(kPages, dt_us)),
           static_cast<unsigned long long>(pd.dem));
    return zero_ok && unmap_ok && pd.dem >= kPages;
}

bool bench_cow_fork() {
    abi::IoRing ring;
    usr::ring_init(ring);

    constexpr uint32_t kPages = 128; // 512 KiB
    constexpr size_t kBytes = static_cast<size_t>(kPages) * kPageSize;
#if __SIZEOF_POINTER__ == 8
    constexpr uint32_t kChildren = 4;
#else
    constexpr uint32_t kChildren = 2;
#endif

    uint8_t* mem = static_cast<uint8_t*>(
        bench::kmap_anon(ring, kBytes, abi::kProtRead | abi::kProtWrite));
    if (!mem) {
        printf("[bench_vm] cow_fork kMap failed\n");
        return false;
    }
    for (uint32_t p = 0; p < kPages; ++p) {
        mem[static_cast<size_t>(p) * kPageSize] = static_cast<uint8_t>(0xA5u ^ (p & 0xFFu));
    }

    bench::PerfSnap p0, p1;
    bench::read_perf(p0);
    const uint64_t t0 = bench::now_us();

    pid_t pids[4]{};
    for (uint32_t c = 0; c < kChildren; ++c) {
        const pid_t pid = fork();
        if (pid < 0) {
            for (uint32_t j = 0; j < c; ++j) {
                int st = 0;
                waitpid(pids[j], &st, 0);
            }
            bench::kunmap_anon(ring, mem, kBytes);
            return false;
        }
        if (pid == 0) {
            const uint8_t tag = static_cast<uint8_t>(0x30u + c);
            for (uint32_t p = 0; p < kPages; ++p) {
                volatile uint8_t* pg = mem + static_cast<size_t>(p) * kPageSize;
                if (*pg != static_cast<uint8_t>(0xA5u ^ (p & 0xFFu))) _exit(2);
                *pg = static_cast<uint8_t>(tag ^ (p & 0xFFu));
            }
            for (uint32_t p = 0; p < kPages; ++p) {
                if (mem[static_cast<size_t>(p) * kPageSize] != static_cast<uint8_t>(tag ^ (p & 0xFFu))) {
                    _exit(3);
                }
            }
            _exit(0);
        }
        pids[c] = pid;
    }

    uint32_t ok_cnt = 0;
    for (uint32_t c = 0; c < kChildren; ++c) {
        int st = -1;
        const pid_t w = waitpid(pids[c], &st, 0);
        if (w == pids[c] && st == 0) ++ok_cnt;
    }
    const uint64_t dt_us = bench::now_us() - t0;
    bench::read_perf(p1);

    // Verify parent pages remained completely isolated from child CoW writes.
    bool parent_ok = true;
    for (uint32_t p = 0; p < kPages; ++p) {
        if (mem[static_cast<size_t>(p) * kPageSize] != static_cast<uint8_t>(0xA5u ^ (p & 0xFFu))) {
            parent_ok = false;
            break;
        }
    }
    const bool unmap_ok = bench::kunmap_anon(ring, mem, kBytes);

    const bench::PerfSnap pd = bench::diff_perf(p0, p1);
    const uint64_t total_pages = static_cast<uint64_t>(kPages) * kChildren;
    printf("[bench_vm] cow_fork: children=%u pages=%llu us=%llu ns/pg=%llu pg/s=%llu cow=%llu lspin=%llu\n",
           kChildren,
           static_cast<unsigned long long>(total_pages),
           static_cast<unsigned long long>(dt_us),
           static_cast<unsigned long long>(bench::ns_per_op(dt_us, total_pages)),
           static_cast<unsigned long long>(bench::rate_per_sec(total_pages, dt_us)),
           static_cast<unsigned long long>(pd.cow),
           static_cast<unsigned long long>(pd.lspin));
    return ok_cnt == kChildren && parent_ok && unmap_ok;
}

bool bench_pmm_leak() {
    abi::IoRing ring;
    usr::ring_init(ring);

    constexpr uint32_t kWarmup = 5;
    constexpr uint32_t kCycles = 50;
    constexpr uint32_t kPages = 16; // 64 KiB per cycle
    constexpr size_t kBytes = static_cast<size_t>(kPages) * kPageSize;

    auto run_cycle = [&]() -> bool {
        uint8_t* mem = static_cast<uint8_t*>(
            bench::kmap_anon(ring, kBytes, abi::kProtRead | abi::kProtWrite | abi::kMapLazy));
        if (!mem) return false;
        for (uint32_t p = 0; p < kPages; ++p) {
            mem[static_cast<size_t>(p) * kPageSize] = static_cast<uint8_t>(p);
        }
        const pid_t pid = fork();
        if (pid < 0) {
            bench::kunmap_anon(ring, mem, kBytes);
            return false;
        }
        if (pid == 0) {
            mem[0] = 0xEEu;
            _exit(0);
        }
        int st = -1;
        const pid_t w = waitpid(pid, &st, 0);
        const bool um = bench::kunmap_anon(ring, mem, kBytes);
        return w == pid && st == 0 && um;
    };

    for (uint32_t i = 0; i < kWarmup; ++i) {
        if (!run_cycle()) return false;
    }

    bench::MemSnap m0, m1;
    if (!bench::read_meminfo(m0)) {
        printf("[bench_vm] read /proc/meminfo failed\n");
        return false;
    }
    for (uint32_t i = 0; i < kCycles; ++i) {
        if (!run_cycle()) {
            printf("[bench_vm] pmm_leak cycle %u failed\n", i);
            return false;
        }
    }
    if (!bench::read_meminfo(m1)) return false;

    const int64_t delta = static_cast<int64_t>(m1.free_pages) - static_cast<int64_t>(m0.free_pages);
    const uint64_t leaked = (m0.free_pages > m1.free_pages) ? (m0.free_pages - m1.free_pages) : 0;
    printf("[bench_vm] pmm_leak: cycles=%u free_before=%llu free_after=%llu delta=%lld leaked=%llu\n",
           kCycles,
           static_cast<unsigned long long>(m0.free_pages),
           static_cast<unsigned long long>(m1.free_pages),
           static_cast<long long>(delta),
           static_cast<unsigned long long>(leaked));
    return leaked <= 4;
}

} // namespace

extern "C" int main(void) {
    printf("[bench_vm] start cpus=%u\n", bench::cpu_count());
    const bool ok1 = bench_demand_zero();
    const bool ok2 = bench_cow_fork();
    const bool ok3 = bench_pmm_leak();
    const bool pass = ok1 && ok2 && ok3;
    printf("[bench_vm] %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
