// First process of a Linux guest: fills volumes with files and symbolic links, for scripts/test-readonly-links.py, test-listings.py and test-btrfs-log.py
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// The kernel command line names them as fill=<device>:<file system>, or as look=... to list the files on them,
// fsync=... to change files on them at random until the power fails, drop=... to begin with the removal of a subvolume, or dump=... to print all there is in files; the modules are /0.ko, /1.ko, ...

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/btrfs.h>
#include <linux/falloc.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/xattr.h>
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

static void make_subvol(int top, const char* name) {
    struct btrfs_ioctl_vol_args args = {0};
    strcpy(args.name, name);
    need(ioctl(top, BTRFS_IOC_SUBVOL_CREATE, &args) == 0, name);
}

static void make_snapshot(int top, const char* source, const char* name, unsigned long long flags) {
    struct btrfs_ioctl_vol_args_v2 args = {.fd = open(source, O_RDONLY), .flags = flags};
    strcpy(args.name, name);
    need(ioctl(top, BTRFS_IOC_SNAP_CREATE_V2, &args) == 0, name);
    close((int)args.fd);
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
    if (strcmp(type, "btrfs") == 0) {
        clone_files();
        const int top = open(".", O_RDONLY);
        make_subvol(top, "sub");
        put("sub/file", "of Linux\n");
        need(mkdir("sub/d", 0755) == 0 && link("sub/file", "sub/d/link") == 0, "sub/d");
        make_snapshot(top, "sub", "frozen", BTRFS_SUBVOL_RDONLY);
        put("sub/file", "of Linux, later\n");
        make_snapshot(top, "sub", "copy-of-sub", 0);
        make_snapshot(top, ".", "all", 0);
        close(top);
        return;
    }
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

static void sync_path(const char* path) {
    const int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return;
    if (rand() % 4) fsync(fd);
    else fdatasync(fd);
    close(fd);
}

// Few names, so that operations meet: files 0 to 9 and directories a to c in the top directory, in "s" and "t", which are subvolumes, and in their directories.
static void random_path(char* path, int is_dir) {
    static const char* const tops[] = {"", "", "s/", "t/"};
    int len = sprintf(path, "%s", tops[rand() % 4]);
    if (rand() % 3) len += sprintf(path + len, "%c/", 'a' + rand() % 3);
    sprintf(path + len, "%c", is_dir ? 'a' + rand() % 3 : '0' + rand() % 10);
}

static void change_at_random(int count, int with_fsync) {
    static char data[70000];
    char path[64], other[64], name[32];
    for (int i = 0; i < count; ++i) {
        const int what = rand() % 20, is_dir = what >= 17 || (what >= 9 && rand() % 4 == 0);
        random_path(path, is_dir);
        random_path(other, is_dir);
        if (what < 7) {
            const int fd = open(path, O_RDWR | O_CREAT, 0600 + rand() % 0200);
            const int size = rand() % 3 ? rand() % 3000 : rand() % (int)sizeof(data);
            const off_t at = rand() % 3 ? lseek(fd, 0, SEEK_END) : rand() % 100000;
            for (int n = 0; n < size; ++n) data[n] = rand() % 5 ? (char)('a' + i % 26) : (char)rand();
            if (fd < 0) continue;
            (void)!pwrite(fd, data, size, at);
            if (rand() % 6 == 0) (void)!ftruncate(fd, rand() % 80000);
            if (rand() % 8 == 0) (void)!fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, rand() % 40000, rand() % 40000);
            if (rand() % 12 == 0) (void)!fallocate(fd, rand() % 2 ? FALLOC_FL_KEEP_SIZE : 0, rand() % 90000, rand() % 40000);
            close(fd);
        } else if (what < 9) {
            (void)!truncate(path, rand() % 3 ? rand() % 5000 : rand() % 90000);
        } else if (what < 12) {
            if (rename(path, other) == 0 && rand() % 2) strcpy(path, other);
        } else if (what == 12) {
            if (link(path, other) == 0 && rand() % 2) strcpy(path, other);
            for (int n = rand() % 5 ? 0 : 40; n > 0; --n) { // more names than fit into one item
                char many[300];
                snprintf(many, sizeof(many), "%.*s%0200d", (int)(strrchr(other, '/') ? strrchr(other, '/') + 1 - other : 0), other, rand() % 60);
                if (rand() % 3) (void)!link(path, many);
                else unlink(many);
            }
        } else if (what < 15) {
            if (is_dir) rmdir(path);
            else unlink(path);
            if (rand() % 2) *strrchr(strcpy(other, path[1] == '/' ? path : "./"), '/') = '\0', strcpy(path, other);
        } else if (what == 15) {
            snprintf(name, sizeof(name), "user.%d", rand() % 4);
            if (rand() % 3) setxattr(path, name, data, rand() % 200, 0);
            else removexattr(path, name);
            if (rand() % 3 == 0) setxattr(path, "btrfs.compression", rand() % 4 ? "zstd" : "none", 4, 0);
        } else if (what == 16) {
            if (rand() % 2) chmod(path, 0600 + rand() % 0200);
            else (void)!symlink(other, path);
        } else {
            mkdir(path, 0755);
        }
        if (with_fsync && rand() % 3 == 0) sync_path(path);
    }
}

static void prepare_and_change(void) {
    const int top = open(".", O_RDONLY);
    make_subvol(top, "s");
    change_at_random(150, 0);
    make_snapshot(top, "s", "t", 0);
    change_at_random(150, 1);
    syncfs(top); // not the volumes before, which are to keep their log
    change_at_random(20 + rand() % 200, 1);
}

// Large trees; while Linux removes one, the volume becomes read only, and it stores where it is
static void remove_subvol(int which) {
    struct btrfs_ioctl_vol_args args = {0};
    const int top = open(".", O_RDONLY);
    char name[64];
    make_subvol(top, "large");
    for (int i = 0; i < 40000; ++i) {
        snprintf(name, sizeof(name), "large/a-file-with-a-name-of-some-length-%05d", i);
        put(name, i % 8 ? "" : name);
        if (i == 15000) make_snapshot(top, "large", "half", 0);
    }
    make_snapshot(top, "large", "second", 0);
    for (int i = 0; i < 40000; i += 100) {
        snprintf(name, sizeof(name), "second/a-file-with-a-name-of-some-length-%05d", i);
        need(unlink(name) == 0, name);
    }
    syncfs(top);
    strcpy(args.name, which % 2 ? "large" : "second");
    need(ioctl(top, BTRFS_IOC_SNAP_DESTROY, &args) == 0, args.name);
    need(mount("", ".", NULL, MS_REMOUNT, "commit=1") == 0, "remount"); // wakes the thread that removes them
    usleep(250 * (which - 1));
    need(mount("", ".", NULL, MS_REMOUNT | MS_RDONLY, "") == 0, "read only");
    close(top);
}

static int by_name(const struct dirent** a, const struct dirent** b) { return strcmp((*a)->d_name, (*b)->d_name); }

static unsigned long long hash(unsigned long long sum, const char* data, size_t len) {
    for (size_t i = 0; i < len; ++i) sum = (sum ^ (unsigned char)data[i]) * 1099511628211ULL;
    return sum;
}

// A line for each file; those of a large directory only go into the sum "all".
static void dump(const char* volume, char* path, size_t len, unsigned long long* all) {
    static const unsigned long long kStart = 14695981039346656037ULL;
    static char data[65536], names[4096], line[PATH_MAX + 512];
    struct stat st;
    if (lstat(path, &st) != 0) return need(0, path);
    unsigned long long sum = kStart;
    const int fd = S_ISREG(st.st_mode) ? open(path, O_RDONLY) : -1;
    ssize_t n = S_ISLNK(st.st_mode) ? readlink(path, data, sizeof(data)) : 0;
    for (;; n = read(fd, data, sizeof(data))) {
        if (n > 0) sum = hash(sum, data, n);
        if (fd < 0 || (n == 0 && lseek(fd, 0, SEEK_CUR) >= st.st_size)) break;
        if (n < 0) {
            need(0, path);
            break;
        }
    }
    if (fd >= 0) close(fd);
    int used = snprintf(line, sizeof(line), "%s mode %o links %u size %lld blocks %lld inode %llu data %llx", path, st.st_mode, (unsigned)st.st_nlink, (long long)st.st_size,
           (long long)st.st_blocks, (unsigned long long)st.st_ino, sum);
    unsigned long long attributes = 0;
    n = llistxattr(path, names, sizeof(names));
    for (char* name = names; n > 0 && name < names + n; name += strlen(name) + 1) { // in no order
        const ssize_t size = lgetxattr(path, name, data, sizeof(data));
        attributes += hash(hash(kStart, name, strlen(name)), data, size > 0 ? size : 0);
    }
    used += snprintf(line + used, sizeof(line) - used, " attributes %llx", attributes);
    if (all) *all = hash(*all, line, used);
    else printf("dump %s: %s\n", volume, line);
    struct dirent** entries;
    const int count = S_ISDIR(st.st_mode) ? scandir(path, &entries, NULL, by_name) : 0;
    unsigned long long own = kStart;
    unsigned long long* const into = all || count < 1000 ? all : &own;
    for (int i = 0; i < count; ++i) {
        if (strcmp(entries[i]->d_name, ".") && strcmp(entries[i]->d_name, "..")) {
            snprintf(path + len, PATH_MAX - len, "/%s", entries[i]->d_name);
            dump(volume, path, strlen(path), into);
            path[len] = '\0';
        }
        free(entries[i]);
    }
    if (S_ISDIR(st.st_mode)) free(entries);
    if (into != all) printf("dump %s: %s has %d entries %llx\n", volume, path, count, own);
}

int main(void) {
    char path[32], line[4096] = "";
    int crash = 0, drops = 0;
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
        if (strncmp(word, "seed=", 5) == 0) srand((unsigned)atoi(word + 5));
        if (type && (strncmp(word, "fsync=", 6) == 0 || strncmp(word, "drop=", 5) == 0 || strncmp(word, "dump=", 5) == 0)) {
            const int breaks = word[0] == 'f';
            char at[PATH_MAX] = ".";
            char* const device = strchr(word, '=') + 1;
            *type = '\0';
            snprintf(path, sizeof(path), "/v/%s", strrchr(device, '/') + 1);
            mkdir(path, 0755);
            need(mount(device, path, type + 1, 0, breaks ? "commit=300" : "") == 0 && chdir(path) == 0, device);
            if (failed) break;
            crash |= breaks;
            if (word[0] == 'f') prepare_and_change();
            else if (word[1] == 'r') remove_subvol(++drops);
            else dump(device, at, 1, NULL);
            need(chdir("/") == 0 && (breaks || umount(path) == 0), "umount");
            continue;
        }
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
    if (!crash) sync();
    reboot(RB_AUTOBOOT);
    return 0;
}
