// Single-device Btrfs CoW read/write filesystem core
// Native multi-device Btrfs pools are intentionally unsupported (use LVM2).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "common/crc32c.h"
#include "common/decompress.h"
#include "common/vec.h"

namespace btrfs {

using abi::rd_le16;
using abi::rd_le32;
using abi::rd_le64;
using abi::wr_le16;
using abi::wr_le32;
using abi::wr_le64;

constexpr uint64_t kSuperblockOffset     = 0x10000ULL;
constexpr uint64_t kSuperblockBackup1    = 0x4000000ULL;
constexpr size_t   kSuperblockSize       = 4096u;
constexpr uint64_t kSuperMagic           = 0x4D5F53665248425FULL; // "_BHRfS_M"
constexpr size_t   kSysChunkArrayOff     = 0x32Bu;
constexpr size_t   kSysChunkArrayMax     = 2048u;

constexpr size_t   kCsumSize             = 32u;
constexpr size_t   kHeaderSize           = 101u;
constexpr size_t   kKeySize              = 17u;
constexpr size_t   kKeyPtrSize           = 33u;
constexpr size_t   kItemSize             = 25u;
constexpr size_t   kChunkHeaderSize      = 48u;
constexpr size_t   kStripeSize           = 32u;
constexpr size_t   kDirItemHeaderSize    = 30u;
constexpr size_t   kInodeItemSize        = 160u;
constexpr size_t   kInodeRefHeaderSize   = 10u;
constexpr size_t   kRootItemMinSize      = 0xEFu;
constexpr size_t   kExtentInlineOffset   = 21u;
constexpr size_t   kExtentRegSize        = 53u;
constexpr size_t   kExtentItemHeaderSize = 24u;
constexpr size_t   kBlockGroupItemSize   = 24u;
constexpr uint32_t kMaxTreeLevel         = 8u;
constexpr size_t   kMaxInlineBytes       = 2048u;

constexpr uint8_t  kKeyInodeItem         = 1u;
constexpr uint8_t  kKeyInodeRef          = 12u;
constexpr uint8_t  kKeyDirItem           = 84u;
constexpr uint8_t  kKeyDirIndex          = 96u;
constexpr uint8_t  kKeyExtentData        = 108u;
constexpr uint8_t  kKeyExtentCsum        = 128u;
constexpr uint8_t  kKeyRootItem          = 132u;
constexpr uint8_t  kKeyExtentItem        = 168u;
constexpr uint8_t  kKeyMetadataItem      = 169u;
constexpr uint8_t  kKeyTreeBlockRef      = 176u;
constexpr uint8_t  kKeyExtentDataRef     = 178u;
constexpr uint8_t  kKeyBlockGroupItem    = 192u;
constexpr uint8_t  kKeyChunkItem         = 228u;

constexpr uint64_t kRootTreeObjectId     = 1ULL;
constexpr uint64_t kExtentTreeObjectId   = 2ULL;
constexpr uint64_t kChunkTreeObjectId    = 3ULL;
constexpr uint64_t kFsTreeObjectId       = 5ULL;
constexpr uint64_t kCsumTreeObjectId     = 7ULL;
constexpr uint64_t kExtentCsumObjectId   = 0xFFFFFFFFFFFFFFF6ULL; // -10ULL
constexpr uint64_t kFirstFreeObjectId    = 256ULL;

constexpr uint64_t kBgData               = 1ULL << 0;
constexpr uint64_t kBgSystem             = 1ULL << 1;
constexpr uint64_t kBgMetadata           = 1ULL << 2;
constexpr uint64_t kBgRaid0              = 1ULL << 3;
constexpr uint64_t kBgRaid1              = 1ULL << 4;
constexpr uint64_t kBgDup                = 1ULL << 5;
constexpr uint64_t kBgRaid10             = 1ULL << 6;
constexpr uint64_t kBgRaid5              = 1ULL << 7;
constexpr uint64_t kBgRaid6              = 1ULL << 8;

constexpr uint64_t kHeaderFlagWritten    = 1ULL << 0;
constexpr uint64_t kHeaderBackrefRev1    = 1ULL << 56;
constexpr uint64_t kExtentFlagData       = 1ULL << 0;
constexpr uint64_t kExtentFlagTreeBlock  = 1ULL << 1;

constexpr uint64_t kCompatRoFreeSpaceTree  = 1ULL << 0;
constexpr uint64_t kCompatRoBlockGroupTree = 1ULL << 3;
constexpr uint64_t kIncompatSkinnyMetadata = 1ULL << 8;

constexpr uint16_t kCsumTypeCrc32c       = 0u;
constexpr uint16_t kCsumTypeXxh64        = 1u;

constexpr uint8_t  kExtentInline         = 0u;
constexpr uint8_t  kExtentReg            = 1u;
constexpr uint8_t  kExtentPrealloc       = 2u;

constexpr uint8_t  kFtRegFile            = 1u;
constexpr uint8_t  kFtDir                = 2u;
constexpr uint8_t  kFtSymlink            = 7u;

constexpr size_t   kNodeCacheSlots       = 32u;

// --- Checksums (CRC32C Castagnoli & XXH64) ---

// Btrfs CRC32C: ~crc32c(~0u, data, len)
inline uint32_t btrfs_crc32c(const uint8_t* data, size_t len) {
    return ~usr::crc32c(0xFFFFFFFFu, data, len);
}

// Btrfs DIR_ITEM name hash: crc32c(~1u, name, len) without final invert (Linux fs/btrfs/hash.h).
inline uint64_t btrfs_name_hash(const char* name, size_t len) {
    return static_cast<uint64_t>(usr::crc32c(0xFFFFFFFEu, reinterpret_cast<const uint8_t*>(name), len));
}

// Btrfs XXH64 (seed = 0).
inline uint64_t xxh64_rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }

inline uint64_t btrfs_xxh64(const uint8_t* data, size_t len) {
    constexpr uint64_t P1 = 0x9E3779B185EBCA87ULL;
    constexpr uint64_t P2 = 0xC2B2AE3D27D4EB4FULL;
    constexpr uint64_t P3 = 0x165667B19E3779F9ULL;
    constexpr uint64_t P4 = 0x85EBCA77C2B2AE63ULL;
    constexpr uint64_t P5 = 0x27D4EB2F165667C5ULL;

    uint64_t h = 0;
    size_t p = 0;
    if (len >= 32u) {
        uint64_t v1 = P1 + P2;
        uint64_t v2 = P2;
        uint64_t v3 = 0;
        uint64_t v4 = 0ULL - P1;
        while (p + 32u <= len) {
            v1 = xxh64_rotl(v1 + rd_le64(data + p + 0) * P2, 31) * P1;
            v2 = xxh64_rotl(v2 + rd_le64(data + p + 8) * P2, 31) * P1;
            v3 = xxh64_rotl(v3 + rd_le64(data + p + 16) * P2, 31) * P1;
            v4 = xxh64_rotl(v4 + rd_le64(data + p + 24) * P2, 31) * P1;
            p += 32u;
        }
        h = xxh64_rotl(v1, 1) + xxh64_rotl(v2, 7) + xxh64_rotl(v3, 12) + xxh64_rotl(v4, 18);
        auto merge = [&](uint64_t v) {
            v = xxh64_rotl(v * P2, 31) * P1;
            h ^= v;
            h = h * P1 + P4;
        };
        merge(v1); merge(v2); merge(v3); merge(v4);
    } else {
        h = P5;
    }
    h += static_cast<uint64_t>(len);
    while (p + 8u <= len) {
        uint64_t k = xxh64_rotl(rd_le64(data + p) * P2, 31) * P1;
        h ^= k;
        h = xxh64_rotl(h, 27) * P1 + P4;
        p += 8u;
    }
    if (p + 4u <= len) {
        h ^= static_cast<uint64_t>(rd_le32(data + p)) * P1;
        h = xxh64_rotl(h, 23) * P2 + P3;
        p += 4u;
    }
    while (p < len) {
        h ^= static_cast<uint64_t>(data[p]) * P5;
        h = xxh64_rotl(h, 11) * P1;
        ++p;
    }
    h ^= h >> 33; h *= P2;
    h ^= h >> 29; h *= P3;
    h ^= h >> 32;
    return h;
}

inline uint32_t csum_bytes_for(uint16_t csum_type) {
    return (csum_type == kCsumTypeXxh64) ? 8u : 4u;
}

inline void compute_csum(uint16_t csum_type, const uint8_t* data, size_t len, uint8_t out[kCsumSize]) {
    __builtin_memset(out, 0, kCsumSize);
    if (csum_type == kCsumTypeCrc32c) {
        wr_le32(out, btrfs_crc32c(data, len));
    } else if (csum_type == kCsumTypeXxh64) {
        wr_le64(out, btrfs_xxh64(data, len));
    }
}

inline bool verify_csum(uint16_t csum_type, const uint8_t* buf, size_t total_len) {
    if (total_len <= kCsumSize) return false;
    if (csum_type != kCsumTypeCrc32c && csum_type != kCsumTypeXxh64) return false;
    uint8_t calc[kCsumSize]{};
    compute_csum(csum_type, buf + kCsumSize, total_len - kCsumSize, calc);
    return __builtin_memcmp(buf, calc, csum_bytes_for(csum_type)) == 0;
}

inline void stamp_csum(uint16_t csum_type, uint8_t* buf, size_t total_len) {
    if (total_len <= kCsumSize) return;
    compute_csum(csum_type, buf + kCsumSize, total_len - kCsumSize, buf);
}

// --- Core Structures ---

struct BtrfsKey {
    uint64_t objectid;
    uint8_t  type;
    uint64_t offset;
};

inline int cmp_key(const BtrfsKey& a, const BtrfsKey& b) {
    if (a.objectid != b.objectid) return (a.objectid < b.objectid) ? -1 : 1;
    if (a.type != b.type) return (a.type < b.type) ? -1 : 1;
    if (a.offset != b.offset) return (a.offset < b.offset) ? -1 : 1;
    return 0;
}

inline BtrfsKey read_key(const uint8_t* p) {
    return BtrfsKey{rd_le64(p), p[8], rd_le64(p + 9)};
}

inline void write_key(uint8_t* p, const BtrfsKey& k) {
    wr_le64(p, k.objectid);
    p[8] = k.type;
    wr_le64(p + 9, k.offset);
}

struct ChunkStripe {
    uint64_t devid;
    uint64_t offset;
};

struct ChunkEntry {
    uint64_t logical;
    uint64_t length;
    uint64_t stripe_len;
    uint64_t type;
    uint16_t num_stripes;
    uint16_t sub_stripes;
    uint32_t first_stripe;
};

struct AllocRange {
    uint64_t start;
    uint64_t len;
};

struct BtrfsInode {
    uint64_t ino;
    uint64_t size;
    uint64_t nbytes;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    uint32_t mode;
    uint64_t mtime_sec;
    uint32_t mtime_nsec;
    uint64_t ctime_sec;
    uint32_t ctime_nsec;
    uint64_t sequence;
    bool     is_dir;
    bool     is_symlink;
};

struct BtrfsBlockIo {
    void* ctx = nullptr;
    bool (*read_phys)(void* ctx, uint64_t phys_off, uint8_t* out, size_t len) = nullptr;
    bool (*write_phys)(void* ctx, uint64_t phys_off, const uint8_t* in, size_t len) = nullptr;
    bool (*sync)(void* ctx) = nullptr;
    uint64_t (*now_sec)(void* ctx) = nullptr;
    void (*log)(void* ctx, const char* msg) = nullptr;
};

struct TreeRoot {
    uint64_t objectid = 0;
    uint64_t bytenr = 0;
    uint8_t  level = 0;
    uint64_t generation = 0;
    uint64_t bytes_used = 0;
    bool     dirty = false;
};

struct BtrfsFs {
    BtrfsBlockIo io{};

    bool     mounted = false;
    bool     read_only = true;
    bool     dirty = false;

    uint8_t  sb_raw[kSuperblockSize]{};
    uint8_t  fsid[16]{};
    uint8_t  chunk_tree_uuid[16]{};
    uint64_t generation = 0;
    uint64_t root_tree_logical = 0;
    uint8_t  root_tree_level = 0;
    uint64_t chunk_tree_logical = 0;
    uint64_t total_bytes = 0;
    uint64_t bytes_used = 0;
    uint64_t root_dir_objectid = 0;
    uint64_t fs_root_dirid = kFirstFreeObjectId;
    uint32_t sectorsize = 4096u;
    uint32_t nodesize = 16384u;
    uint16_t csum_type = kCsumTypeCrc32c;
    uint64_t incompat_flags = 0;
    uint64_t compat_ro_flags = 0;
    bool     skinny_metadata = false;

    TreeRoot fs_root{};
    TreeRoot extent_root{};
    TreeRoot csum_root{};
    BtrfsInode root_inode{};
    uint64_t next_ino = kFirstFreeObjectId + 1ULL;

    usr::Vec<ChunkEntry>  chunks{};
    usr::Vec<ChunkStripe> stripes{};
    usr::Vec<AllocRange>  used_extents{}; // sorted by start, non-overlapping

    usr::Vec<uint8_t> node_cache_buf{};
    usr::Vec<uint8_t> level_buf{};
    uint64_t cache_logical[kNodeCacheSlots]{};
    uint32_t cache_age[kNodeCacheSlots]{};
    bool     cache_valid[kNodeCacheSlots]{};
    uint32_t cache_clock = 0;

    // Pending frees deferred until after commit_transaction writes the new superblock
    // so CoW never overwrites blocks referenced by the previous committed generation!
    usr::Vec<AllocRange> deferred_frees{};

    bool read_phys(uint64_t phys_off, uint8_t* out, size_t len) const {
        return io.read_phys && io.read_phys(io.ctx, phys_off, out, len);
    }

    bool write_phys(uint64_t phys_off, const uint8_t* in, size_t len) const {
        return io.write_phys && io.write_phys(io.ctx, phys_off, in, len);
    }

    uint64_t now_sec() const {
        return io.now_sec ? io.now_sec(io.ctx) : 0ULL;
    }

    void log_msg(const char* s) const {
        if (io.log) io.log(io.ctx, s);
    }

    // --- Chunk mapping ---

    bool add_chunk(uint64_t logical, const uint8_t* data, size_t size) {
        if (size < kChunkHeaderSize) return false;
        const uint64_t length = rd_le64(data + 0x00);
        const uint64_t stripe_len = rd_le64(data + 0x10);
        const uint64_t type = rd_le64(data + 0x18);
        const uint16_t num_stripes = rd_le16(data + 0x2C);
        const uint16_t sub_stripes = rd_le16(data + 0x2E);
        if (length == 0 || num_stripes == 0) return false;
        if (kChunkHeaderSize + static_cast<size_t>(num_stripes) * kStripeSize > size) return false;

        for (size_t i = 0; i < chunks.size(); ++i) {
            if (chunks[i].logical == logical) return true;
        }
        const uint32_t first = static_cast<uint32_t>(stripes.size());
        for (uint16_t i = 0; i < num_stripes; ++i) {
            const uint8_t* sp = data + kChunkHeaderSize + static_cast<size_t>(i) * kStripeSize;
            if (!stripes.push(ChunkStripe{rd_le64(sp), rd_le64(sp + 8)})) return false;
        }
        return chunks.push(ChunkEntry{logical, length, stripe_len, type, num_stripes, sub_stripes, first});
    }

    const ChunkEntry* find_chunk(uint64_t logical) const {
        for (size_t i = 0; i < chunks.size(); ++i) {
            if (logical >= chunks[i].logical && logical < chunks[i].logical + chunks[i].length) {
                return &chunks[i];
            }
        }
        return nullptr;
    }

    bool map_logical(uint64_t logical, uint64_t* phys_out, uint64_t* avail_out) const {
        const ChunkEntry* c = find_chunk(logical);
        if (!c) return false;
        const uint64_t off = logical - c->logical;
        const uint64_t rem = c->length - off;
        if ((c->type & (kBgRaid5 | kBgRaid6)) != 0) return false;
        if ((c->type & kBgRaid0) != 0 && c->num_stripes > 1 && c->stripe_len > 0) {
            const uint64_t stripe_nr = off / c->stripe_len;
            const uint64_t stripe_off = off % c->stripe_len;
            const size_t stripe_idx = static_cast<size_t>(stripe_nr % c->num_stripes);
            const uint64_t stripe_row = stripe_nr / c->num_stripes;
            *phys_out = stripes[c->first_stripe + stripe_idx].offset + stripe_row * c->stripe_len + stripe_off;
            const uint64_t stripe_avail = c->stripe_len - stripe_off;
            *avail_out = (stripe_avail < rem) ? stripe_avail : rem;
            return true;
        }
        *phys_out = stripes[c->first_stripe].offset + off;
        *avail_out = rem;
        return true;
    }

    bool read_logical(uint64_t logical, uint8_t* out, size_t len) const {
        size_t done = 0;
        while (done < len) {
            uint64_t phys = 0, avail = 0;
            if (!map_logical(logical + done, &phys, &avail) || avail == 0) return false;
            size_t take = len - done;
            if (take > avail) take = static_cast<size_t>(avail);
            if (!read_phys(phys, out + done, take)) return false;
            done += take;
        }
        return true;
    }

    // Writes to all mirrored stripes for DUP/RAID1 single-device chunks.
    bool write_logical(uint64_t logical, const uint8_t* in, size_t len) const {
        if (read_only) return false;
        size_t done = 0;
        while (done < len) {
            const ChunkEntry* c = find_chunk(logical + done);
            if (!c) return false;
            if ((c->type & (kBgRaid0 | kBgRaid10 | kBgRaid5 | kBgRaid6)) != 0) return false;
            const uint64_t off = (logical + done) - c->logical;
            const uint64_t rem = c->length - off;
            size_t take = len - done;
            if (take > rem) take = static_cast<size_t>(rem);
            for (uint16_t s = 0; s < c->num_stripes; ++s) {
                const uint64_t phys = stripes[c->first_stripe + s].offset + off;
                if (!write_phys(phys, in + done, take)) return false;
            }
            done += take;
        }
        return true;
    }

    // --- Node Cache ---

    void cache_put(uint64_t logical, const uint8_t* src) {
        for (size_t i = 0; i < kNodeCacheSlots; ++i) {
            if (cache_valid[i] && cache_logical[i] == logical) {
                cache_age[i] = ++cache_clock;
                __builtin_memcpy(node_cache_buf.data() + i * nodesize, src, nodesize);
                return;
            }
        }
        size_t victim = 0;
        uint32_t oldest = 0xFFFFFFFFu;
        for (size_t i = 0; i < kNodeCacheSlots; ++i) {
            if (!cache_valid[i]) { victim = i; break; }
            if (cache_age[i] < oldest) { oldest = cache_age[i]; victim = i; }
        }
        cache_valid[victim] = true;
        cache_logical[victim] = logical;
        cache_age[victim] = ++cache_clock;
        __builtin_memcpy(node_cache_buf.data() + victim * nodesize, src, nodesize);
    }

    bool read_node(uint64_t logical, uint8_t* dst) {
        for (size_t i = 0; i < kNodeCacheSlots; ++i) {
            if (cache_valid[i] && cache_logical[i] == logical) {
                cache_age[i] = ++cache_clock;
                __builtin_memcpy(dst, node_cache_buf.data() + i * nodesize, nodesize);
                return true;
            }
        }
        size_t victim = 0;
        uint32_t oldest = 0xFFFFFFFFu;
        for (size_t i = 0; i < kNodeCacheSlots; ++i) {
            if (!cache_valid[i]) { victim = i; break; }
            if (cache_age[i] < oldest) { oldest = cache_age[i]; victim = i; }
        }
        uint8_t* slot = node_cache_buf.data() + victim * nodesize;
        if (!read_logical(logical, slot, nodesize)) return false;
        if (rd_le64(slot + 0x30) != logical) return false;
        cache_valid[victim] = true;
        cache_logical[victim] = logical;
        cache_age[victim] = ++cache_clock;
        __builtin_memcpy(dst, slot, nodesize);
        return true;
    }

    // --- Logical Space Allocator ---

    void add_used_range(uint64_t start, uint64_t len) {
        if (len == 0) return;
        size_t pos = 0;
        while (pos < used_extents.size() && used_extents[pos].start < start) ++pos;
        if (pos < used_extents.size() && used_extents[pos].start == start) {
            if (len > used_extents[pos].len) used_extents[pos].len = len;
            return;
        }
        if (!used_extents.push(AllocRange{start, len})) return;
        for (size_t i = used_extents.size() - 1u; i > pos; --i) {
            used_extents[i] = used_extents[i - 1u];
        }
        used_extents[pos] = AllocRange{start, len};
    }

    void remove_used_range(uint64_t start) {
        for (size_t i = 0; i < used_extents.size(); ++i) {
            if (used_extents[i].start == start) {
                for (size_t j = i + 1u; j < used_extents.size(); ++j) {
                    used_extents[j - 1u] = used_extents[j];
                }
                used_extents.pop();
                return;
            }
        }
    }

    // Reserve a free aligned range inside a chunk matching type_mask (kBgData or kBgMetadata).
    bool alloc_logical(uint64_t len, uint64_t align, uint64_t type_mask, uint64_t* out_logical) {
        if (len == 0 || align == 0) return false;
        // Prefer exact chunk profile first, then mixed DATA|METADATA chunks.
        for (int pass = 0; pass < 2; ++pass) {
            for (size_t ci = 0; ci < chunks.size(); ++ci) {
                const ChunkEntry& c = chunks[ci];
                if ((c.type & type_mask) == 0) continue;
                if ((c.type & (kBgRaid0 | kBgRaid10 | kBgRaid5 | kBgRaid6)) != 0) continue;
                const bool is_mixed = (c.type & (kBgData | kBgMetadata)) == (kBgData | kBgMetadata);
                if (pass == 0 && is_mixed) continue;

                uint64_t cand = (c.logical + align - 1u) & ~(align - 1u);
                const uint64_t c_end = c.logical + c.length;
                if (cand < c.logical || cand + len > c_end) continue;

                for (size_t i = 0; i < used_extents.size() && cand + len <= c_end; ++i) {
                    const uint64_t es = used_extents[i].start;
                    const uint64_t ee = es + used_extents[i].len;
                    if (ee <= cand) continue;
                    if (es >= cand + len) break;
                    cand = (ee + align - 1u) & ~(align - 1u);
                }
                if (cand + len <= c_end) {
                    add_used_range(cand, len);
                    *out_logical = cand;
                    return true;
                }
            }
        }
        return false;
    }

    // --- B-Tree Read Scan ---

    template <class Fn>
    bool btree_scan_node(uint64_t node_logical, uint32_t depth,
                         const BtrfsKey& min_key, const BtrfsKey& max_key,
                         bool& stop, Fn&& fn) {
        if (stop) return true;
        if (depth >= kMaxTreeLevel) return false;
        uint8_t* buf = level_buf.data() + static_cast<size_t>(depth) * nodesize;
        if (!read_node(node_logical, buf)) return false;

        const uint32_t nritems = rd_le32(buf + 0x60);
        const uint8_t level = buf[0x64];
        if (level == 0) {
            if (kHeaderSize + static_cast<uint64_t>(nritems) * kItemSize > nodesize) return false;
            for (uint32_t i = 0; i < nritems; ++i) {
                const uint8_t* ip = buf + kHeaderSize + static_cast<size_t>(i) * kItemSize;
                const BtrfsKey k = read_key(ip);
                if (cmp_key(k, min_key) < 0) continue;
                if (cmp_key(k, max_key) > 0) { stop = true; return true; }
                const uint32_t data_off = rd_le32(ip + 17);
                const uint32_t data_sz = rd_le32(ip + 21);
                if (kHeaderSize + static_cast<uint64_t>(data_off) + data_sz > nodesize) continue;
                if (!fn(k, buf + kHeaderSize + data_off, data_sz)) {
                    stop = true;
                    return true;
                }
            }
            return true;
        }

        if (kHeaderSize + static_cast<uint64_t>(nritems) * kKeyPtrSize > nodesize) return false;
        for (uint32_t i = 0; i < nritems && !stop; ++i) {
            const uint8_t* kp = buf + kHeaderSize + static_cast<size_t>(i) * kKeyPtrSize;
            const BtrfsKey k = read_key(kp);
            if (cmp_key(k, max_key) > 0) break;
            if (i + 1u < nritems) {
                const BtrfsKey next_k = read_key(buf + kHeaderSize + static_cast<size_t>(i + 1u) * kKeyPtrSize);
                if (cmp_key(next_k, min_key) <= 0) continue;
            }
            const uint64_t child_logical = rd_le64(kp + 17);
            if (!btree_scan_node(child_logical, depth + 1u, min_key, max_key, stop, fn)) return false;
        }
        return true;
    }

    template <class Fn>
    bool btree_scan(uint64_t root_logical, const BtrfsKey& min_key, const BtrfsKey& max_key, Fn&& fn) {
        bool stop = false;
        return btree_scan_node(root_logical, 0, min_key, max_key, stop, fn);
    }

    // --- CoW B-Tree Mutation Engine ---

    void init_node_header(uint8_t* buf, uint64_t logical, uint64_t owner, uint32_t nritems, uint8_t level) const {
        __builtin_memset(buf, 0, kHeaderSize);
        __builtin_memcpy(buf + 0x20, fsid, 16);
        wr_le64(buf + 0x30, logical);
        wr_le64(buf + 0x38, kHeaderFlagWritten | kHeaderBackrefRev1);
        __builtin_memcpy(buf + 0x40, chunk_tree_uuid, 16);
        wr_le64(buf + 0x50, generation);
        wr_le64(buf + 0x58, owner);
        wr_le32(buf + 0x60, nritems);
        buf[0x64] = level;
    }

    bool write_cow_node(uint8_t* buf, uint64_t new_logical, uint64_t owner, uint32_t nritems, uint8_t level) {
        __builtin_memcpy(buf + 0x20, fsid, 16);
        wr_le64(buf + 0x30, new_logical);
        wr_le64(buf + 0x38, kHeaderFlagWritten | kHeaderBackrefRev1);
        __builtin_memcpy(buf + 0x40, chunk_tree_uuid, 16);
        wr_le64(buf + 0x50, generation);
        wr_le64(buf + 0x58, owner);
        wr_le32(buf + 0x60, nritems);
        buf[0x64] = level;
        stamp_csum(csum_type, buf, nodesize);
        if (!write_logical(new_logical, buf, nodesize)) return false;
        cache_put(new_logical, buf);
        return true;
    }

    // Repack leaf items cleanly with zero fragmentation from a list of keys & payloads.
    struct LeafItemRef {
        BtrfsKey       key;
        const uint8_t* data;
        uint32_t       size;
    };

    bool pack_leaf(uint8_t* out, uint64_t logical, uint64_t owner,
                   const LeafItemRef* items, uint32_t count) const {
        const uint32_t data_area = nodesize - static_cast<uint32_t>(kHeaderSize);
        uint32_t total_data = 0;
        for (uint32_t i = 0; i < count; ++i) total_data += items[i].size;
        if (static_cast<uint64_t>(count) * kItemSize + total_data > data_area) return false;

        __builtin_memset(out, 0, nodesize);
        init_node_header(out, logical, owner, count, 0);
        uint32_t end_off = data_area;
        for (uint32_t i = 0; i < count; ++i) {
            end_off -= items[i].size;
            uint8_t* ip = out + kHeaderSize + static_cast<size_t>(i) * kItemSize;
            write_key(ip, items[i].key);
            wr_le32(ip + 17, end_off);
            wr_le32(ip + 21, items[i].size);
            if (items[i].size > 0) {
                __builtin_memcpy(out + kHeaderSize + end_off, items[i].data, items[i].size);
            }
        }
        return true;
    }

    bool record_tree_block_alloc(uint64_t logical, uint64_t owner, uint8_t level, const BtrfsKey& first_key,
                                 bool track_extent_tree) {
        bytes_used += nodesize;
        if (!track_extent_tree || extent_root.bytenr == 0 || owner == kExtentTreeObjectId) return true;
        bool ok = false;
        if (skinny_metadata) {
            uint8_t item[kExtentItemHeaderSize + 9u]{};
            wr_le64(item + 0x00, 1ULL); // refs
            wr_le64(item + 0x08, generation);
            wr_le64(item + 0x10, kExtentFlagTreeBlock);
            item[0x18] = kKeyTreeBlockRef;
            wr_le64(item + 0x19, owner);
            ok = btree_put_raw(extent_root.bytenr, extent_root.level, kExtentTreeObjectId,
                               BtrfsKey{logical, kKeyMetadataItem, level}, item, sizeof(item), false);
        } else {
            uint8_t item[kExtentItemHeaderSize + kKeySize + 1u + 9u]{};
            wr_le64(item + 0x00, 1ULL);
            wr_le64(item + 0x08, generation);
            wr_le64(item + 0x10, kExtentFlagTreeBlock);
            write_key(item + 0x18, first_key);
            item[0x18 + kKeySize] = level;
            item[0x18 + kKeySize + 1u] = kKeyTreeBlockRef;
            wr_le64(item + 0x18 + kKeySize + 2u, owner);
            ok = btree_put_raw(extent_root.bytenr, extent_root.level, kExtentTreeObjectId,
                               BtrfsKey{logical, kKeyExtentItem, nodesize}, item, sizeof(item), false);
        }
        if (ok) {
            extent_root.generation = generation;
            extent_root.dirty = true;
        }
        return ok;
    }

    void cache_invalidate(uint64_t logical) {
        for (size_t i = 0; i < kNodeCacheSlots; ++i) {
            if (cache_valid[i] && cache_logical[i] == logical) {
                cache_valid[i] = false;
            }
        }
    }

    void record_tree_block_free(uint64_t old_logical, uint64_t old_gen, uint64_t owner, uint8_t level,
                                bool track_extent_tree) {
        if (bytes_used >= nodesize) bytes_used -= nodesize;
        cache_invalidate(old_logical);
        if (old_gen == generation) {
            // Uncommitted node from the current transaction: safe to reclaim immediately.
            remove_used_range(old_logical);
        } else {
            // Committed node from an older generation: keep intact until after superblock sync.
            (void)deferred_frees.push(AllocRange{old_logical, nodesize});
        }
        if (!track_extent_tree || extent_root.bytenr == 0 || owner == kExtentTreeObjectId) return;
        const BtrfsKey k = skinny_metadata
            ? BtrfsKey{old_logical, kKeyMetadataItem, level}
            : BtrfsKey{old_logical, kKeyExtentItem, nodesize};
        if (btree_del_raw(extent_root.bytenr, extent_root.level, kExtentTreeObjectId, k, false)) {
            extent_root.generation = generation;
            extent_root.dirty = true;
        }
    }

    void update_block_group_used(uint64_t logical, int64_t delta, bool track_extent_tree) {
        if (!track_extent_tree || extent_root.bytenr == 0) return;
        const ChunkEntry* c = find_chunk(logical);
        if (!c) return;
        const BtrfsKey bgk{c->logical, kKeyBlockGroupItem, c->length};
        uint8_t raw[kBlockGroupItemSize]{};
        bool found = false;
        (void)btree_scan(extent_root.bytenr, bgk, bgk,
                         [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
                             if (sz >= kBlockGroupItemSize) {
                                 __builtin_memcpy(raw, data, kBlockGroupItemSize);
                                 found = true;
                             }
                             return false;
                         });
        if (!found) return;
        uint64_t used = rd_le64(raw + 0x00);
        if (delta >= 0) used += static_cast<uint64_t>(delta);
        else used = (used > static_cast<uint64_t>(-delta)) ? (used - static_cast<uint64_t>(-delta)) : 0ULL;
        wr_le64(raw + 0x00, used);
        if (btree_put_raw(extent_root.bytenr, extent_root.level, kExtentTreeObjectId, bgk, raw, sizeof(raw), false)) {
            extent_root.generation = generation;
            extent_root.dirty = true;
        }
    }

    // Core CoW B-tree insert-or-replace with automatic leaf & internal node splitting.
    bool btree_put_raw(uint64_t& tree_root, uint8_t& tree_level, uint64_t owner,
                       const BtrfsKey& key, const uint8_t* payload, uint32_t payload_sz,
                       bool track_extent_tree) {
        if (read_only) return false;
        if (kHeaderSize + kItemSize + payload_sz > nodesize) return false;

        // Walk root -> leaf recording path in private buffers (safe against recursive extent-tree updates).
        usr::Vec<uint8_t> path_bufs;
        if (!path_bufs.resize(kMaxTreeLevel * nodesize)) return false;
        uint64_t path_logical[kMaxTreeLevel]{};
        uint32_t path_slot[kMaxTreeLevel]{};
        uint32_t depth = 0;

        uint64_t cur = tree_root;
        for (;;) {
            if (depth >= kMaxTreeLevel) return false;
            uint8_t* nb = path_bufs.data() + static_cast<size_t>(depth) * nodesize;
            if (!read_node(cur, nb)) return false;
            path_logical[depth] = cur;
            const uint32_t nritems = rd_le32(nb + 0x60);
            const uint8_t lvl = nb[0x64];
            if (lvl == 0) {
                path_slot[depth] = nritems;
                break;
            }
            if (nritems == 0) return false;
            uint32_t slot = 0;
            for (uint32_t i = 0; i < nritems; ++i) {
                const BtrfsKey k = read_key(nb + kHeaderSize + static_cast<size_t>(i) * kKeyPtrSize);
                if (cmp_key(k, key) <= 0) slot = i;
                else break;
            }
            path_slot[depth] = slot;
            cur = rd_le64(nb + kHeaderSize + static_cast<size_t>(slot) * kKeyPtrSize + 17u);
            ++depth;
        }

        // Build updated item list for leaf.
        const uint8_t* leaf = path_bufs.data() + static_cast<size_t>(depth) * nodesize;
        const uint64_t leaf_gen = rd_le64(leaf + 0x50);
        const uint32_t old_n = rd_le32(leaf + 0x60);
        usr::Vec<LeafItemRef> items;
        bool inserted = false;
        for (uint32_t i = 0; i < old_n; ++i) {
            const uint8_t* ip = leaf + kHeaderSize + static_cast<size_t>(i) * kItemSize;
            const BtrfsKey k = read_key(ip);
            const uint32_t off = rd_le32(ip + 17);
            const uint32_t sz = rd_le32(ip + 21);
            const int c = cmp_key(k, key);
            if (c == 0) {
                if (!items.push(LeafItemRef{key, payload, payload_sz})) return false;
                inserted = true;
            } else {
                if (!inserted && c > 0) {
                    if (!items.push(LeafItemRef{key, payload, payload_sz})) return false;
                    inserted = true;
                }
                if (!items.push(LeafItemRef{k, leaf + kHeaderSize + off, sz})) return false;
            }
        }
        if (!inserted && !items.push(LeafItemRef{key, payload, payload_sz})) return false;

        usr::Vec<uint8_t> tmp1, tmp2;
        if (!tmp1.resize(nodesize) || !tmp2.resize(nodesize)) return false;

        bool has_split = false;
        BtrfsKey left_first_key = items[0].key;
        BtrfsKey right_first_key{};
        uint64_t left_logical = 0;
        uint64_t right_logical = 0;

        if (!alloc_logical(nodesize, nodesize, kBgMetadata, &left_logical)) return false;
        if (pack_leaf(tmp1.data(), left_logical, owner, items.data(), static_cast<uint32_t>(items.size()))) {
            if (!write_cow_node(tmp1.data(), left_logical, owner, static_cast<uint32_t>(items.size()), 0)) return false;
            if (!record_tree_block_alloc(left_logical, owner, 0, left_first_key, track_extent_tree)) return false;
            update_block_group_used(left_logical, static_cast<int64_t>(nodesize), track_extent_tree);
        } else {
            // Leaf full -> split into left and right halves.
            const uint32_t total = static_cast<uint32_t>(items.size());
            uint32_t mid = total / 2u;
            if (mid == 0) mid = 1u;
            if (mid >= total) return false;
            if (!alloc_logical(nodesize, nodesize, kBgMetadata, &right_logical)) return false;
            if (!pack_leaf(tmp1.data(), left_logical, owner, items.data(), mid) ||
                !pack_leaf(tmp2.data(), right_logical, owner, items.data() + mid, total - mid)) {
                return false;
            }
            right_first_key = items[mid].key;
            if (!write_cow_node(tmp1.data(), left_logical, owner, mid, 0)) return false;
            if (!write_cow_node(tmp2.data(), right_logical, owner, total - mid, 0)) return false;
            if (!record_tree_block_alloc(left_logical, owner, 0, left_first_key, track_extent_tree)) return false;
            if (!record_tree_block_alloc(right_logical, owner, 0, right_first_key, track_extent_tree)) return false;
            update_block_group_used(left_logical, static_cast<int64_t>(nodesize), track_extent_tree);
            update_block_group_used(right_logical, static_cast<int64_t>(nodesize), track_extent_tree);
            has_split = true;
        }
        record_tree_block_free(path_logical[depth], leaf_gen, owner, 0, track_extent_tree);
        update_block_group_used(path_logical[depth], -static_cast<int64_t>(nodesize), track_extent_tree);

        // Propagate CoW updates and splits up to the root.
        uint64_t child_left = left_logical;
        BtrfsKey child_left_key = left_first_key;
        uint64_t child_right = right_logical;
        BtrfsKey child_right_key = right_first_key;
        uint8_t cur_level = 0;

        for (uint32_t d = depth; d-- > 0;) {
            ++cur_level;
            const uint8_t* pnode = path_bufs.data() + static_cast<size_t>(d) * nodesize;
            const uint64_t pnode_gen = rd_le64(pnode + 0x50);
            const uint32_t pn = rd_le32(pnode + 0x60);
            const uint32_t pslot = path_slot[d];

            struct KpEntry {
                BtrfsKey key;
                uint64_t ptr;
                uint64_t gen;
            };
            usr::Vec<KpEntry> kps;
            for (uint32_t i = 0; i < pn; ++i) {
                const uint8_t* kp = pnode + kHeaderSize + static_cast<size_t>(i) * kKeyPtrSize;
                if (i == pslot) {
                    if (!kps.push(KpEntry{child_left_key, child_left, generation})) return false;
                    if (has_split && !kps.push(KpEntry{child_right_key, child_right, generation})) return false;
                } else {
                    if (!kps.push(KpEntry{read_key(kp), rd_le64(kp + 17), rd_le64(kp + 25)})) return false;
                }
            }

            const uint32_t max_kps = static_cast<uint32_t>((nodesize - kHeaderSize) / kKeyPtrSize);
            auto pack_internal = [&](uint8_t* dst, uint64_t log_addr, const KpEntry* arr, uint32_t cnt) -> bool {
                __builtin_memset(dst, 0, nodesize);
                for (uint32_t i = 0; i < cnt; ++i) {
                    uint8_t* kp = dst + kHeaderSize + static_cast<size_t>(i) * kKeyPtrSize;
                    write_key(kp, arr[i].key);
                    wr_le64(kp + 17, arr[i].ptr);
                    wr_le64(kp + 25, arr[i].gen);
                }
                return write_cow_node(dst, log_addr, owner, cnt, cur_level);
            };

            uint64_t new_left = 0, new_right = 0;
            if (!alloc_logical(nodesize, nodesize, kBgMetadata, &new_left)) return false;
            if (kps.size() <= max_kps) {
                if (!pack_internal(tmp1.data(), new_left, kps.data(), static_cast<uint32_t>(kps.size()))) return false;
                if (!record_tree_block_alloc(new_left, owner, cur_level, kps[0].key, track_extent_tree)) return false;
                update_block_group_used(new_left, static_cast<int64_t>(nodesize), track_extent_tree);
                has_split = false;
                child_left = new_left;
                child_left_key = kps[0].key;
            } else {
                const uint32_t total = static_cast<uint32_t>(kps.size());
                const uint32_t mid = total / 2u;
                if (!alloc_logical(nodesize, nodesize, kBgMetadata, &new_right)) return false;
                if (!pack_internal(tmp1.data(), new_left, kps.data(), mid) ||
                    !pack_internal(tmp2.data(), new_right, kps.data() + mid, total - mid)) {
                    return false;
                }
                if (!record_tree_block_alloc(new_left, owner, cur_level, kps[0].key, track_extent_tree)) return false;
                if (!record_tree_block_alloc(new_right, owner, cur_level, kps[mid].key, track_extent_tree)) return false;
                update_block_group_used(new_left, static_cast<int64_t>(nodesize), track_extent_tree);
                update_block_group_used(new_right, static_cast<int64_t>(nodesize), track_extent_tree);
                has_split = true;
                child_left = new_left;
                child_left_key = kps[0].key;
                child_right = new_right;
                child_right_key = kps[mid].key;
            }
            record_tree_block_free(path_logical[d], pnode_gen, owner, cur_level, track_extent_tree);
            update_block_group_used(path_logical[d], -static_cast<int64_t>(nodesize), track_extent_tree);
        }

        if (has_split) {
            if (cur_level + 1u >= kMaxTreeLevel) return false;
            const uint8_t new_lvl = static_cast<uint8_t>(cur_level + 1u);
            uint64_t new_root = 0;
            if (!alloc_logical(nodesize, nodesize, kBgMetadata, &new_root)) return false;
            __builtin_memset(tmp1.data(), 0, nodesize);
            uint8_t* kp0 = tmp1.data() + kHeaderSize;
            uint8_t* kp1 = kp0 + kKeyPtrSize;
            write_key(kp0, child_left_key);  wr_le64(kp0 + 17, child_left);  wr_le64(kp0 + 25, generation);
            write_key(kp1, child_right_key); wr_le64(kp1 + 17, child_right); wr_le64(kp1 + 25, generation);
            if (!write_cow_node(tmp1.data(), new_root, owner, 2u, new_lvl)) return false;
            if (!record_tree_block_alloc(new_root, owner, new_lvl, child_left_key, track_extent_tree)) return false;
            update_block_group_used(new_root, static_cast<int64_t>(nodesize), track_extent_tree);
            tree_root = new_root;
            tree_level = new_lvl;
        } else {
            tree_root = child_left;
            tree_level = cur_level;
        }
        return true;
    }

    // Core CoW B-tree exact-key delete.
    bool btree_del_raw(uint64_t& tree_root, uint8_t& tree_level, uint64_t owner,
                       const BtrfsKey& key, bool track_extent_tree) {
        if (read_only) return false;
        usr::Vec<uint8_t> path_bufs;
        if (!path_bufs.resize(kMaxTreeLevel * nodesize)) return false;
        uint64_t path_logical[kMaxTreeLevel]{};
        uint32_t path_slot[kMaxTreeLevel]{};
        uint32_t depth = 0;

        uint64_t cur = tree_root;
        for (;;) {
            if (depth >= kMaxTreeLevel) return false;
            uint8_t* nb = path_bufs.data() + static_cast<size_t>(depth) * nodesize;
            if (!read_node(cur, nb)) return false;
            path_logical[depth] = cur;
            const uint32_t nritems = rd_le32(nb + 0x60);
            const uint8_t lvl = nb[0x64];
            if (lvl == 0) break;
            if (nritems == 0) return false;
            uint32_t slot = 0;
            for (uint32_t i = 0; i < nritems; ++i) {
                const BtrfsKey k = read_key(nb + kHeaderSize + static_cast<size_t>(i) * kKeyPtrSize);
                if (cmp_key(k, key) <= 0) slot = i;
                else break;
            }
            path_slot[depth] = slot;
            cur = rd_le64(nb + kHeaderSize + static_cast<size_t>(slot) * kKeyPtrSize + 17u);
            ++depth;
        }

        const uint8_t* leaf = path_bufs.data() + static_cast<size_t>(depth) * nodesize;
        const uint64_t leaf_gen = rd_le64(leaf + 0x50);
        const uint32_t old_n = rd_le32(leaf + 0x60);
        usr::Vec<LeafItemRef> items;
        bool found = false;
        for (uint32_t i = 0; i < old_n; ++i) {
            const uint8_t* ip = leaf + kHeaderSize + static_cast<size_t>(i) * kItemSize;
            const BtrfsKey k = read_key(ip);
            if (cmp_key(k, key) == 0) {
                found = true;
                continue;
            }
            const uint32_t off = rd_le32(ip + 17);
            const uint32_t sz = rd_le32(ip + 21);
            if (!items.push(LeafItemRef{k, leaf + kHeaderSize + off, sz})) return false;
        }
        if (!found) return false;

        usr::Vec<uint8_t> tmp;
        if (!tmp.resize(nodesize)) return false;

        bool child_removed = false;
        uint64_t child_ptr = 0;
        BtrfsKey child_key{};
        uint8_t cur_level = 0;

        if (items.empty() && depth > 0) {
            // Empty non-root leaf: drop it from parent.
            child_removed = true;
            record_tree_block_free(path_logical[depth], leaf_gen, owner, 0, track_extent_tree);
            update_block_group_used(path_logical[depth], -static_cast<int64_t>(nodesize), track_extent_tree);
        } else {
            if (!alloc_logical(nodesize, nodesize, kBgMetadata, &child_ptr)) return false;
            if (!pack_leaf(tmp.data(), child_ptr, owner, items.data(), static_cast<uint32_t>(items.size()))) return false;
            if (!write_cow_node(tmp.data(), child_ptr, owner, static_cast<uint32_t>(items.size()), 0)) return false;
            child_key = items.empty() ? BtrfsKey{0, 0, 0} : items[0].key;
            if (!record_tree_block_alloc(child_ptr, owner, 0, child_key, track_extent_tree)) return false;
            update_block_group_used(child_ptr, static_cast<int64_t>(nodesize), track_extent_tree);
            record_tree_block_free(path_logical[depth], leaf_gen, owner, 0, track_extent_tree);
            update_block_group_used(path_logical[depth], -static_cast<int64_t>(nodesize), track_extent_tree);
        }

        for (uint32_t d = depth; d-- > 0;) {
            ++cur_level;
            const uint8_t* pnode = path_bufs.data() + static_cast<size_t>(d) * nodesize;
            const uint64_t pnode_gen = rd_le64(pnode + 0x50);
            const uint32_t pn = rd_le32(pnode + 0x60);
            const uint32_t pslot = path_slot[d];

            struct KpEntry { BtrfsKey key; uint64_t ptr; uint64_t gen; };
            usr::Vec<KpEntry> kps;
            for (uint32_t i = 0; i < pn; ++i) {
                const uint8_t* kp = pnode + kHeaderSize + static_cast<size_t>(i) * kKeyPtrSize;
                if (i == pslot) {
                    if (!child_removed && !kps.push(KpEntry{child_key, child_ptr, generation})) return false;
                } else {
                    if (!kps.push(KpEntry{read_key(kp), rd_le64(kp + 17), rd_le64(kp + 25)})) return false;
                }
            }
            record_tree_block_free(path_logical[d], pnode_gen, owner, cur_level, track_extent_tree);
            update_block_group_used(path_logical[d], -static_cast<int64_t>(nodesize), track_extent_tree);

            if (kps.empty() && d > 0) {
                child_removed = true;
                continue;
            }
            if (d == 0 && kps.size() == 1u) {
                // Collapse single-child root directly to its remaining child.
                tree_root = kps[0].ptr;
                tree_level = static_cast<uint8_t>(cur_level - 1u);
                return true;
            }
            uint64_t new_p = 0;
            if (!alloc_logical(nodesize, nodesize, kBgMetadata, &new_p)) return false;
            __builtin_memset(tmp.data(), 0, nodesize);
            for (size_t i = 0; i < kps.size(); ++i) {
                uint8_t* kp = tmp.data() + kHeaderSize + i * kKeyPtrSize;
                write_key(kp, kps[i].key);
                wr_le64(kp + 17, kps[i].ptr);
                wr_le64(kp + 25, kps[i].gen);
            }
            if (!write_cow_node(tmp.data(), new_p, owner, static_cast<uint32_t>(kps.size()), cur_level)) return false;
            child_key = kps.empty() ? BtrfsKey{0, 0, 0} : kps[0].key;
            if (!record_tree_block_alloc(new_p, owner, cur_level, child_key, track_extent_tree)) return false;
            update_block_group_used(new_p, static_cast<int64_t>(nodesize), track_extent_tree);
            child_ptr = new_p;
            child_removed = false;
        }

        tree_root = child_ptr;
        tree_level = cur_level;
        return true;
    }

    bool fs_put(const BtrfsKey& k, const uint8_t* data, uint32_t sz) {
        if (!btree_put_raw(fs_root.bytenr, fs_root.level, kFsTreeObjectId, k, data, sz, true)) return false;
        fs_root.generation = generation;
        fs_root.dirty = true;
        dirty = true;
        return true;
    }

    bool fs_del(const BtrfsKey& k) {
        if (!btree_del_raw(fs_root.bytenr, fs_root.level, kFsTreeObjectId, k, true)) return false;
        fs_root.generation = generation;
        fs_root.dirty = true;
        dirty = true;
        return true;
    }

    // --- Extent Data & CSUM Helpers ---

    bool record_data_extent_alloc(uint64_t logical, uint64_t len, uint64_t ino, uint64_t file_off,
                                  const uint8_t* data) {
        bytes_used += len;
        if (extent_root.bytenr != 0) {
            uint8_t item[kExtentItemHeaderSize + 29u]{};
            wr_le64(item + 0x00, 1ULL);
            wr_le64(item + 0x08, generation);
            wr_le64(item + 0x10, kExtentFlagData);
            item[0x18] = kKeyExtentDataRef;
            wr_le64(item + 0x19, kFsTreeObjectId);
            wr_le64(item + 0x21, ino);
            wr_le64(item + 0x29, file_off);
            wr_le32(item + 0x31, 1u);
            if (!btree_put_raw(extent_root.bytenr, extent_root.level, kExtentTreeObjectId,
                               BtrfsKey{logical, kKeyExtentItem, len}, item, sizeof(item), false)) {
                return false;
            }
            update_block_group_used(logical, static_cast<int64_t>(len), true);
            extent_root.dirty = true;
        }
        if (csum_root.bytenr != 0 && data != nullptr) {
            const uint32_t cs = csum_bytes_for(csum_type);
            const uint32_t max_per_item = (nodesize - static_cast<uint32_t>(kHeaderSize) - 256u) / cs;
            uint64_t off = 0;
            usr::Vec<uint8_t> cbuf;
            while (off < len) {
                uint64_t secs = (len - off) / sectorsize;
                if (secs > max_per_item) secs = max_per_item;
                if (secs == 0) break;
                if (!cbuf.resize(static_cast<size_t>(secs) * cs)) return false;
                for (uint64_t s = 0; s < secs; ++s) {
                    uint8_t tmp[kCsumSize]{};
                    compute_csum(csum_type, data + off + s * sectorsize, sectorsize, tmp);
                    __builtin_memcpy(cbuf.data() + s * cs, tmp, cs);
                }
                if (!btree_put_raw(csum_root.bytenr, csum_root.level, kCsumTreeObjectId,
                                   BtrfsKey{kExtentCsumObjectId, kKeyExtentCsum, logical + off},
                                   cbuf.data(), static_cast<uint32_t>(cbuf.size()), true)) {
                    return false;
                }
                csum_root.dirty = true;
                off += secs * sectorsize;
            }
        }
        return true;
    }

    void free_data_extent(uint64_t logical, uint64_t len) {
        if (logical == 0 || len == 0) return;
        if (bytes_used >= len) bytes_used -= len;
        (void)deferred_frees.push(AllocRange{logical, len});
        if (extent_root.bytenr != 0) {
            (void)btree_del_raw(extent_root.bytenr, extent_root.level, kExtentTreeObjectId,
                                BtrfsKey{logical, kKeyExtentItem, len}, false);
            update_block_group_used(logical, -static_cast<int64_t>(len), true);
            extent_root.dirty = true;
        }
        if (csum_root.bytenr != 0) {
            usr::Vec<BtrfsKey> ckeys;
            (void)btree_scan(csum_root.bytenr,
                             BtrfsKey{kExtentCsumObjectId, kKeyExtentCsum, logical},
                             BtrfsKey{kExtentCsumObjectId, kKeyExtentCsum, logical + len - 1u},
                             [&](const BtrfsKey& k, const uint8_t*, size_t) -> bool {
                                 (void)ckeys.push(k);
                                 return true;
                             });
            for (size_t i = 0; i < ckeys.size(); ++i) {
                (void)btree_del_raw(csum_root.bytenr, csum_root.level, kCsumTreeObjectId, ckeys[i], true);
            }
            csum_root.dirty = true;
        }
    }

    // --- Transaction Commit (Atomic CoW Superblock Update) ---

    bool update_root_item(const TreeRoot& tr, bool track_extent_tree = true) {
        if (tr.bytenr == 0) return true;
        const BtrfsKey min_k{tr.objectid, kKeyRootItem, 0};
        const BtrfsKey max_k{tr.objectid, kKeyRootItem, ~0ULL};
        BtrfsKey found_k{};
        usr::Vec<uint8_t> raw;
        bool found = false;
        (void)btree_scan(root_tree_logical, min_k, max_k,
                         [&](const BtrfsKey& k, const uint8_t* data, size_t sz) -> bool {
                             if (sz >= kRootItemMinSize) {
                                 found_k = k;
                                 if (raw.resize(sz)) {
                                     __builtin_memcpy(raw.data(), data, sz);
                                     found = true;
                                 }
                             }
                             return false;
                         });
        if (!found) return false;
        wr_le64(raw.data() + 0xA0, generation);
        wr_le64(raw.data() + 0xB0, tr.bytenr);
        raw[0xEE] = tr.level;
        return btree_put_raw(root_tree_logical, root_tree_level, kRootTreeObjectId,
                             found_k, raw.data(), static_cast<uint32_t>(raw.size()), track_extent_tree);
    }

    bool commit_transaction() {
        if (read_only) return true;
        if (!dirty) return true;

        // Update subvolume FS, CSUM, and Extent ROOT_ITEMs in Root Tree.
        // Update extent_root last with track_extent_tree=false so its recorded bytenr is final.
        if (fs_root.dirty && !update_root_item(fs_root, true)) return false;
        if (csum_root.dirty && csum_root.bytenr != 0 && !update_root_item(csum_root, true)) return false;
        if (extent_root.dirty && extent_root.bytenr != 0 && !update_root_item(extent_root, false)) return false;

        // Sync all data extents and CoW B-tree nodes before updating the superblock!
        if (io.sync && !io.sync(io.ctx)) return false;

        wr_le64(sb_raw + 0x30, kSuperblockOffset);
        wr_le64(sb_raw + 0x48, generation);
        wr_le64(sb_raw + 0x50, root_tree_logical);
        wr_le64(sb_raw + 0x78, bytes_used);
        sb_raw[0xC6] = root_tree_level;
        stamp_csum(csum_type, sb_raw, kSuperblockSize);

        if (!write_phys(kSuperblockOffset, sb_raw, kSuperblockSize)) return false;
        if (total_bytes >= kSuperblockBackup1 + kSuperblockSize) {
            uint8_t sb_bak[kSuperblockSize];
            __builtin_memcpy(sb_bak, sb_raw, kSuperblockSize);
            wr_le64(sb_bak + 0x30, kSuperblockBackup1);
            stamp_csum(csum_type, sb_bak, kSuperblockSize);
            (void)write_phys(kSuperblockBackup1, sb_bak, kSuperblockSize);
        }
        if (io.sync && !io.sync(io.ctx)) return false;

        // Now that the new generation is durable on disk, release deferred old CoW blocks.
        for (size_t i = 0; i < deferred_frees.size(); ++i) {
            remove_used_range(deferred_frees[i].start);
        }
        deferred_frees.clear();
        fs_root.dirty = false;
        csum_root.dirty = false;
        extent_root.dirty = false;
        dirty = false;
        ++generation;
        return true;
    }

    // --- Inode & Directory Helpers ---

    bool read_inode_raw(uint64_t ino, uint8_t out[kInodeItemSize]) {
        bool found = false;
        const BtrfsKey min_k{ino, kKeyInodeItem, 0};
        const BtrfsKey max_k{ino, kKeyInodeItem, ~0ULL};
        if (!btree_scan(fs_root.bytenr, min_k, max_k,
                        [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
                            if (sz < kInodeItemSize) return true;
                            __builtin_memcpy(out, data, kInodeItemSize);
                            found = true;
                            return false;
                        })) {
            return false;
        }
        return found;
    }

    static void decode_inode(uint64_t ino, const uint8_t data[kInodeItemSize], BtrfsInode* out) {
        const uint32_t mode = rd_le32(data + 0x34);
        out->ino = ino;
        out->size = rd_le64(data + 0x10);
        out->nbytes = rd_le64(data + 0x18);
        out->nlink = rd_le32(data + 0x28);
        out->uid = rd_le32(data + 0x2C);
        out->gid = rd_le32(data + 0x30);
        out->mode = mode;
        out->sequence = rd_le64(data + 0x48);
        out->ctime_sec = rd_le64(data + 0x7C);
        out->ctime_nsec = rd_le32(data + 0x84);
        out->mtime_sec = rd_le64(data + 0x88);
        out->mtime_nsec = rd_le32(data + 0x90);
        out->is_dir = (mode & 0170000u) == 0040000u;
        out->is_symlink = (mode & 0170000u) == 0120000u;
    }

    bool read_inode(uint64_t ino, BtrfsInode* out) {
        uint8_t raw[kInodeItemSize];
        if (!read_inode_raw(ino, raw)) return false;
        decode_inode(ino, raw, out);
        return true;
    }

    bool write_inode_item(const BtrfsInode& ino) {
        uint8_t raw[kInodeItemSize]{};
        (void)read_inode_raw(ino.ino, raw);
        if (rd_le64(raw + 0x00) == 0) wr_le64(raw + 0x00, generation);
        wr_le64(raw + 0x08, generation);
        wr_le64(raw + 0x10, ino.size);
        wr_le64(raw + 0x18, ino.nbytes);
        wr_le32(raw + 0x28, ino.nlink);
        wr_le32(raw + 0x2C, ino.uid);
        wr_le32(raw + 0x30, ino.gid);
        wr_le32(raw + 0x34, ino.mode);
        wr_le64(raw + 0x48, ino.sequence);
        wr_le64(raw + 0x7C, ino.ctime_sec);
        wr_le32(raw + 0x84, ino.ctime_nsec);
        wr_le64(raw + 0x88, ino.mtime_sec);
        wr_le32(raw + 0x90, ino.mtime_nsec);
        if (rd_le64(raw + 0x94) == 0) wr_le64(raw + 0x94, ino.ctime_sec);
        const bool ok = fs_put(BtrfsKey{ino.ino, kKeyInodeItem, 0}, raw, kInodeItemSize);
        if (ok && ino.ino == root_inode.ino) root_inode = ino;
        return ok;
    }

    bool dir_lookup_key_type(uint64_t dir_ino, uint8_t key_type,
                             const char* name, size_t nlen, uint64_t* child_ino,
                             uint64_t* dir_idx_out = nullptr) {
        bool found = false;
        const BtrfsKey min_k{dir_ino, key_type, 0};
        const BtrfsKey max_k{dir_ino, key_type, ~0ULL};
        (void)btree_scan(fs_root.bytenr, min_k, max_k,
                         [&](const BtrfsKey& k, const uint8_t* data, size_t sz) -> bool {
                             size_t off = 0;
                             while (off + kDirItemHeaderSize <= sz) {
                                 const BtrfsKey loc = read_key(data + off);
                                 const uint16_t data_len = rd_le16(data + off + 0x19);
                                 const uint16_t name_len = rd_le16(data + off + 0x1B);
                                 const size_t entry_sz = kDirItemHeaderSize + name_len + data_len;
                                 if (off + entry_sz > sz) break;
                                 if (name_len == nlen &&
                                     __builtin_memcmp(data + off + kDirItemHeaderSize, name, nlen) == 0 &&
                                     loc.type == kKeyInodeItem) {
                                     *child_ino = loc.objectid;
                                     if (dir_idx_out) *dir_idx_out = k.offset;
                                     found = true;
                                     return false;
                                 }
                                 off += entry_sz;
                             }
                             return true;
                         });
        return found;
    }

    bool dir_lookup(uint64_t dir_ino, const char* name, size_t nlen,
                    uint64_t* child_ino, uint64_t* dir_idx_out = nullptr) {
        if (dir_lookup_key_type(dir_ino, kKeyDirIndex, name, nlen, child_ino, dir_idx_out)) return true;
        return dir_lookup_key_type(dir_ino, kKeyDirItem, name, nlen, child_ino, nullptr);
    }

    bool resolve_path(const char* rel, size_t rlen, BtrfsInode* out) {
        while (rlen > 0 && rel[0] == '/') { ++rel; --rlen; }
        while (rlen > 0 && rel[rlen - 1] == '/') --rlen;
        if (rlen == 0 || (rlen == 1 && rel[0] == '.')) {
            *out = root_inode;
            return true;
        }
        BtrfsInode cur = root_inode;
        size_t p = 0;
        while (p < rlen) {
            while (p < rlen && rel[p] == '/') ++p;
            if (p >= rlen) break;
            const size_t start = p;
            while (p < rlen && rel[p] != '/') ++p;
            const size_t clen = p - start;
            if (clen == 1 && rel[start] == '.') continue;
            if (!cur.is_dir) return false;
            uint64_t child_ino = 0;
            if (!dir_lookup(cur.ino, rel + start, clen, &child_ino)) return false;
            if (!read_inode(child_ino, &cur)) return false;
        }
        *out = cur;
        return true;
    }

    bool resolve_parent(const char* rel, size_t rlen, BtrfsInode* parent_out,
                        const char** leaf_out, size_t* leaf_len_out) {
        while (rlen > 0 && rel[0] == '/') { ++rel; --rlen; }
        while (rlen > 0 && rel[rlen - 1] == '/') --rlen;
        if (rlen == 0) return false;
        size_t slash = rlen;
        for (size_t i = 0; i < rlen; ++i) {
            if (rel[i] == '/') slash = i;
        }
        if (slash == rlen) {
            *parent_out = root_inode;
            *leaf_out = rel;
            *leaf_len_out = rlen;
            return true;
        }
        if (!resolve_path(rel, slash, parent_out) || !parent_out->is_dir) return false;
        *leaf_out = rel + slash + 1u;
        *leaf_len_out = rlen - slash - 1u;
        return *leaf_len_out > 0;
    }

    // Calls add(name, length, is a directory)
    template <class Add> bool list_dir(uint64_t dir_ino, Add&& add) {
        bool any = false;
        auto scan_type = [&](uint8_t key_type) {
            return btree_scan(fs_root.bytenr, BtrfsKey{dir_ino, key_type, 0}, BtrfsKey{dir_ino, key_type, ~0ULL},
                              [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
                                  size_t off = 0;
                                  while (off + kDirItemHeaderSize <= sz) {
                                      const uint16_t data_len = rd_le16(data + off + 0x19);
                                      const uint16_t name_len = rd_le16(data + off + 0x1B);
                                      const size_t entry_sz = kDirItemHeaderSize + name_len + data_len;
                                      if (off + entry_sz > sz) break;
                                      if (name_len > 0) {
                                          add(reinterpret_cast<const char*>(data + off + kDirItemHeaderSize), name_len, data[off + 0x1D] == kFtDir);
                                          any = true;
                                      }
                                      off += entry_sz;
                                  }
                                  return true;
                              });
        };
        return scan_type(kKeyDirIndex) && (any || scan_type(kKeyDirItem));
    }

    bool dir_is_empty(uint64_t dir_ino) {
        bool has_entry = false;
        (void)btree_scan(fs_root.bytenr,
                         BtrfsKey{dir_ino, kKeyDirIndex, 0},
                         BtrfsKey{dir_ino, kKeyDirIndex, ~0ULL},
                         [&](const BtrfsKey&, const uint8_t*, size_t sz) -> bool {
                             if (sz >= kDirItemHeaderSize) has_entry = true;
                             return !has_entry;
                         });
        return !has_entry;
    }

    // Whether a directory is another one or anywhere below it.
    bool is_within(uint64_t ino, uint64_t dir_ino) {
        while (ino != dir_ino) {
            uint64_t parent = ino; // the root is its own parent
            (void)btree_scan(fs_root.bytenr, BtrfsKey{ino, kKeyInodeRef, 0}, BtrfsKey{ino, kKeyInodeRef, ~0ULL},
                             [&](const BtrfsKey& k, const uint8_t*, size_t) -> bool {
                                 parent = k.offset;
                                 return false;
                             });
            if (parent == ino) return false;
            ino = parent;
        }
        return true;
    }

    uint64_t next_dir_index(uint64_t dir_ino) {
        uint64_t max_idx = 1ULL;
        (void)btree_scan(fs_root.bytenr,
                         BtrfsKey{dir_ino, kKeyDirIndex, 0},
                         BtrfsKey{dir_ino, kKeyDirIndex, ~0ULL},
                         [&](const BtrfsKey& k, const uint8_t*, size_t) -> bool {
                             if (k.offset > max_idx) max_idx = k.offset;
                             return true;
                         });
        return max_idx + 1ULL;
    }

    bool add_dir_entry(uint64_t dir_ino, uint64_t child_ino, uint8_t ft,
                       const char* name, size_t nlen) {
        if (nlen == 0 || nlen > 255u) return false;
        const uint64_t idx = next_dir_index(dir_ino);
        const uint64_t hash = btrfs_name_hash(name, nlen);

        // 1. Build 30 + nlen DIR_ITEM / DIR_INDEX entry.
        usr::Vec<uint8_t> entry;
        if (!entry.resize(kDirItemHeaderSize + nlen)) return false;
        __builtin_memset(entry.data(), 0, kDirItemHeaderSize);
        write_key(entry.data(), BtrfsKey{child_ino, kKeyInodeItem, 0});
        wr_le64(entry.data() + 0x11, generation);
        wr_le16(entry.data() + 0x19, 0u);
        wr_le16(entry.data() + 0x1B, static_cast<uint16_t>(nlen));
        entry[0x1D] = ft;
        __builtin_memcpy(entry.data() + kDirItemHeaderSize, name, nlen);

        // 2. Insert DIR_INDEX.
        if (!fs_put(BtrfsKey{dir_ino, kKeyDirIndex, idx}, entry.data(), static_cast<uint32_t>(entry.size()))) {
            return false;
        }

        // 3. Insert or append to DIR_ITEM (handles CRC32C hash collisions cleanly).
        const BtrfsKey dk{dir_ino, kKeyDirItem, hash};
        usr::Vec<uint8_t> dpayload;
        (void)btree_scan(fs_root.bytenr, dk, dk,
                         [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
                             (void)dpayload.append(data, sz);
                             return false;
                         });
        if (!dpayload.append(entry.data(), entry.size())) return false;
        if (!fs_put(dk, dpayload.data(), static_cast<uint32_t>(dpayload.size()))) return false;

        // 4. Insert/append INODE_REF (child_ino, INODE_REF, dir_ino).
        const BtrfsKey rk{child_ino, kKeyInodeRef, dir_ino};
        usr::Vec<uint8_t> rpayload;
        (void)btree_scan(fs_root.bytenr, rk, rk,
                         [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
                             (void)rpayload.append(data, sz);
                             return false;
                         });
        const size_t roff = rpayload.size();
        if (!rpayload.resize(roff + kInodeRefHeaderSize + nlen)) return false;
        wr_le64(rpayload.data() + roff + 0x00, idx);
        wr_le16(rpayload.data() + roff + 0x08, static_cast<uint16_t>(nlen));
        __builtin_memcpy(rpayload.data() + roff + kInodeRefHeaderSize, name, nlen);
        if (!fs_put(rk, rpayload.data(), static_cast<uint32_t>(rpayload.size()))) return false;

        // 5. Update parent directory INODE_ITEM size & timestamps.
        BtrfsInode p{};
        if (read_inode(dir_ino, &p)) {
            p.size += static_cast<uint64_t>(nlen) * 2ULL;
            p.mtime_sec = p.ctime_sec = now_sec();
            ++p.sequence;
            if (!write_inode_item(p)) return false;
        }
        return true;
    }

    bool remove_dir_entry(uint64_t dir_ino, uint64_t child_ino,
                          const char* name, size_t nlen, uint64_t dir_idx) {
        // 1. Delete DIR_INDEX.
        if (dir_idx != 0) (void)fs_del(BtrfsKey{dir_ino, kKeyDirIndex, dir_idx});

        // 2. Remove matching entry from DIR_ITEM (preserve other hash-colliding entries if any).
        const BtrfsKey dk{dir_ino, kKeyDirItem, btrfs_name_hash(name, nlen)};
        usr::Vec<uint8_t> kept;
        bool had_dk = false;
        (void)btree_scan(fs_root.bytenr, dk, dk,
                         [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
                             had_dk = true;
                             size_t off = 0;
                             while (off + kDirItemHeaderSize <= sz) {
                                 const uint16_t dlen = rd_le16(data + off + 0x19);
                                 const uint16_t nml = rd_le16(data + off + 0x1B);
                                 const size_t esz = kDirItemHeaderSize + nml + dlen;
                                 if (off + esz > sz) break;
                                 const bool match = (nml == nlen &&
                                     __builtin_memcmp(data + off + kDirItemHeaderSize, name, nlen) == 0);
                                 if (!match) (void)kept.append(data + off, esz);
                                 off += esz;
                             }
                             return false;
                         });
        if (had_dk) {
            if (kept.empty()) (void)fs_del(dk);
            else (void)fs_put(dk, kept.data(), static_cast<uint32_t>(kept.size()));
        }

        // 3. Remove matching entry from INODE_REF.
        const BtrfsKey rk{child_ino, kKeyInodeRef, dir_ino};
        usr::Vec<uint8_t> rkept;
        bool had_rk = false;
        (void)btree_scan(fs_root.bytenr, rk, rk,
                         [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
                             had_rk = true;
                             size_t off = 0;
                             while (off + kInodeRefHeaderSize <= sz) {
                                 const uint16_t nml = rd_le16(data + off + 0x08);
                                 const size_t esz = kInodeRefHeaderSize + nml;
                                 if (off + esz > sz) break;
                                 const bool match = (nml == nlen &&
                                     __builtin_memcmp(data + off + kInodeRefHeaderSize, name, nlen) == 0);
                                 if (!match) (void)rkept.append(data + off, esz);
                                 off += esz;
                             }
                             return false;
                         });
        if (had_rk) {
            if (rkept.empty()) (void)fs_del(rk);
            else (void)fs_put(rk, rkept.data(), static_cast<uint32_t>(rkept.size()));
        }

        // 4. Update parent directory INODE_ITEM.
        BtrfsInode p{};
        if (read_inode(dir_ino, &p)) {
            const uint64_t dec = static_cast<uint64_t>(nlen) * 2ULL;
            p.size = (p.size > dec) ? (p.size - dec) : 0ULL;
            p.mtime_sec = p.ctime_sec = now_sec();
            ++p.sequence;
            (void)write_inode_item(p);
        }
        return true;
    }

    // --- File Read ---

    bool read_file(const BtrfsInode& ino, uint64_t file_off, uint8_t* dst, size_t len, size_t* got_out) {
        *got_out = 0;
        if (file_off >= ino.size || len == 0) return true;
        size_t want = len;
        if (want > ino.size - file_off) want = static_cast<size_t>(ino.size - file_off);
        __builtin_memset(dst, 0, want);

        const uint64_t req_end = file_off + want;
        const BtrfsKey min_k{ino.ino, kKeyExtentData, 0};
        const BtrfsKey max_k{ino.ino, kKeyExtentData, req_end - 1u};
        bool io_err = false;

        if (!btree_scan(fs_root.bytenr, min_k, max_k,
                        [&](const BtrfsKey& k, const uint8_t* data, size_t sz) -> bool {
                            if (sz < kExtentInlineOffset) return true;
                            const uint64_t ram_bytes = rd_le64(data + 0x08);
                            const uint8_t compression = data[0x10];
                            const uint8_t encryption = data[0x11];
                            const uint16_t other_enc = rd_le16(data + 0x12);
                            const uint8_t ext_type = data[0x14];

                            const uint64_t ext_start = k.offset;
                            uint64_t ext_end = ext_start;
                            if (ext_type == kExtentInline) {
                                const uint64_t ext_len = compression ? ram_bytes
                                    : (ram_bytes < (sz - kExtentInlineOffset) ? ram_bytes : (sz - kExtentInlineOffset));
                                ext_end = ext_start + ext_len;
                            } else if (ext_type == kExtentReg || ext_type == kExtentPrealloc) {
                                if (sz < kExtentRegSize) return true;
                                ext_end = ext_start + rd_le64(data + 0x2D);
                            } else {
                                return true;
                            }

                            const uint64_t ov_start = (file_off > ext_start) ? file_off : ext_start;
                            const uint64_t ov_end = (req_end < ext_end) ? req_end : ext_end;
                            if (ov_start >= ov_end) return true;

                            if (encryption != 0 || other_enc != 0 ||
                                (compression != 0 && compression != 1 && compression != 3)) {
                                io_err = true;
                                return false;
                            }

                            const size_t ov_len = static_cast<size_t>(ov_end - ov_start);
                            const size_t dst_off = static_cast<size_t>(ov_start - file_off);
                            if (compression == 0) {
                                if (ext_type == kExtentInline) {
                                    const size_t src_off = static_cast<size_t>(ov_start - ext_start);
                                    __builtin_memcpy(dst + dst_off, data + kExtentInlineOffset + src_off, ov_len);
                                } else if (ext_type == kExtentReg) {
                                    const uint64_t disk_bytenr = rd_le64(data + 0x15);
                                    const uint64_t disk_offset = rd_le64(data + 0x25);
                                    if (disk_bytenr != 0) {
                                        const uint64_t log_addr = disk_bytenr + disk_offset + (ov_start - ext_start);
                                        if (!read_logical(log_addr, dst + dst_off, ov_len)) {
                                            io_err = true;
                                            return false;
                                        }
                                    }
                                }
                            } else if (ext_type == kExtentInline || ext_type == kExtentReg) {
                                if (ram_bytes == 0 || ram_bytes > (2u << 20)) {
                                    io_err = true;
                                    return false;
                                }
                                usr::Vec<uint8_t> comp_buf, raw_buf;
                                const uint8_t* csrc = nullptr;
                                size_t csrc_len = 0;
                                uint64_t disk_offset = 0;
                                if (ext_type == kExtentInline) {
                                    csrc = data + kExtentInlineOffset;
                                    csrc_len = sz - kExtentInlineOffset;
                                } else {
                                    const uint64_t disk_bytenr = rd_le64(data + 0x15);
                                    const uint64_t disk_num_bytes = rd_le64(data + 0x1D);
                                    disk_offset = rd_le64(data + 0x25);
                                    if (disk_bytenr == 0) return true;
                                    if (disk_num_bytes == 0 || disk_num_bytes > (2u << 20) ||
                                        !comp_buf.resize(static_cast<size_t>(disk_num_bytes)) ||
                                        !read_logical(disk_bytenr, comp_buf.data(), static_cast<size_t>(disk_num_bytes))) {
                                        io_err = true;
                                        return false;
                                    }
                                    csrc = comp_buf.data();
                                    csrc_len = static_cast<size_t>(disk_num_bytes);
                                }
                                if (!raw_buf.resize(static_cast<size_t>(ram_bytes))) {
                                    io_err = true;
                                    return false;
                                }
                                size_t dec_len = 0;
                                const bool dec_ok = (compression == 1)
                                    ? usr::inflate_zlib(csrc, csrc_len, raw_buf.data(), raw_buf.size(), &dec_len)
                                    : usr::decompress_zstd(csrc, csrc_len, raw_buf.data(), raw_buf.size(), &dec_len, true);
                                const uint64_t src_off = disk_offset + (ov_start - ext_start);
                                if (!dec_ok || src_off + ov_len > ram_bytes) {
                                    io_err = true;
                                    return false;
                                }
                                // Zeros follow where the compressed data ends before the last sector.
                                if (src_off < dec_len) __builtin_memcpy(dst + dst_off, raw_buf.data() + src_off, src_off + ov_len < dec_len ? ov_len : dec_len - src_off);
                            }
                            return true;
                        })) {
            return false;
        }
        if (io_err) return false;
        *got_out = want;
        return true;
    }

    // --- File Create / Mkdir / Unlink / Rename / Truncate / Write ---

    bool create_entry(uint64_t dir_ino, const char* name, size_t nlen, uint32_t mode,
                      uint32_t uid, uint32_t gid, BtrfsInode* out) {
        if (read_only || nlen == 0 || nlen > 255u) return false;
        uint64_t existing = 0;
        if (dir_lookup(dir_ino, name, nlen, &existing)) return false;

        const uint64_t ino_num = next_ino++;
        const uint64_t now = now_sec();
        BtrfsInode ino{};
        ino.ino = ino_num;
        ino.size = 0;
        ino.nbytes = 0;
        ino.nlink = 1u;
        ino.uid = uid;
        ino.gid = gid;
        ino.mode = mode;
        ino.mtime_sec = ino.ctime_sec = now;
        ino.sequence = 1ULL;
        ino.is_dir = (mode & 0170000u) == 0040000u;
        ino.is_symlink = (mode & 0170000u) == 0120000u;

        if (!write_inode_item(ino)) return false;
        const uint8_t ft = ino.is_dir ? kFtDir : (ino.is_symlink ? kFtSymlink : kFtRegFile);
        if (!add_dir_entry(dir_ino, ino_num, ft, name, nlen)) return false;
        if (out) *out = ino;
        return true;
    }

    struct OldExtent {
        uint64_t file_off;
        uint64_t file_len;
        uint8_t  type;
        uint8_t  compression;
        uint64_t disk_bytenr;
        uint64_t disk_num_bytes;
        uint64_t disk_offset;
        uint64_t ram_bytes;
    };

    void collect_extents(uint64_t ino, usr::Vec<OldExtent>& out) {
        out.clear();
        (void)btree_scan(fs_root.bytenr,
                         BtrfsKey{ino, kKeyExtentData, 0},
                         BtrfsKey{ino, kKeyExtentData, ~0ULL},
                         [&](const BtrfsKey& k, const uint8_t* data, size_t sz) -> bool {
                             if (sz < kExtentInlineOffset) return true;
                             OldExtent e{};
                             e.file_off = k.offset;
                             e.ram_bytes = rd_le64(data + 0x08);
                             e.compression = data[0x10];
                             e.type = data[0x14];
                             if (e.type == kExtentInline) {
                                 e.file_len = e.compression ? e.ram_bytes
                                     : (e.ram_bytes < (sz - kExtentInlineOffset) ? e.ram_bytes : (sz - kExtentInlineOffset));
                             } else if (sz >= kExtentRegSize) {
                                 e.disk_bytenr = rd_le64(data + 0x15);
                                 e.disk_num_bytes = rd_le64(data + 0x1D);
                                 e.disk_offset = rd_le64(data + 0x25);
                                 e.file_len = rd_le64(data + 0x2D);
                             }
                             (void)out.push(e);
                             return true;
                         });
    }

    bool write_reg_extent_item(uint64_t ino, uint64_t file_off, uint64_t disk_bytenr,
                               uint64_t disk_num_bytes, uint64_t disk_offset, uint64_t num_bytes) {
        uint8_t ext[kExtentRegSize]{};
        wr_le64(ext + 0x00, generation);
        wr_le64(ext + 0x08, disk_num_bytes); // ram_bytes
        ext[0x10] = 0u; // uncompressed
        ext[0x11] = 0u;
        wr_le16(ext + 0x12, 0u);
        ext[0x14] = kExtentReg;
        wr_le64(ext + 0x15, disk_bytenr);
        wr_le64(ext + 0x1D, disk_num_bytes);
        wr_le64(ext + 0x25, disk_offset);
        wr_le64(ext + 0x2D, num_bytes);
        return fs_put(BtrfsKey{ino, kKeyExtentData, file_off}, ext, kExtentRegSize);
    }

    bool truncate_file(BtrfsInode& ino, uint64_t new_size) {
        if (read_only || ino.is_dir) return false;
        if (new_size == ino.size) return true;

        if (new_size < ino.size) {
            const uint64_t keep_aligned = (new_size + sectorsize - 1u) & ~static_cast<uint64_t>(sectorsize - 1u);
            usr::Vec<OldExtent> exts;
            collect_extents(ino.ino, exts);

            // If shrinking into the middle of a regular extent sector, CoW-zero [new_size, keep_aligned)
            // so subsequent extends read zeros and data CSUMs remain valid.
            if (new_size < keep_aligned) {
                bool overlaps_reg = false;
                for (size_t i = 0; i < exts.size(); ++i) {
                    if (exts[i].type == kExtentReg &&
                        exts[i].file_off < keep_aligned &&
                        exts[i].file_off + exts[i].file_len > new_size) {
                        overlaps_reg = true;
                        break;
                    }
                }
                if (overlaps_reg) {
                    const size_t zlen = static_cast<size_t>(keep_aligned - new_size);
                    usr::Vec<uint8_t> zeros;
                    if (!zeros.resize(zlen)) return false;
                    size_t w = 0;
                    if (!write_file(ino, new_size, zeros.data(), zlen, &w)) return false;
                    collect_extents(ino.ino, exts);
                }
            }

            uint64_t new_nbytes = 0;

            for (size_t i = 0; i < exts.size(); ++i) {
                const OldExtent& e = exts[i];
                if (e.type == kExtentInline) {
                    if (new_size == 0) {
                        (void)fs_del(BtrfsKey{ino.ino, kKeyExtentData, e.file_off});
                    } else if (new_size < e.file_len) {
                        usr::Vec<uint8_t> tmp;
                        size_t got = 0;
                        if (!tmp.resize(static_cast<size_t>(new_size)) ||
                            !read_file(ino, 0, tmp.data(), static_cast<size_t>(new_size), &got)) {
                            return false;
                        }
                        usr::Vec<uint8_t> item;
                        if (!item.resize(kExtentInlineOffset + static_cast<size_t>(new_size))) return false;
                        __builtin_memset(item.data(), 0, kExtentInlineOffset);
                        wr_le64(item.data() + 0x00, generation);
                        wr_le64(item.data() + 0x08, new_size);
                        item[0x14] = kExtentInline;
                        __builtin_memcpy(item.data() + kExtentInlineOffset, tmp.data(), static_cast<size_t>(new_size));
                        if (!fs_put(BtrfsKey{ino.ino, kKeyExtentData, 0}, item.data(), static_cast<uint32_t>(item.size()))) {
                            return false;
                        }
                        new_nbytes += new_size;
                    } else {
                        new_nbytes += e.file_len;
                    }
                    continue;
                }
                const uint64_t e_end = e.file_off + e.file_len;
                if (e.file_off >= keep_aligned) {
                    (void)fs_del(BtrfsKey{ino.ino, kKeyExtentData, e.file_off});
                    if (e.disk_bytenr && e.disk_offset == 0 && e.file_len == e.disk_num_bytes) {
                        free_data_extent(e.disk_bytenr, e.disk_num_bytes);
                    }
                } else if (e_end > keep_aligned) {
                    const uint64_t trim_len = keep_aligned - e.file_off;
                    if (!write_reg_extent_item(ino.ino, e.file_off, e.disk_bytenr, e.disk_num_bytes,
                                               e.disk_offset, trim_len)) {
                        return false;
                    }
                    new_nbytes += trim_len;
                } else {
                    new_nbytes += e.file_len;
                }
            }
            ino.nbytes = new_nbytes;
        }

        ino.size = new_size;
        ino.mtime_sec = ino.ctime_sec = now_sec();
        ++ino.sequence;
        return write_inode_item(ino);
    }

    // CoW file write supporting inline small files and sectorsize-aligned regular CoW extents.
    bool write_file(BtrfsInode& ino, uint64_t file_off, const uint8_t* src, size_t len, size_t* written_out) {
        *written_out = 0;
        if (read_only || ino.is_dir) return false;
        if (len == 0) return true;

        const uint64_t end_off = file_off + len;
        const uint64_t new_size = (end_off > ino.size) ? end_off : ino.size;

        // Fast path: small file fitting cleanly in an inline extent (<= kMaxInlineBytes, no regular extents).
        if (new_size <= kMaxInlineBytes) {
            usr::Vec<OldExtent> exts;
            collect_extents(ino.ino, exts);
            bool has_reg = false;
            for (size_t i = 0; i < exts.size(); ++i) {
                if (exts[i].type != kExtentInline) has_reg = true;
            }
            if (!has_reg) {
                usr::Vec<uint8_t> item;
                if (!item.resize(kExtentInlineOffset + static_cast<size_t>(new_size))) return false;
                __builtin_memset(item.data(), 0, item.size());
                if (ino.size > 0) {
                    size_t got = 0;
                    if (!read_file(ino, 0, item.data() + kExtentInlineOffset, static_cast<size_t>(ino.size), &got)) {
                        return false;
                    }
                }
                __builtin_memcpy(item.data() + kExtentInlineOffset + file_off, src, len);
                wr_le64(item.data() + 0x00, generation);
                wr_le64(item.data() + 0x08, new_size);
                item[0x14] = kExtentInline;
                if (!fs_put(BtrfsKey{ino.ino, kKeyExtentData, 0}, item.data(), static_cast<uint32_t>(item.size()))) {
                    return false;
                }
                ino.size = new_size;
                ino.nbytes = new_size;
                ino.mtime_sec = ino.ctime_sec = now_sec();
                ++ino.sequence;
                if (!write_inode_item(ino)) return false;
                *written_out = len;
                return true;
            }
        }

        // Promote any existing inline extent to a sectorsize-aligned regular CoW extent first.
        usr::Vec<OldExtent> exts;
        collect_extents(ino.ino, exts);
        for (size_t i = 0; i < exts.size(); ++i) {
            if (exts[i].type == kExtentInline) {
                usr::Vec<uint8_t> page;
                if (!page.resize(sectorsize)) return false;
                __builtin_memset(page.data(), 0, sectorsize);
                size_t got = 0;
                if (ino.size > 0 && !read_file(ino, 0, page.data(), sectorsize, &got)) return false;
                uint64_t log_addr = 0;
                if (!alloc_logical(sectorsize, sectorsize, kBgData, &log_addr)) return false;
                if (!write_logical(log_addr, page.data(), sectorsize)) return false;
                if (!record_data_extent_alloc(log_addr, sectorsize, ino.ino, 0, page.data())) return false;
                (void)fs_del(BtrfsKey{ino.ino, kKeyExtentData, exts[i].file_off});
                if (!write_reg_extent_item(ino.ino, 0, log_addr, sectorsize, 0, sectorsize)) return false;
                collect_extents(ino.ino, exts);
                break;
            }
        }

        // Write CoW sectorsize-aligned extent covering [aligned_start, aligned_end).
        const uint64_t mask = static_cast<uint64_t>(sectorsize - 1u);
        const uint64_t aligned_start = file_off & ~mask;
        const uint64_t aligned_end = (end_off + mask) & ~mask;
        const uint64_t ext_len = aligned_end - aligned_start;

        usr::Vec<uint8_t> wbuf;
        if (!wbuf.resize(static_cast<size_t>(ext_len))) return false;
        __builtin_memset(wbuf.data(), 0, wbuf.size());

        // Preserve untouched head/tail bytes of partial edge sectors.
        if (file_off > aligned_start && aligned_start < ino.size) {
            size_t got = 0;
            if (!read_file(ino, aligned_start, wbuf.data(), sectorsize, &got)) return false;
        }
        if (end_off < aligned_end && aligned_end - sectorsize < ino.size) {
            const uint64_t tail_sec = aligned_end - sectorsize;
            if (tail_sec != aligned_start || file_off == aligned_start) {
                size_t got = 0;
                if (!read_file(ino, tail_sec, wbuf.data() + (tail_sec - aligned_start), sectorsize, &got)) {
                    return false;
                }
            }
        }
        __builtin_memcpy(wbuf.data() + (file_off - aligned_start), src, len);

        uint64_t new_logical = 0;
        if (!alloc_logical(ext_len, sectorsize, kBgData, &new_logical)) return false;
        if (!write_logical(new_logical, wbuf.data(), static_cast<size_t>(ext_len))) return false;
        if (!record_data_extent_alloc(new_logical, ext_len, ino.ino, aligned_start, wbuf.data())) return false;

        // Trim/split/delete any overlapping old regular extents in [aligned_start, aligned_end).
        for (size_t i = 0; i < exts.size(); ++i) {
            const OldExtent& e = exts[i];
            if (e.type == kExtentInline) continue;
            const uint64_t e_end = e.file_off + e.file_len;
            if (e_end <= aligned_start || e.file_off >= aligned_end) continue;

            (void)fs_del(BtrfsKey{ino.ino, kKeyExtentData, e.file_off});
            const bool keep_head = e.file_off < aligned_start;
            const bool keep_tail = e_end > aligned_end;
            if (keep_head) {
                const uint64_t head_len = aligned_start - e.file_off;
                if (!write_reg_extent_item(ino.ino, e.file_off, e.disk_bytenr, e.disk_num_bytes,
                                           e.disk_offset, head_len)) {
                    return false;
                }
            }
            if (keep_tail) {
                const uint64_t tail_skip = aligned_end - e.file_off;
                const uint64_t tail_len = e_end - aligned_end;
                if (!write_reg_extent_item(ino.ino, aligned_end, e.disk_bytenr, e.disk_num_bytes,
                                           e.disk_offset + tail_skip, tail_len)) {
                    return false;
                }
            }
            if (!keep_head && !keep_tail && e.disk_bytenr &&
                e.disk_offset == 0 && e.file_len == e.disk_num_bytes) {
                free_data_extent(e.disk_bytenr, e.disk_num_bytes);
            }
        }

        if (!write_reg_extent_item(ino.ino, aligned_start, new_logical, ext_len, 0, ext_len)) return false;

        // Recompute nbytes accurately from current extents.
        collect_extents(ino.ino, exts);
        uint64_t nb = 0;
        for (size_t i = 0; i < exts.size(); ++i) nb += exts[i].file_len;
        ino.size = new_size;
        ino.nbytes = nb;
        ino.mtime_sec = ino.ctime_sec = now_sec();
        ++ino.sequence;
        if (!write_inode_item(ino)) return false;

        *written_out = len;
        return true;
    }

    bool unlink_entry(const char* rel, size_t rlen) {
        BtrfsInode parent{};
        const char* leaf = nullptr;
        size_t llen = 0;
        return resolve_parent(rel, rlen, &parent, &leaf, &llen) && unlink_in(parent, leaf, llen);
    }

    bool unlink_in(const BtrfsInode& parent, const char* leaf, size_t llen) {
        if (read_only) return false;
        uint64_t child_ino = 0, dir_idx = 0;
        if (!dir_lookup(parent.ino, leaf, llen, &child_ino, &dir_idx)) return false;
        BtrfsInode child{};
        if (!read_inode(child_ino, &child)) return false;
        if (child.is_dir && !dir_is_empty(child.ino)) return false;

        if (!remove_dir_entry(parent.ino, child.ino, leaf, llen, dir_idx)) return false;
        if (child.nlink > 1u) {
            --child.nlink;
            child.ctime_sec = now_sec();
            ++child.sequence;
            return write_inode_item(child);
        }

        // Last link removed: free file extents and delete inode.
        if (!child.is_dir) {
            (void)truncate_file(child, 0);
        }
        return fs_del(BtrfsKey{child.ino, kKeyInodeItem, 0});
    }

    bool rename_entry(const char* src, size_t slen, const char* dst, size_t dlen) {
        BtrfsInode sp{}, dp{};
        const char *sleaf = nullptr, *dleaf = nullptr;
        size_t sllen = 0, dllen = 0;
        return resolve_parent(src, slen, &sp, &sleaf, &sllen) && resolve_parent(dst, dlen, &dp, &dleaf, &dllen) &&
               rename_in(sp, sleaf, sllen, dp, dleaf, dllen);
    }

    bool rename_in(const BtrfsInode& sp, const char* sleaf, size_t sllen, const BtrfsInode& dp, const char* dleaf, size_t dllen) {
        if (read_only) return false;
        uint64_t sino = 0, sidx = 0;
        if (!dir_lookup(sp.ino, sleaf, sllen, &sino, &sidx)) return false;
        BtrfsInode sent{};
        if (!read_inode(sino, &sent)) return false;

        if (sp.ino == dp.ino && sllen == dllen && __builtin_memcmp(sleaf, dleaf, sllen) == 0) {
            return true;
        }

        // If destination exists, remove it first (must be file or empty dir).
        uint64_t dino = 0;
        if (dir_lookup(dp.ino, dleaf, dllen, &dino)) {
            if (dino == sino) return true;
            if (!unlink_in(dp, dleaf, dllen)) return false;
        }

        const uint8_t ft = sent.is_dir ? kFtDir : (sent.is_symlink ? kFtSymlink : kFtRegFile);
        if (!remove_dir_entry(sp.ino, sino, sleaf, sllen, sidx)) return false;
        if (!add_dir_entry(dp.ino, sino, ft, dleaf, dllen)) return false;
        sent.ctime_sec = now_sec();
        ++sent.sequence;
        return write_inode_item(sent);
    }

    // --- Mount / Probe ---

    bool load_tree_root(uint64_t objid, TreeRoot& out, uint64_t* dirid_out = nullptr) {
        bool found = false;
        uint64_t best_gen = 0;
        const BtrfsKey min_k{objid, kKeyRootItem, 0};
        const BtrfsKey max_k{objid, kKeyRootItem, ~0ULL};
        if (!btree_scan(root_tree_logical, min_k, max_k,
                        [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
                            if (sz < 0xB8u) return true;
                            const uint64_t gen = rd_le64(data + 0xA0);
                            const uint64_t dirid = rd_le64(data + 0xA8);
                            const uint64_t bytenr = rd_le64(data + 0xB0);
                            const uint8_t lvl = (sz >= kRootItemMinSize) ? data[0xEE] : 0u;
                            if (bytenr != 0 && (!found || gen >= best_gen)) {
                                best_gen = gen;
                                out.objectid = objid;
                                out.bytenr = bytenr;
                                out.level = lvl;
                                out.generation = gen;
                                out.dirty = false;
                                if (dirid_out) *dirid_out = dirid;
                                found = true;
                            }
                            return true;
                        })) {
            return false;
        }
        return found;
    }

    bool probe_and_mount(bool want_rw) {
        for (size_t i = 0; i < kNodeCacheSlots; ++i) cache_valid[i] = false;
        chunks.clear();
        stripes.clear();
        used_extents.clear();
        deferred_frees.clear();
        mounted = false;
        read_only = true;
        dirty = false;

        if (!read_phys(kSuperblockOffset, sb_raw, sizeof(sb_raw))) return false;
        if (rd_le64(sb_raw + 0x40) != kSuperMagic) return false;

        __builtin_memcpy(fsid, sb_raw + 0x20, 16);
        generation = rd_le64(sb_raw + 0x48);
        root_tree_logical = rd_le64(sb_raw + 0x50);
        chunk_tree_logical = rd_le64(sb_raw + 0x58);
        total_bytes = rd_le64(sb_raw + 0x70);
        bytes_used = rd_le64(sb_raw + 0x78);
        root_dir_objectid = rd_le64(sb_raw + 0x80);
        const uint64_t num_devices = rd_le64(sb_raw + 0x88);
        if (num_devices > 1u) {
            log_msg("btrfs: native multi-device pools are not supported (use LVM2)");
            return false;
        }
        sectorsize = rd_le32(sb_raw + 0x90);
        nodesize = rd_le32(sb_raw + 0x94);
        const uint32_t sys_chunk_array_size = rd_le32(sb_raw + 0xA0);
        compat_ro_flags = rd_le64(sb_raw + 0xB4);
        incompat_flags = rd_le64(sb_raw + 0xBC);
        csum_type = rd_le16(sb_raw + 0xC4);
        root_tree_level = sb_raw[0xC6];
        skinny_metadata = (incompat_flags & kIncompatSkinnyMetadata) != 0;

        if (sectorsize < 512u || sectorsize > 65536u || (sectorsize & (sectorsize - 1u)) != 0u) return false;
        if (nodesize < 4096u || nodesize > 65536u || (nodesize & (nodesize - 1u)) != 0u) return false;
        if (sys_chunk_array_size == 0 || sys_chunk_array_size > kSysChunkArrayMax) return false;

        if (!node_cache_buf.resize(kNodeCacheSlots * nodesize)) return false;
        if (!level_buf.resize(kMaxTreeLevel * nodesize)) return false;

        // Bootstrap logical-to-physical mappings from superblock sys_chunk_array.
        const uint8_t* arr = sb_raw + kSysChunkArrayOff;
        size_t pos = 0;
        while (pos + kKeySize + kChunkHeaderSize <= sys_chunk_array_size) {
            const BtrfsKey k = read_key(arr + pos);
            pos += kKeySize;
            const uint16_t num_stripes = rd_le16(arr + pos + 0x2C);
            const size_t chunk_sz = kChunkHeaderSize + static_cast<size_t>(num_stripes) * kStripeSize;
            if (num_stripes == 0 || pos + chunk_sz > sys_chunk_array_size) break;
            if (k.type == kKeyChunkItem) {
                if (!add_chunk(k.offset, arr + pos, chunk_sz)) return false;
            }
            pos += chunk_sz;
        }
        if (chunks.empty()) return false;

        // Read chunk tree header to capture chunk_tree_uuid for CoW node headers.
        {
            uint8_t* croot = level_buf.data();
            if (!read_node(chunk_tree_logical, croot)) return false;
            __builtin_memcpy(chunk_tree_uuid, croot + 0x40, 16);
        }

        // Walk Chunk Tree to load all CHUNK_ITEMs.
        if (!btree_scan(chunk_tree_logical, BtrfsKey{0, 0, 0}, BtrfsKey{~0ULL, 255u, ~0ULL},
                        [&](const BtrfsKey& k, const uint8_t* data, size_t sz) -> bool {
                            if (k.type == kKeyChunkItem) (void)add_chunk(k.offset, data, sz);
                            return true;
                        })) {
            return false;
        }

        // Locate FS Tree (5), Extent Tree (2), and CSUM Tree (7).
        uint64_t dirid = 0;
        if (!load_tree_root(kFsTreeObjectId, fs_root, &dirid)) return false;
        fs_root_dirid = dirid ? dirid : kFirstFreeObjectId;
        (void)load_tree_root(kExtentTreeObjectId, extent_root);
        (void)load_tree_root(kCsumTreeObjectId, csum_root);

        if (!read_inode(fs_root_dirid, &root_inode)) {
            root_inode = BtrfsInode{};
            root_inode.ino = fs_root_dirid;
            root_inode.mode = 0040755u;
            root_inode.nlink = 1u;
            root_inode.is_dir = true;
        }

        // Determine if RW mount is safe.
        bool can_rw = want_rw && io.write_phys != nullptr;
        if (can_rw) {
            if (csum_type != kCsumTypeCrc32c && csum_type != kCsumTypeXxh64) {
                log_msg("btrfs: unsupported csum_type for write; mounting read-only");
                can_rw = false;
            } else if (!verify_csum(csum_type, sb_raw, kSuperblockSize)) {
                log_msg("btrfs: superblock checksum mismatch; mounting read-only");
                can_rw = false;
            } else if ((compat_ro_flags & (kCompatRoFreeSpaceTree | kCompatRoBlockGroupTree)) != 0) {
                log_msg("btrfs: compat_ro free-space/block-group tree present; mounting read-only");
                can_rw = false;
            }
        }

        if (can_rw) {
            // Index all currently allocated extents from Extent Tree + tree roots.
            add_used_range(root_tree_logical, nodesize);
            add_used_range(chunk_tree_logical, nodesize);
            add_used_range(fs_root.bytenr, nodesize);
            if (extent_root.bytenr) add_used_range(extent_root.bytenr, nodesize);
            if (csum_root.bytenr) add_used_range(csum_root.bytenr, nodesize);

            if (extent_root.bytenr != 0) {
                (void)btree_scan(extent_root.bytenr, BtrfsKey{0, 0, 0}, BtrfsKey{~0ULL, 255u, ~0ULL},
                                 [&](const BtrfsKey& k, const uint8_t*, size_t) -> bool {
                                     if (k.type == kKeyExtentItem && k.offset > 0) {
                                         add_used_range(k.objectid, k.offset);
                                     } else if (k.type == kKeyMetadataItem) {
                                         add_used_range(k.objectid, nodesize);
                                     }
                                     return true;
                                 });
            }
            // Find highest existing inode objectid in FS Tree.
            uint64_t max_ino = fs_root_dirid;
            (void)btree_scan(fs_root.bytenr, BtrfsKey{kFirstFreeObjectId, 0, 0}, BtrfsKey{~0ULL - 1024ULL, 255u, ~0ULL},
                             [&](const BtrfsKey& k, const uint8_t*, size_t) -> bool {
                                 if (k.type == kKeyInodeItem && k.objectid > max_ino) max_ino = k.objectid;
                                 return true;
                             });
            next_ino = max_ino + 1ULL;
            ++generation; // next transaction generation
            read_only = false;
        }

        mounted = true;
        return true;
    }
};

} // namespace btrfs
