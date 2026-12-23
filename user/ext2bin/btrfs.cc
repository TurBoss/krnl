// Subvolumes and snapshots of a mounted btrfs volume, made by its server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/ring_client.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/stat.h"
#include "libc/unistd.h"

namespace {

int usage() {
    fprintf(stderr, "usage: btrfs subvolume create path...\n"
                    "       btrfs subvolume snapshot [-r] source target\n"
                    "       btrfs subvolume delete path...\n"
                    "       btrfs subvolume list path\n");
    return 1;
}

int fail(const char* path, const char* why) {
    fprintf(stderr, "btrfs: %s: %s\n", path, why);
    return 1;
}

// A path as the server knows it, and the mount point. The last component may be missing.
struct Place {
    char path[abi::kPathMax];
    char mount[abi::kPathMax];

    bool find(const char* name, bool is_dir) {
        char dir[abi::kPathMax], back[abi::kPathMax];
        size_t len = strlen(name);
        while (len > 1 && name[len - 1] == '/') --len;
        if (len == 0 || len >= sizeof(dir) || !getcwd(back, sizeof(back))) return false;
        size_t leaf = is_dir ? len : 0;
        for (size_t i = 0; !is_dir && i < len; ++i) {
            if (name[i] == '/') leaf = i + 1;
        }
        memcpy(dir, name, leaf);
        dir[leaf] = '\0';
        if (chdir(leaf ? dir : ".") != 0) return false;
        const bool ok = getcwd(path, sizeof(path)) != nullptr;
        if (chdir(back) != 0 || !ok) return false;

        abi::IoRing ring;
        usr::ring_init(ring);
        auto sq = usr::make_sqe(abi::OpCode::kStat, 0, reinterpret_cast<uintptr_t>(path), static_cast<uint32_t>(strlen(path)), abi::kStatMount, 1);
        sq.aux[0] = reinterpret_cast<uintptr_t>(mount);
        sq.aux[1] = sizeof(mount);
        if (usr::ring_call(ring, sq) < 0) return false;
        const size_t at = strlen(path), rest = len - leaf;
        if (rest == 0) return true;
        const bool slash = at > 0 && path[at - 1] != '/';
        if (at + slash + rest >= sizeof(path)) return false;
        if (slash) path[at] = '/';
        memcpy(path + at + slash, name + leaf, rest);
        path[at + slash + rest] = '\0';
        return true;
    }
};

int open_control(const char* mount, int flags) {
    char path[abi::kPathMax];
    const int len = snprintf(path, sizeof(path), "%s/.ctl", strcmp(mount, "/") ? mount : "");
    return len < 0 || static_cast<size_t>(len) >= sizeof(path) ? -1 : open(path, flags);
}

int command(const char* mount, const char* name, const char* first, const char* second) {
    static char line[2 * abi::kPathMax + 32];
    size_t len = 0;
    const char* const words[] = {name, first, second};
    for (const char* const word : words) {
        if (!word) continue;
        if (len) line[len++] = '\0';
        memcpy(line + len, word, strlen(word));
        len += strlen(word);
    }
    const int fd = open_control(mount, O_WRONLY);
    if (fd < 0) return fail(mount, "not a btrfs volume");
    const bool ok = write(fd, line, len) == static_cast<ssize_t>(len);
    const int error = errno;
    close(fd);
    return ok ? 0 : fail(second ? second : first, strerror(error));
}

int snapshot(int argc, char** argv) {
    static Place from, to;
    bool is_read_only = false;
    if (argc > 0 && !strcmp(argv[0], "-r")) is_read_only = true, --argc, ++argv;
    if (argc != 2) return usage();
    if (!from.find(argv[0], true)) return fail(argv[0], strerror(errno));
    char target[abi::kPathMax];
    const char* name = argv[1];
    struct stat st;
    if (stat(name, &st) == 0 && S_ISDIR(st.st_mode)) { // into it, with the name of the source
        const char* const leaf = strrchr(from.path, '/');
        const int len = snprintf(target, sizeof(target), "%s/%s", name, leaf ? leaf + 1 : from.path);
        if (len < 0 || static_cast<size_t>(len) >= sizeof(target)) return fail(name, "name too long");
        name = target;
    }
    if (!to.find(name, false)) return fail(name, strerror(errno));
    if (strcmp(from.mount, to.mount)) return fail(name, "not on the volume of the source");
    return command(from.mount, is_read_only ? "snapshot-ro" : "snapshot", from.path, to.path);
}

int list(const char* path) {
    static Place at;
    if (!at.find(path, true)) return fail(path, strerror(errno));
    const int fd = open_control(at.mount, O_RDONLY);
    if (fd < 0) return fail(at.mount, "not a btrfs volume");
    char part[4096];
    bool first = true, is_btrfs = true; // the first line is about the volume
    ssize_t n = 0;
    for (bool start = true; (n = read(fd, part, sizeof(part))) > 0; start = false) {
        if (start) is_btrfs = n > 6 && !strncmp(part, "btrfs ", 6);
        for (ssize_t i = 0; is_btrfs && i < n; ++i) {
            if (!first) putchar(part[i]);
            if (part[i] == '\n') first = false;
        }
    }
    close(fd);
    return n < 0 ? fail(at.mount, strerror(errno)) : is_btrfs ? 0 : fail(at.mount, "not a btrfs volume");
}

} // namespace

extern "C" int main(int argc, char** argv) {
    static Place at;
    if (argc < 4 || strncmp(argv[1], "subvolume", strlen(argv[1])) || !argv[1][0]) return usage();
    const char* const what = argv[2];
    if (!strcmp(what, "snapshot")) return snapshot(argc - 3, argv + 3);
    if (!strcmp(what, "list")) return argc == 4 ? list(argv[3]) : usage();
    const bool create = !strcmp(what, "create");
    if (!create && strcmp(what, "delete")) return usage();
    int status = 0;
    for (int i = 3; i < argc; ++i) {
        status |= at.find(argv[i], false) ? command(at.mount, create ? "subvolume" : "delete", at.path, nullptr) : fail(argv[i], strerror(errno));
    }
    return status;
}
