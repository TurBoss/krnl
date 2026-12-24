// Which files get compressed data: the property "btrfs.compression" and the flags of inodes, as in Linux
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "btrfs.h"

namespace btrfs {

inline constexpr char kCompressionProperty[] = "btrfs.compression"; // an extended attribute
constexpr size_t kCompressionPropertyLen = sizeof(kCompressionProperty) - 1u;

inline BtrfsKey BtrfsFs::compression_key(uint64_t ino) {
    return BtrfsKey{ino, kKeyXattrItem, btrfs_name_hash(kCompressionProperty, kCompressionPropertyLen)};
}

// The value of the property, empty without it
inline bool BtrfsFs::read_compression(const BtrfsInode& n, usr::Vec<char>& value) {
    usr::Vec<uint8_t> item;
    value.clear();
    if (!read_item(tree_of(n), compression_key(n.ino), item)) return true;
    (void)each_entry(item.data(), item.size(), [&](const uint8_t* entry, size_t len, const uint8_t* name, size_t name_len) {
        if (!is_name(name, name_len, kCompressionProperty, kCompressionPropertyLen)) return true;
        const size_t head = kDirItemHeaderSize + name_len;
        (void)value.append(reinterpret_cast<const char*>(entry) + head, len - head);
        return false;
    });
    return !value.failed();
}

inline bool BtrfsFs::write_compression(const BtrfsInode& n, const char* value, size_t len) {
    TreeRoot& tree = tree_of(n);
    const BtrfsKey key = compression_key(n.ino);
    usr::Vec<uint8_t> old, item;
    if (read_item(tree, key, old)) {
        (void)each_entry(old.data(), old.size(), [&](const uint8_t* entry, size_t size, const uint8_t* name, size_t name_len) { // others with the same hash stay
            return is_name(name, name_len, kCompressionProperty, kCompressionPropertyLen) || item.append(entry, size);
        });
    }
    if (len != 0) {
        const size_t at = item.size();
        if (!item.resize(at + kDirItemHeaderSize + kCompressionPropertyLen + len)) return abort_changes("no memory");
        uint8_t* const p = item.data() + at;
        wr_le64(p + kDirTransid, generation);
        wr_le16(p + kDirDataLen, static_cast<uint16_t>(len));
        wr_le16(p + kDirNameLen, static_cast<uint16_t>(kCompressionPropertyLen));
        p[kDirType] = kFtXattr;
        __builtin_memcpy(p + kDirItemHeaderSize, kCompressionProperty, kCompressionPropertyLen);
        __builtin_memcpy(p + kDirItemHeaderSize + kCompressionPropertyLen, value, len);
    }
    if (item.failed()) return abort_changes("no memory");
    if (item.empty()) return old.empty() || remove_item(tree, key);
    return change_item(tree, key, item.data(), static_cast<uint32_t>(item.size()));
}

// "zstd", "none", or nothing to remove the property. Data that is there already stays as it is.
inline bool BtrfsFs::set_compression(BtrfsInode& n, const char* value, size_t len) {
    const bool zstd = len == 4u && __builtin_memcmp(value, "zstd", 4) == 0, none = len == 4u && __builtin_memcmp(value, "none", 4) == 0;
    if (!can_change(n) || n.is_symlink || (len != 0 && !zstd && !none) || (zstd && !may_compress(n)) || !make_room()) return false;
    n.flags = (n.flags & ~(kInodeCompress | kInodeNoCompress)) | (zstd ? kInodeCompress : none ? kInodeNoCompress : 0u);
    n.ctime_sec = now_sec();
    n.ctime_nsec = 0;
    ++n.sequence;
    if (zstd) add_incompat(kIncompatCompressZstd);
    return write_inode_item(n) && write_compression(n, value, len);
}

// A new inode has the property and the flags of its directory.
inline bool BtrfsFs::inherit_compression(const BtrfsInode& dir, const BtrfsInode& n) {
    usr::Vec<char> value;
    if ((dir.flags & (kInodeCompress | kInodeNoCompress)) == 0 || n.is_symlink) return true;
    return (read_compression(dir, value) || abort_changes("no memory")) && (value.empty() || write_compression(n, value.data(), value.size()));
}

} // namespace btrfs
