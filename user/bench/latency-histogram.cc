// LinuxCNC-style periodic latency histogram with a 2D latency-over-time plot
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/input.h"
#include "bench/bench_util.h"
#include "libc/fcntl.h"
#include "libc/poll.h"
#include "libc/pthread.h"
#include "libc/signal.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

constexpr uint32_t kMaxBins = 1000;
constexpr uint32_t kMaxWidth = 200;
constexpr uint32_t kMaxHeight = 40;
constexpr uint32_t kMaxHistory = 1024;
constexpr int64_t kI64Max = 0x7fffffffffffffffLL;
constexpr int64_t kI64Min = -kI64Max - 1;

enum class Mode { kLive, kNox, kOnce, kGui };

struct Options {
    int64_t base_ns = 25000;
    int64_t servo_ns = 1000000;
    int64_t bbin_ns = 250; // one tick of the VF2 4 MHz counter
    int64_t sbin_ns = 250;
    uint32_t bbins = 200;
    uint32_t sbins = 200;
    bool logscale = true;
    bool show = false;
    bool nobase = false;
    bool noservo = false;
    bool verbose = false;
    bool no_rt = false;
    Mode mode = Mode::kLive;
    uint32_t seconds = 0;
    uint32_t time_ms = 1000;
    uint32_t width = 68;
    uint32_t height = 10;
    int32_t cpu = -1;
    int32_t base_cpu = -1;
    int32_t servo_cpu = -1;
    uint32_t prio = 8;
    const char* text = "";
    const char* fb_out = nullptr;
};

Options g_opt;
uint32_t g_freq_hz = 0;
volatile int g_stop = 0;
volatile sig_atomic_t g_sig_stop = 0;

inline uint64_t rdtime() {
    uint64_t t;
    asm volatile("rdtime %0" : "=r"(t));
    return t;
}

void on_signal(int) {
    g_sig_stop = 1;
}

struct Out {
    char* buf = nullptr;
    size_t cap = 0;
    size_t len = 0;

    Out(char* b, size_t c) : buf(b), cap(c) {}
    void ch(char c) {
        if (len < cap) buf[len++] = c;
    }
    void s(const char* p) {
        if (!p) return;
        while (*p != '\0') ch(*p++);
    }
    void u(uint64_t v) {
        char tmp[24];
        size_t n = 0;
        do {
            tmp[n++] = static_cast<char>('0' + v % 10u);
            v /= 10u;
        } while (v != 0);
        while (n != 0) ch(tmp[--n]);
    }
    void i(int64_t v) {
        if (v < 0) {
            ch('-');
            u(static_cast<uint64_t>(-(v + 1)) + 1ULL);
        } else {
            u(static_cast<uint64_t>(v));
        }
    }
    void spaces(size_t n) {
        while (n-- != 0) ch(' ');
    }
    // Microseconds with fixed decimals (0..3), rounded.
    void fixed_us(int64_t ns, uint32_t decimals) {
        const bool neg = ns < 0;
        const uint64_t mag = neg ? static_cast<uint64_t>(-(ns + 1)) + 1ULL : static_cast<uint64_t>(ns);
        static constexpr uint64_t kPow10[4] = {1u, 10u, 100u, 1000u};
        const uint32_t d = decimals > 3u ? 3u : decimals;
        const uint64_t scale = kPow10[d];
        const uint64_t whole = mag / 1000ULL;
        const uint64_t rem = mag % 1000ULL;
        const uint64_t units = whole * scale + (rem * scale + 500ULL) / 1000ULL;
        const uint64_t ip = units / scale;
        const uint64_t fp = units % scale;
        if (neg && units != 0) ch('-');
        u(ip);
        if (d != 0u) {
            ch('.');
            uint64_t div = scale / 10u;
            while (div > 1u) {
                ch(static_cast<char>('0' + (fp / div) % 10u));
                div /= 10u;
            }
            ch(static_cast<char>('0' + fp % 10u));
        }
    }
};

void flush_out(const Out& o) {
    const char* p = o.buf;
    size_t n = o.len;
    while (n != 0) {
        const ssize_t w = write(1, p, n);
        if (w <= 0) return;
        p += w;
        n -= static_cast<size_t>(w);
    }
}

void print_str(const char* s) {
    size_t n = strlen(s);
    while (n != 0) {
        const ssize_t w = write(1, s, n);
        if (w <= 0) return;
        s += w;
        n -= static_cast<size_t>(w);
    }
}

void print_error(const char* a, const char* b = nullptr, int64_t v = 0, bool has_v = false) {
    char buf[256];
    Out o(buf, sizeof(buf));
    o.s("latency-histogram: ");
    o.s(a);
    if (b) o.s(b);
    if (has_v) o.i(v);
    o.s("\n");
    flush_out(o);
}

void usage() {
    print_str(
        "usage: latency-histogram [options]\n"
        "\n"
        "LinuxCNC-style latency test with a 2D latency history plot and histogram.\n"
        "\n"
        "Options:\n"
        "  -?, --help       show this help\n"
        "  --base NS        base thread period in ns (default 25000, min 5000)\n"
        "  --servo NS       servo thread period in ns (default 1000000, min 25000)\n"
        "  --bbinsize NS    base histogram bin in ns (default 250, multiple of 10)\n"
        "  --sbinsize NS    servo histogram bin in ns (default 250, multiple of 10)\n"
        "  --bbins N        base histogram bins per side (default 200, max 1000)\n"
        "  --sbins N        servo histogram bins per side (default 200, max 1000)\n"
        "  --logscale 0|1   histogram y axis log scale (default 1)\n"
        "  --text NOTE      note shown in the header\n"
        "  --show           always show overflow tail counts\n"
        "  --nobase         servo thread only\n"
        "  --noservo        base thread only\n"
        "  --nox            no live plot; print one summary line per interval\n"
        "  --once           run and print a single static report with both plots\n"
        "  --gui            draw the live 2D dashboard on the framebuffer (q/ESC quits)\n"
        "  --fb-out FILE    with --gui: save the final screen as a PPM image\n"
        "  --seconds N      stop after N seconds (default: until Ctrl-C)\n"
        "  --time MS        history interval and refresh period in ms (default 1000)\n"
        "  --width COLS     plot width in columns (default 68, max 200)\n"
        "  --height ROWS    history plot height in rows (default 10, max 40)\n"
        "  --cpu N          CPU for both test threads (default: 1 if online)\n"
        "  --base-cpu N     override CPU of the base test thread\n"
        "  --servo-cpu N    override CPU of the servo test thread\n"
        "  --prio N         FIFO RT priority 1..8 (default 8)\n"
        "  --no-rt          do not request realtime scheduling (for diagnostics)\n"
        "\n"
        "Notes:\n"
        "  Stop LinuxCNC/CNC before measuring. The kernel must allow RT scheduling.\n"
        "  The plot shows the maximum latency in each interval; the histogram shows\n"
        "  the full distribution. Latencies beyond the histogram are in +tail/-tail.\n");
}

bool parse_u64(const char* s, uint64_t& out) {
    if (!s || *s == '\0') return false;
    uint64_t v = 0;
    while (*s != '\0') {
        if (*s < '0' || *s > '9') return false;
        const uint64_t d = static_cast<uint64_t>(*s - '0');
        if (v > (0xffffffffffffffffULL - d) / 10ULL) return false;
        v = v * 10ULL + d;
        ++s;
    }
    out = v;
    return true;
}

struct HistoryEntry {
    uint64_t seq;
    uint64_t bucket;
    int64_t max_ns;
    int64_t min_ns;
    uint64_t samples;
};

struct ThreadState {
    const char* name;
    bool enabled;
    int64_t period_ns;
    int64_t binsize_ns;
    uint32_t maxbins;
    uint32_t cpu;
    uint32_t prio;
    int32_t status; // 0 starting, 1 ready, -1 failed (atomic)
    int32_t error_code;
    uint64_t samples;
    int64_t sum_ns;
    uint64_t sum_sq_q2;
    int64_t min_ns;
    int64_t max_ns;
    uint64_t ptail;
    uint64_t ntail;
    uint64_t pbins[kMaxBins + 1];
    uint64_t nbins[kMaxBins + 1];
    uint64_t hist_head;
    HistoryEntry hist[kMaxHistory];
};

ThreadState g_threads[2];

int32_t set_affinity(abi::IoRing& ring, uint32_t cpu) {
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kSetAffinity, 0, 0, 0, 1u << cpu, 0);
    return usr::ring_call(ring, sq);
}

int32_t set_rt(abi::IoRing& ring, uint32_t prio) {
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kSetSched, 0, 0, 0, prio, 0);
    return usr::ring_call(ring, sq);
}

int32_t sleep_abs(abi::IoRing& ring, uint64_t deadline) {
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kSleepAbs, 0, 0, 0, 0, 0);
    sq.aux[0] = deadline;
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) r = usr::ring_call(ring, sq);
    return r;
}

int64_t ticks_to_ns(int64_t ticks) {
    if (ticks == 0) return 0;
    const bool neg = ticks < 0;
    const uint64_t mag = neg ? static_cast<uint64_t>(-(ticks + 1)) + 1ULL : static_cast<uint64_t>(ticks);
    uint32_t rem = 0;
    const uint64_t sec = abi::divmod_u64_u32(mag, g_freq_hz, &rem);
    const uint64_t nsec = abi::divmod_u64_u32(static_cast<uint64_t>(rem) * 1000000000ULL, g_freq_hz, nullptr);
    const uint64_t ns = sec * 1000000000ULL + nsec;
    return neg ? -static_cast<int64_t>(ns) : static_cast<int64_t>(ns);
}

inline int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}

void publish_bucket(ThreadState& st, uint64_t bucket, int64_t cur_min, int64_t cur_max, uint64_t cur_samples) {
    HistoryEntry& e = st.hist[bucket % kMaxHistory];
    e.bucket = bucket;
    e.min_ns = cur_samples ? cur_min : 0;
    e.max_ns = cur_samples ? cur_max : 0;
    e.samples = cur_samples;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&e.seq, bucket + 1ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&st.hist_head, bucket + 1ULL, __ATOMIC_RELEASE);
}

void record_sample(ThreadState& st, int64_t lat_ns) {
    __atomic_fetch_add(&st.samples, 1ULL, __ATOMIC_RELAXED);
    __atomic_fetch_add(&st.sum_ns, lat_ns, __ATOMIC_RELAXED);
    const uint64_t abs_ns = lat_ns < 0 ? static_cast<uint64_t>(-(lat_ns + 1)) + 1ULL : static_cast<uint64_t>(lat_ns);
    const uint64_t q = abs_ns / 100ULL; // tenths of a microsecond
    __atomic_fetch_add(&st.sum_sq_q2, q * q, __ATOMIC_RELAXED);

    int64_t v = __atomic_load_n(&st.min_ns, __ATOMIC_RELAXED);
    while (lat_ns < v) {
        if (__atomic_compare_exchange_n(&st.min_ns, &v, lat_ns, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) break;
    }
    v = __atomic_load_n(&st.max_ns, __ATOMIC_RELAXED);
    while (lat_ns > v) {
        if (__atomic_compare_exchange_n(&st.max_ns, &v, lat_ns, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) break;
    }

    const int64_t bin = floor_div(lat_ns, st.binsize_ns);
    if (bin >= 0) {
        if (static_cast<uint64_t>(bin) > st.maxbins) {
            __atomic_fetch_add(&st.ptail, 1ULL, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&st.pbins[bin], 1ULL, __ATOMIC_RELAXED);
        }
    } else {
        const int64_t mag = -bin;
        if (static_cast<uint64_t>(mag) > st.maxbins) {
            __atomic_fetch_add(&st.ntail, 1ULL, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_add(&st.nbins[mag], 1ULL, __ATOMIC_RELAXED);
        }
    }
}

void init_thread(ThreadState& st, const char* name, bool enabled, int64_t period_ns,
                 int64_t binsize_ns, uint32_t maxbins, uint32_t cpu, uint32_t prio) {
    __builtin_memset(&st, 0, sizeof(st));
    st.name = name;
    st.enabled = enabled;
    st.period_ns = period_ns;
    st.binsize_ns = binsize_ns;
    st.maxbins = maxbins;
    st.cpu = cpu;
    st.prio = prio;
    st.status = 0;
    st.error_code = 0;
    st.min_ns = kI64Max;
    st.max_ns = kI64Min;
}

void* worker_main(void* arg) {
    ThreadState& st = *static_cast<ThreadState*>(arg);
    abi::IoRing ring;
    usr::ring_init(ring);

    int32_t rc = set_affinity(ring, st.cpu);
    if (rc != 0) {
        __atomic_store_n(&st.error_code, rc, __ATOMIC_RELEASE);
        __atomic_store_n(&st.status, -1, __ATOMIC_RELEASE);
        return nullptr;
    }

    const uint64_t period_scaled = static_cast<uint64_t>(st.period_ns) * static_cast<uint64_t>(g_freq_hz);
    const uint64_t add_whole = period_scaled / 1000000000ULL;
    const uint64_t add_rem = period_scaled % 1000000000ULL;
    uint64_t frac = 0;
    auto advance = [&](uint64_t& t) {
        t += add_whole;
        frac += add_rem;
        if (frac >= 1000000000ULL) {
            frac -= 1000000000ULL;
            ++t;
        }
    };

    // Warm up code, stack and the absolute sleep path while still non-RT.
    uint64_t target = rdtime();
    for (uint32_t i = 0; i < 32u; ++i) {
        advance(target);
        (void)sleep_abs(ring, target);
        if (g_sig_stop) break;
    }

    if (!g_opt.no_rt) {
        rc = set_rt(ring, st.prio);
        if (rc != 0) {
            __atomic_store_n(&st.error_code, rc, __ATOMIC_RELEASE);
            __atomic_store_n(&st.status, -1, __ATOMIC_RELEASE);
            return nullptr;
        }
    }

    const uint64_t start = rdtime();
    uint64_t deadline = start;
    frac = 0;
    advance(deadline);
    uint64_t history_ticks = (static_cast<uint64_t>(g_opt.time_ms) * g_freq_hz) / 1000ULL;
    if (history_ticks == 0) history_ticks = 1;
    uint64_t bucket_end = start + history_ticks;
    uint64_t bucket = 0;
    int64_t cur_min = kI64Max;
    int64_t cur_max = kI64Min;
    uint64_t cur_samples = 0;

    __atomic_store_n(&st.status, 1, __ATOMIC_RELEASE);

    abi::Sqe sleep_sqe = usr::make_sqe(abi::OpCode::kSleepAbs, 0, 0, 0, 0, 0);
    bool have_prev = false;
    uint64_t prev_wake = 0;
    while (!__atomic_load_n(&g_stop, __ATOMIC_RELAXED) && !g_sig_stop) {
        sleep_sqe.aux[0] = deadline;
        int32_t sr = abi::kErrAgain;
        while (sr == abi::kErrAgain) sr = usr::ring_call(ring, sleep_sqe);
        if (sr != 0) {
            if (sr == abi::kErrIntr && (g_sig_stop || __atomic_load_n(&g_stop, __ATOMIC_RELAXED))) break;
            __atomic_store_n(&st.error_code, sr, __ATOMIC_RELEASE);
            break;
        }
        const uint64_t now = rdtime();
        if (!have_prev) {
            // First wake is the baseline for the signed period-latency measurement.
            have_prev = true;
            prev_wake = now;
            advance(deadline);
            continue;
        }
        const int64_t lat_ns = ticks_to_ns(static_cast<int64_t>(now - prev_wake)) - st.period_ns;
        prev_wake = now;

        while (deadline >= bucket_end) {
            publish_bucket(st, bucket, cur_min, cur_max, cur_samples);
            ++bucket;
            bucket_end += history_ticks;
            cur_min = kI64Max;
            cur_max = kI64Min;
            cur_samples = 0;
        }

        record_sample(st, lat_ns);
        if (cur_samples == 0 || lat_ns < cur_min) cur_min = lat_ns;
        if (cur_samples == 0 || lat_ns > cur_max) cur_max = lat_ns;
        ++cur_samples;
        advance(deadline);
    }

    if (cur_samples != 0) publish_bucket(st, bucket, cur_min, cur_max, cur_samples);
    return nullptr;
}

struct Stats {
    uint64_t samples = 0;
    int64_t sum_ns = 0;
    uint64_t sum_sq_q2 = 0;
    int64_t min_ns = 0;
    int64_t max_ns = 0;
    uint64_t ptail = 0;
    uint64_t ntail = 0;

    void load(const ThreadState& st) {
        samples = __atomic_load_n(&st.samples, __ATOMIC_RELAXED);
        sum_ns = __atomic_load_n(&st.sum_ns, __ATOMIC_RELAXED);
        sum_sq_q2 = __atomic_load_n(&st.sum_sq_q2, __ATOMIC_RELAXED);
        ptail = __atomic_load_n(&st.ptail, __ATOMIC_RELAXED);
        ntail = __atomic_load_n(&st.ntail, __ATOMIC_RELAXED);
        if (samples != 0) {
            min_ns = __atomic_load_n(&st.min_ns, __ATOMIC_RELAXED);
            max_ns = __atomic_load_n(&st.max_ns, __ATOMIC_RELAXED);
        } else {
            min_ns = max_ns = 0;
        }
    }

    int64_t avg_ns() const {
        return samples ? sum_ns / static_cast<int64_t>(samples) : 0;
    }
};

uint64_t isqrt_u64(uint64_t n) {
    if (n == 0) return 0;
    uint64_t x = n;
    uint64_t y = (x + 1ULL) / 2ULL;
    while (y < x) {
        x = y;
        y = (x + n / x) / 2ULL;
    }
    return x;
}

int64_t sdev_ns(const Stats& s) {
    if (s.samples < 2) return 0;
    const uint64_t n = s.samples;
    const int64_t signed_sum_q = s.sum_ns / 100LL; // signed sum in 0.1 us units
    const uint64_t sum_q = signed_sum_q < 0
                               ? static_cast<uint64_t>(-(signed_sum_q + 1)) + 1ULL
                               : static_cast<uint64_t>(signed_sum_q);
    const uint64_t avg_q = sum_q / n;
    const uint64_t avg_term = avg_q * sum_q;
    const uint64_t num = s.sum_sq_q2 > avg_term ? s.sum_sq_q2 - avg_term : 0;
    const uint64_t var_q2 = num / (n - 1ULL);
    const uint64_t scaled = var_q2 > 0xffffffffffffffffULL / 100ULL ? 0xffffffffffffffffULL : var_q2 * 100ULL;
    const uint64_t root = isqrt_u64(scaled); // hundredths of a microsecond
    return static_cast<int64_t>(root * 10ULL);
}

void append_label(Out& o, int64_t ns, uint32_t decimals, int32_t width) {
    char tmp[48];
    Out t(tmp, sizeof(tmp));
    t.fixed_us(ns, decimals);
    t.s("us");
    const int32_t pad = width - static_cast<int32_t>(t.len);
    if (pad > 0) o.spaces(static_cast<size_t>(pad));
    for (size_t i = 0; i < t.len; ++i) o.ch(tmp[i]);
}

void append_count_label(Out& o, uint64_t v, int32_t width) {
    char tmp[32];
    Out t(tmp, sizeof(tmp));
    t.u(v);
    const int32_t pad = width - static_cast<int32_t>(t.len);
    if (pad > 0) o.spaces(static_cast<size_t>(pad));
    for (size_t i = 0; i < t.len; ++i) o.ch(tmp[i]);
}

void append_fixed_field(Out& o, int64_t ns, uint32_t decimals, int32_t width) {
    char tmp[48];
    Out t(tmp, sizeof(tmp));
    t.fixed_us(ns, decimals);
    const int32_t pad = width - static_cast<int32_t>(t.len);
    if (pad > 0) o.spaces(static_cast<size_t>(pad));
    for (size_t i = 0; i < t.len; ++i) o.ch(tmp[i]);
}

void append_xlabels(Out& o, const char* left, const char* right, uint32_t width) {
    char line[kMaxWidth];
    for (uint32_t i = 0; i < width; ++i) line[i] = ' ';
    const size_t ll = strlen(left);
    for (size_t i = 0; i < ll && i < width; ++i) line[i] = left[i];
    const size_t rl = strlen(right);
    if (rl <= width) {
        const size_t start = width - rl;
        if (start >= ll + 1u) {
            for (size_t i = 0; i < rl; ++i) line[start + i] = right[i];
        }
    }
    for (uint32_t i = 0; i < width; ++i) o.ch(line[i]);
}

void append_xlabels3(Out& o, const char* left, const char* mid, const char* right, uint32_t width) {
    char line[kMaxWidth];
    for (uint32_t i = 0; i < width; ++i) line[i] = ' ';
    const size_t ll = strlen(left);
    for (size_t i = 0; i < ll && i < width; ++i) line[i] = left[i];
    const size_t rl = strlen(right);
    size_t right_start = width;
    if (rl <= width) {
        right_start = width - rl;
        if (right_start >= ll + 1u) {
            for (size_t i = 0; i < rl; ++i) line[right_start + i] = right[i];
        } else {
            right_start = width;
        }
    }
    const size_t ml = strlen(mid);
    if (ml <= width) {
        size_t start = (width > ml ? (width - ml) / 2u : 0u);
        if (start < ll) start = ll;
        if (start + ml + 1u > right_start) start = right_start > ml ? right_start - ml : 0u;
        if (start + ml <= width && start >= ll) {
            for (size_t i = 0; i < ml; ++i) line[start + i] = mid[i];
        }
    }
    for (uint32_t i = 0; i < width; ++i) o.ch(line[i]);
}

uint32_t ilog2_u64(uint64_t v) {
    uint32_t r = 0;
    while (v > 1ULL) {
        v >>= 1;
        ++r;
    }
    return r;
}

void render_history(Out& o, const ThreadState& st, const Stats& stats) {
    const uint32_t W = g_opt.width;
    const uint32_t H = g_opt.height;
    int64_t mins[kMaxWidth];
    int64_t maxs[kMaxWidth];
    bool have[kMaxWidth];
    const uint64_t head = __atomic_load_n(&st.hist_head, __ATOMIC_ACQUIRE);
    const int64_t start = static_cast<int64_t>(head) - static_cast<int64_t>(W);
    int64_t ymax = 0;
    for (uint32_t c = 0; c < W; ++c) {
        mins[c] = maxs[c] = 0;
        have[c] = false;
        const int64_t b = start + static_cast<int64_t>(c);
        if (b < 0) continue;
        const HistoryEntry& e = st.hist[static_cast<uint64_t>(b) % kMaxHistory];
        if (__atomic_load_n(&e.seq, __ATOMIC_ACQUIRE) != static_cast<uint64_t>(b) + 1ULL) continue;
        if (e.samples == 0) continue;
        mins[c] = e.min_ns;
        maxs[c] = e.max_ns;
        have[c] = true;
        const int64_t lo = e.min_ns < 0 ? -e.min_ns : e.min_ns;
        const int64_t hi = e.max_ns < 0 ? -e.max_ns : e.max_ns;
        if (lo > ymax) ymax = lo;
        if (hi > ymax) ymax = hi;
    }
    if (ymax <= 0) ymax = 1000;

    o.s("  history (min..max per interval; last ");
    const uint64_t window_ms = static_cast<uint64_t>(W) * g_opt.time_ms;
    if (window_ms >= 1000ULL && (window_ms % 1000ULL) == 0) {
        o.u(window_ms / 1000ULL);
        o.s("s");
    } else {
        o.u(window_ms);
        o.s("ms");
    }
    o.s("):\n");

    const auto row_of = [ymax, H](int64_t ns) -> int32_t {
        // bottom row (H-1) = -ymax, top row (0) = +ymax.
        const int64_t clamped = ns < -ymax ? -ymax : ns > ymax ? ymax : ns;
        const int64_t span = 2 * ymax;
        return static_cast<int32_t>(H - 1u - ((clamped + ymax) * (H - 1u)) / span);
    };
    for (uint32_t r = 0; r < H; ++r) {
        int64_t ylabel = 0;
        if (r == 0) ylabel = ymax;
        else if (r == H / 2u) ylabel = 0;
        else if (r == H - 1u) ylabel = -ymax;
        if (r == 0 || r == H / 2u || r == H - 1u) append_label(o, ylabel, 1, 8);
        else o.spaces(8);
        o.s(" |");
        for (uint32_t c = 0; c < W; ++c) {
            bool mark = false;
            if (have[c]) {
                int32_t r0 = row_of(mins[c]);
                int32_t r1 = row_of(maxs[c]);
                if (r0 < r1) { const int32_t t = r0; r0 = r1; r1 = t; }
                if (static_cast<int32_t>(r) >= r0 && static_cast<int32_t>(r) <= r1) mark = true;
                if (mins[c] == maxs[c] && static_cast<int32_t>(r) != r0) mark = false;
            }
            o.ch(mark ? '#' : ' ');
        }
        o.ch('\n');
    }
    o.spaces(8);
    o.ch('+');
    for (uint32_t c = 0; c < W; ++c) o.ch('-');
    o.ch('\n');
    char left[32];
    Out lb(left, sizeof(left));
    lb.ch('-');
    if (window_ms >= 1000ULL && (window_ms % 1000ULL) == 0) {
        lb.u(window_ms / 1000ULL);
        lb.s("s");
    } else {
        lb.u(window_ms);
        lb.s("ms");
    }
    left[lb.len] = '\0';
    o.spaces(8);
    o.ch(' ');
    append_xlabels(o, left, "now", W);
    o.ch('\n');
    (void)stats;
}

void render_histogram(Out& o, const ThreadState& st, const Stats& stats) {
    const uint32_t W = g_opt.width;
    const uint32_t H = g_opt.height > 8u ? 8u : (g_opt.height < 4u ? 4u : g_opt.height);
    uint64_t cols[kMaxWidth];
    for (uint32_t c = 0; c < W; ++c) cols[c] = 0;
    const uint32_t usable = W > 3u ? W - 2u : 0u;
    const uint32_t left_cols = usable / 2u;
    const uint32_t right_cols = usable - left_cols;
    const uint32_t right_start = 1u + left_cols; // zero boundary between negative and positive bins
    if (usable > 0u && st.maxbins > 0u) {
        for (uint32_t b = 0; b <= st.maxbins; ++b) {
            const uint64_t count = __atomic_load_n(&st.pbins[b], __ATOMIC_RELAXED);
            if (count == 0) continue;
            uint32_t c = right_start;
            if (right_cols > 1u) {
                c += static_cast<uint32_t>((static_cast<uint64_t>(b) * (right_cols - 1u)) / st.maxbins);
            }
            if (c >= W - 1u) c = W - 2u;
            cols[c] += count;
        }
        for (uint32_t m = 1; m <= st.maxbins; ++m) {
            const uint64_t count = __atomic_load_n(&st.nbins[m], __ATOMIC_RELAXED);
            if (count == 0) continue;
            uint32_t c = 1u;
            if (left_cols > 1u && st.maxbins > 1u) {
                c += static_cast<uint32_t>((static_cast<uint64_t>(st.maxbins - m) * (left_cols - 1u)) / (st.maxbins - 1u));
            }
            if (c >= right_start) c = right_start - 1u;
            cols[c] += count;
        }
    }
    if (W > 0u) {
        cols[0] = __atomic_load_n(&st.ntail, __ATOMIC_RELAXED);
        cols[W - 1u] = __atomic_load_n(&st.ptail, __ATOMIC_RELAXED);
    }
    uint64_t max_count = 0;
    for (uint32_t c = 0; c < W; ++c) if (cols[c] > max_count) max_count = cols[c];

    const uint64_t range_us = (static_cast<uint64_t>(st.maxbins) * static_cast<uint64_t>(st.binsize_ns)) / 1000ULL;
    o.s("  histogram (-");
    o.u(range_us);
    o.s("..+");
    o.u(range_us);
    o.s("us, bin ");
    o.fixed_us(st.binsize_ns, 3);
    o.s("us, y=");
    o.s(g_opt.logscale ? "log count" : "count");
    o.s("):\n");

    const uint32_t max_log = max_count ? ilog2_u64(max_count) + 1u : 1u;
    for (uint32_t r = 0; r < H; ++r) {
        const uint32_t level = H - r;
        if (r == 0) append_count_label(o, max_count, 8);
        else if (r == H / 2u) append_count_label(o, max_count / 2ULL, 8);
        else if (r == H - 1u) o.spaces(8), o.ch('0');
        else o.spaces(8);
        o.s(" |");
        for (uint32_t c = 0; c < W; ++c) {
            uint32_t h = 0;
            const uint64_t count = cols[c];
            if (count != 0) {
                if (g_opt.logscale) {
                    const uint32_t lc = ilog2_u64(count) + 1u;
                    h = (lc * H + max_log - 1u) / max_log;
                } else if (count >= max_count) {
                    h = H;
                } else {
                    h = static_cast<uint32_t>((count * H + max_count - 1ULL) / max_count);
                }
                if (h == 0) h = 1;
                if (h > H) h = H;
            }
            o.ch(h >= level ? '#' : ' ');
        }
        o.ch('\n');
    }
    o.spaces(8);
    o.ch('+');
    for (uint32_t c = 0; c < W; ++c) o.ch('-');
    o.ch('\n');
    char left[32], mid[16], right[32];
    Out lb(left, sizeof(left)), mb(mid, sizeof(mid)), rb(right, sizeof(right));
    lb.ch('-');
    lb.u(range_us);
    lb.s("us");
    left[lb.len] = '\0';
    mb.s("0us");
    mid[mb.len] = '\0';
    rb.ch('+');
    rb.u(range_us);
    rb.s("us");
    right[rb.len] = '\0';
    o.spaces(8);
    o.ch(' ');
    append_xlabels3(o, left, mid, right, W);
    o.ch('\n');
    (void)stats;
}

void render_thread(Out& o, ThreadState& st) {
    Stats stats;
    stats.load(st);
    o.s("  [");
    o.s(st.name);
    o.s("] period=");
    o.fixed_us(st.period_ns, 3);
    o.s("us cpu=");
    o.u(st.cpu);
    o.s(" prio=");
    o.u(st.prio);
    if (g_opt.no_rt) o.s(" (no-rt)");
    o.s(" samples=");
    o.u(stats.samples);
    o.s("\n");
    o.s("    min=");
    o.fixed_us(stats.min_ns, 3);
    o.s("us avg=");
    o.fixed_us(stats.avg_ns(), 3);
    o.s("us max=");
    o.fixed_us(stats.max_ns, 3);
    o.s("us sdev=");
    o.fixed_us(sdev_ns(stats), 3);
    o.s("us");
    if (g_opt.show || stats.ptail != 0 || stats.ntail != 0) {
        o.s(" tail +");
        o.u(stats.ptail);
        o.s(" -");
        o.u(stats.ntail);
    }
    const int32_t err = __atomic_load_n(&st.error_code, __ATOMIC_RELAXED);
    if (err != 0) {
        o.s(" error=");
        o.i(err);
    }
    o.ch('\n');
    render_history(o, st, stats);
    render_histogram(o, st, stats);
}

void render_frame(Out& o, uint64_t elapsed_ticks, bool clear_screen) {
    if (clear_screen) o.s("\x1b[H\x1b[J");
    o.s("latency-histogram  krnl  timer=");
    o.u(g_freq_hz);
    o.s("Hz tick=");
    o.fixed_us(1000000000LL / static_cast<int64_t>(g_freq_hz), 3);
    o.s("us  interval=");
    o.u(g_opt.time_ms);
    o.s("ms  elapsed=");
    o.u(elapsed_ticks / g_freq_hz);
    o.s("s\n");
    o.s("  threads:");
    for (uint32_t i = 0; i < 2u; ++i) {
        const ThreadState& st = g_threads[i];
        if (!st.enabled) continue;
        o.s(" ");
        o.s(st.name);
        o.s("=");
        o.fixed_us(st.period_ns, 3);
        o.s("us@cpu");
        o.u(st.cpu);
    }
    if (g_opt.text && g_opt.text[0] != '\0') {
        o.s("  note=");
        o.s(g_opt.text);
    }
    o.ch('\n');
    for (uint32_t i = 0; i < 2u; ++i) {
        if (!g_threads[i].enabled) continue;
        render_thread(o, g_threads[i]);
    }
}

bool wait_until_or_stop(abi::IoRing& ring, uint64_t deadline) {
    while (!g_sig_stop && !__atomic_load_n(&g_stop, __ATOMIC_RELAXED)) {
        const uint64_t now = rdtime();
        if (now >= deadline) return true;
        const uint64_t left = deadline - now;
        uint64_t slice = g_freq_hz / 20u; // at most 50 ms
        if (slice == 0) slice = 1;
        const uint64_t until = left > slice ? now + slice : deadline;
        (void)sleep_abs(ring, until);
    }
    return false;
}

void print_nox_line(uint64_t elapsed_ticks) {
    char buf[512];
    Out o(buf, sizeof(buf));
    for (uint32_t i = 0; i < 2u; ++i) {
        const ThreadState& st = g_threads[i];
        if (!st.enabled) continue;
        Stats s;
        s.load(st);
        const uint64_t sec = elapsed_ticks / g_freq_hz;
        const uint32_t rem = static_cast<uint32_t>(elapsed_ticks % g_freq_hz);
        const uint32_t tenths = abi::divmod_u64_u32(static_cast<uint64_t>(rem) * 10ULL, g_freq_hz, nullptr);
        char num[24];
        Out n(num, sizeof(num));
        n.u(sec);
        n.ch('.');
        n.ch(static_cast<char>('0' + tenths));
        o.spaces(1);
        if (n.len < 6) o.spaces(6 - n.len);
        for (size_t k = 0; k < n.len; ++k) o.ch(num[k]);
        o.s(" s ");
        const size_t nl = strlen(st.name);
        if (nl < 6) o.spaces(6 - nl);
        o.s(st.name);
        o.s(" min:");
        append_fixed_field(o, s.min_ns, 3, 8);
        o.s(" us max:");
        append_fixed_field(o, s.max_ns, 3, 8);
        o.s(" us sdev:");
        append_fixed_field(o, sdev_ns(s), 3, 8);
        o.s(" us\n");
    }
    flush_out(o);
}


// --- Framebuffer GUI -------------------------------------------------------

constexpr uint32_t kGuiBg = 0x0a1118u;
constexpr uint32_t kGuiHeader = 0x0e1924u;
constexpr uint32_t kGuiPanel = 0x111d29u;
constexpr uint32_t kGuiPanelBorder = 0x263d52u;
constexpr uint32_t kGuiTile = 0x0c1620u;
constexpr uint32_t kGuiPlot = 0x081018u;
constexpr uint32_t kGuiGrid = 0x1b2d3e;
constexpr uint32_t kGuiAxis = 0x3a5a76u;
constexpr uint32_t kGuiText = 0xe6f2ffu;
constexpr uint32_t kGuiDim = 0x8aa3bdu;
constexpr uint32_t kGuiBase = 0x39d98au;
constexpr uint32_t kGuiServo = 0x58aaffu;
constexpr uint32_t kGuiWarn = 0xffb454u;
constexpr uint32_t kGuiErr = 0xff5b6bu;
constexpr uint32_t kMaxGuiCols = 2048;

struct GuiFb {
    uint32_t* shadow = nullptr;
    volatile uint8_t* fb = nullptr;
    uint32_t w = 0, h = 0, pitch = 0, bpp = 0;
};

GuiFb g_gui;
uint8_t g_gui_glyphs[128u * 16u];
uint32_t g_gui_font_h = 16;
bool g_gui_font = false;

bool gui_open(abi::IoRing& ring) {
    abi::FbBootInfo info{};
    const int32_t rc = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                                          reinterpret_cast<uintptr_t>(&info),
                                                          sizeof(info), 6, 0));
    if (rc != 0 || info.present == 0 || info.fb_va == 0 || info.width == 0 || info.height == 0 ||
        (info.bpp != 32u && info.bpp != 16u) || info.pitch < info.width * (info.bpp / 8u)) {
        return false;
    }
    auto* shadow = static_cast<uint32_t*>(malloc(static_cast<size_t>(info.width) * info.height * 4u));
    if (!shadow) return false;
    g_gui.shadow = shadow;
    g_gui.fb = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(info.fb_va));
    g_gui.w = info.width;
    g_gui.h = info.height;
    g_gui.pitch = info.pitch;
    g_gui.bpp = info.bpp;
    return true;
}

void gui_close() {
    if (g_gui.shadow) free(g_gui.shadow);
    g_gui = GuiFb{};
}

bool gui_load_font() {
    static uint8_t fbuf[4100];
    static const char* const kPaths[] = {"/boot/font8x16.psf", "/ext2/etc/font8x16.psf", "/boot/font8x8.psf"};
    for (const char* path : kPaths) {
        const ssize_t n = readfile(AT_FDCWD, path, fbuf, sizeof(fbuf), 0);
        if (n < 4 + 128 * 8) continue;
        if (fbuf[0] != 0x36u || fbuf[1] != 0x04u) continue;
        const uint32_t h = fbuf[3];
        if (h < 8u || h > 16u || static_cast<size_t>(n) < 4u + 128u * h) continue;
        g_gui_font_h = h;
        for (size_t i = 0; i < 128u * h; ++i) g_gui_glyphs[i] = fbuf[4u + i];
        g_gui_font = true;
        return true;
    }
    return false;
}

void gui_present(abi::IoRing& ring) {
    if (!g_gui.fb || !g_gui.shadow) return;
    if (g_gui.bpp == 32u) {
        auto* dst = const_cast<uint8_t*>(g_gui.fb);
        for (uint32_t y = 0; y < g_gui.h; ++y) {
            memcpy(dst + static_cast<size_t>(y) * g_gui.pitch,
                   g_gui.shadow + static_cast<size_t>(y) * g_gui.w,
                   static_cast<size_t>(g_gui.w) * 4u);
        }
    } else if (g_gui.bpp == 16u) {
        for (uint32_t y = 0; y < g_gui.h; ++y) {
            auto* dst = reinterpret_cast<uint16_t*>(const_cast<uint8_t*>(g_gui.fb) + static_cast<size_t>(y) * g_gui.pitch);
            const uint32_t* src = g_gui.shadow + static_cast<size_t>(y) * g_gui.w;
            for (uint32_t x = 0; x < g_gui.w; ++x) {
                const uint32_t c = src[x];
                const uint32_t r = (c >> 16) & 0xffu, g = (c >> 8) & 0xffu, b = c & 0xffu;
                dst[x] = static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
            }
        }
    }
    // VF2's DC8200 scanout reads DRAM without snooping the CPU/L2 caches, so
    // dirty framebuffer lines can otherwise show up one frame late.
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kAdvise, 0,
                                reinterpret_cast<uintptr_t>(const_cast<uint8_t*>(g_gui.fb)),
                                g_gui.pitch * g_gui.h, abi::kAdvCacheFlush, 0);
    (void)usr::ring_call(ring, sq);
}

void gui_fill(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    if (!g_gui.shadow || w <= 0 || h <= 0) return;
    int32_t x0 = x < 0 ? 0 : x;
    int32_t y0 = y < 0 ? 0 : y;
    int32_t x1 = x + w;
    int32_t y1 = y + h;
    if (x1 > static_cast<int32_t>(g_gui.w)) x1 = static_cast<int32_t>(g_gui.w);
    if (y1 > static_cast<int32_t>(g_gui.h)) y1 = static_cast<int32_t>(g_gui.h);
    if (x0 >= x1 || y0 >= y1) return;
    for (int32_t row = y0; row < y1; ++row) {
        uint32_t* p = g_gui.shadow + static_cast<size_t>(row) * g_gui.w;
        for (int32_t col = x0; col < x1; ++col) p[col] = color;
    }
}

void gui_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
    gui_fill(x, y, w, 1, color);
    gui_fill(x, y + h - 1, w, 1, color);
    gui_fill(x, y, 1, h, color);
    gui_fill(x + w - 1, y, 1, h, color);
}

uint32_t gui_text_width(const char* s, uint32_t scale) {
    return static_cast<uint32_t>(strlen(s)) * 8u * scale;
}

void gui_text(int32_t x, int32_t y, const char* s, uint32_t color, uint32_t scale = 1) {
    if (!g_gui_font || !g_gui.shadow || !s) return;
    const int32_t glyph_h = static_cast<int32_t>(g_gui_font_h);
    for (; *s != '\0'; ++s) {
        unsigned char ch = static_cast<unsigned char>(*s);
        if (ch < 32u || ch >= 128u) ch = '?';
        const uint8_t* glyph = g_gui_glyphs + static_cast<size_t>(ch) * static_cast<size_t>(glyph_h);
        for (int32_t gy = 0; gy < glyph_h; ++gy) {
            const uint8_t bits = glyph[gy];
            if (!bits) continue;
            int32_t gx = 0;
            while (gx < 8) {
                while (gx < 8 && (bits & (0x80u >> gx)) == 0u) ++gx;
                const int32_t start = gx;
                while (gx < 8 && (bits & (0x80u >> gx)) != 0u) ++gx;
                if (gx > start) {
                    gui_fill(x + start * static_cast<int32_t>(scale),
                             y + gy * static_cast<int32_t>(scale),
                             (gx - start) * static_cast<int32_t>(scale),
                             static_cast<int32_t>(scale), color);
                }
            }
        }
        x += 8 * static_cast<int32_t>(scale);
    }
}

void gui_text_right(int32_t right, int32_t y, const char* s, uint32_t color, uint32_t scale = 1) {
    gui_text(right - static_cast<int32_t>(gui_text_width(s, scale)), y, s, color, scale);
}

void gui_text_center(int32_t x, int32_t w, int32_t y, const char* s, uint32_t color, uint32_t scale = 1) {
    gui_text(x + (w - static_cast<int32_t>(gui_text_width(s, scale))) / 2, y, s, color, scale);
}

void gui_fmt_us(char* out, size_t cap, int64_t ns, uint32_t dec) {
    Out o(out, cap);
    o.fixed_us(ns, dec);
    if (o.len < cap) out[o.len] = '\0';
}

void gui_fmt_us_unit(char* out, size_t cap, int64_t ns, uint32_t dec) {
    Out o(out, cap);
    o.fixed_us(ns, dec);
    o.s("us");
    if (o.len < cap) out[o.len] = '\0';
}

void gui_fmt_u(char* out, size_t cap, uint64_t v) {
    Out o(out, cap);
    o.u(v);
    if (o.len < cap) out[o.len] = '\0';
}

struct GuiPlot {
    int32_t box_x = 0, box_y = 0, box_w = 0, box_h = 0;
    int32_t ax = 0, ay = 0, aw = 0, ah = 0;
    bool ok = false;
};

void gui_plot_frame(int32_t x, int32_t y, int32_t w, int32_t h, GuiPlot& p, const char* title, const char* sub) {
    p = GuiPlot{};
    gui_text(x, y, title, kGuiDim, 1);
    if (sub && sub[0] != '\0') gui_text_right(x + w, y, sub, kGuiDim, 1);
    const int32_t top = y + 22;
    const int32_t box_h = h - 22;
    p.box_x = x;
    p.box_y = top;
    p.box_w = w;
    p.box_h = box_h;
    if (w < 140 || box_h < 70) return;
    gui_fill(x, top, w, box_h, kGuiPlot);
    gui_rect(x, top, w, box_h, kGuiPanelBorder);
    const int32_t ax = x + 66;
    const int32_t ay = top + 10;
    const int32_t aw = w - 66 - 10;
    const int32_t ah = box_h - 10 - 26;
    if (aw < 20 || ah < 16) return;
    p.ax = ax;
    p.ay = ay;
    p.aw = aw;
    p.ah = ah;
    p.ok = true;
    for (int32_t i = 0; i <= 4; ++i) {
        const int32_t gy = ay + (ah * i) / 4;
        gui_fill(ax, gy, aw, 1, kGuiGrid);
    }
    for (int32_t i = 0; i <= 8; ++i) {
        const int32_t gx = ax + (aw * i) / 8;
        gui_fill(gx, ay, 1, ah + 1, kGuiGrid);
    }
}

void gui_plot_axes(const GuiPlot& p) {
    gui_fill(p.ax - 1, p.ay, 1, p.ah + 1, kGuiAxis);
    gui_fill(p.ax, p.ay + p.ah, p.aw, 1, kGuiAxis);
}

void gui_plot_ylabel_us(const GuiPlot& p, int32_t row, int64_t ns) {
    char buf[64];
    gui_fmt_us_unit(buf, sizeof(buf), ns, 1);
    int32_t ly = p.ay + (p.ah * row) / 4 - 8;
    if (ly < p.box_y + 2) ly = p.box_y + 2;
    gui_text_right(p.ax - 8, ly, buf, kGuiDim, 1);
}

void gui_plot_ylabel_u(const GuiPlot& p, int32_t row, uint64_t v) {
    char buf[64];
    gui_fmt_u(buf, sizeof(buf), v);
    int32_t ly = p.ay + (p.ah * row) / 4 - 8;
    if (ly < p.box_y + 2) ly = p.box_y + 2;
    gui_text_right(p.ax - 8, ly, buf, kGuiDim, 1);
}

void gui_fmt_window(char* out, size_t cap, uint64_t window_ms) {
    Out o(out, cap);
    if (window_ms >= 1000ULL && (window_ms % 1000ULL) == 0ULL) {
        o.u(window_ms / 1000ULL);
        o.s("s");
    } else {
        o.u(window_ms);
        o.s("ms");
    }
    if (o.len < cap) out[o.len] = '\0';
}

void gui_draw_history(int32_t x, int32_t y, int32_t w, int32_t h, const ThreadState& st, uint32_t accent) {
    const uint32_t n = g_opt.width;
    int64_t mins[kMaxWidth];
    int64_t maxs[kMaxWidth];
    bool have[kMaxWidth];
    const uint64_t head = __atomic_load_n(&st.hist_head, __ATOMIC_ACQUIRE);
    const int64_t start = static_cast<int64_t>(head) - static_cast<int64_t>(n);
    int64_t ymax = 0;
    bool any = false;
    for (uint32_t c = 0; c < n; ++c) {
        mins[c] = maxs[c] = 0;
        have[c] = false;
        const int64_t b = start + static_cast<int64_t>(c);
        if (b < 0) continue;
        const HistoryEntry& e = st.hist[static_cast<uint64_t>(b) % kMaxHistory];
        if (__atomic_load_n(&e.seq, __ATOMIC_ACQUIRE) != static_cast<uint64_t>(b) + 1ULL || e.samples == 0) continue;
        mins[c] = e.min_ns;
        maxs[c] = e.max_ns;
        have[c] = true;
        any = true;
        const int64_t lo = e.min_ns < 0 ? -e.min_ns : e.min_ns;
        const int64_t hi = e.max_ns < 0 ? -e.max_ns : e.max_ns;
        if (lo > ymax) ymax = lo;
        if (hi > ymax) ymax = hi;
    }
    if (ymax <= 0) ymax = 1000;
    char win[32];
    gui_fmt_window(win, sizeof(win), static_cast<uint64_t>(n) * g_opt.time_ms);
    char sub[96];
    {
        Out o(sub, sizeof(sub));
        o.s("min..max / ");
        o.u(g_opt.time_ms);
        o.s("ms   last -");
        o.s(win);
        if (o.len < sizeof(sub)) sub[o.len] = '\0';
    }
    GuiPlot p;
    gui_plot_frame(x, y, w, h, p, "LATENCY / INTERVAL", sub);
    if (!p.ok) return;
    const int32_t center = p.ay + p.ah / 2;
    const int32_t half = p.ah / 2;
    if (any) {
        const auto y_of = [center, half, ymax](int64_t ns) -> int32_t {
            const int64_t clamped = ns < -ymax ? -ymax : ns > ymax ? ymax : ns;
            return center - static_cast<int32_t>((clamped * half) / ymax);
        };
        for (uint32_t c = 0; c < n; ++c) {
            if (!have[c]) continue;
            const int32_t x0 = p.ax + static_cast<int32_t>((static_cast<uint64_t>(c) * p.aw) / n);
            const int32_t x1 = p.ax + static_cast<int32_t>((static_cast<uint64_t>(c + 1u) * p.aw) / n);
            int32_t bw = x1 - x0 - 1;
            if (bw < 1) bw = 1;
            int32_t y_top = y_of(maxs[c]);
            int32_t y_bot = y_of(mins[c]);
            if (y_top < p.ay) y_top = p.ay;
            if (y_bot > p.ay + p.ah) y_bot = p.ay + p.ah;
            if (y_bot < y_top) { const int32_t t = y_top; y_top = y_bot; y_bot = t; }
            int32_t bh = y_bot - y_top + 1;
            if (bh < 1) bh = 1;
            gui_fill(x0, y_top, bw, bh, accent);
        }
    } else {
        gui_text_center(p.ax, p.aw, center - 8, "waiting for samples...", kGuiDim, 1);
    }
    gui_plot_axes(p);
    gui_fill(p.ax, center, p.aw, 1, kGuiAxis);
    for (int32_t i = 0; i <= 4; ++i) {
        const int64_t v = ymax - (2 * ymax * i) / 4;
        gui_plot_ylabel_us(p, i, v);
    }
    char left[32];
    Out lo(left, sizeof(left));
    lo.ch('-');
    lo.s(win);
    if (lo.len < sizeof(left)) left[lo.len] = '\0';
    gui_text(p.ax, p.ay + p.ah + 6, left, kGuiDim, 1);
    gui_text_right(p.ax + p.aw, p.ay + p.ah + 6, "now", kGuiDim, 1);
}

void gui_draw_histogram(int32_t x, int32_t y, int32_t w, int32_t h, const ThreadState& st, uint32_t accent) {
    const uint64_t range_us = (static_cast<uint64_t>(st.maxbins) * static_cast<uint64_t>(st.binsize_ns)) / 1000ULL;
    char sub[128];
    {
        Out o(sub, sizeof(sub));
        o.ch('-');
        o.u(range_us);
        o.s("..+");
        o.u(range_us);
        o.s("us  bin ");
        o.fixed_us(st.binsize_ns, 3);
        o.s("us  y=");
        o.s(g_opt.logscale ? "log count" : "count");
        if (o.len < sizeof(sub)) sub[o.len] = '\0';
    }
    GuiPlot p;
    gui_plot_frame(x, y, w, h, p, "LATENCY HISTOGRAM", sub);
    if (!p.ok) return;
    const int32_t aw = p.aw > static_cast<int32_t>(kMaxGuiCols) ? static_cast<int32_t>(kMaxGuiCols) : p.aw;
    uint64_t cols[kMaxGuiCols];
    for (int32_t c = 0; c < aw; ++c) cols[c] = 0;
    const int32_t usable = aw > 3 ? aw - 2 : 0;
    const int32_t left_cols = usable / 2;
    const int32_t right_cols = usable - left_cols;
    const int32_t right_start = 1 + left_cols; // zero boundary
    if (usable > 0 && st.maxbins > 0) {
        for (uint32_t b = 0; b <= st.maxbins; ++b) {
            const uint64_t count = __atomic_load_n(&st.pbins[b], __ATOMIC_RELAXED);
            if (count == 0) continue;
            int32_t c = right_start;
            if (right_cols > 1) {
                c += static_cast<int32_t>((static_cast<uint64_t>(b) * static_cast<uint64_t>(right_cols - 1)) / st.maxbins);
            }
            if (c >= aw - 1) c = aw - 2;
            cols[c] += count;
        }
        for (uint32_t m = 1; m <= st.maxbins; ++m) {
            const uint64_t count = __atomic_load_n(&st.nbins[m], __ATOMIC_RELAXED);
            if (count == 0) continue;
            int32_t c = 1;
            if (left_cols > 1 && st.maxbins > 1) {
                c += static_cast<int32_t>((static_cast<uint64_t>(st.maxbins - m) * static_cast<uint64_t>(left_cols - 1)) /
                                          (st.maxbins - 1));
            }
            if (c >= right_start) c = right_start - 1;
            cols[c] += count;
        }
    }
    const uint64_t ntail = __atomic_load_n(&st.ntail, __ATOMIC_RELAXED);
    const uint64_t ptail = __atomic_load_n(&st.ptail, __ATOMIC_RELAXED);
    cols[0] = ntail;
    cols[aw - 1] = ptail;
    uint64_t max_count = 0;
    for (int32_t c = 0; c < aw; ++c) if (cols[c] > max_count) max_count = cols[c];
    const uint32_t max_log = max_count ? ilog2_u64(max_count) + 1u : 1u;
    for (int32_t c = 0; c < aw; ++c) {
        const uint64_t count = cols[c];
        if (count == 0) continue;
        int32_t bh = 0;
        if (g_opt.logscale) {
            const uint32_t lc = ilog2_u64(count) + 1u;
            bh = static_cast<int32_t>((static_cast<uint64_t>(lc) * static_cast<uint64_t>(p.ah) + max_log - 1u) / max_log);
        } else if (count >= max_count) {
            bh = p.ah;
        } else {
            bh = static_cast<int32_t>((count * static_cast<uint64_t>(p.ah) + max_count - 1ULL) / max_count);
        }
        if (bh < 1) bh = 1;
        if (bh > p.ah) bh = p.ah;
        const bool tail = (c == 0 && ntail != 0) || (c == aw - 1 && ptail != 0);
        const uint32_t color = tail ? kGuiWarn : accent;
        gui_fill(p.ax + c, p.ay + p.ah - bh, 1, bh, color);
    }
    gui_plot_axes(p);
    const int32_t zx = p.ax + right_start;
    gui_fill(zx, p.ay, 1, p.ah + 1, kGuiAxis);
    gui_plot_ylabel_u(p, 0, max_count);
    gui_plot_ylabel_u(p, 2, max_count / 2ULL);
    gui_plot_ylabel_u(p, 4, 0);
    char left_lbl[32], right_lbl[32];
    Out lo(left_lbl, sizeof(left_lbl)), ro(right_lbl, sizeof(right_lbl));
    lo.ch('-');
    lo.u(range_us);
    lo.s("us");
    if (lo.len < sizeof(left_lbl)) left_lbl[lo.len] = '\0';
    ro.ch('+');
    ro.u(range_us);
    ro.s("us");
    if (ro.len < sizeof(right_lbl)) right_lbl[ro.len] = '\0';
    gui_text(p.ax, p.ay + p.ah + 6, left_lbl, kGuiDim, 1);
    gui_text(zx - 12, p.ay + p.ah + 6, "0us", kGuiDim, 1);
    gui_text_right(p.ax + p.aw, p.ay + p.ah + 6, right_lbl, kGuiDim, 1);
}

void gui_draw_tile(int32_t x, int32_t y, int32_t w, int32_t h, const char* label, const char* value, uint32_t color) {
    gui_fill(x, y, w, h, kGuiTile);
    gui_rect(x, y, w, h, kGuiPanelBorder);
    gui_text(x + 10, y + 8, label, kGuiDim, 1);
    uint32_t scale = 2;
    if (gui_text_width(value, 2) > static_cast<uint32_t>(w - 20)) scale = 1;
    gui_text(x + 10, y + (scale == 2 ? 28 : 34), value, color, scale);
}

void gui_render(uint64_t elapsed_ticks) {
    if (!g_gui.shadow) return;
    const int32_t W = static_cast<int32_t>(g_gui.w);
    const int32_t H = static_cast<int32_t>(g_gui.h);
    const int32_t margin = W >= 900 ? 20 : 12;
    const int32_t header_h = 70;
    gui_fill(0, 0, W, H, kGuiBg);
    gui_fill(0, 0, W, header_h, kGuiHeader);
    gui_fill(0, header_h - 1, W, 1, kGuiPanelBorder);
    gui_text(margin, 12, "LATENCY HISTOGRAM", kGuiText, 2);
    gui_text(margin, 46, "KRNL REALTIME MONITOR", kGuiDim, 1);

    char line1[128], line2[128], line3[160];
    {
        Out o(line1, sizeof(line1));
        o.s(g_opt.no_rt ? "NO-RT" : "RT FIFO");
        o.s(" p");
        o.u(g_opt.prio);
        o.s("   timer ");
        o.u(g_freq_hz);
        o.s("Hz");
        if (o.len < sizeof(line1)) line1[o.len] = '\0';
    }
    {
        const uint64_t sec = elapsed_ticks / g_freq_hz;
        const uint32_t rem = static_cast<uint32_t>(elapsed_ticks % g_freq_hz);
        const uint32_t tenths = abi::divmod_u64_u32(static_cast<uint64_t>(rem) * 10ULL, g_freq_hz, nullptr);
        Out o(line2, sizeof(line2));
        o.s("elapsed ");
        o.u(sec);
        o.ch('.');
        o.ch(static_cast<char>('0' + tenths));
        o.s("s   interval ");
        o.u(g_opt.time_ms);
        o.s("ms");
        if (o.len < sizeof(line2)) line2[o.len] = '\0';
    }
    if (g_opt.text && g_opt.text[0] != '\0') {
        Out o(line3, sizeof(line3));
        o.s(g_opt.text);
        if (o.len < sizeof(line3)) line3[o.len] = '\0';
    } else {
        Out o(line3, sizeof(line3));
        o.s("q / ESC quit");
        if (o.len < sizeof(line3)) line3[o.len] = '\0';
    }
    gui_text_right(W - margin, 8, line1, g_opt.no_rt ? kGuiWarn : kGuiBase, 1);
    gui_text_right(W - margin, 28, line2, kGuiDim, 1);
    gui_text_right(W - margin, 48, line3, kGuiDim, 1);

    uint32_t nthreads = 0;
    for (uint32_t i = 0; i < 2u; ++i) if (g_threads[i].enabled) ++nthreads;
    if (nthreads == 0) return;
    const int32_t content_top = header_h + 10;
    const int32_t content_h = H - content_top - margin;
    const int32_t gap = nthreads > 1u ? 16 : 0;
    const int32_t panel_w = (W - 2 * margin - gap * static_cast<int32_t>(nthreads - 1u)) / static_cast<int32_t>(nthreads);
    uint32_t idx = 0;
    for (uint32_t t = 0; t < 2u; ++t) {
        ThreadState& st = g_threads[t];
        if (!st.enabled) continue;
        const uint32_t accent = t == 0u ? kGuiBase : kGuiServo;
        const int32_t px = margin + static_cast<int32_t>(idx) * (panel_w + gap);
        const int32_t py = content_top;
        idx++;
        Stats stats;
        stats.load(st);
        gui_fill(px, py, panel_w, content_h, kGuiPanel);
        gui_rect(px, py, panel_w, content_h, kGuiPanelBorder);
        gui_fill(px + 1, py + 1, panel_w - 2, 4, accent);

        const int32_t p = panel_w >= 400 ? 16 : 10;
        const int32_t ix = px + p;
        const int32_t iw = panel_w - 2 * p;
        int32_t y = py + 14;

        char title[32];
        size_t tl = 0;
        for (const char* s = st.name; *s != '\0' && tl + 8 < sizeof(title); ++s) {
            char c = *s;
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            title[tl++] = c;
        }
        static constexpr char kThread[] = " THREAD";
        for (size_t i = 0; kThread[i] != '\0' && tl + 1 < sizeof(title); ++i) title[tl++] = kThread[i];
        title[tl] = '\0';
        gui_text(ix, y, title, accent, 2);
        y += 34;
        {
            char sub[128];
            Out o(sub, sizeof(sub));
            o.s("period ");
            o.fixed_us(st.period_ns, 3);
            o.s("us   cpu ");
            o.u(st.cpu);
            o.s("   prio ");
            o.u(st.prio);
            if (g_opt.no_rt) o.s("   NO-RT");
            if (o.len < sizeof(sub)) sub[o.len] = '\0';
            gui_text(ix, y, sub, kGuiDim, 1);
            y += 22;
        }

        const int32_t tgap = 8;
        const int32_t tw = (iw - 3 * tgap) / 4;
        const int32_t th = 72;
        char vals[4][48];
        gui_fmt_us(vals[0], sizeof(vals[0]), stats.min_ns, 3);
        gui_fmt_us(vals[1], sizeof(vals[1]), stats.avg_ns(), 3);
        gui_fmt_us(vals[2], sizeof(vals[2]), stats.max_ns, 3);
        gui_fmt_us(vals[3], sizeof(vals[3]), sdev_ns(stats), 3);
        const uint32_t max_color = (stats.ptail != 0 || stats.ntail != 0) ? kGuiWarn : kGuiText;
        gui_draw_tile(ix, y, tw, th, "MIN us", vals[0], kGuiText);
        gui_draw_tile(ix + (tw + tgap), y, tw, th, "AVG us", vals[1], kGuiText);
        gui_draw_tile(ix + 2 * (tw + tgap), y, tw, th, "MAX us", vals[2], max_color);
        gui_draw_tile(ix + 3 * (tw + tgap), y, tw, th, "SDEV us", vals[3], kGuiText);
        y += th + 8;

        {
            char info[96], tail[96];
            Out o(info, sizeof(info));
            o.s("samples ");
            o.u(stats.samples);
            const int32_t err = __atomic_load_n(&st.error_code, __ATOMIC_RELAXED);
            if (err != 0) {
                o.s("   error ");
                o.i(err);
            }
            if (o.len < sizeof(info)) info[o.len] = '\0';
            gui_text(ix, y, info, err != 0 ? kGuiErr : kGuiDim, 1);
            if (g_opt.show || stats.ptail != 0 || stats.ntail != 0) {
                Out to(tail, sizeof(tail));
                to.s("tail +");
                to.u(stats.ptail);
                to.s(" / -");
                to.u(stats.ntail);
                if (to.len < sizeof(tail)) tail[to.len] = '\0';
                gui_text_right(ix + iw, y, tail, (stats.ptail != 0 || stats.ntail != 0) ? kGuiWarn : kGuiDim, 1);
            }
            y += 22;
        }

        const int32_t bottom = py + content_h - p;
        int32_t avail = bottom - y;
        if (avail < 150) return;
        const int32_t pgap = 14;
        int32_t hist_h = (avail * 36) / 100;
        if (hist_h < 100) hist_h = 100;
        int32_t history_h = avail - hist_h - pgap;
        if (history_h < 110) {
            history_h = 110;
            hist_h = avail - history_h - pgap;
            if (hist_h < 80) hist_h = 80;
        }
        gui_draw_history(ix, y, iw, history_h, st, accent);
        gui_draw_histogram(ix, y + history_h + pgap, iw, hist_h, st, accent);
    }
}

void write_fd_all(int fd, const char* p, size_t n) {
    while (n != 0) {
        const ssize_t w = write(fd, p, n);
        if (w <= 0) return;
        p += w;
        n -= static_cast<size_t>(w);
    }
}

bool gui_save_ppm(const char* path) {
    if (!path || !g_gui.shadow) return false;
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    char hdr[64];
    Out o(hdr, sizeof(hdr));
    o.s("P6\n");
    o.u(g_gui.w);
    o.ch(' ');
    o.u(g_gui.h);
    o.s("\n255\n");
    write_fd_all(fd, hdr, o.len);
    uint8_t* row = static_cast<uint8_t*>(malloc(static_cast<size_t>(g_gui.w) * 3u));
    if (!row) {
        close(fd);
        return false;
    }
    for (uint32_t y = 0; y < g_gui.h; ++y) {
        const uint32_t* src = g_gui.shadow + static_cast<size_t>(y) * g_gui.w;
        for (uint32_t x = 0; x < g_gui.w; ++x) {
            const uint32_t c = src[x];
            row[x * 3u + 0u] = static_cast<uint8_t>((c >> 16) & 0xffu);
            row[x * 3u + 1u] = static_cast<uint8_t>((c >> 8) & 0xffu);
            row[x * 3u + 2u] = static_cast<uint8_t>(c & 0xffu);
        }
        write_fd_all(fd, reinterpret_cast<const char*>(row), static_cast<size_t>(g_gui.w) * 3u);
    }
    free(row);
    close(fd);
    return true;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    bool mode_set = false;
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (strcmp(a, "-?") == 0 || strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            usage();
            return 0;
        }
        auto next = [&](const char* opt) -> const char* {
            if (i + 1 >= argc) {
                print_error("missing value for ", opt);
                return nullptr;
            }
            return argv[++i];
        };
        uint64_t v = 0;
        if (strcmp(a, "--base") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --base value"); return 1; }
            g_opt.base_ns = static_cast<int64_t>(v);
        } else if (strcmp(a, "--servo") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --servo value"); return 1; }
            g_opt.servo_ns = static_cast<int64_t>(v);
        } else if (strcmp(a, "--bbinsize") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --bbinsize value"); return 1; }
            g_opt.bbin_ns = static_cast<int64_t>(v);
        } else if (strcmp(a, "--sbinsize") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --sbinsize value"); return 1; }
            g_opt.sbin_ns = static_cast<int64_t>(v);
        } else if (strcmp(a, "--bbins") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --bbins value"); return 1; }
            g_opt.bbins = static_cast<uint32_t>(v);
        } else if (strcmp(a, "--sbins") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --sbins value"); return 1; }
            g_opt.sbins = static_cast<uint32_t>(v);
        } else if (strcmp(a, "--logscale") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v) || (v != 0 && v != 1)) { print_error("bad --logscale value"); return 1; }
            g_opt.logscale = v != 0;
        } else if (strcmp(a, "--text") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            g_opt.text = x;
        } else if (strcmp(a, "--show") == 0) {
            g_opt.show = true;
        } else if (strcmp(a, "--nobase") == 0) {
            g_opt.nobase = true;
        } else if (strcmp(a, "--noservo") == 0) {
            g_opt.noservo = true;
        } else if (strcmp(a, "--nox") == 0) {
            g_opt.mode = Mode::kNox;
            mode_set = true;
        } else if (strcmp(a, "--once") == 0) {
            g_opt.mode = Mode::kOnce;
            mode_set = true;
        } else if (strcmp(a, "--live") == 0) {
            g_opt.mode = Mode::kLive;
            mode_set = true;
        } else if (strcmp(a, "--gui") == 0) {
            g_opt.mode = Mode::kGui;
            mode_set = true;
        } else if (strcmp(a, "--fb-out") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            g_opt.fb_out = x;
        } else if (strcmp(a, "--verbose") == 0) {
            g_opt.verbose = true;
        } else if (strcmp(a, "--no-rt") == 0) {
            g_opt.no_rt = true;
        } else if (strcmp(a, "--legacy") == 0) {
            // compatibility with LinuxCNC's latency-histogram; this tool is always atomic
        } else if (strcmp(a, "--seconds") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --seconds value"); return 1; }
            g_opt.seconds = static_cast<uint32_t>(v);
        } else if (strcmp(a, "--time") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --time value"); return 1; }
            g_opt.time_ms = static_cast<uint32_t>(v);
        } else if (strcmp(a, "--width") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --width value"); return 1; }
            g_opt.width = static_cast<uint32_t>(v);
        } else if (strcmp(a, "--height") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --height value"); return 1; }
            g_opt.height = static_cast<uint32_t>(v);
        } else if (strcmp(a, "--cpu") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --cpu value"); return 1; }
            g_opt.cpu = static_cast<int32_t>(v);
        } else if (strcmp(a, "--base-cpu") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --base-cpu value"); return 1; }
            g_opt.base_cpu = static_cast<int32_t>(v);
        } else if (strcmp(a, "--servo-cpu") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --servo-cpu value"); return 1; }
            g_opt.servo_cpu = static_cast<int32_t>(v);
        } else if (strcmp(a, "--prio") == 0) {
            const char* x = next(a);
            if (!x) return 1;
            if (!parse_u64(x, v)) { print_error("bad --prio value"); return 1; }
            g_opt.prio = static_cast<uint32_t>(v);
        } else {
            print_error("unknown option ", a);
            return 1;
        }
    }
    (void)mode_set;

    if (g_opt.nobase && g_opt.noservo) { print_error("both --nobase and --noservo given"); return 1; }
    const bool use_base = !g_opt.nobase;
    const bool use_servo = !g_opt.noservo;
    if (use_base && g_opt.base_ns < 5000) { print_error("--base must be at least 5000 ns"); return 1; }
    if (use_servo && g_opt.servo_ns < 25000) { print_error("--servo must be at least 25000 ns"); return 1; }
    if (g_opt.base_ns <= 0 || g_opt.servo_ns <= 0) { print_error("period must be positive"); return 1; }
    if (use_base && use_servo && g_opt.base_ns > g_opt.servo_ns) {
        print_error("--base period must not exceed --servo period");
        return 1;
    }
    if (g_opt.bbin_ns < 10 || g_opt.sbin_ns < 10 || (g_opt.bbin_ns % 10) != 0 || (g_opt.sbin_ns % 10) != 0) {
        print_error("bin sizes must be positive multiples of 10 ns");
        return 1;
    }
    if (g_opt.bbins == 0 || g_opt.bbins > kMaxBins || g_opt.sbins == 0 || g_opt.sbins > kMaxBins) {
        print_error("bin counts must be in 1..1000");
        return 1;
    }
    if (static_cast<uint64_t>(g_opt.bbin_ns) * g_opt.bbins > 2000000000ULL ||
        static_cast<uint64_t>(g_opt.sbin_ns) * g_opt.sbins > 2000000000ULL) {
        print_error("histogram range too large (reduce bins or bin size)");
        return 1;
    }
    if (g_opt.width < 20 || g_opt.width > kMaxWidth) { print_error("--width must be 20..200"); return 1; }
    if (g_opt.height < 4 || g_opt.height > kMaxHeight) { print_error("--height must be 4..40"); return 1; }
    if (g_opt.time_ms < 10 || g_opt.time_ms > 100000) { print_error("--time must be 10..100000 ms"); return 1; }
    if (g_opt.seconds > 1000000u) { print_error("--seconds is too large"); return 1; }
    if (g_opt.prio < 1 || g_opt.prio > 8) { print_error("--prio must be 1..8"); return 1; }

    const uint32_t ncpus = bench::cpu_count();
    const uint32_t online = ncpus ? ncpus : 1u;
    int32_t default_cpu = g_opt.cpu >= 0 ? g_opt.cpu : (online > 1u ? 1 : 0);
    int32_t base_cpu = g_opt.base_cpu >= 0 ? g_opt.base_cpu : default_cpu;
    int32_t servo_cpu = g_opt.servo_cpu >= 0 ? g_opt.servo_cpu : default_cpu;
    if (base_cpu < 0 || base_cpu >= static_cast<int32_t>(online) || base_cpu >= 32 ||
        servo_cpu < 0 || servo_cpu >= static_cast<int32_t>(online) || servo_cpu >= 32) {
        print_error("CPU is not online");
        return 1;
    }

    char timebuf[256]{};
    const ssize_t tn = readfile(AT_FDCWD, "/dev/time", timebuf, sizeof(timebuf) - 1, 0);
    uint64_t freq = 0;
    if (tn > 0) {
        timebuf[tn] = '\0';
        (void)bench::parse_kv_u64(timebuf, "freq_hz", freq);
    }
    if (freq == 0 || freq > 0xffffffffULL) {
        print_error("cannot read timer frequency from /dev/time");
        return 1;
    }
    g_freq_hz = static_cast<uint32_t>(freq);

    init_thread(g_threads[0], "base", use_base, g_opt.base_ns, g_opt.bbin_ns, g_opt.bbins,
                static_cast<uint32_t>(base_cpu), g_opt.prio);
    init_thread(g_threads[1], "servo", use_servo, g_opt.servo_ns, g_opt.sbin_ns, g_opt.sbins,
                static_cast<uint32_t>(servo_cpu), g_opt.prio);

    abi::IoRing ring;
    usr::ring_init(ring);
    if (g_opt.mode == Mode::kGui) {
        if (!gui_open(ring)) {
            print_error("cannot map the boot framebuffer for --gui");
            return 1;
        }
        if (!gui_load_font()) {
            print_error("cannot load PSF font for --gui");
            gui_close();
            return 1;
        }
    }

    (void)signal(SIGINT, on_signal);
    (void)signal(SIGTERM, on_signal);

    if (g_opt.verbose) {
        char buf[256];
        Out o(buf, sizeof(buf));
        o.s("latency-histogram: timer=");
        o.u(g_freq_hz);
        o.s("Hz, tick=");
        o.fixed_us(1000000000LL / static_cast<int64_t>(g_freq_hz), 3);
        o.s("us\n");
        flush_out(o);
    }

    pthread_t th[2]{};
    bool created[2] = {false, false};
    for (uint32_t i = 0; i < 2u; ++i) {
        if (!g_threads[i].enabled) continue;
        if (pthread_create(&th[i], nullptr, worker_main, &g_threads[i]) != 0) {
            print_error("cannot create test thread");
            __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
            for (uint32_t j = 0; j < i; ++j) if (created[j]) pthread_join(th[j], nullptr);
            if (g_opt.mode == Mode::kGui) gui_close();
            return 1;
        }
        created[i] = true;
    }

    // Wait until both workers are either running realtime or failed.
    bool ready = false;
    for (uint32_t tries = 0; tries < 5000u; ++tries) {
        bool all = true;
        bool failed = false;
        for (uint32_t i = 0; i < 2u; ++i) {
            if (!created[i]) continue;
            const int32_t st = __atomic_load_n(&g_threads[i].status, __ATOMIC_ACQUIRE);
            if (st == 0) all = false;
            else if (st < 0) failed = true;
        }
        if (all && !failed) { ready = true; break; }
        if (failed || g_sig_stop) break;
        usleep(1000);
    }
    if (!ready) {
        if (!g_sig_stop) print_error("test thread failed to start (RT/affinity refused?)");
        __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
        for (uint32_t i = 0; i < 2u; ++i) if (created[i]) pthread_join(th[i], nullptr);
        for (uint32_t i = 0; i < 2u; ++i) {
            if (created[i] && !g_sig_stop) {
                const int32_t err = __atomic_load_n(&g_threads[i].error_code, __ATOMIC_RELAXED);
                if (err != 0) print_error("thread ", g_threads[i].name, err, true);
            }
        }
        if (g_opt.mode == Mode::kGui) gui_close();
        return 1;
    }
    for (uint32_t i = 0; i < 2u; ++i) {
        if (!created[i]) continue;
        const int32_t err = __atomic_load_n(&g_threads[i].error_code, __ATOMIC_RELAXED);
        if (err != 0) {
            print_error("thread ", g_threads[i].name, err, true);
            __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
            for (uint32_t j = 0; j < 2u; ++j) if (created[j]) pthread_join(th[j], nullptr);
            if (g_opt.mode == Mode::kGui) gui_close();
            return 1;
        }
    }

    const uint64_t start_ticks = rdtime();
    uint64_t stop_at = 0;
    if (g_opt.seconds != 0) stop_at = start_ticks + static_cast<uint64_t>(g_opt.seconds) * g_freq_hz;
    uint64_t refresh_ticks = (static_cast<uint64_t>(g_opt.time_ms) * g_freq_hz) / 1000ULL;
    if (refresh_ticks == 0) refresh_ticks = 1;
    uint64_t next_report = start_ticks + refresh_ticks;

    auto stop_workers = [&]() {
        __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
        for (uint32_t i = 0; i < 2u; ++i) if (created[i]) pthread_join(th[i], nullptr);
    };

    if (g_opt.mode == Mode::kOnce && g_opt.seconds == 0) {
        stop_at = start_ticks + 10ULL * g_freq_hz; // default duration for a static report
    }

    if (g_opt.mode == Mode::kGui) {
        // Keep UI rendering off the RT test CPUs when the board has another CPU.
        int32_t ui_cpu = -1;
        for (uint32_t c = 1; c < online; ++c) {
            if (static_cast<int32_t>(c) != base_cpu && static_cast<int32_t>(c) != servo_cpu) {
                ui_cpu = static_cast<int32_t>(c);
                break;
            }
        }
        if (ui_cpu < 0) {
            for (uint32_t c = 0; c < online; ++c) {
                if (static_cast<int32_t>(c) != base_cpu && static_cast<int32_t>(c) != servo_cpu) {
                    ui_cpu = static_cast<int32_t>(c);
                    break;
                }
            }
        }
        if (ui_cpu >= 0) (void)set_affinity(ring, static_cast<uint32_t>(ui_cpu));
        int kfd = open("/dev/kbd", O_RDONLY | O_NONBLOCK);
        if (kfd < 0) kfd = open("/dev/kbd", O_RDONLY);
        bool quit = false;
        uint64_t now = rdtime();
        // Warm up the framebuffer path before the live loop: on VF2 the first
        // few presents can otherwise expose leftover cache lines until the
        // L1/L2 flush cycle settles.
        for (uint32_t i = 0; i < 4u; ++i) {
            gui_render(now - start_ticks);
            gui_present(ring);
            if (i + 1u < 4u) usleep(20000);
        }
        while (!quit && !g_sig_stop) {
            now = rdtime();
            if (stop_at != 0 && now >= stop_at) break;
            if (now >= next_report) {
                gui_render(now - start_ticks);
                gui_present(ring);
                next_report += refresh_ticks;
                if (next_report <= now) next_report = now + refresh_ticks;
                continue;
            }
            uint64_t target = next_report;
            if (stop_at != 0 && stop_at < target) target = stop_at;
            const uint64_t diff = target > now ? target - now : 0;
            const uint64_t wait_ms64 = (diff * 1000ULL + g_freq_hz - 1u) / g_freq_hz;
            int wait_ms = wait_ms64 > 50ULL ? 50 : static_cast<int>(wait_ms64);
            if (wait_ms < 1) wait_ms = 1;
            if (kfd >= 0) {
                struct pollfd pfd{kfd, POLLIN, 0};
                const int pr = poll(&pfd, 1, wait_ms);
                if (pr > 0) {
                    if ((pfd.revents & POLLIN) != 0) {
                        abi::InputEvent evs[16];
                        const ssize_t n = read(kfd, evs, sizeof(evs));
                        if (n > 0) {
                            const size_t count = static_cast<size_t>(n) / sizeof(abi::InputEvent);
                            for (size_t i = 0; i < count; ++i) {
                                if (evs[i].type != static_cast<uint16_t>(abi::InputEvType::kKey) || evs[i].value != 1) continue;
                                if (evs[i].ascii == 'q' || evs[i].ascii == 'Q' || evs[i].ascii == 27) quit = true;
                            }
                        } else {
                            // No keyboard server behind the node any more; fall back to sleeping.
                            close(kfd);
                            kfd = -1;
                        }
                    } else if ((pfd.revents & (POLLHUP | POLLNVAL)) != 0) {
                        close(kfd);
                        kfd = -1;
                    }
                }
            } else {
                usleep(static_cast<uint32_t>(wait_ms) * 1000u);
            }
        }
        if (kfd >= 0) close(kfd);
        stop_workers();
        gui_render(rdtime() - start_ticks);
        gui_present(ring);
        bool saved = true;
        if (g_opt.fb_out) saved = gui_save_ppm(g_opt.fb_out);
        if (g_opt.fb_out && !saved) print_error("cannot write --fb-out file");
        gui_close();
        return saved ? 0 : 1;
    }

    if (g_opt.mode == Mode::kNox) {
        bool printed_final = false;
        while (!g_sig_stop) {
            uint64_t target = next_report;
            if (stop_at != 0 && stop_at < target) target = stop_at;
            if (!wait_until_or_stop(ring, target)) break;
            const uint64_t now = rdtime();
            print_nox_line(now - start_ticks);
            if (stop_at != 0 && now >= stop_at) {
                printed_final = true;
                break;
            }
            next_report += refresh_ticks;
        }
        if (!printed_final && (g_sig_stop || stop_at != 0)) {
            // one final line for the last partial interval
            print_nox_line(rdtime() - start_ticks);
        }
    } else if (g_opt.mode == Mode::kOnce) {
        (void)wait_until_or_stop(ring, stop_at);
    } else {
        // Live 2D dashboard.
        char frame[32768];
        for (;;) {
            const uint64_t now = rdtime();
            Out out(frame, sizeof(frame));
            render_frame(out, now - start_ticks, true);
            flush_out(out);
            uint64_t target = next_report;
            if (stop_at != 0 && stop_at < target) target = stop_at;
            if (!wait_until_or_stop(ring, target)) break;
            if (stop_at != 0 && rdtime() >= stop_at) break;
            next_report += refresh_ticks;
        }
    }

    if (g_opt.mode == Mode::kOnce || g_opt.mode == Mode::kLive) {
        // Leave the final static snapshot on screen/log after stopping the workers.
        stop_workers();
        if (g_opt.mode == Mode::kOnce) {
            char frame[32768];
            Out out(frame, sizeof(frame));
            render_frame(out, rdtime() - start_ticks, false);
            flush_out(out);
        } else {
            char frame[32768];
            Out out(frame, sizeof(frame));
            render_frame(out, rdtime() - start_ticks, true);
            flush_out(out);
        }
    } else {
        stop_workers();
    }
    return 0;
}
