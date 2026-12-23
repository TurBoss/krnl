// chown and chgrp: change the owner and group of files
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/accounts.h"
#include "libc/dirent.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/sys/stat.h"
#include "libc/unistd.h"
#include "../libc/internal.h"

namespace {

struct Change {
    uint32_t uid = UINT32_MAX, gid = UINT32_MAX; // these leave the id as it is
    bool recursive = false;
};

// A directory is changed after its contents, which may need the rights of the old owner.
bool change(const char* path, const Change& to) {
    bool ok = true;
    struct stat st{};
    if (lstat(path, &st) != 0) {
        perror(path);
        return false;
    }
    if (S_ISLNK(st.st_mode) && to.recursive) return true; // it may lead anywhere
    if (to.recursive && S_ISDIR(st.st_mode)) {
        DIR* const dir = opendir(path);
        if (!dir) perror(path), ok = false;
        while (const dirent* e = dir ? readdir(dir) : nullptr) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            usr::Vec<char> name;
            ok = name.fmt("%s/%s", path, e->d_name) && name.push('\0') && change(name.data(), to) && ok;
        }
        if (dir) closedir(dir);
    }
    if (chown(path, to.uid, to.gid) == 0) return ok;
    perror(path);
    return false;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* const slash = argc ? strrchr(argv[0], '/') : nullptr;
    const bool group_only = argc && !strcmp(slash ? slash + 1 : argv[0], "chgrp");
    Change to;
    int i = 1;
    if (i < argc && !strcmp(argv[i], "-R")) to.recursive = true, ++i;
    if (argc - i < 2) {
        fprintf(stderr, group_only ? "usage: chgrp [-R] group file...\n" : "usage: chown [-R] [user][:group] file...\n");
        return 1;
    }
    usr::Accounts accounts;
    (void)accounts.load(krnl_libc::ring());
    char* user = group_only ? nullptr : argv[i];
    char* group = group_only ? argv[i] : strchr(argv[i], ':');
    if (!group_only && group) *group++ = '\0';
    usr::Account a;
    if (user && *user) {
        if (accounts.by_name(user, a)) to.uid = a.uid;
        else if (!usr::parse_id(user, to.uid)) return fprintf(stderr, "chown: no user %s\n", user), 1;
    }
    if (group && *group && !accounts.group_id(group, to.gid) && !usr::parse_id(group, to.gid))
        return fprintf(stderr, "chown: no group %s\n", group), 1;
    bool ok = true;
    for (++i; i < argc; ++i) ok = change(argv[i], to) && ok;
    return !ok;
}
