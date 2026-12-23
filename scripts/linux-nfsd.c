// First process of a Linux guest: an NFS server with a large directory, for scripts/test-nfs.py
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// It exports /export. The modules are /0.ko, /1.ko, ... The user network of QEMU has fixed addresses.

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <net/route.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static void need(int ok, const char* what) {
    if (!ok) printf("nfsd: %s: %s\n", what, strerror(errno));
}

static void put(const char* path, const char* text) {
    const int fd = open(path, O_WRONLY | O_CREAT, 0644);
    need(fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text), path);
    close(fd);
}

static void run(const char* const* argv) {
    const pid_t pid = fork();
    if (pid == 0) execv(argv[0], (char* const*)argv), _exit(127);
    int status = 0;
    need(waitpid(pid, &status, 0) == pid && status == 0, argv[0]);
}

static void address(int fd, struct ifreq* r, unsigned long op, const char* text) {
    struct sockaddr_in* const a = (struct sockaddr_in*)&r->ifr_addr;
    a->sin_family = AF_INET;
    inet_pton(AF_INET, text, &a->sin_addr);
    need(ioctl(fd, op, r) == 0, text);
}

static void up(int fd, const char* name) {
    struct ifreq r = {0};
    strcpy(r.ifr_name, name);
    r.ifr_flags = IFF_UP;
    need(ioctl(fd, SIOCSIFFLAGS, &r) == 0, name);
}

int main(void) {
    char path[96];
    for (int i = 0; snprintf(path, sizeof(path), "/%d.ko", i), access(path, F_OK) == 0; ++i) {
        const int fd = open(path, O_RDONLY);
        need(syscall(SYS_finit_module, fd, "", 0) == 0, path);
        close(fd);
    }
    static const char* const dirs[] = {"/dev", "/proc", "/run", "/tmp", "/var", "/var/lib", "/var/lib/nfs", "/var/lib/nfs/v4recovery", "/export"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) mkdir(dirs[i], 0755);
    need(mount("dev", "/dev", "devtmpfs", 0, "") == 0 && mount("proc", "/proc", "proc", 0, "") == 0 && mount("files", "/export", "tmpfs", 0, "") == 0, "mount");
    need(mount("nfsd", "/proc/fs/nfsd", "nfsd", 0, "") == 0, "nfsd");

    put("/export/file", "from Linux\n");
    mkdir("/export/many", 0755);
    for (int i = 0; i < 700; ++i) {
        snprintf(path, sizeof(path), "/export/many/a-long-file-name-that-fills-the-listing-%03d", i);
        put(path, "");
    }
    mkdir("/export/many/zz-directory", 0755);
    symlink("many", "/export/link");

    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r = {0};
    up(fd, "lo");
    strcpy(r.ifr_name, "eth0");
    address(fd, &r, SIOCSIFADDR, "10.0.2.15");
    address(fd, &r, SIOCSIFNETMASK, "255.255.255.0");
    up(fd, "eth0");
    close(fd);

    put("/etc/exports", ""), put("/var/lib/nfs/etab", ""), put("/var/lib/nfs/rmtab", "");
    put("/proc/fs/nfsd/nfsv4leasetime", "10"), put("/proc/fs/nfsd/nfsv4gracetime", "10");
    run((const char* const[]){"/usr/sbin/rpc.mountd", "--no-udp", "-N", "3", NULL});
    run((const char* const[]){"/usr/sbin/exportfs", "-o", "rw,insecure,no_root_squash,no_subtree_check,fsid=1", "*:/export", NULL});
    run((const char* const[]){"/usr/sbin/rpc.nfsd", "-N", "3", "2", NULL});
    printf("nfsd: ready\n");
    fflush(stdout);
    for (;;) wait(NULL), sleep(1);
}
