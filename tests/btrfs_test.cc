// Host unit test for single-device Btrfs CoW read/write engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdint.h>
#include <string>
#include <vector>

#include "usr/usr.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void  free(void* p) { std::free(p); }
} // namespace usr

#define KRNL_LRU_CACHE_HOST_TEST
#include "btrfs.h"

using abi::rd_le32;
using abi::rd_le64;
using abi::wr_le16;
using abi::wr_le32;
using abi::wr_le64;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            std::exit(1);                                                                \
        }                                                                                \
    } while (0)

namespace {

struct RamDisk {
    std::vector<uint8_t> data;
    uint64_t sync_count = 0;
    uint64_t clock_sec = 1700000000ULL;
    std::string last_log;
};

bool ram_read(void* ctx, uint64_t off, uint8_t* out, size_t len) {
    auto* d = static_cast<RamDisk*>(ctx);
    if (off + len > d->data.size()) return false;
    std::memcpy(out, d->data.data() + off, len);
    return true;
}

bool ram_write(void* ctx, uint64_t off, const uint8_t* src, size_t len) {
    auto* d = static_cast<RamDisk*>(ctx);
    if (off + len > d->data.size()) return false;
    std::memcpy(d->data.data() + off, src, len);
    return true;
}

bool ram_sync(void* ctx) {
    auto* d = static_cast<RamDisk*>(ctx);
    ++d->sync_count;
    return true;
}

uint64_t ram_now(void* ctx) {
    auto* d = static_cast<RamDisk*>(ctx);
    return ++d->clock_sec;
}

void ram_log(void* ctx, const char* msg) {
    auto* d = static_cast<RamDisk*>(ctx);
    if (msg) d->last_log = msg;
}

btrfs::BtrfsBlockIo make_io(RamDisk& d, bool writable = true) {
    return btrfs::BtrfsBlockIo{
        &d,
        ram_read,
        writable ? ram_write : nullptr,
        ram_sync,
        ram_now,
        ram_log,
    };
}

// Helper to construct a spec-compliant single-device minimal Btrfs image in RAM.
struct ImageCfg {
    size_t   disk_size = 16u * 1024u * 1024u;
    uint32_t sectorsize = 4096u;
    uint32_t nodesize = 4096u;
    uint16_t csum_type = btrfs::kCsumTypeCrc32c;
    bool     dup_metadata = false;
    uint64_t num_devices = 1ULL;
    uint64_t compat_ro = 0ULL;
    bool     fs_tree_known = true;     // in the extent tree
    uint64_t log_root = 0ULL;
};

struct LeafItem {
    btrfs::BtrfsKey      key;
    std::vector<uint8_t> data;
};

void build_leaf(uint8_t* dst, uint32_t nodesize, uint16_t csum_type,
                const uint8_t fsid[16], const uint8_t chunk_uuid[16],
                uint64_t logical, uint64_t owner, uint64_t gen,
                const std::vector<LeafItem>& items) {
    std::memset(dst, 0, nodesize);
    std::memcpy(dst + 0x20, fsid, 16);
    wr_le64(dst + 0x30, logical);
    wr_le64(dst + 0x38, btrfs::kHeaderFlagWritten | btrfs::kHeaderBackrefRev1);
    std::memcpy(dst + 0x40, chunk_uuid, 16);
    wr_le64(dst + 0x50, gen);
    wr_le64(dst + 0x58, owner);
    wr_le32(dst + 0x60, static_cast<uint32_t>(items.size()));
    dst[0x64] = 0u;

    uint32_t end_off = nodesize - static_cast<uint32_t>(btrfs::kHeaderSize);
    for (size_t i = 0; i < items.size(); ++i) {
        end_off -= static_cast<uint32_t>(items[i].data.size());
        uint8_t* ip = dst + btrfs::kHeaderSize + i * btrfs::kItemSize;
        btrfs::write_key(ip, items[i].key);
        wr_le32(ip + 17, end_off);
        wr_le32(ip + 21, static_cast<uint32_t>(items[i].data.size()));
        if (!items[i].data.empty()) {
            std::memcpy(dst + btrfs::kHeaderSize + end_off, items[i].data.data(), items[i].data.size());
        }
    }
    btrfs::stamp_csum(csum_type, dst, nodesize);
}

std::vector<uint8_t> make_chunk_item(uint64_t length, uint64_t type,
                                     const std::vector<uint64_t>& stripe_phys) {
    std::vector<uint8_t> out(btrfs::kChunkHeaderSize + stripe_phys.size() * btrfs::kStripeSize, 0);
    wr_le64(out.data() + 0x00, length);
    wr_le64(out.data() + 0x08, btrfs::kExtentTreeObjectId);
    wr_le64(out.data() + 0x10, 65536ULL); // stripe_len
    wr_le64(out.data() + 0x18, type);
    wr_le32(out.data() + 0x20, 4096u);
    wr_le32(out.data() + 0x24, 4096u);
    wr_le32(out.data() + 0x28, 4096u);
    wr_le16(out.data() + 0x2C, static_cast<uint16_t>(stripe_phys.size()));
    wr_le16(out.data() + 0x2E, 1u);
    for (size_t i = 0; i < stripe_phys.size(); ++i) {
        uint8_t* sp = out.data() + btrfs::kChunkHeaderSize + i * btrfs::kStripeSize;
        wr_le64(sp + 0x00, 1ULL); // devid = 1
        wr_le64(sp + 0x08, stripe_phys[i]);
    }
    return out;
}

std::vector<uint8_t> make_root_item(uint64_t bytenr, uint64_t dirid, uint64_t gen, uint8_t level = 0) {
    std::vector<uint8_t> out(0x1B7u, 0);
    wr_le64(out.data() + 0xA0, gen);
    wr_le64(out.data() + 0xA8, dirid);
    wr_le64(out.data() + 0xB0, bytenr);
    wr_le32(out.data() + 0xD8, 1);
    out[0xEE] = level;
    return out;
}

std::vector<uint8_t> make_bg_item(uint64_t used, uint64_t flags) {
    std::vector<uint8_t> out(btrfs::kBlockGroupItemSize, 0);
    wr_le64(out.data() + 0x00, used);
    wr_le64(out.data() + 0x08, 0x100ULL);
    wr_le64(out.data() + 0x10, flags);
    return out;
}

std::vector<uint8_t> make_meta_extent(uint64_t owner, uint64_t gen) {
    std::vector<uint8_t> out(btrfs::kExtentItemHeaderSize + 9u, 0);
    wr_le64(out.data() + 0x00, 1ULL);
    wr_le64(out.data() + 0x08, gen);
    wr_le64(out.data() + 0x10, btrfs::kExtentFlagTreeBlock);
    out[0x18] = btrfs::kKeyTreeBlockRef;
    wr_le64(out.data() + 0x19, owner);
    return out;
}

void format_btrfs(RamDisk& disk, const ImageCfg& cfg) {
    disk.data.assign(cfg.disk_size, 0);
    const uint8_t fsid[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    const uint8_t cuuid[16] = {16,15,14,13,12,11,10,9,8,7,6,5,4,3,2,1};

    // Logical layout:
    // System chunk:   logical 0x100000, len 0x100000 -> phys 0x100000
    // Metadata chunk: logical 0x200000, len 0x400000 -> phys 0x200000 (and 0x600000 if DUP)
    // Data chunk:     logical 0xA00000, len 0x400000 -> phys 0xA00000
    const uint64_t sys_log  = 0x100000ULL, sys_len  = 0x100000ULL;
    const uint64_t meta_log = 0x200000ULL, meta_len = 0x400000ULL;
    const uint64_t meta_p0  = 0x200000ULL, meta_p1  = 0x600000ULL;
    const uint64_t data_log = 0xA00000ULL, data_len = 0x400000ULL;

    const uint64_t chunk_root_log  = sys_log;
    const uint64_t root_tree_log   = meta_log;
    const uint64_t extent_tree_log = meta_log + cfg.nodesize;
    const uint64_t fs_tree_log     = meta_log + 2ULL * cfg.nodesize;
    const uint64_t csum_tree_log   = meta_log + 3ULL * cfg.nodesize;

    const uint64_t meta_type = btrfs::kBgMetadata | (cfg.dup_metadata ? btrfs::kBgDup : 0ULL);
    std::vector<uint64_t> meta_stripes = {meta_p0};
    if (cfg.dup_metadata) meta_stripes.push_back(meta_p1);

    auto write_meta_node = [&](uint64_t logical, const std::vector<uint8_t>& buf) {
        const uint64_t off = logical - meta_log;
        std::memcpy(disk.data.data() + meta_p0 + off, buf.data(), buf.size());
        if (cfg.dup_metadata) {
            std::memcpy(disk.data.data() + meta_p1 + off, buf.data(), buf.size());
        }
    };

    auto sys_ci  = make_chunk_item(sys_len, btrfs::kBgSystem, {sys_log});
    auto meta_ci = make_chunk_item(meta_len, meta_type, meta_stripes);
    auto data_ci = make_chunk_item(data_len, btrfs::kBgData, {data_log});

    // 1. Chunk Tree at chunk_root_log.
    std::vector<uint8_t> node(cfg.nodesize);
    build_leaf(node.data(), cfg.nodesize, cfg.csum_type, fsid, cuuid,
               chunk_root_log, btrfs::kChunkTreeObjectId, 1ULL,
               {
                   {{btrfs::kFirstFreeObjectId, btrfs::kKeyChunkItem, sys_log}, sys_ci},
                   {{btrfs::kFirstFreeObjectId, btrfs::kKeyChunkItem, meta_log}, meta_ci},
                   {{btrfs::kFirstFreeObjectId, btrfs::kKeyChunkItem, data_log}, data_ci},
               });
    std::memcpy(disk.data.data() + chunk_root_log, node.data(), cfg.nodesize);

    // 2. Root Tree at root_tree_log.
    build_leaf(node.data(), cfg.nodesize, cfg.csum_type, fsid, cuuid,
               root_tree_log, btrfs::kRootTreeObjectId, 1ULL,
               {
                   {{btrfs::kExtentTreeObjectId, btrfs::kKeyRootItem, 0}, make_root_item(extent_tree_log, 0, 1ULL)},
                   {{btrfs::kFsTreeObjectId, btrfs::kKeyRootItem, 0}, make_root_item(fs_tree_log, 256ULL, 1ULL)},
                   {{btrfs::kCsumTreeObjectId, btrfs::kKeyRootItem, 0}, make_root_item(csum_tree_log, 0, 1ULL)},
               });
    write_meta_node(root_tree_log, node);

    // 3. Extent Tree at extent_tree_log (keys sorted strictly!).
    auto fs_tree_extent = make_meta_extent(btrfs::kFsTreeObjectId, 1ULL);
    build_leaf(node.data(), cfg.nodesize, cfg.csum_type, fsid, cuuid,
               extent_tree_log, btrfs::kExtentTreeObjectId, 1ULL,
               {
                   {{chunk_root_log, btrfs::kKeyMetadataItem, 0}, make_meta_extent(btrfs::kChunkTreeObjectId, 1ULL)},
                   {{sys_log, btrfs::kKeyBlockGroupItem, sys_len}, make_bg_item(cfg.nodesize, btrfs::kBgSystem)},
                   {{root_tree_log, btrfs::kKeyMetadataItem, 0}, make_meta_extent(btrfs::kRootTreeObjectId, 1ULL)},
                   {{meta_log, btrfs::kKeyBlockGroupItem, meta_len}, make_bg_item(4ULL * cfg.nodesize, meta_type)},
                   {{extent_tree_log, btrfs::kKeyMetadataItem, 0}, make_meta_extent(btrfs::kExtentTreeObjectId, 1ULL)},
                   {{fs_tree_log, cfg.fs_tree_known ? btrfs::kKeyMetadataItem : btrfs::kKeyTreeBlockRef, 0}, fs_tree_extent},
                   {{csum_tree_log, btrfs::kKeyMetadataItem, 0}, make_meta_extent(btrfs::kCsumTreeObjectId, 1ULL)},
                   {{data_log, btrfs::kKeyBlockGroupItem, data_len}, make_bg_item(0ULL, btrfs::kBgData)},
               });
    write_meta_node(extent_tree_log, node);

    // 4. FS Tree at fs_tree_log with root dir inode 256.
    std::vector<uint8_t> root_ino(btrfs::kInodeItemSize, 0);
    wr_le64(root_ino.data() + 0x00, 1ULL);
    wr_le64(root_ino.data() + 0x08, 1ULL);
    wr_le32(root_ino.data() + 0x28, 1u);
    wr_le32(root_ino.data() + 0x34, 0040755u);
    build_leaf(node.data(), cfg.nodesize, cfg.csum_type, fsid, cuuid,
               fs_tree_log, btrfs::kFsTreeObjectId, 1ULL,
               {
                   {{256ULL, btrfs::kKeyInodeItem, 0}, root_ino},
               });
    write_meta_node(fs_tree_log, node);

    // 5. CSUM Tree at csum_tree_log (empty leaf).
    build_leaf(node.data(), cfg.nodesize, cfg.csum_type, fsid, cuuid,
               csum_tree_log, btrfs::kCsumTreeObjectId, 1ULL, {});
    write_meta_node(csum_tree_log, node);

    // 6. Superblock at 0x10000.
    uint8_t sb[btrfs::kSuperblockSize]{};
    std::memcpy(sb + 0x20, fsid, 16);
    wr_le64(sb + 0x30, btrfs::kSuperblockOffset);
    wr_le64(sb + 0x38, 1ULL);
    wr_le64(sb + 0x40, btrfs::kSuperMagic);
    wr_le64(sb + 0x48, 1ULL); // generation
    wr_le64(sb + 0x50, root_tree_log);
    wr_le64(sb + 0x58, chunk_root_log);
    wr_le64(sb + 0x60, cfg.log_root);
    wr_le64(sb + 0x70, cfg.disk_size);
    wr_le64(sb + 0x78, 5ULL * cfg.nodesize);
    wr_le64(sb + 0x80, 6ULL);
    wr_le64(sb + 0x88, cfg.num_devices);
    wr_le32(sb + 0x90, cfg.sectorsize);
    wr_le32(sb + 0x94, cfg.nodesize);
    wr_le64(sb + 0xB4, cfg.compat_ro);
    wr_le64(sb + 0xBC, btrfs::kIncompatSkinnyMetadata);
    wr_le16(sb + 0xC4, cfg.csum_type);
    sb[0xC6] = 0u;

    // sys_chunk_array: system chunk key + chunk item.
    uint8_t* arr = sb + btrfs::kSysChunkArrayOff;
    btrfs::write_key(arr, btrfs::BtrfsKey{btrfs::kFirstFreeObjectId, btrfs::kKeyChunkItem, sys_log});
    std::memcpy(arr + btrfs::kKeySize, sys_ci.data(), sys_ci.size());
    wr_le32(sb + 0xA0, static_cast<uint32_t>(btrfs::kKeySize + sys_ci.size()));

    btrfs::stamp_csum(cfg.csum_type, sb, sizeof(sb));
    std::memcpy(disk.data.data() + btrfs::kSuperblockOffset, sb, sizeof(sb));
}

// Recursively verify every node in a Btrfs B-tree: bytenr, checksum, key ordering, and DUP mirror equality!
void verify_tree_recursive(btrfs::BtrfsFs& fs, const RamDisk& disk, uint64_t logical, uint8_t expected_level,
                           bool check_dup, uint64_t meta_log, uint64_t meta_p0, uint64_t meta_p1, uint64_t meta_len,
                           size_t& node_count) {
    std::vector<uint8_t> buf(fs.nodesize);
    CHECK(fs.read_logical(logical, buf.data(), fs.nodesize));
    CHECK(rd_le64(buf.data() + 0x30) == logical);
    CHECK(btrfs::verify_csum(fs.csum_type, buf.data(), fs.nodesize));
    const uint8_t lvl = buf[0x64];
    CHECK(lvl == expected_level);
    ++node_count;

    if (check_dup && logical >= meta_log && logical < meta_log + meta_len) {
        const uint64_t off = logical - meta_log;
        CHECK(std::memcmp(disk.data.data() + meta_p0 + off, disk.data.data() + meta_p1 + off, fs.nodesize) == 0);
    }

    const uint32_t n = rd_le32(buf.data() + 0x60);
    if (lvl == 0) {
        btrfs::BtrfsKey prev{};
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t* ip = buf.data() + btrfs::kHeaderSize + i * btrfs::kItemSize;
            const btrfs::BtrfsKey k = btrfs::read_key(ip);
            if (i > 0) CHECK(btrfs::cmp_key(prev, k) < 0);
            prev = k;
        }
    } else {
        CHECK(n > 0);
        btrfs::BtrfsKey prev{};
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t* kp = buf.data() + btrfs::kHeaderSize + i * btrfs::kKeyPtrSize;
            const btrfs::BtrfsKey k = btrfs::read_key(kp);
            if (i > 0) CHECK(btrfs::cmp_key(prev, k) < 0);
            prev = k;
            const uint64_t child = rd_le64(kp + 17);
            verify_tree_recursive(fs, disk, child, static_cast<uint8_t>(lvl - 1u),
                                  check_dup, meta_log, meta_p0, meta_p1, meta_len, node_count);
        }
    }
}

void verify_all_trees(btrfs::BtrfsFs& fs, const RamDisk& disk, bool check_dup) {
    CHECK(btrfs::verify_csum(fs.csum_type, disk.data.data() + btrfs::kSuperblockOffset, btrfs::kSuperblockSize));
    size_t nodes = 0;
    verify_tree_recursive(fs, disk, fs.root_tree.bytenr, fs.root_tree.level, check_dup,
                          0x200000ULL, 0x200000ULL, 0x600000ULL, 0x400000ULL, nodes);
    verify_tree_recursive(fs, disk, fs.chunk_tree.bytenr, 0, check_dup,
                          0x200000ULL, 0x200000ULL, 0x600000ULL, 0x400000ULL, nodes);
    verify_tree_recursive(fs, disk, fs.top().bytenr, fs.top().level, check_dup,
                          0x200000ULL, 0x200000ULL, 0x600000ULL, 0x400000ULL, nodes);
    verify_tree_recursive(fs, disk, fs.extent_root.bytenr, fs.extent_root.level, check_dup,
                          0x200000ULL, 0x200000ULL, 0x600000ULL, 0x400000ULL, nodes);
    verify_tree_recursive(fs, disk, fs.csum_root.bytenr, fs.csum_root.level, check_dup,
                          0x200000ULL, 0x200000ULL, 0x600000ULL, 0x400000ULL, nodes);
    CHECK(nodes >= 5u);
}

void verify_file_data_csums(btrfs::BtrfsFs& fs, uint64_t ino) {
    usr::Vec<btrfs::BtrfsFs::OldExtent> exts;
    fs.collect_extents(fs.top(), ino, exts);
    const uint32_t cs = btrfs::csum_bytes_for(fs.csum_type);
    std::vector<uint8_t> sec(fs.sectorsize);
    for (size_t i = 0; i < exts.size(); ++i) {
        if (exts[i].type != btrfs::kExtentReg || exts[i].disk_bytenr == 0) continue;
        for (uint64_t off = 0; off < exts[i].disk_num_bytes; off += fs.sectorsize) {
            const uint64_t log = exts[i].disk_bytenr + off;
            CHECK(fs.read_logical(log, sec.data(), fs.sectorsize));
            uint8_t expected[btrfs::kCsumSize]{};
            btrfs::compute_csum(fs.csum_type, sec.data(), fs.sectorsize, expected);

            bool found_csum = false;
            (void)fs.btree_scan(
                fs.csum_root.bytenr,
                btrfs::BtrfsKey{btrfs::kExtentCsumObjectId, btrfs::kKeyExtentCsum, 0},
                btrfs::BtrfsKey{btrfs::kExtentCsumObjectId, btrfs::kKeyExtentCsum, log},
                [&](const btrfs::BtrfsKey& k, const uint8_t* data, size_t sz) -> bool {
                    const uint64_t nsecs = sz / cs;
                    if (log >= k.offset && log < k.offset + nsecs * fs.sectorsize) {
                        const uint64_t idx = (log - k.offset) / fs.sectorsize;
                        CHECK(std::memcmp(data + idx * cs, expected, cs) == 0);
                        found_csum = true;
                        return false;
                    }
                    return true;
                });
            CHECK(found_csum);
        }
    }
}

void test_multidevice_rejected() {
    RamDisk disk;
    ImageCfg cfg{};
    cfg.num_devices = 2ULL;
    format_btrfs(disk, cfg);

    btrfs::BtrfsFs fs{};
    fs.io = make_io(disk, true);
    CHECK(!fs.probe_and_mount(true));
    CHECK(disk.last_log.find("multi-device") != std::string::npos);
    std::printf("[PASS] multi-device pool rejection\n");
}

void test_compat_ro_fallback() {
    RamDisk disk;
    ImageCfg cfg{};
    cfg.compat_ro = btrfs::kCompatRoFreeSpaceTree;
    format_btrfs(disk, cfg);

    btrfs::BtrfsFs fs{};
    fs.io = make_io(disk, true);
    CHECK(fs.probe_and_mount(true));
    CHECK(fs.read_only);
    btrfs::BtrfsInode out{};
    CHECK(!fs.create_entry(fs.root_inode, "denied.txt", 10, 0100644u, 0, 0, &out));
    std::printf("[PASS] compat_ro read-only fallback\n");
}

// Volumes that a change would damage
void test_refused_volumes() {
    ImageCfg damaged{}, log{};
    damaged.fs_tree_known = false;
    log.log_root = 0x300000;
    const std::pair<const ImageCfg*, const char*> cases[] = {{&damaged, "missing"}, {&log, "log tree"}};
    for (const auto& [cfg, reason] : cases) {
        RamDisk disk;
        format_btrfs(disk, *cfg);
        const std::vector<uint8_t> before = disk.data;
        btrfs::BtrfsFs fs{};
        fs.io = make_io(disk, true);
        CHECK(fs.probe_and_mount(true) && fs.read_only);
        CHECK(disk.last_log.find(reason) != std::string::npos);
        CHECK(!fs.create_entry(fs.root_inode, "denied", 6, 0100644u, 0, 0, nullptr) && disk.data == before);
    }
    std::printf("[PASS] read only with a damaged extent tree or log tree\n");
}

// A drive that fails in a transaction: the volume is as before it.
void test_failed_transaction() {
    RamDisk disk;
    format_btrfs(disk, ImageCfg{});
    btrfs::BtrfsFs fs{};
    fs.io = make_io(disk, true);
    CHECK(fs.probe_and_mount(true) && fs.create_entry(fs.root_inode, "kept", 4, 0100644u, 0, 0, nullptr) && fs.commit_transaction());
    CHECK(fs.create_entry(fs.root_inode, "lost", 4, 0100644u, 0, 0, nullptr));
    fs.io.sync = [](void*) { return false; };
    CHECK(!fs.commit_transaction() && fs.aborted && fs.read_only && !fs.commit_transaction());
    btrfs::BtrfsInode n{};
    CHECK(fs.resolve_path("kept", 4, &n) && !fs.resolve_path("lost", 4, &n));
    verify_all_trees(fs, disk, false);
    std::printf("[PASS] failed transaction\n");
}

void test_full_rw_crc32c_and_splits() {
    RamDisk disk;
    ImageCfg cfg{};
    cfg.nodesize = 4096u;
    cfg.csum_type = btrfs::kCsumTypeCrc32c;
    format_btrfs(disk, cfg);

    {
        btrfs::BtrfsFs fs{};
        fs.io = make_io(disk, true);
        CHECK(fs.probe_and_mount(true));
        CHECK(!fs.read_only);

        // 1. Inline create, write, overwrite, read.
        btrfs::BtrfsInode hello{};
        CHECK(fs.create_entry(fs.root_inode, "hello.txt", 9, 0100644u, 0, 0, &hello));
        const char* msg1 = "hello, btrfs!";
        size_t w = 0, g = 0;
        CHECK(fs.write_file(hello, 0, reinterpret_cast<const uint8_t*>(msg1), 13, &w) && w == 13);
        uint8_t rbuf[64]{};
        CHECK(fs.read_file(hello, 0, rbuf, sizeof(rbuf), &g) && g == 13);
        CHECK(std::memcmp(rbuf, msg1, 13) == 0);

        // Overwrite inline mid-file.
        CHECK(fs.write_file(hello, 7, reinterpret_cast<const uint8_t*>("BTRFS"), 5, &w) && w == 5);
        CHECK(fs.read_file(hello, 0, rbuf, sizeof(rbuf), &g) && g == 13);
        CHECK(std::memcmp(rbuf, "hello, BTRFS!", 13) == 0);

        // 2. Promote inline -> regular CoW extent (> 2048 B) + verify head preserved.
        std::vector<uint8_t> promo(6000, 0x5Au);
        CHECK(fs.write_file(hello, 13, promo.data(), promo.size(), &w) && w == promo.size());
        CHECK(hello.size == 6013u);
        std::vector<uint8_t> check_promo(6013);
        CHECK(fs.read_file(hello, 0, check_promo.data(), check_promo.size(), &g) && g == 6013u);
        CHECK(std::memcmp(check_promo.data(), "hello, BTRFS!", 13) == 0);
        for (size_t i = 13; i < 6013; ++i) CHECK(check_promo[i] == 0x5Au);

        // 3. Large 128 KiB file + unaligned mid-sector overwrite (tests RMW & extent splitting!).
        btrfs::BtrfsInode big{};
        CHECK(fs.create_entry(fs.root_inode, "big.bin", 7, 0100644u, 0, 0, &big));
        std::vector<uint8_t> expected(128u * 1024u);
        for (size_t i = 0; i < expected.size(); ++i) expected[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);
        CHECK(fs.write_file(big, 0, expected.data(), expected.size(), &w) && w == expected.size());

        std::vector<uint8_t> patch(6000);
        for (size_t i = 0; i < patch.size(); ++i) patch[i] = static_cast<uint8_t>(0xA0u ^ (i & 0xFFu));
        CHECK(fs.write_file(big, 5000, patch.data(), patch.size(), &w) && w == patch.size());
        std::memcpy(expected.data() + 5000, patch.data(), patch.size());

        std::vector<uint8_t> actual(expected.size());
        CHECK(fs.read_file(big, 0, actual.data(), actual.size(), &g) && g == expected.size());
        CHECK(actual == expected);

        // 4. Truncate shrink & extend.
        btrfs::BtrfsInode tr{};
        CHECK(fs.create_entry(fs.root_inode, "trunc.bin", 9, 0100644u, 0, 0, &tr));
        CHECK(fs.write_file(tr, 0, expected.data(), 24000, &w) && w == 24000);
        CHECK(fs.truncate_file(tr, 10000));
        CHECK(tr.size == 10000u);
        CHECK(fs.truncate_file(tr, 16000));
        CHECK(tr.size == 16000u);
        std::vector<uint8_t> tr_got(16000);
        CHECK(fs.read_file(tr, 0, tr_got.data(), 16000, &g) && g == 16000u);
        CHECK(std::memcmp(tr_got.data(), expected.data(), 10000) == 0);
        for (size_t i = 10000; i < 16000; ++i) CHECK(tr_got[i] == 0u);

        // 5. Mkdir, nested create, rename across dirs, rename-replace, unlink non-empty/empty dir.
        btrfs::BtrfsInode sub{}, deep{}, f{};
        CHECK(fs.create_entry(fs.root_inode, "sub", 3, 0040755u, 0, 0, &sub));
        CHECK(fs.create_entry(sub, "deep", 4, 0040755u, 0, 0, &deep));
        CHECK(fs.create_entry(deep, "orig.txt", 8, 0100644u, 0, 0, &f));
        CHECK(fs.write_file(f, 0, reinterpret_cast<const uint8_t*>("moved-ok"), 8, &w) && w == 8);

        // Non-empty dir unlink must fail.
        CHECK(!fs.unlink_entry("sub/deep", 8));
        // Rename across directories.
        CHECK(fs.rename_entry("sub/deep/orig.txt", 17, "moved.txt", 9));
        // Now sub/deep is empty -> unlink succeeds!
        CHECK(fs.unlink_entry("sub/deep", 8));
        CHECK(fs.unlink_entry("sub", 3));

        // 6. Stress B-tree leaf & internal node splitting (90 files in /many).
        btrfs::BtrfsInode many{};
        CHECK(fs.create_entry(fs.root_inode, "many", 4, 0040755u, 0, 0, &many));
        for (int i = 0; i < 90; ++i) {
            char name[32];
            int nlen = std::snprintf(name, sizeof(name), "file_%03d.dat", i);
            btrfs::BtrfsInode fi{};
            CHECK(fs.create_entry(many, name, static_cast<size_t>(nlen), 0100644u, 0, 0, &fi));
            char payload[64];
            int plen = std::snprintf(payload, sizeof(payload), "content-for-file-%03d-check", i);
            CHECK(fs.write_file(fi, 0, reinterpret_cast<const uint8_t*>(payload), static_cast<size_t>(plen), &w));
        }
        CHECK(fs.top().level >= 1u); // Verified real B-tree split & height growth!
        CHECK(fs.commit_transaction());
        CHECK(disk.sync_count >= 2u);

        // Delete 80 of the 90 files in a second transaction to exercise CoW deletion & space reuse!
        for (int i = 0; i < 80; ++i) {
            char path[48];
            int plen = std::snprintf(path, sizeof(path), "many/file_%03d.dat", i);
            CHECK(fs.unlink_entry(path, static_cast<size_t>(plen)));
        }
        CHECK(fs.commit_transaction());
    }

    // 7. Remount a brand-new BtrfsFs from the disk image and verify EVERY invariant!
    {
        btrfs::BtrfsFs fs{};
        fs.io = make_io(disk, true);
        CHECK(fs.probe_and_mount(true));
        CHECK(!fs.read_only);
        CHECK(fs.generation == 4ULL); // initial gen 1 -> commit 2 -> commit 3 -> next gen 4

        verify_all_trees(fs, disk, false);

        btrfs::BtrfsInode big{}, hello{}, moved{}, tr{};
        CHECK(fs.resolve_path("big.bin", 7, &big));
        CHECK(big.size == 128u * 1024u);
        verify_file_data_csums(fs, big.ino);

        std::vector<uint8_t> expected(128u * 1024u);
        for (size_t i = 0; i < expected.size(); ++i) expected[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);
        for (size_t i = 0; i < 6000; ++i) expected[5000 + i] = static_cast<uint8_t>(0xA0u ^ (i & 0xFFu));
        std::vector<uint8_t> actual(expected.size());
        size_t g = 0;
        CHECK(fs.read_file(big, 0, actual.data(), actual.size(), &g) && g == expected.size());
        CHECK(actual == expected);

        CHECK(fs.resolve_path("hello.txt", 9, &hello));
        CHECK(hello.size == 6013u);
        verify_file_data_csums(fs, hello.ino);
        uint8_t hbuf[16]{};
        CHECK(fs.read_file(hello, 0, hbuf, 13, &g) && g == 13);
        CHECK(std::memcmp(hbuf, "hello, BTRFS!", 13) == 0);

        CHECK(fs.resolve_path("moved.txt", 9, &moved));
        CHECK(moved.size == 8u);
        CHECK(fs.read_file(moved, 0, hbuf, 8, &g) && g == 8);
        CHECK(std::memcmp(hbuf, "moved-ok", 8) == 0);

        CHECK(fs.resolve_path("trunc.bin", 9, &tr));
        CHECK(tr.size == 16000u);

        // Verify remaining 10 files in /many and that deleted 80 are gone.
        for (int i = 0; i < 90; ++i) {
            char path[48];
            int plen = std::snprintf(path, sizeof(path), "many/file_%03d.dat", i);
            btrfs::BtrfsInode fi{};
            if (i < 80) {
                CHECK(!fs.resolve_path(path, static_cast<size_t>(plen), &fi));
            } else {
                CHECK(fs.resolve_path(path, static_cast<size_t>(plen), &fi));
                char exp[64];
                int elen = std::snprintf(exp, sizeof(exp), "content-for-file-%03d-check", i);
                CHECK(fi.size == static_cast<uint64_t>(elen));
                uint8_t got[64]{};
                CHECK(fs.read_file(fi, 0, got, sizeof(got), &g) && g == static_cast<size_t>(elen));
                CHECK(std::memcmp(got, exp, static_cast<size_t>(elen)) == 0);
            }
        }
    }

    std::printf("[PASS] CRC32C full RW, inline->reg promotion, extent split, B-tree splits, remount & CSUM check\n");
}

void test_xxh64_dup_metadata() {
    RamDisk disk;
    ImageCfg cfg{};
    cfg.nodesize = 16384u;
    cfg.csum_type = btrfs::kCsumTypeXxh64;
    cfg.dup_metadata = true;
    format_btrfs(disk, cfg);

    {
        btrfs::BtrfsFs fs{};
        fs.io = make_io(disk, true);
        CHECK(fs.probe_and_mount(true));
        CHECK(!fs.read_only);

        btrfs::BtrfsInode f{};
        CHECK(fs.create_entry(fs.root_inode, "xxh.bin", 7, 0100644u, 0, 0, &f));
        std::vector<uint8_t> data(32768);
        for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>((i * 19u + 7u) & 0xFFu);
        size_t w = 0;
        CHECK(fs.write_file(f, 0, data.data(), data.size(), &w) && w == data.size());
        CHECK(fs.commit_transaction());
    }

    {
        btrfs::BtrfsFs fs{};
        fs.io = make_io(disk, true);
        CHECK(fs.probe_and_mount(true));
        verify_all_trees(fs, disk, true); // Verifies BOTH DUP metadata stripes match byte-for-byte!

        btrfs::BtrfsInode f{};
        CHECK(fs.resolve_path("xxh.bin", 7, &f));
        CHECK(f.size == 32768u);
        verify_file_data_csums(fs, f.ino);

        std::vector<uint8_t> got(32768);
        size_t g = 0;
        CHECK(fs.read_file(f, 0, got.data(), got.size(), &g) && g == 32768u);
        for (size_t i = 0; i < got.size(); ++i) {
            CHECK(got[i] == static_cast<uint8_t>((i * 19u + 7u) & 0xFFu));
        }
    }

    std::printf("[PASS] XXH64 + DUP metadata 16KiB nodesize + CSUM & mirror check\n");
}

// Names that do not fit into the INODE_REF item go into INODE_EXTREF items, which the volume must have as a feature.
void test_hard_links() {
    for (const bool extended : {true, false}) {
        RamDisk disk;
        ImageCfg cfg{};
        format_btrfs(disk, cfg);
        btrfs::BtrfsFs fs{};
        fs.io = make_io(disk, true);
        CHECK(fs.probe_and_mount(true) && !fs.read_only);
        if (extended) fs.incompat_flags |= btrfs::kIncompatExtendedIref;
        else fs.incompat_flags &= ~btrfs::kIncompatExtendedIref;
        btrfs::BtrfsInode f{}, dir{};
        size_t wrote = 0;
        CHECK(fs.create_entry(fs.root_inode, "file", 4, 0100644u, 0, 0, &f) && fs.write_file(f, 0, reinterpret_cast<const uint8_t*>("text"), 4, &wrote));
        CHECK(fs.create_entry(fs.root_inode, "dir", 3, 0040755u, 0, 0, &dir) && !fs.link_in(dir, dir, "loop", 4));
        const auto name = [](uint32_t i) { return std::string(200, 'n') + std::to_string(i); };
        const auto items = [&](uint8_t type) {
            size_t n = 0;
            CHECK(fs.btree_scan(fs.top().bytenr, btrfs::BtrfsKey{f.ino, type, 0}, btrfs::BtrfsKey{f.ino, type, ~0ULL}, [&](const btrfs::BtrfsKey&, const uint8_t*, size_t) { return ++n != 0; }));
            return n;
        };
        uint32_t made = 0;
        while (made < 300 && fs.link_in(f, dir, name(made).data(), name(made).size())) ++made;
        CHECK(!fs.aborted && f.nlink == made + 1u && (extended ? made == 300 && items(btrfs::kKeyInodeExtref) > 100 : made > 10 && made < 300 && items(btrfs::kKeyInodeExtref) == 0));
        CHECK(!fs.link_in(f, dir, name(0).data(), name(0).size()) && !fs.aborted); // it is there
        const std::string from = "file", to = "dir/" + name(1000);
        CHECK(fs.rename_entry(from.data(), from.size(), to.data(), to.size()) == extended && !fs.aborted);
        for (uint32_t i = 0; i < made; ++i) {
            const std::string path = "dir/" + name(i * 7919u % made);
            if (!fs.resolve_path(path.data(), path.size(), &f)) continue;
            CHECK(fs.unlink_entry(path.data(), path.size()));
        }
        CHECK(fs.commit_transaction() && fs.probe_and_mount(true));
        const std::string& left = extended ? to : from;
        uint8_t text[4];
        size_t got = 0;
        CHECK(fs.resolve_path(left.data(), left.size(), &f) && f.nlink == 1 && items(btrfs::kKeyInodeExtref) + items(btrfs::kKeyInodeRef) == 1);
        CHECK(fs.read_file(f, 0, text, 4, &got) && got == 4 && std::memcmp(text, "text", 4) == 0);
        f.nlink = btrfs::kMostLinks;
        CHECK(!fs.link_in(f, fs.root_inode, "more", 4) && !fs.aborted);
        verify_all_trees(fs, disk, false);
    }
    std::printf("[PASS] hard links with and without extended references\n");
}

} // namespace

int main() {
    test_hard_links();
    test_multidevice_rejected();
    test_compat_ro_fallback();
    test_refused_volumes();
    test_failed_transaction();
    test_full_rw_crc32c_and_splits();
    test_xxh64_dup_metadata();
    std::printf("ALL BTRFS TESTS PASSED\n");
    return 0;
}
