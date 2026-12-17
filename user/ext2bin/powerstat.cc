// powerstat: power and idle states of the CPU over some seconds, from the counters of /dev/intel-power
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/time.h"
#include "libc/unistd.h"

#include <stdint.h>

namespace {

constexpr char kPath[] = "/dev/intel-power";

struct Snapshot {
    char* text = nullptr;
    uint64_t us = 0;

    bool take() {
        free(text);
        text = nullptr;
        const int fd = open(kPath, O_RDONLY);
        if (fd < 0) return false;
        size_t cap = 4096, n = 0;
        text = static_cast<char*>(malloc(cap));
        while (text) {
            const ssize_t r = read(fd, text + n, cap - n - 1);
            if (r <= 0) {
                if (r < 0) n = 0;
                break;
            }
            const size_t got = strnlen(text + n, static_cast<size_t>(r));
            n += got;
            if (got < static_cast<size_t>(r)) break;
            if (cap - n > 1) continue;
            char* more = static_cast<char*>(realloc(text, cap *= 2));
            if (!more) free(text);
            text = more;
        }
        const int error = errno;
        close(fd);
        errno = error;
        timespec t{};
        clock_gettime(CLOCK_MONOTONIC, &t);
        us = static_cast<uint64_t>(t.tv_sec) * 1000000u + static_cast<uint64_t>(t.tv_nsec / 1000);
        if (text) text[n] = '\0';
        return n != 0;
    }
};

// devmgr starts the drivers when its list is read for the first time.
bool take_after_start(Snapshot& s) {
    const int fd = open("/dev/drivers", O_RDONLY);
    if (fd < 0) return false;
    char first[64];
    (void)read(fd, first, sizeof(first));
    close(fd);
    for (int i = 0; i < 20; ++i, usleep(50000)) if (s.take()) return true;
    return false;
}

struct Field {
    const char *key, *value;
    size_t key_len, value_len;
    bool is(const char* k) const { return strlen(k) == key_len && memcmp(k, key, key_len) == 0; }
    uint64_t number() const { return strtoull(value, nullptr, 10); }
};

// Takes the next key=value of the line at p.
bool next_field(const char*& p, Field& f) {
    while (*p == ' ') ++p;
    f.key = p;
    while (*p && *p != ' ' && *p != '\n' && *p != '=') ++p;
    if (*p != '=') return false;
    f.key_len = static_cast<size_t>(p - f.key);
    f.value = ++p;
    while (*p && *p != ' ' && *p != '\n') ++p;
    f.value_len = static_cast<size_t>(p - f.value);
    return true;
}

bool find(const char* line, const char* key, Field& f) {
    while (next_field(line, f)) if (f.is(key)) return true;
    return false;
}

const char* next_line(const char* p) {
    p = strchr(p, '\n');
    return p ? p + 1 : "";
}

// The power limits of a package, and what holds the clocks back at this moment.
void show_limits(const char* line) {
    static constexpr const char* kLimits[][2] = {{"pl1_mw", "pl1_us"}, {"pl2_mw", "pl2_us"}};
    Field f, time;
    const char* sep = "          power limits:";
    for (const auto& l : kLimits) {
        if (!find(line, l[0], f) || !find(line, l[1], time)) continue;
        const double s = static_cast<double>(time.number()) / 1e6;
        printf("%s %.1f W over %.3g %s", sep, static_cast<double>(f.number()) / 1000.0, s < 1.0 ? s * 1000.0 : s, s < 1.0 ? "ms" : "s");
        sep = ",";
    }
    if (*sep == ',') printf(find(line, "pl_locked", f) && f.number() ? " (locked)\n" : "\n");
    sep = "          held back by:";
    for (const char* p = line; next_field(p, f);) {
        if (f.key_len < 4 || memcmp(f.key, "by_", 3) != 0) continue;
        printf("%s %.*s %.*s", sep, static_cast<int>(f.key_len - 3), f.key + 3, static_cast<int>(f.value_len), f.value);
        sep = ",";
    }
    if (*sep == ',') printf("\n");
}

// Both snapshots have the same lines, one for each package and core.
void show(const char* a, const char* b, double seconds) {
    for (; *a && *b; a = next_line(a), b = next_line(b)) {
        Field f, old;
        const bool package = find(b, "package", f);
        if (!package && !find(b, "core", f)) continue;
        printf("%s %u", package ? "package" : "  core", static_cast<unsigned>(f.number()));
        Field tsc, shift;
        const double cycles = find(b, "tsc", tsc) && find(a, "tsc", old) ? static_cast<double>(tsc.number() - old.number()) : 0.0;
        if (find(b, "shift", shift)) {
            const double joule = 1.0 / static_cast<double>(1ull << (shift.number() & 63u));
            for (const char* p = b; next_field(p, f);) {
                if (f.key_len < 3 || memcmp(f.key, "e_", 2) != 0) continue;
                char key[32];
                snprintf(key, sizeof(key), "%.*s", static_cast<int>(f.key_len), f.key);
                if (!find(a, key, old)) continue;
                const uint32_t units = static_cast<uint32_t>(f.number() - old.number()); // the counter has 32 bits
                printf("  %s %.3f W", key + 2, units * joule / seconds);
            }
            if (find(b, "tdp_mw", f)) printf("  (TDP %.1f W)", static_cast<double>(f.number()) / 1000.0);
            printf("\n        ");
        }
        double rest = 100.0;
        bool any = false;
        for (const char* p = b; cycles > 0 && next_field(p, f);) {
            char key[8];
            if (f.key[0] != 'c' || f.key_len >= sizeof(key) || f.key[1] < '0' || f.key[1] > '9') continue;
            snprintf(key, sizeof(key), "%.*s", static_cast<int>(f.key_len), f.key);
            if (!find(a, key, old)) continue;
            const double share = 100.0 * static_cast<double>(f.number() - old.number()) / cycles;
            rest -= share;
            any = true;
            printf("  %s %.1f %%", key, share);
        }
        if (any) printf("  other %.1f %%\n", rest);
        else printf("  no counters of idle states\n");
        show_limits(b);
        if (!find(b, "limit", f)) continue;
        printf("          deepest state allowed: %.*s", static_cast<int>(f.value_len), f.value);
        if (find(b, "locked", f)) printf(f.number() ? " (locked)" : " (not locked)");
        static constexpr const char* kMore[] = {"demote", "undemote"};
        for (const char* key : kMore)
            if (find(b, key, f)) printf(", %s %.*s", key, static_cast<int>(f.value_len), f.value);
        printf("\n");
    }
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const bool raw = argc == 2 && strcmp(argv[1], "-u") == 0;
    const double seconds = argc > 1 && !raw ? strtod(argv[1], nullptr) : 5.0;
    const long rounds = argc > 2 ? strtol(argv[2], nullptr, 10) : 1;
    if (argc > 3 || !(seconds >= 0.1 && seconds <= 1000.0) || rounds < 1) {
        fprintf(stderr, "usage: powerstat [seconds [rounds]] | -u\n"
                        "Power and the share of time in each idle state. -u prints the counters.\n");
        return 2;
    }
    Snapshot s[2];
    if (!s[0].take() && !(errno == ENOENT && take_after_start(s[0]))) {
        fprintf(stderr, errno == EPERM || errno == EACCES ? "powerstat: only for the superuser\n"
                                                          : "powerstat: no %s, the CPU is not supported\n", kPath);
        return 1;
    }
    if (raw) {
        fputs(s[0].text, stdout);
        return 0;
    }
    for (long i = 0; i < rounds; ++i) {
        usleep(static_cast<uint32_t>(seconds * 1e6));
        Snapshot &a = s[i % 2], &b = s[(i + 1) % 2];
        if (!b.take()) return 1;
        const double took = static_cast<double>(b.us - a.us) / 1e6;
        printf("%.1f s\n", took);
        show(a.text, b.text, took);
        fflush(stdout);
    }
    return 0;
}
