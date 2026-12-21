// Checks that busy tasks are spread over idle cores before sibling threads share one
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/wait.h"
#include "libc/unistd.h"

namespace {

// Whole file as a string; the caller frees it.
char* slurp(const char* path) {
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return nullptr;
    size_t n = 0, cap = 4096;
    char* buf = static_cast<char*>(malloc(cap));
    while (buf) {
        const ssize_t r = read(fd, buf + n, cap - n - 1);
        if (r <= 0) break;
        n += static_cast<size_t>(r);
        if (cap - n > 1024) continue;
        char* grown = static_cast<char*>(realloc(buf, cap *= 2));
        if (!grown) free(buf);
        buf = grown;
    }
    if (buf) buf[n] = '\0';
    close(fd);
    return buf;
}

bool field(const char* line, const char* key, unsigned& out) {
    const char* p = strstr(line, key);
    if (!p) return false;
    out = static_cast<unsigned>(strtoul(p + strlen(key), nullptr, 0));
    return true;
}

struct Cpu { unsigned id, package, die, core, node; };

bool same_core(const Cpu& a, const Cpu& b) {
    return a.package == b.package && a.die == b.die && a.core == b.core && a.node == b.node;
}

// CPU a task last ran on, from its "#pid:name(S,c=N," entry.
bool task_cpu(const char* top, pid_t pid, unsigned& cpu) {
    char tag[24];
    snprintf(tag, sizeof(tag), "#%d:", static_cast<int>(pid));
    const char* p = strstr(top, tag);
    return p && field(p, ",c=", cpu);
}

} // namespace

// Exit code: 0 spread, 1 shared a core, 2 error, 3 no SMT or too few cores to tell.
extern "C" int main() {
    size_t cap = 4096, len = 0;
    char* topo = static_cast<char*>(malloc(cap));
    if (!topo) return 2;
    for (unsigned idx = 0;; ++idx) {
        char path[48];
        snprintf(path, sizeof(path), "/dev/cpu/cpu%u/topology", idx);
        char* one = slurp(path);
        if (!one) break;
        const size_t n = strlen(one);
        if (len + n + 1 > cap) {
            cap = (len + n + 1) * 2;
            char* grown = static_cast<char*>(realloc(topo, cap));
            if (!grown) { free(one); free(topo); return 2; }
            topo = grown;
        }
        memcpy(topo + len, one, n);
        len += n;
        topo[len] = '\0';
        free(one);
    }
    if (len == 0) { free(topo); return 2; }
    size_t lines = 0;
    for (const char* p = topo; *p; ++p) lines += *p == '\n';
    Cpu* cpus = static_cast<Cpu*>(calloc(lines ? lines : 1, sizeof(Cpu)));
    if (!cpus) return 2;
    size_t n = 0, cores = 0;
    for (char* p = topo; *p && n < lines; ++n) {
        char* end = strchr(p, '\n');
        if (!end) break;
        *end = '\0';
        Cpu& c = cpus[n];
        if (!field(p, "cpu=", c.id) || !field(p, "package=", c.package) || !field(p, "die=", c.die) ||
            !field(p, " core=", c.core) || !field(p, "node=", c.node)) return 2;
        bool first = true;
        for (size_t i = 0; i < n; ++i) first = first && !same_core(cpus[i], c);
        cores += first;
        p = end + 1;
    }
    if (cores == n || cores < 3) return 3;

    // One core stays free for this task and the servers; more workers than a few add nothing.
    const size_t workers = cores - 1 < 6 ? cores - 1 : 6;
    pid_t pid[6];
    for (size_t i = 0; i < workers; ++i) {
        pid[i] = fork();
        if (pid[i] == 0) {
            for (;;) asm volatile("" ::: "memory");
        }
        if (pid[i] < 0) return 2;
    }
    constexpr int kSamples = 10;
    int spread = 0;
    usleep(300000);
    for (int s = 0; s < kSamples; ++s) {
        usleep(50000);
        char* top = slurp("/proc/top");
        const Cpu* on[6]{};
        bool ok = top != nullptr;
        for (size_t i = 0; ok && i < workers; ++i) {
            unsigned id = 0;
            ok = task_cpu(top, pid[i], id);
            for (size_t k = 0; k < n; ++k) if (cpus[k].id == id) on[i] = &cpus[k];
            ok = ok && on[i];
            for (size_t j = 0; ok && j < i; ++j) ok = !same_core(*on[i], *on[j]);
        }
        spread += ok;
        free(top);
    }
    for (size_t i = 0; i < workers; ++i) {
        kill(pid[i], 9);
        waitpid(pid[i], nullptr, 0);
    }
    return spread >= kSamples - 2 ? 0 : 1;
}
