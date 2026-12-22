// swapon: enable swap space on a block device or swap file, or show /proc/swaps
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/ring.h"
#include "common/ring_client.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/swap.h"
#include "libc/unistd.h"

namespace {

int show_swaps() {
    const int fd = open("/proc/swaps", O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "swapon: cannot open /proc/swaps\n");
        return 1;
    }
    char buf[1024];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        (void)write(1, buf, static_cast<size_t>(n));
    }
    close(fd);
    return 0;
}

uint64_t parse_size(const char* s) {
    char* end = nullptr;
    unsigned long long v = strtoull(s, &end, 10);
    if (!end || end == s) return 0;
    if (*end == 'k' || *end == 'K') v <<= 10;
    else if (*end == 'm' || *end == 'M') v <<= 20;
    else if (*end == 'g' || *end == 'G') v <<= 30;
    else if (*end != '\0') return 0;
    return static_cast<uint64_t>(v);
}

} // namespace

extern "C" int main(int argc, char** argv) {
    if (argc <= 1 || (argc == 2 && (strcmp(argv[1], "-s") == 0 || strcmp(argv[1], "--show") == 0))) {
        return show_swaps();
    }
    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        fprintf(stderr, "usage: swapon [-s] <device-or-file> [size]\n");
        return 0;
    }
    const char* path = argv[1];
    if (argc >= 3) {
        const uint64_t bytes = parse_size(argv[2]);
        if (bytes < 8192u) {
            fprintf(stderr, "swapon: invalid size '%s'\n", argv[2]);
            return 1;
        }
        const bool is_blk = strncmp(path, "/dev/blk", 8) == 0;
        const int fd = open(path, O_RDWR | (is_blk ? O_EXCL : 0));
        if (fd < 0) {
            fprintf(stderr, "swapon: open %s failed (errno=%d)\n", path, errno);
            return 1;
        }
        abi::IoRing ring{};
        usr::ring_init(ring);
        abi::Sqe sq = usr::make_sqe(abi::OpCode::kSwap, static_cast<uint32_t>(fd),
                                    reinterpret_cast<uintptr_t>(path), static_cast<uint32_t>(strlen(path)),
                                    abi::kSwapOn, 1);
        sq.offset = bytes;
        const int32_t rc = usr::ring_call(ring, sq);
        close(fd);
        if (rc != 0) {
            fprintf(stderr, "swapon: %s failed (err=%d)\n", path, static_cast<int>(rc));
            return 1;
        }
        return 0;
    }
    if (swapon(path, 0) != 0) {
        fprintf(stderr, "swapon: %s failed (errno=%d)\n", path, errno);
        return 1;
    }
    return 0;
}
