// The init of a Linux guest that does what the lines of /commands say: programs, and a few own ones for logical volumes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <linux/fs.h>
#include <unistd.h>

enum { BLOCK = 4096 };

static void load_modules(void) {
    for (int i = 0;; ++i) {
        char name[32];
        snprintf(name, sizeof(name), "/%d.ko", i);
        const int fd = open(name, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return;
        if (syscall(SYS_finit_module, fd, "", 0) && errno != EEXIST) printf("%s: %s\n", name, strerror(errno));
        close(fd);
    }
}

// Each block of 4 KiB: its number, the seed, and words that follow from both
static void pattern(uint64_t* block, uint64_t number, uint64_t seed) {
    uint64_t x = number * 0x9e3779b97f4a7c15u ^ seed * 0xff51afd7ed558ccdu;
    block[0] = number;
    block[1] = seed;
    for (int i = 2; i < BLOCK / 8; ++i) x = x * 6364136223846793005u + 1442695040888963407u, block[i] = x ^ x >> 29;
}

// fill <device> <seed> [step]: every step-th block. dump <device> <any>: how many blocks have no such pattern or cannot be read, and a hash of all
static int blocks(int argc, char** argv, int write_them) {
    const int fd = argc > 2 ? open(argv[1], (write_them ? O_RDWR : O_RDONLY) | O_DIRECT) : -1;
    uint64_t bytes = 0;
    if (fd < 0 || ioctl(fd, BLKGETSIZE64, &bytes)) return printf("%s: %s\n", argc > 1 ? argv[1] : "?", strerror(errno)), 1;
    uint64_t* data;
    uint64_t want[BLOCK / 8];
    if (posix_memalign((void**)&data, BLOCK, BLOCK)) return 1;
    const uint64_t seed = strtoull(argv[2], 0, 0), step = argc > 3 ? strtoull(argv[3], 0, 0) : 1;
    uint64_t bad = 0, first = 0, errors = 0, hash = 1469598103934665603u;
    for (uint64_t n = 0; n < bytes / BLOCK; n += write_them ? step : 1) {
        if (write_them) {
            pattern(data, n, seed);
            if (pwrite(fd, data, BLOCK, (off_t)(n * BLOCK)) != BLOCK) return printf("write %s %llu: %s\n", argv[1], (unsigned long long)n, strerror(errno)), 1;
            continue;
        }
        if (pread(fd, data, BLOCK, (off_t)(n * BLOCK)) != BLOCK) {
            ++errors;
            continue;
        }
        pattern(want, data[0], data[1]);
        if (data[0] != n || memcmp(want, data, BLOCK)) {
            if (!bad++) first = n;
        }
        for (int i = 0; i < BLOCK / 8; ++i) hash = (hash ^ data[i]) * 1099511628211u;
    }
    if (write_them) {
        if (fsync(fd)) return printf("fsync %s: %s\n", argv[1], strerror(errno)), 1;
    } else {
        printf("dump %s: %llu blocks, %llu strange, first %llu, %llu unreadable, hash %016llx\n", argv[1], (unsigned long long)(bytes / BLOCK),
               (unsigned long long)bad, (unsigned long long)first, (unsigned long long)errors, (unsigned long long)hash);
    }
    return close(fd) != 0;
}

// copy <from> <to>: until one of them ends
static int copy(const char* from, const char* to) {
    static char data[1 << 20];
    const int in = open(from, O_RDONLY), out = open(to, O_WRONLY);
    ssize_t n = -1, w = 0;
    while (in >= 0 && out >= 0 && (n = read(in, data, sizeof(data))) > 0 && (w = write(out, data, (size_t)n)) == n) {}
    const int bad = n < 0 || (n && w < 0 && errno != ENOSPC) || fsync(out);
    if (bad) printf("copy %s %s: %s\n", from, to, strerror(errno));
    close(in), close(out);
    return bad;
}

static int run(char* line) {
    char* argv[64];
    int argc = 0;
    for (char* w = strtok(line, " \t\n"); w && argc < 63; w = strtok(0, " \t\n")) argv[argc++] = w;
    argv[argc] = 0;
    if (!argc) return 0;
    if (!strcmp(argv[0], "fill")) return blocks(argc, argv, 1);
    if (!strcmp(argv[0], "dump")) return blocks(argc, argv, 0);
    if (!strcmp(argv[0], "copy") && argc > 2) return copy(argv[1], argv[2]);
    if (!strcmp(argv[0], "crash")) reboot(RB_AUTOBOOT);
    if (!strcmp(argv[0], "cat") && argc > 1) {
        char b[4096];
        const int fd = open(argv[1], O_RDONLY);
        for (ssize_t n; fd >= 0 && (n = read(fd, b, sizeof(b))) > 0;) (void)!write(1, b, (size_t)n);
        return fd < 0;
    }
    if (!strcmp(argv[0], "sleep") && argc > 1) return usleep((useconds_t)(atof(argv[1]) * 1e6));
    const pid_t child = fork();
    if (!child) {
        char* env[] = {"PATH=/", "LVM_SUPPRESS_FD_WARNINGS=1", 0};
        execve(argv[0], argv, env);
        _exit(127);
    }
    int status = 0;
    waitpid(child, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

int main(void) {
    setvbuf(stdout, 0, _IONBF, 0);
    mkdir("/dev", 0755), mkdir("/proc", 0755), mkdir("/sys", 0755), mkdir("/run", 0755), mkdir("/etc", 0755), mkdir("/tmp", 01777);
    mount("dev", "/dev", "devtmpfs", 0, 0);
    mount("proc", "/proc", "proc", 0, 0);
    mount("sys", "/sys", "sysfs", 0, 0);
    load_modules();
    FILE* f = fopen("/commands", "r");
    char line[1024];
    while (f && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\n")] = 0;
        printf("$ %s\n", line);
        const int status = run(line);
        if (status) printf("exit status %d\n", status);
    }
    printf("commands: done\n");
    sync();
    reboot(RB_POWER_OFF);
    return 0;
}
