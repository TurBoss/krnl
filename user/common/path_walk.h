// Path lookup and the permissions of file operations, the same for all file servers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/access.h"
#include "common/vec.h"

namespace usr {

// Where a path leads. dir and name are those of its last component, behind symbolic links that were followed.
template <class Node> struct Walked {
    Node node{}; // if found
    Node dir{};
    bool has_dir = false; // not for the root, "." and ".."
    size_t len = 0;
    char name[abi::kNameMax + 1u];
};

constexpr uint32_t kMaxLinks = 40;

// Tree has: Node root(), bool is_dir(const Node&), bool same(const Node&, const Node&), Owner owner(const Node&) and
// int32_t lookup(const Node& dir, const char* name, size_t len, Node& out), which also gets "..".
// With symbolic links: bool is_link(const Node&), bool read_link(const Node&, Vec<char>&), const char* mount_point().
// Returns 0 if the path exists, kErrNoEnt with has_dir if only its last component is missing, or another error.
template <class Tree, class Node>
int32_t walk(Tree& tree, const Client& who, const char* path, size_t len, bool follow_last, Walked<Node>& out) {
    out.has_dir = false;
    Vec<char> linked; // what is left of the path after a symbolic link
    uint32_t links = 0;
    const char* p = path;
    const char* end = path + len;
    for (Node cur = tree.root();;) {
        while (p < end && *p == '/') ++p;
        if (p == end) {
            out.node = cur;
            return abi::kErrOk;
        }
        const char* const name = p;
        while (p < end && *p != '/') ++p;
        const size_t n = static_cast<size_t>(p - name);
        const char* rest = p;
        while (rest < end && *rest == '/') ++rest;
        out.has_dir = false;
        if (!tree.is_dir(cur)) return abi::kErrNoEnt;
        if (!who.may(tree.owner(cur), kMayExec)) return abi::kErrPerm;
        if (n == 1 && name[0] == '.') continue;
        if (n > abi::kNameMax) return abi::kErrNoEnt;
        if (rest == end && !(n == 2 && name[0] == '.' && name[1] == '.')) {
            out.dir = cur;
            out.has_dir = true;
            out.len = n;
            __builtin_memcpy(out.name, name, n);
            out.name[n] = '\0';
        }
        Node next{};
        const int32_t status = tree.lookup(cur, name, n, next);
        if (status < 0) return status;
        if constexpr (requires { tree.is_link(next); }) {
            if (tree.is_link(next) && (rest != end || follow_last)) {
                out.has_dir = false;
                Vec<char> target;
                if (++links > kMaxLinks || !tree.read_link(next, target) || target.empty()) return abi::kErrNoEnt;
                if (target[0] == '/') cur = tree.root();
                const char* const at = tree.mount_point();
                const size_t at_len = cstr_len(at);
                const bool below = target.size() >= at_len && __builtin_memcmp(target.data(), at, at_len) == 0 &&
                                   (target.size() == at_len || target[at_len] == '/');
                const size_t skip = below ? at_len : 0; // absolute targets name the mount point as well
                if (!target.push('/') || !target.append(rest, static_cast<size_t>(end - rest))) return abi::kErrNoMem;
                linked = static_cast<Vec<char>&&>(target);
                p = linked.data() + skip;
                end = linked.data() + linked.size();
                continue;
            }
        }
        cur = next;
    }
}

// The rest takes the result of walk() and returns 0 if the operation may go on. kOpen creates the file if it is missing.
template <class Tree, class Node>
int32_t may_create(Tree& tree, const Client& who, int32_t found, const Walked<Node>& at) {
    if (found == abi::kErrOk) return abi::kErrExists;
    if (found != abi::kErrNoEnt || !at.has_dir) return found;
    return who.may(tree.owner(at.dir), kMayWrite | kMayExec) ? abi::kErrOk : abi::kErrPerm;
}

template <class Tree, class Node>
int32_t may_open(Tree& tree, const Client& who, int32_t found, const Walked<Node>& at, uint64_t flags) {
    if (found == abi::kErrOk && !abi::must_create(static_cast<uint32_t>(flags)))
        return who.may_open(tree.owner(at.node), flags) ? abi::kErrOk : abi::kErrPerm;
    return found == abi::kErrOk || (flags & abi::kOpenCreate) != 0 ? may_create(tree, who, found, at) : found;
}

template <class Tree, class Node>
int32_t may_remove(Tree& tree, const Client& who, int32_t found, const Walked<Node>& at) {
    if (found != abi::kErrOk) return found;
    if (!at.has_dir) return abi::kErrInval;
    return who.may_remove(tree.owner(at.dir), tree.owner(at.node)) ? abi::kErrOk : abi::kErrPerm;
}

template <class Tree, class Node>
int32_t may_rename(Tree& tree, const Client& who, int32_t found, const Walked<Node>& from, int32_t to_found, const Walked<Node>& to) {
    int32_t status = may_remove(tree, who, found, from);
    if (status == abi::kErrOk)
        status = to_found == abi::kErrOk ? may_remove(tree, who, to_found, to) : may_create(tree, who, to_found, to);
    // Another parent directory changes the ".." of a directory.
    if (status == abi::kErrOk && tree.is_dir(from.node) && !tree.same(from.dir, to.dir) &&
        !who.may(tree.owner(from.node), kMayWrite)) status = abi::kErrPerm;
    return status;
}

// kOpen of a file system that never changes, or kStat with flags = 0
template <class Tree, class Node>
int32_t open_read_only(Tree& tree, const Client& who, const char* path, size_t len, uint64_t flags, Node& out) {
    Walked<Node> at;
    const int32_t found = walk(tree, who, path, len, true, at);
    const int32_t status = may_open(tree, who, found, at, flags);
    if (status == abi::kErrOk && found < 0) return abi::kErrPerm; // kOpenCreate
    if (status == abi::kErrOk) out = at.node;
    return status;
}

template <class Tree, class Node>
int32_t open_read_only(Tree& tree, const Client& who, const IpcPathView& path, uint64_t flags, Node& out) {
    return path.ok() ? open_read_only(tree, who, path.data(), path.len(), flags, out) : static_cast<int32_t>(abi::kErrInval);
}

} // namespace usr
