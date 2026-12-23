// First process of a Linux guest: fills volumes with files and symbolic links, for scripts/test-readonly-links.py and test-listings.py
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// The kernel command line names them as fill=<device>:<file system>, or as look=... to list the files on them; the modules are /0.ko, /1.ko, ...

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static int failed;

static void need(int ok, const char* what) {
    if (ok) return;
    printf("fill: %s: %s\n", what, strerror(errno));
    failed = 1;
}

static void put(const char* path, const char* text) {
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    need(fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text) && close(fd) == 0, path);
}

// Files that share their data: with this many, not all references fit into the item of the extent.
static void clone_files(void) {
    char name[32];
    int first = -1;
    need(mkdir("clones", 0755) == 0, "clones");
    for (int i = 0; i < 60; ++i) {
        snprintf(name, sizeof(name), "clones/%02d", i);
        const int fd = open(name, O_RDWR | O_CREAT | O_TRUNC, 0644);
        need(fd >= 0, name);
        for (int n = 0; i == 0 && n < 10000; ++n) need(dprintf(fd, "%07d\n", n) == 8, name);
        if (i == 0) first = fd;
        else need(ioctl(fd, FICLONE, first) == 0 && close(fd) == 0, name);
    }
    close(first);

    // Free space in many small pieces, for which Linux uses bitmaps
    char text[4096];
    memset(text, 'x', sizeof(text));
    need(mkdir("pieces", 0755) == 0, "pieces");
    for (int i = 0; i < 400; ++i) {
        snprintf(name, sizeof(name), "pieces/%03d", i);
        const int fd = open(name, O_WRONLY | O_CREAT, 0644);
        need(fd >= 0 && write(fd, text, sizeof(text)) == sizeof(text) && fsync(fd) == 0 && close(fd) == 0, name);
    }
    sync();
    for (int i = 0; i < 400; i += 2) {
        snprintf(name, sizeof(name), "pieces/%03d", i);
        need(unlink(name) == 0, name);
    }
}

static void fill(const char* type) {
    if (strcmp(type, "btrfs") == 0) return clone_files();
    char text[64], far[700] = "";
    const int links_too = strcmp(type, "exfat") != 0;
    snprintf(text, sizeof(text), "in %s\n", type);
    need(mkdir("d", 0755) == 0, "mkdir");
    put("d/f", text);
    put("d/gr\xc3\xbcn \xe2\x82\xac", "not ASCII\n");
    put("private", "of ann\n");
    for (int i = 0; i < 300; ++i) strcat(far, "./");
    strcat(far, "d/f");
    const char* const links[][2] = {
        {"d/f", "rel"}, {"d", "dir"}, {"/home/ann/public", "abs"}, {"../home/ann/public", "up"}, {"/tmp", "tmp"}, {"/", "root"},
        {"loop", "loop"}, {"nothing", "nowhere"}, {"private", "secret"}, {"dir/../rel", "twice"}, {far, "far"}, {"d/gr\xc3\xbcn \xe2\x82\xac", "utf8"},
    };
    for (size_t i = 0; i < sizeof(links) / sizeof(links[0]) && links_too; ++i) need(symlink(links[i][0], links[i][1]) == 0, links[i][1]);
    need(mkdir("many", 0755) == 0, "many");
    for (int i = 0; i < 700; ++i) {
        snprintf(text, sizeof(text), "many/a-long-file-name-that-fills-the-listing-%03d", i);
        put(text, "");
    }
    need(mkdir("many/zz-directory", 0755) == 0, "many");
    need(!links_too || (chown("private", 1000, 100) == 0 && chmod("private", 0600) == 0), "owner");
    const struct timespec times[2] = {{1700000000, 0}, {1700000000, 0}};
    need(utimensat(AT_FDCWD, "d/f", times, 0) == 0, "time");
}

// Opens each file by its name, which the file system has to find, and prints it.
static void look(char* path, size_t len) {
    struct stat st;
    if (stat(path, &st) != 0) return need(0, path);
    if (len > 1) printf("look: %s%s\n", path + 2, S_ISDIR(st.st_mode) ? "/" : "");
    DIR* const dir = S_ISDIR(st.st_mode) ? opendir(path) : NULL;
    for (struct dirent* e; dir && (e = readdir(dir));) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        snprintf(path + len, PATH_MAX - len, "/%s", e->d_name);
        look(path, strlen(path));
        path[len] = '\0';
    }
    if (dir) closedir(dir);
}

int main(void) {
    char path[32], line[4096] = "";
    for (int i = 0; snprintf(path, sizeof(path), "/%d.ko", i), access(path, F_OK) == 0; ++i) {
        const int fd = open(path, O_RDONLY);
        need(syscall(SYS_finit_module, fd, "", 0) == 0, path);
        close(fd);
    }
    mkdir("/dev", 0755), mkdir("/proc", 0755), mkdir("/v", 0755);
    need(mount("dev", "/dev", "devtmpfs", 0, "") == 0 && mount("proc", "/proc", "proc", 0, "") == 0, "mount");
    const int fd = open("/proc/cmdline", O_RDONLY);
    need(fd >= 0 && read(fd, line, sizeof(line) - 1) > 0, "command line");
    for (char* word = strtok(line, " \n"); word; word = strtok(NULL, " \n")) {
        char* const type = strchr(word, ':');
        const int fills = strncmp(word, "fill=", 5) == 0;
        if ((!fills && strncmp(word, "look=", 5) != 0) || !type) continue;
        *type = '\0';
        if (mount(word + 5, "/v", type + 1, 0, "") != 0) need(0, type + 1);
        else {
            need(chdir("/v") == 0, "chdir");
            char at[PATH_MAX] = ".";
            if (fills) fill(type + 1);
            else {
                if (strcmp(type + 1, "btrfs") == 0) put("by-linux", "Linux can write, too\n");
                look(at, 1);
            }
            need(chdir("/") == 0 && umount("/v") == 0, "umount");
        }
    }
    printf("fill: %s\n", failed ? "failed" : "done");
    fflush(stdout);
    sync();
    reboot(RB_AUTOBOOT);
    return 0;
}
