// Sector-exact disk check: concurrent raw reads and writes of a known pattern, also on disks that answer late
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// bench_disk <device> fill|check|run|batch <seed> [<processes> <blocks> <KiB per block> <sector of the page the data starts at>
// <1: no two pages in a row>]: "run" reads the blocks of <seed> and writes those of <seed> + 1 behind them, after a line on
// stdin. Overwrites the device.

#include "bench/bench_util.h"
#include "libc/fcntl.h"
#include "libc/stdlib.h"
#include "libc/sys/mman.h"
#include "libc/sys/wait.h"
#include "libc/time.h"

namespace {

uint64_t word_of(uint64_t seed, uint64_t sector, uint32_t i) {
    uint64_t x = (seed << 48) ^ (sector << 8) ^ i;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

void fill(uint64_t* buf, size_t bytes, uint64_t seed, uint64_t sector) {
    for (size_t i = 0; i < bytes / 8u; ++i) buf[i] = word_of(seed, sector + i / 64u, i % 64u);
}

bool same(const uint64_t* buf, size_t bytes, uint64_t seed, uint64_t sector) {
    for (size_t i = 0; i < bytes / 8u; ++i) {
        if (buf[i] != word_of(seed, sector + i / 64u, i % 64u)) return false;
    }
    return true;
}

uint64_t now_ms() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1000u + static_cast<uint64_t>(t.tv_nsec) / 1000000u;
}

// Requests of any size up to 256 KiB through shared memory, as the file systems send them; libc would split them
class Disk {
public:
    Disk(const char* path, size_t skew, bool scattered) : path_(path), skew_(skew), scattered_(scattered) {}

    bool open(size_t bytes) { // in the process that uses it
        usr::ring_init(ring_);
        fd_ = usr::p9_open(ring_, path_, abi::kOpenRead | abi::kOpenWrite);
        ctl_ = usr::p9_open(ring_, "/dev/blk0.ctl", abi::kOpenWrite);
        if (scattered_ && !make_holes(bytes + skew_)) return false;
        const int32_t id = usr::ring_call(ring_, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, static_cast<uint32_t>(bytes + skew_), 0, 0));
        shm_ = id > 0 ? static_cast<uint32_t>(id) : 0u;
        const uintptr_t at = shm_ ? usr::shm_map(ring_, shm_, static_cast<uint32_t>(bytes + skew_)) : 0u;
        data_ = at ? reinterpret_cast<uint64_t*>(at + skew_) : nullptr;
        return fd_ >= 0 && ctl_ >= 0 && data_;
    }
    uint64_t* data() { return data_; }

    bool transfer(bool writes, uint64_t at, size_t bytes) {
        abi::Sqe q = usr::make_sqe(writes ? abi::OpCode::kWrite : abi::OpCode::kRead, static_cast<uint32_t>(fd_), 0,
                                   static_cast<uint32_t>(bytes), 0, 0);
        q.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
        q.offset = skew_;
        q.aux[0] = shm_;
        q.aux[1] = at;
        return usr::call_service(ring_, q) == static_cast<int32_t>(bytes);
    }

    bool transfer_batch(bool writes, uint64_t base_at, size_t bytes, unsigned qd) {
        for (unsigned i = 0; i < qd; ++i) {
            abi::Sqe q = usr::make_sqe(writes ? abi::OpCode::kWrite : abi::OpCode::kRead, static_cast<uint32_t>(fd_), 0,
                                       static_cast<uint32_t>(bytes), 0, static_cast<uint64_t>(i + 1u));
            q.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
            q.offset = skew_ + static_cast<uint64_t>(i) * bytes;
            q.aux[0] = shm_;
            q.aux[1] = base_at + static_cast<uint64_t>(i) * bytes;
            usr::ring_push(ring_, q);
        }
        unsigned got = 0;
        bool ok = true;
        while (got < qd) {
            abi::sys_ring_enter(&ring_, 0);
            abi::Cqe cqe;
            while (usr::ring_pop_cqe(ring_, cqe)) {
                if (cqe.result != static_cast<int32_t>(bytes)) ok = false;
                ++got;
            }
        }
        return ok;
    }

    bool flush() {
        const char cmd[] = "sync";
        abi::Sqe q = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(ctl_), reinterpret_cast<uintptr_t>(cmd), sizeof(cmd) - 1u, 0, 0);
        q.flags = abi::kSqeFlagWaitReply;
        return usr::call_service(ring_, q) >= 0;
    }

private:
    // Frees every other page of a mapping, for the shared memory that comes next.
    static bool make_holes(size_t bytes) {
        const size_t all = 2u * bytes + 64u * 4096u;
        void* const m = mmap(nullptr, all, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) return false;
        memset(m, 1, all);
        for (size_t at = 0; at < all; at += 8192u)
            if (munmap(static_cast<char*>(m) + at, 4096u) != 0) return false;
        return true;
    }

    const char* path_;
    size_t skew_; // bytes before the data in the shared memory
    bool scattered_;
    abi::IoRing ring_{};
    int32_t fd_ = -1, ctl_ = -1;
    uint32_t shm_ = 0;
    uint64_t* data_ = nullptr;
};

// Returns whether all that the disk reported as done was right; a request that fails is only counted.
bool run(Disk& disk, bool writes, uint64_t seed, unsigned who, unsigned procs, unsigned blocks, size_t bytes) {
    uint64_t* buf = disk.data();
    unsigned good = 0, failed = 0, wrong = 0;
    uint64_t longest = 0;
    for (unsigned b = 0; b < blocks; ++b) {
        const uint64_t at = (static_cast<uint64_t>(b) * procs + who + (writes ? static_cast<uint64_t>(blocks) * procs : 0u)) * bytes;
        if (writes) fill(buf, bytes, seed + 1u, at / 512u);
        else memset(buf, 0x5A, bytes);
        const uint64_t t = now_ms();
        const bool done = disk.transfer(writes, at, bytes) && (!writes || disk.flush());
        const uint64_t took = now_ms() - t;
        if (took > longest) longest = took;
        if (!done) ++failed;
        else if (!writes && !same(buf, bytes, seed, at / 512u)) ++wrong;
        else ++good;
        if (writes && done) printf("wrote %llu\n", static_cast<unsigned long long>(at));
    }
    printf("%s %u: %u right, %u failed, %u WRONG, longest %llu ms\n", writes ? "write" : "read", who, good, failed, wrong,
           static_cast<unsigned long long>(longest));
    return wrong == 0;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const unsigned procs = argc > 4 ? static_cast<unsigned>(atoi(argv[4])) : 2u, blocks = argc > 5 ? static_cast<unsigned>(atoi(argv[5])) : 3u;
    const size_t bytes = (argc > 6 ? static_cast<size_t>(atoi(argv[6])) : 64u) * 1024u;
    const size_t skew = (argc > 7 ? static_cast<size_t>(atoi(argv[7])) : 0u) * 512u;
    if (argc < 4 || !procs || !blocks || !bytes || bytes > 262144u || skew >= 4096u) {
        printf("usage: bench_disk <device> fill|check|run|batch <seed> [<processes> <blocks> <KiB, at most 256> <sector of the page, 0 to 7> <1: scattered pages>]\n");
        return 2;
    }
    const uint64_t seed = static_cast<uint64_t>(atoi(argv[3]));
    Disk disk(argv[1], skew, argc > 8 && atoi(argv[8]) != 0);
    if (argv[2][0] == 'b') {
        const unsigned qd = procs > (abi::kRingCapacity - 1u) ? (abi::kRingCapacity - 1u) : procs;
        const size_t total_shm = static_cast<size_t>(qd) * bytes;
        if (total_shm + skew > 1024u * 1024u || !disk.open(total_shm)) return 2;
        unsigned failed = 0, wrong = 0;
        const uint64_t total_bytes = static_cast<uint64_t>(blocks) * total_shm;
        const uint64_t tw0 = bench::now_us();
        for (unsigned b = 0; b < blocks; ++b) {
            const uint64_t base = static_cast<uint64_t>(b) * total_shm;
            for (unsigned i = 0; i < qd; ++i) {
                fill(disk.data() + (static_cast<size_t>(i) * bytes) / 8u, bytes, seed, (base + static_cast<uint64_t>(i) * bytes) / 512u);
            }
            if (!disk.transfer_batch(true, base, bytes, qd)) ++failed;
        }
        if (!disk.flush()) ++failed;
        const uint64_t tw_us = bench::now_us() - tw0;

        const uint64_t tr0 = bench::now_us();
        for (unsigned b = 0; b < blocks; ++b) {
            const uint64_t base = static_cast<uint64_t>(b) * total_shm;
            if (!disk.transfer_batch(false, base, bytes, qd)) {
                ++failed;
            } else {
                for (unsigned i = 0; i < qd; ++i) {
                    if (!same(disk.data() + (static_cast<size_t>(i) * bytes) / 8u, bytes, seed, (base + static_cast<uint64_t>(i) * bytes) / 512u)) {
                        ++wrong;
                    }
                }
            }
        }
        const uint64_t tr_us = bench::now_us() - tr0;
        const uint64_t w_x10 = tw_us ? ((total_bytes >> 10) * 9766ULL) / tw_us : 0ULL;
        const uint64_t r_x10 = tr_us ? ((total_bytes >> 10) * 9766ULL) / tr_us : 0ULL;
        printf("batch qd=%u %lluKiB (%zuKiB/req): write=%llu.%llums (%llu.%llu MiB/s) read=%llu.%llums (%llu.%llu MiB/s) failed=%u wrong=%u\n",
               qd, static_cast<unsigned long long>(total_bytes >> 10), bytes >> 10,
               static_cast<unsigned long long>(tw_us / 1000u), static_cast<unsigned long long>((tw_us % 1000u) / 100u),
               static_cast<unsigned long long>(w_x10 / 10u), static_cast<unsigned long long>(w_x10 % 10u),
               static_cast<unsigned long long>(tr_us / 1000u), static_cast<unsigned long long>((tr_us % 1000u) / 100u),
               static_cast<unsigned long long>(r_x10 / 10u), static_cast<unsigned long long>(r_x10 % 10u),
               failed, wrong);
        return failed || wrong ? 1 : 0;
    }
    if (argv[2][0] != 'r') {
        if (!disk.open(bytes)) return 2;
        const bool writes = argv[2][0] == 'f';
        unsigned failed = 0, wrong = 0;
        for (uint64_t b = 0; b < static_cast<uint64_t>(procs) * blocks; ++b) {
            if (writes) fill(disk.data(), bytes, seed, b * bytes / 512u);
            if (!disk.transfer(writes, b * bytes, bytes)) ++failed, printf("failed at sector %llu\n", static_cast<unsigned long long>(b * bytes / 512u));
            else if (!writes && !same(disk.data(), bytes, seed, b * bytes / 512u)) ++wrong;
        }
        if (writes && !disk.flush()) ++failed;
        printf("%s: %u blocks failed, %u with other data\n", argv[2], failed, wrong);
        return failed || wrong ? 1 : 0;
    }

    int gate[2], up[2];
    if (pipe(gate) != 0 || pipe(up) != 0) return 2;
    for (unsigned who = 0; who < procs; ++who) {
        if (fork() != 0) continue;
        close(gate[1]);
        char c = disk.open(bytes) ? '+' : '-';
        (void)write(up[1], &c, 1);
        if (c == '-') _exit(2);
        (void)read(gate[0], &c, 1); // ends when the parent closes the pipe
        const bool reads_ok = run(disk, false, seed, who, procs, blocks, bytes);
        const bool writes_ok = run(disk, true, seed, who, procs, blocks, bytes);
        fflush(stdout);
        _exit(reads_ok && writes_ok ? 0 : 1);
    }
    for (unsigned i = 0; i < procs; ++i) {
        char c = '-';
        if (read(up[0], &c, 1) != 1 || c != '+') {
            printf("bench_disk: FAILED, %s does not open\n", argv[1]);
            return 2;
        }
    }
    printf("ready\n");
    fflush(stdout);
    char line[8];
    (void)read(0, line, sizeof(line));
    close(gate[0]);
    close(gate[1]);
    int bad = 0, st = 0;
    while (wait(&st) > 0) bad |= st;
    printf("bench_disk: %s\n", bad ? "FAILED" : "passed");
    return bad ? 1 : 0;
}
