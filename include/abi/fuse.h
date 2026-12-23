// FUSE protocol 7.31, as VirtIO file systems use it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

constexpr uint32_t kFuseMajor = 7, kFuseMinor = 31;
constexpr uint64_t kFuseRoot = 1; // node of the root directory

enum FuseOp : uint32_t {
    kFuseLookup = 1,
    kFuseForget = 2, // without an answer
    kFuseGetattr = 3,
    kFuseSetattr = 4,
    kFuseReadlink = 5,
    kFuseSymlink = 6,
    kFuseMknod = 8,
    kFuseMkdir = 9,
    kFuseUnlink = 10,
    kFuseRmdir = 11,
    kFuseRename = 12,
    kFuseLink = 13,
    kFuseOpen = 14,
    kFuseRead = 15,
    kFuseWrite = 16,
    kFuseStatfs = 17,
    kFuseRelease = 18,
    kFuseFsync = 20,
    kFuseFlush = 25,
    kFuseInit = 26,
    kFuseOpendir = 27,
    kFuseReaddir = 28,
    kFuseReleasedir = 29,
    kFuseFsyncdir = 30,
    kFuseCreate = 35,
    kFuseDestroy = 38,
    kFuseBatchForget = 42, // without an answer
    kFuseReaddirplus = 44,
    kFuseRename2 = 45,
};

struct FuseInHeader {
    uint32_t len, opcode;
    uint64_t unique, nodeid;
    uint32_t uid, gid, pid, padding;
};
struct FuseOutHeader {
    uint32_t len;
    int32_t error; // negative errno of Linux
    uint64_t unique;
};

struct FuseAttr {
    uint64_t ino, size, blocks, atime, mtime, ctime;
    uint32_t atimensec, mtimensec, ctimensec, mode, nlink, uid, gid, rdev, blksize, flags;
};
struct FuseEntryOut {
    uint64_t nodeid, generation, entry_valid, attr_valid; // seconds for which the guest may keep them
    uint32_t entry_valid_nsec, attr_valid_nsec;
    FuseAttr attr;
};
struct FuseAttrOut {
    uint64_t attr_valid;
    uint32_t attr_valid_nsec, dummy;
    FuseAttr attr;
};

constexpr uint32_t kFuseAsyncRead = 1u << 0, kFuseAtomicOTrunc = 1u << 3, kFuseBigWrites = 1u << 5, kFuseDoReaddirplus = 1u << 13, kFuseReaddirplusAuto = 1u << 14,
                   kFuseNoOpenSupport = 1u << 17, kFuseParallelDirops = 1u << 18, kFuseMaxPages = 1u << 22, kFuseCacheSymlinks = 1u << 23;
constexpr uint32_t kFuseOpenKeepCache = 1u << 1, kFuseOpenCacheDir = 1u << 3, kFuseOpenNoFlush = 1u << 5; // FuseOpenOut::open_flags
struct FuseInitIn {
    uint32_t major, minor, max_readahead, flags;
};
struct FuseInitOut {
    uint32_t major, minor, max_readahead, flags;
    uint16_t max_background, congestion_threshold;
    uint32_t max_write, time_gran;
    uint16_t max_pages, map_alignment;
    uint32_t flags2, unused[7];
};

constexpr uint32_t kFuseSetMode = 1, kFuseSetUid = 2, kFuseSetGid = 4, kFuseSetSize = 8, kFuseSetAtime = 16, kFuseSetMtime = 32, kFuseSetFh = 64, kFuseSetAtimeNow = 128, kFuseSetMtimeNow = 256;
struct FuseSetattrIn {
    uint32_t valid, padding;
    uint64_t fh, size, lock_owner, atime, mtime, ctime;
    uint32_t atimensec, mtimensec, ctimensec, mode, unused4, uid, gid, unused5;
};

struct FuseOpenIn {
    uint32_t flags, open_flags;
};
struct FuseOpenOut {
    uint64_t fh;
    uint32_t open_flags, padding;
};
struct FuseCreateIn { // and a name; the answer is a FuseEntryOut and a FuseOpenOut
    uint32_t flags, mode, umask, open_flags;
};
struct FuseMkdirIn { // and a name
    uint32_t mode, umask;
};
struct FuseMknodIn { // and a name
    uint32_t mode, rdev, umask, padding;
};
struct FuseRenameIn { // and two names
    uint64_t newdir;
};
constexpr uint32_t kFuseRenameNoReplace = 1;
struct FuseRename2In { // and two names
    uint64_t newdir;
    uint32_t flags, padding;
};
struct FuseReadIn { // also of directories; for a write the data follow
    uint64_t fh, offset;
    uint32_t size, read_flags;
    uint64_t lock_owner;
    uint32_t flags, padding;
};
struct FuseWriteOut {
    uint32_t size, padding;
};
struct FuseReleaseIn {
    uint64_t fh;
    uint32_t flags, release_flags;
    uint64_t lock_owner;
};
struct FuseFsyncIn {
    uint64_t fh;
    uint32_t fsync_flags, padding;
};
struct FuseForgetIn {
    uint64_t nlookup;
};
struct FuseBatchForgetIn { // and the nodes
    uint32_t count, dummy;
};
struct FuseForgetOne {
    uint64_t nodeid, nlookup;
};
struct FuseStatfsOut {
    uint64_t blocks, bfree, bavail, files, ffree;
    uint32_t bsize, namelen, frsize, padding, spare[6];
};
struct FuseDirent { // and the name, up to a multiple of 8 bytes; with kFuseReaddirplus a FuseEntryOut before it
    uint64_t ino, off;
    uint32_t namelen, type;
};

static_assert(sizeof(FuseInHeader) == 40 && sizeof(FuseOutHeader) == 16 && sizeof(FuseAttr) == 88 && sizeof(FuseEntryOut) == 128 && sizeof(FuseAttrOut) == 104);
static_assert(sizeof(FuseInitOut) == 64 && sizeof(FuseSetattrIn) == 88 && sizeof(FuseReadIn) == 40 && sizeof(FuseStatfsOut) == 80 && sizeof(FuseDirent) == 24);

} // namespace abi
