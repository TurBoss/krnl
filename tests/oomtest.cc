// Memory on demand: a heap larger than the memory, and the end of the process that uses all of it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/proc_value.h"
#include "libc/fcntl.h"
#include "libc/signal.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/wait.h"
#include "libc/unistd.h"

namespace {

constexpr size_t kChunk = 16u << 20;
size_t g_page, g_chunks; // so many chunks are twice the free memory
int g_failed = 0;

void check(bool ok, const char* what) {
    printf("oomtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    g_failed += !ok;
}

uint64_t free_pages() {
    char text[512]{};
    uint64_t n = 0;
    if (readfile(AT_FDCWD, "/proc/meminfo", text, sizeof(text) - 1u, 0) > 0) (void)usr::proc_value(text, "free_pages", n);
    return n;
}

// Runs f(chunk) for memory after memory in a process of its own; returns whether that was killed.
template <class F> bool ends(F&& f) {
    fflush(stdout);
    const pid_t child = fork();
    if (child == 0) {
        for (size_t i = 0; i < g_chunks; ++i)
            if (auto* p = static_cast<uint8_t*>(malloc(kChunk)); !p || !f(p)) _exit(1);
        _exit(0);
    }
    int status = 0;
    if (child < 0 || waitpid(child, &status, 0) != child) return false;
    if (!WIFSIGNALED(status)) printf("oomtest: status 0x%x\n", static_cast<unsigned>(status));
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
}

} // namespace

extern "C" int main() {
    g_page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    const uint64_t before = free_pages();
    g_chunks = static_cast<size_t>(before * g_page / kChunk) * 2u + 2u;

    auto** const all = static_cast<uint8_t**>(calloc(g_chunks, sizeof(uint8_t*)));
    bool ok = before != 0 && all, zero = true;
    size_t count = 0;
    for (size_t i = 0; ok && i < g_chunks; ++i) {
        auto* p = static_cast<uint8_t*>(i & 1u ? calloc(1, kChunk) : malloc(kChunk));
        ok = p != nullptr;
        if (!ok) break;
        all[count++] = p;
        if (i & 1u) zero = zero && p[0] == 0 && p[kChunk / 2u] == 0 && p[kChunk - 1u] == 0;
        p[kChunk / 2u] = 1;
    }
    const uint64_t used = before - free_pages();
    printf("oomtest: %zu MiB of heap with %llu MiB free, %llu pages used\n", count * (kChunk >> 20),
           static_cast<unsigned long long>(before * g_page >> 20), static_cast<unsigned long long>(used));
    check(ok && used < before / 8u, "a heap larger than the memory");
    for (size_t i = 0; i < count; ++i) free(all[i]);
    free(all);

    constexpr size_t kDirty = 1u << 20;
    if (auto* p = static_cast<uint8_t*>(malloc(kDirty))) memset(p, 0xAA, kDirty), free(p);
    const auto* clean = static_cast<const uint8_t*>(calloc(1, kDirty));
    for (size_t i = 0; clean && i < kDirty; ++i) zero = zero && clean[i] == 0;
    check(clean && zero, "calloc gives zeroes");

    check(ends([](uint8_t* p) {
              for (size_t i = 0; i < kChunk; i += g_page) p[i] = 1;
              return true;
          }), "the process that uses all memory is killed");
    const int fd = open("/dev/zero", O_RDONLY);
    check(ends([fd](uint8_t* p) {
              for (size_t i = 0; i < kChunk; i += 65536u)
                  if (read(fd, p + i, 65536u) != 65536) return false;
              return true;
          }), "and the one that lets the kernel use it");
    close(fd);

    char text[64]{};
    const int file = open("/oomtest.tmp", O_RDWR | O_CREAT | O_TRUNC, 0600);
    check(file >= 0 && write(file, "alive", 5) == 5 && lseek(file, 0, SEEK_SET) == 0 && read(file, text, sizeof(text)) == 5 && !strcmp(text, "alive"), "the file system goes on");
    close(file), unlink("/oomtest.tmp");
    check(free_pages() + before / 8u > before, "its memory is free again");
    printf("oomtest: %s\n", g_failed ? "FAIL" : "PASS");
    return g_failed != 0;
}
