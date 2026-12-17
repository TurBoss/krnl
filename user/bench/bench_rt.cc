// Real-time periodic wake jitter benchmark using kSleepAbs and RISC-V rdtime
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bench/bench_util.h"
#include "libc/pthread.h"
#include "libc/stdlib.h"

namespace {

constexpr uint32_t kMaxIters = 8192;
constexpr uint32_t kWarmupIters = 200;

static int64_t g_late[kMaxIters];
static int64_t g_sorted[kMaxIters];
static volatile uint8_t g_prefault[64u * 1024u];

static inline uint64_t rdtime() {
    uint64_t t;
    asm volatile("rdtime %0" : "=r"(t));
    return t;
}

void sort_i64(int64_t* a, int32_t n) {
    if (n < 2) return;
    if (n <= 16) {
        for (int32_t i = 1; i < n; ++i) {
            const int64_t v = a[i];
            int32_t j = i;
            while (j > 0 && a[j - 1] > v) {
                a[j] = a[j - 1];
                --j;
            }
            a[j] = v;
        }
        return;
    }
    const int64_t pivot = a[n / 2];
    int32_t i = 0;
    int32_t j = n - 1;
    while (i <= j) {
        while (a[i] < pivot) ++i;
        while (a[j] > pivot) --j;
        if (i <= j) {
            const int64_t tmp = a[i];
            a[i] = a[j];
            a[j] = tmp;
            ++i;
            --j;
        }
    }
    sort_i64(a, j + 1);
    sort_i64(a + i, n - i);
}

int32_t ring_op(abi::OpCode op, uint32_t flags, uint64_t aux) {
    abi::IoRing ring;
    usr::ring_init(ring);
    return usr::ring_call(ring, usr::make_sqe(op, 0, 0, 0, flags, aux));
}
int32_t set_cpu(uint32_t cpu) { return ring_op(abi::OpCode::kSetAffinity, 1u << cpu, 1); }
int32_t set_rt(uint32_t priority) { return ring_op(abi::OpCode::kSetSched, priority, 2); }

struct Spin {
    uint64_t ticks, first, last;
    int32_t error;
};

void* spin(void* arg) {
    auto& s = *static_cast<Spin*>(arg);
    s.error = set_rt(5); // before the move: the other one keeps CPU 1 busy
    if (s.error == 0) s.error = set_cpu(1);
    s.first = rdtime();
    while ((s.last = rdtime()) - s.first < s.ticks) {}
    return nullptr;
}

void* wait_for_byte(void* arg) {
    char c = 0;
    if (set_cpu(1) == 0) (void)read(*static_cast<int*>(arg), &c, 1);
    return nullptr;
}

// Two equal real-time tasks share CPU 1 while CPU 0 wakes others there: the first has to finish before the second runs.
bool check_fifo(uint64_t freq_hz) {
    constexpr uint32_t kWakes = 8;
    pthread_t waiters[kWakes], threads[2];
    int pipes[kWakes][2];
    Spin spins[2]{{freq_hz / 5u, 0, 0, 0}, {freq_hz / 5u, 0, 0, 0}};
    if (set_cpu(0) != 0) return false;
    for (uint32_t i = 0; i < kWakes; ++i)
        if (pipe(pipes[i]) != 0 || pthread_create(&waiters[i], nullptr, wait_for_byte, &pipes[i][0]) != 0) return false;
    usleep(50000);
    for (uint32_t i = 0; i < 2; ++i)
        if (pthread_create(&threads[i], nullptr, spin, &spins[i]) != 0) return false;
    for (auto& p : pipes) {
        usleep(20000);
        (void)write(p[1], "x", 1);
    }
    for (pthread_t t : threads) pthread_join(t, nullptr);
    for (pthread_t t : waiters) pthread_join(t, nullptr);
    for (auto& p : pipes) close(p[0]), close(p[1]);
    const bool ok = spins[0].error == 0 && spins[1].error == 0 &&
                    (spins[0].last <= spins[1].first || spins[1].last <= spins[0].first);
    printf("[bench_rt] fifo: first %llu..%llu second %llu..%llu %s\n",
           static_cast<unsigned long long>(spins[0].first), static_cast<unsigned long long>(spins[0].last),
           static_cast<unsigned long long>(spins[1].first), static_cast<unsigned long long>(spins[1].last), ok ? "OK" : "FAIL");
    return ok;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    uint32_t hz = 1000;
    uint32_t iters = 4000;
    if (argc >= 2) {
        const int v = atoi(argv[1]);
        if (v > 0) hz = static_cast<uint32_t>(v);
    }
    if (argc >= 3) {
        const int v = atoi(argv[2]);
        if (v > 0) iters = static_cast<uint32_t>(v);
    }
    if (iters > kMaxIters) iters = kMaxIters;
    if (iters == 0) iters = 1;

    char timebuf[256]{};
    uint64_t freq_hz = 0;
    uint64_t now_ticks = 0;
    const ssize_t tn = readfile(AT_FDCWD, "/dev/time", timebuf, sizeof(timebuf) - 1, 0);
    if (tn > 0) {
        timebuf[tn] = '\0';
        (void)bench::parse_kv_u64(timebuf, "freq_hz", freq_hz);
        (void)bench::parse_kv_u64(timebuf, "now", now_ticks);
    }
    if (freq_hz == 0) {
        printf("[bench_rt] FAIL (no /dev/time freq_hz)\n");
        return 1;
    }
    if (now_ticks == 0) {
        printf("[bench_rt] FAIL (no /dev/time now)\n");
        return 1;
    }

    const uint32_t ncpus = bench::cpu_count();
    if (ncpus > 1 && !check_fifo(freq_hz)) {
        printf("[bench_rt] FAIL (equal priorities take the CPU from each other)\n");
        return 1;
    }
    const uint32_t target_cpu = (ncpus > 1) ? 1u : 0u;
    uint64_t period_ticks = freq_hz / hz;
    if (period_ticks < 1) period_ticks = 1;

    abi::IoRing ring;
    usr::ring_init(ring);

    const uint32_t aff_mask = 1u << target_cpu;
    const int32_t aff_rc = usr::ring_call(
        ring, usr::make_sqe(abi::OpCode::kSetAffinity, 0, 0, 0, aff_mask, 4001));
    if (aff_rc != 0) {
        printf("[bench_rt] FAIL (set affinity cpu=%u rc=%d)\n", target_cpu, aff_rc);
        return 1;
    }

    // Touch static data so all pages are resident before the measured loop.
    for (size_t i = 0; i < sizeof(g_prefault); ++i) {
        g_prefault[i] = static_cast<uint8_t>(i);
    }

    // Warm up code, stack, and the sleep path before enabling RT scheduling.
    abi::Sqe sleep_sqe = usr::make_sqe(abi::OpCode::kSleepAbs, 0, 0, 0, 0, 0);
    const uint64_t warm_start = rdtime();
    for (uint32_t i = 0; i < kWarmupIters; ++i) {
        sleep_sqe.aux[0] = warm_start + (static_cast<uint64_t>(i) + 1ULL) * period_ticks;
        int32_t rc = abi::kErrAgain;
        while (rc == abi::kErrAgain) {
            rc = usr::ring_call(ring, sleep_sqe);
        }
        if (rc != 0) {
            printf("[bench_rt] FAIL (warmup sleep rc=%d at %u)\n", rc, i);
            return 1;
        }
    }

    const int32_t sched_rc = usr::ring_call(
        ring, usr::make_sqe(abi::OpCode::kSetSched, 0, 0, 0, 8u, 4002));
    if (sched_rc != 0) {
        if (sched_rc == abi::kErrInval || sched_rc == abi::kErrNotImpl) {
            printf("[bench_rt] FAIL (set RT sched: rc=%d not implemented/invalid)\n", sched_rc);
        } else {
            printf("[bench_rt] FAIL (set RT sched rc=%d)\n", sched_rc);
        }
        return 1;
    }

    const uint64_t start = rdtime();
    uint32_t completed = 0;
    for (uint32_t i = 0; i < iters; ++i) {
        const uint64_t target = start + (static_cast<uint64_t>(i) + 1ULL) * period_ticks;
        sleep_sqe.aux[0] = target;
        int32_t rc = abi::kErrAgain;
        while (rc == abi::kErrAgain) {
            rc = usr::ring_call(ring, sleep_sqe);
        }
        if (rc != 0) {
            printf("[bench_rt] FAIL (sleep rc=%d at %u completed=%u/%u)\n",
                   rc, i, completed, iters);
            return 1;
        }
        const uint64_t now = rdtime();
        g_late[i] = static_cast<int64_t>(now - target);
        ++completed;
    }

    if (completed == 0 || completed != iters) {
        printf("[bench_rt] FAIL (completed=%u/%u)\n", completed, iters);
        return 1;
    }

    for (uint32_t i = 0; i < completed; ++i) {
        g_sorted[i] = g_late[i];
    }
    sort_i64(g_sorted, static_cast<int32_t>(completed));

    int64_t min_ticks = g_sorted[0];
    int64_t max_ticks = g_sorted[completed - 1];
    int64_t sum_ticks = 0;
    uint32_t early = 0;
    uint32_t over_1ms = 0;
    const int64_t one_ms_ticks = static_cast<int64_t>((freq_hz / 1000u) > 0 ? (freq_hz / 1000u) : 1u);
    for (uint32_t i = 0; i < completed; ++i) {
        const int64_t v = g_late[i];
        sum_ticks += v;
        if (v < 0) ++early;
        if (v > one_ms_ticks) ++over_1ms;
    }
    const int64_t avg_ticks = sum_ticks / static_cast<int64_t>(completed);
    const int64_t p50 = g_sorted[(completed * 50u) / 100u];
    const int64_t p99 = g_sorted[(completed * 99u) / 100u];
    (void)over_1ms;

    printf("[bench_rt] hz=%u freq_hz=%llu period_ticks=%llu iters=%u "
           "min_ticks=%lld avg_ticks=%lld p50=%lld p99=%lld max_ticks=%lld early=%u\n",
           hz,
           static_cast<unsigned long long>(freq_hz),
           static_cast<unsigned long long>(period_ticks),
           iters,
           static_cast<long long>(min_ticks),
           static_cast<long long>(avg_ticks),
           static_cast<long long>(p50),
           static_cast<long long>(p99),
           static_cast<long long>(max_ticks),
           early);
    printf("[bench_rt] PASS\n");
    return 0;
}
