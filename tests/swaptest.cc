// End-to-end swap subsystem test: swapon, reclaim/swap-out, demand swap-in, fork, munmap, swapoff
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/ring.h"
#include "common/ring_client.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include <stdint.h>
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/mman.h"
#include "libc/sys/swap.h"
#include "libc/sys/wait.h"
#include "libc/unistd.h"

namespace {

bool read_proc(const char* path, char* buf, size_t cap) {
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    const ssize_t n = read(fd, buf, cap - 1u);
    close(fd);
    if (n < 0) return false;
    buf[n] = '\0';
    return true;
}

uint64_t parse_kv(const char* text, const char* key) {
    const char* p = strstr(text, key);
    if (!p) return 0;
    p += strlen(key);
    return static_cast<uint64_t>(strtoull(p, nullptr, 10));
}

bool create_swapfile(const char* path, size_t bytes) {
    const int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0600);
    if (fd < 0) {
        fprintf(stderr, "swaptest: open %s failed (errno=%d)\n", path, errno);
        return false;
    }
    static uint8_t zero[4096];
    memset(zero, 0, sizeof(zero));
    size_t written = 0;
    while (written < bytes) {
        const size_t chunk = (bytes - written < sizeof(zero)) ? (bytes - written) : sizeof(zero);
        const ssize_t n = write(fd, zero, chunk);
        if (n <= 0) {
            fprintf(stderr, "swaptest: write %s failed at %zu (errno=%d)\n", path, written, errno);
            close(fd);
            return false;
        }
        written += static_cast<size_t>(n);
    }
    close(fd);
    return true;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* path = (argc >= 2) ? argv[1] : "/swaptest.img";
    const bool is_blk = strncmp(path, "/dev/blk", 8) == 0;
    constexpr size_t kSwapBytes = 8u * 1024u * 1024u; // 8 MiB (fits on test-disk.img)

    if (!is_blk) {
        printf("swaptest: creating %zu MiB swapfile %s\n", kSwapBytes >> 20, path);
        if (!create_swapfile(path, kSwapBytes)) return 1;
        if (swapon(path, 0) != 0) {
            fprintf(stderr, "swaptest: swapon(%s) failed (errno=%d)\n", path, errno);
            unlink(path);
            return 1;
        }
    } else {
        const int fd = open(path, O_RDWR | O_EXCL);
        if (fd < 0) {
            fprintf(stderr, "swaptest: open(%s) failed (errno=%d)\n", path, errno);
            return 1;
        }
        abi::IoRing ring{};
        usr::ring_init(ring);
        abi::Sqe sq = usr::make_sqe(abi::OpCode::kSwap, static_cast<uint32_t>(fd),
                                    reinterpret_cast<uintptr_t>(path), static_cast<uint32_t>(strlen(path)),
                                    abi::kSwapOn, 1);
        sq.offset = 32u * 1024u * 1024u;
        const int32_t rc = usr::ring_call(ring, sq);
        close(fd);
        if (rc != 0) {
            fprintf(stderr, "swaptest: kSwapOn(%s) failed (err=%d)\n", path, static_cast<int>(rc));
            return 1;
        }
    }

    char info[1024];
    if (!read_proc("/proc/swaps", info, sizeof(info))) {
        fprintf(stderr, "swaptest: failed to read /proc/swaps\n");
        return 1;
    }
    printf("swaptest: /proc/swaps after swapon:\n%s", info);

    if (!read_proc("/proc/meminfo", info, sizeof(info))) {
        fprintf(stderr, "swaptest: failed to read /proc/meminfo\n");
        return 1;
    }
    const uint64_t free_pg = parse_kv(info, "free_pages=");
    const uint64_t sw_tot = parse_kv(info, "swap_total=");
    printf("swaptest: free_pages=%llu swap_total=%llu\n",
           static_cast<unsigned long long>(free_pg), static_cast<unsigned long long>(sw_tot));
    if (sw_tot == 0) {
        fprintf(stderr, "swaptest: swap_total is 0!\n");
        return 1;
    }

    // Allocate enough anonymous memory to push free_pages below the reclaim watermark and trigger swap-out.
    size_t target_pages = static_cast<size_t>(free_pg) + 256u;
    if (target_pages > 8192u) target_pages = 8192u; // cap at 32 MiB for quick test
    const size_t map_bytes = target_pages * 4096u;
    printf("swaptest: mapping %zu pages (%zu KiB) to exercise swap\n", target_pages, map_bytes >> 10);

    auto* buf = static_cast<uint32_t*>(mmap(nullptr, map_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
    if (buf == MAP_FAILED) {
        fprintf(stderr, "swaptest: mmap(%zu) failed (errno=%d)\n", map_bytes, errno);
        (void)swapoff(path);
        if (!is_blk) unlink(path);
        return 1;
    }

    // Touch every page with a unique deterministic pattern.
    for (size_t p = 0; p < target_pages; ++p) {
        uint32_t* pg = buf + p * 1024u;
        pg[0] = static_cast<uint32_t>(p ^ 0xA5A55A5Au);
        pg[511] = static_cast<uint32_t>((p * 2654435761u) ^ 0x13579BDFu);
        pg[1023] = static_cast<uint32_t>(~p);
    }

    if (read_proc("/proc/meminfo", info, sizeof(info))) {
        printf("swaptest: after write: free_pages=%llu swap_free=%llu swap_out=%llu swap_in=%llu\n",
               static_cast<unsigned long long>(parse_kv(info, "free_pages=")),
               static_cast<unsigned long long>(parse_kv(info, "swap_free=")),
               static_cast<unsigned long long>(parse_kv(info, "swap_out=")),
               static_cast<unsigned long long>(parse_kv(info, "swap_in=")));
    }

    // Verify all pages (triggers demand swap-in for swapped-out pages).
    for (size_t p = 0; p < target_pages; ++p) {
        const uint32_t* pg = buf + p * 1024u;
        const uint32_t e0 = static_cast<uint32_t>(p ^ 0xA5A55A5Au);
        const uint32_t e1 = static_cast<uint32_t>((p * 2654435761u) ^ 0x13579BDFu);
        const uint32_t e2 = static_cast<uint32_t>(~p);
        if (pg[0] != e0 || pg[511] != e1 || pg[1023] != e2) {
            fprintf(stderr, "swaptest: DATA MISMATCH at page %zu: got (%x,%x,%x) expected (%x,%x,%x)\n",
                    p, pg[0], pg[511], pg[1023], e0, e1, e2);
            return 1;
        }
    }

    if (read_proc("/proc/meminfo", info, sizeof(info))) {
        printf("swaptest: after verify: free_pages=%llu swap_free=%llu swap_out=%llu swap_in=%llu\n",
               static_cast<unsigned long long>(parse_kv(info, "free_pages=")),
               static_cast<unsigned long long>(parse_kv(info, "swap_free=")),
               static_cast<unsigned long long>(parse_kv(info, "swap_out=")),
               static_cast<unsigned long long>(parse_kv(info, "swap_in=")));
    }

    // Fork test with potentially swapped pages.
    const pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "swaptest: fork failed (errno=%d)\n", errno);
        return 1;
    }
    if (pid == 0) {
        // Child verifies a stride of pages and exits.
        for (size_t p = 0; p < target_pages; p += 17u) {
            const uint32_t* pg = buf + p * 1024u;
            if (pg[0] != static_cast<uint32_t>(p ^ 0xA5A55A5Au)) _exit(2);
        }
        _exit(0);
    }
    int wstatus = 0;
    if (waitpid(pid, &wstatus, 0) < 0 || !WIFEXITED(wstatus) || WEXITSTATUS(wstatus) != 0) {
        fprintf(stderr, "swaptest: child failed (status=%d)\n", wstatus);
        return 1;
    }

    // Unmap the big buffer so swapoff has plenty of free RAM to pull any remaining pages back.
    if (munmap(buf, map_bytes) != 0) {
        fprintf(stderr, "swaptest: munmap failed\n");
        return 1;
    }

    if (swapoff(path) != 0) {
        fprintf(stderr, "swaptest: swapoff failed (errno=%d)\n", errno);
        if (!is_blk) unlink(path);
        return 1;
    }

    if (!is_blk) unlink(path);
    printf("swaptest: PASS!\n");
    return 0;
}
