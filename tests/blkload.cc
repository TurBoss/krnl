// Write load and check for the test of blk-srv recovery: a file or a block device of a pattern given by a seed.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/block_dev.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

constexpr size_t kChunk = 4096;

void fill(uint8_t* buf, uint64_t seed, uint64_t at) {
    uint64_t x = (seed + 1u) * 0x9E3779B97F4A7C15ull ^ at;
    for (size_t i = 0; i < kChunk; i += 8) {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        memcpy(buf + i, &x, 8);
    }
}

int usage() {
    puts("usage: blkload write|check <file> <KiB> <seed> [sync]\n"
         "       blkload devwrite|devcheck <device> <KiB> <seed>: through BlockDev, flushed only at the end");
    return 2;
}

// Small writes, which blk-srv acknowledges from its cache
int device(const char* path, bool write, uint64_t chunks, uint64_t seed) {
    usr::BlockDev d;
    if (!d.open_or_tell("blkload", path, write)) return 1;
    static uint8_t want[kChunk], got[kChunk];
    for (uint64_t c = 0; c < chunks; ++c) {
        fill(want, seed, c * kChunk);
        const bool ok = write ? d.write(c * kChunk, want, kChunk) : d.read(c * kChunk, got, kChunk) && memcmp(got, want, kChunk) == 0;
        if (!ok) return printf("blkload: %s %s at %llu\n", path, write ? "write failed" : "differs", static_cast<unsigned long long>(c * kChunk)), 1;
    }
    if (!d.finish()) return printf("blkload: flush of %s failed\n", path), 1;
    if (d.link.reconnects()) printf("blkload: %u new servers\n", d.link.reconnects());
    return 0;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    if (argc < 5 || argc > 6) return usage();
    const uint64_t chunks = strtoull(argv[3], nullptr, 10) * 1024u / kChunk, seed = strtoull(argv[4], nullptr, 10);
    if (!strcmp(argv[1], "devwrite") || !strcmp(argv[1], "devcheck")) return device(argv[2], argv[1][3] == 'w', chunks, seed);
    const bool write = !strcmp(argv[1], "write");
    if (!write && strcmp(argv[1], "check")) return usage();
    const bool sync_each = argc == 6 && !strcmp(argv[5], "sync");
    const int fd = open(argv[2], write ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY, 0644);
    if (fd < 0) return printf("blkload: %s cannot be opened\n", argv[2]), 1;
    static uint8_t want[kChunk], got[kChunk];
    for (uint64_t c = 0; c < chunks; ++c) {
        fill(want, seed, c * kChunk);
        if (write) {
            if (::write(fd, want, kChunk) != static_cast<ssize_t>(kChunk)) return printf("blkload: write of %s failed at %llu\n", argv[2], static_cast<unsigned long long>(c * kChunk)), 1;
            if (sync_each && fsync(fd) != 0) return printf("blkload: fsync of %s failed at %llu\n", argv[2], static_cast<unsigned long long>(c * kChunk)), 1;
        } else if (::read(fd, got, kChunk) != static_cast<ssize_t>(kChunk) || memcmp(got, want, kChunk) != 0) {
            return printf("blkload: %s differs at %llu\n", argv[2], static_cast<unsigned long long>(c * kChunk)), 1;
        }
    }
    if (write && fsync(fd) != 0) return printf("blkload: fsync of %s failed\n", argv[2]), 1;
    close(fd);
    return 0;
}
