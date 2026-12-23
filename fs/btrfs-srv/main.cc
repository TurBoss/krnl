// Read-only Btrfs filesystem server (single-device; native multi-device Btrfs pools are intentionally unsupported — use LVM2)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/ring.h"
#include "common/decompress.h"
#include "common/fs_space.h"
#include "common/klog.h"
#include "common/mount_args.h"
#include "common/open_files.h"
#include "common/ring_client.h"
#include "common/vec.h"

namespace {

using abi::rd_le16;
using abi::rd_le32;
using abi::rd_le64;

constexpr uint64_t kSuperblockOffset   = 0x10000ULL;
constexpr size_t   kSuperblockSize     = 4096u;
constexpr uint64_t kSuperMagic         = 0x4D5F53665248425FULL; // "_BHRfS_M"
constexpr size_t   kSysChunkArrayOff   = 0x32Bu;
constexpr size_t   kSysChunkArrayMax   = 2048u;

constexpr size_t   kHeaderSize         = 101u;
constexpr size_t   kKeySize            = 17u;
constexpr size_t   kKeyPtrSize         = 33u;
constexpr size_t   kItemSize           = 25u;
constexpr size_t   kChunkHeaderSize    = 48u;
constexpr size_t   kStripeSize         = 32u;
constexpr size_t   kDirItemHeaderSize  = 30u;
constexpr size_t   kInodeItemSize      = 160u;
constexpr size_t   kRootItemMinSize    = 0xB8u;
constexpr size_t   kExtentInlineOffset = 21u;
constexpr size_t   kExtentRegSize      = 53u;
constexpr uint32_t kMaxTreeLevel       = 8u;

constexpr uint8_t  kKeyInodeItem       = 1u;
constexpr uint8_t  kKeyDirItem         = 84u;
constexpr uint8_t  kKeyDirIndex        = 96u;
constexpr uint8_t  kKeyExtentData      = 108u;
constexpr uint8_t  kKeyRootItem        = 132u;
constexpr uint8_t  kKeyChunkItem       = 228u;

constexpr uint64_t kFsTreeObjectId     = 5ULL;
constexpr uint64_t kFirstFreeObjectId  = 256ULL;

constexpr uint64_t kBgRaid0            = 1ULL << 3;
constexpr uint64_t kBgRaid5            = 1ULL << 7;
constexpr uint64_t kBgRaid6            = 1ULL << 8;

constexpr uint8_t  kExtentInline       = 0u;
constexpr uint8_t  kExtentReg          = 1u;
constexpr uint8_t  kExtentPrealloc     = 2u;

constexpr uint8_t  kFtDir              = 2u;

#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__) && !defined(__mips__)
constexpr size_t   kBlkShmSize         = 262144u;
#else
constexpr size_t   kBlkShmSize         = 65536u;
#endif
constexpr size_t   kNodeCacheSlots     = 16u;

char* map_client_shm(abi::IoRing& ring, uint32_t shm_id, uint32_t off = 0, uint32_t len = 0) {
    static usr::ClientShmWindow w{};
    return w.map(ring, shm_id, off, len);
}

struct BtrfsKey {
    uint64_t objectid;
    uint8_t  type;
    uint64_t offset;
};

int cmp_key(const BtrfsKey& a, const BtrfsKey& b) {
    if (a.objectid != b.objectid) return (a.objectid < b.objectid) ? -1 : 1;
    if (a.type != b.type) return (a.type < b.type) ? -1 : 1;
    if (a.offset != b.offset) return (a.offset < b.offset) ? -1 : 1;
    return 0;
}

BtrfsKey read_key(const uint8_t* p) {
    return BtrfsKey{rd_le64(p), p[8], rd_le64(p + 9)};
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

struct BtrfsInode {
    uint64_t ino;
    uint64_t size;
    uint64_t nbytes;
    uint32_t mode;
    uint64_t mtime_sec;
    uint32_t mtime_nsec;
    bool     is_dir;
    bool     is_symlink;
};

struct BtrfsFs {
    abi::IoRing* ring = nullptr;
    int32_t  blk_fd = -1;
    uint32_t blk_shm_id = 0;
    uint8_t* blk_shm = nullptr;

    bool     mounted = false;
    uint64_t root_tree_logical = 0;
    uint64_t chunk_tree_logical = 0;
    uint64_t fs_tree_logical = 0;
    uint64_t total_bytes = 0;
    uint64_t bytes_used = 0;
    uint64_t root_dir_objectid = 0;
    uint64_t fs_root_dirid = kFirstFreeObjectId;
    uint32_t sectorsize = 4096u;
    uint32_t nodesize = 16384u;
    BtrfsInode root_inode{};

    usr::Vec<ChunkEntry>  chunks{};
    usr::Vec<ChunkStripe> stripes{};

    usr::Vec<uint8_t> node_cache_buf{};
    usr::Vec<uint8_t> level_buf{};
    uint64_t cache_logical[kNodeCacheSlots]{};
    uint32_t cache_age[kNodeCacheSlots]{};
    bool     cache_valid[kNodeCacheSlots]{};
    uint32_t cache_clock = 0;

    bool read_phys(uint64_t phys_off, uint8_t* out, size_t len) {
        if (blk_fd < 0 || !blk_shm) return false;
        size_t done = 0;
        while (done < len) {
            const uint64_t cur = phys_off + done;
            const uint64_t sec_off = cur & ~511ULL;
            const size_t in_sec = static_cast<size_t>(cur & 511ULL);
            const size_t want = len - done;
            size_t read_len = (in_sec + want + 511u) & ~static_cast<size_t>(511u);
            if (read_len > kBlkShmSize) read_len = kBlkShmSize;

            abi::Sqe sq = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(blk_fd),
                                        0, static_cast<uint32_t>(read_len), 0, 300);
            sq.flags = abi::kSqeFlagShm;
            sq.offset = 0;
            sq.aux[0] = blk_shm_id;
            sq.aux[1] = sec_off;
            int32_t r = abi::kErrAgain;
            while (r == abi::kErrAgain) r = usr::ring_call(*ring, sq);
            if (r < 0) return false;

            size_t take = read_len - in_sec;
            if (take > want) take = want;
            __builtin_memcpy(out + done, blk_shm + in_sec, take);
            done += take;
        }
        return true;
    }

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

    bool map_logical(uint64_t logical, uint64_t* phys_out, uint64_t* avail_out) const {
        for (size_t i = 0; i < chunks.size(); ++i) {
            const ChunkEntry& c = chunks[i];
            if (logical < c.logical || logical >= c.logical + c.length) continue;
            const uint64_t off = logical - c.logical;
            const uint64_t rem = c.length - off;
            if ((c.type & (kBgRaid5 | kBgRaid6)) != 0) return false;
            if ((c.type & kBgRaid0) != 0 && c.num_stripes > 1 && c.stripe_len > 0) {
                const uint64_t stripe_nr = off / c.stripe_len;
                const uint64_t stripe_off = off % c.stripe_len;
                const size_t stripe_idx = static_cast<size_t>(stripe_nr % c.num_stripes);
                const uint64_t stripe_row = stripe_nr / c.num_stripes;
                *phys_out = stripes[c.first_stripe + stripe_idx].offset +
                            stripe_row * c.stripe_len + stripe_off;
                const uint64_t stripe_avail = c.stripe_len - stripe_off;
                *avail_out = (stripe_avail < rem) ? stripe_avail : rem;
                return true;
            }
            // Single, DUP, RAID1, RAID1C3/C4: read from stripe 0.
            *phys_out = stripes[c.first_stripe].offset + off;
            *avail_out = rem;
            return true;
        }
        return false;
    }

    bool read_logical(uint64_t logical, uint8_t* out, size_t len) {
        size_t done = 0;
        while (done < len) {
            uint64_t phys = 0;
            uint64_t avail = 0;
            if (!map_logical(logical + done, &phys, &avail) || avail == 0) return false;
            size_t take = len - done;
            if (take > avail) take = static_cast<size_t>(avail);
            if (!read_phys(phys, out + done, take)) return false;
            done += take;
        }
        return true;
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

    bool read_inode(uint64_t ino, BtrfsInode* out) {
        bool found = false;
        const BtrfsKey min_k{ino, kKeyInodeItem, 0};
        const BtrfsKey max_k{ino, kKeyInodeItem, ~0ULL};
        if (!btree_scan(fs_tree_logical, min_k, max_k,
                        [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
                            if (sz < kInodeItemSize) return true;
                            const uint32_t mode = rd_le32(data + 0x34);
                            out->ino = ino;
                            out->size = rd_le64(data + 0x10);
                            out->nbytes = rd_le64(data + 0x18);
                            out->mode = mode;
                            out->mtime_sec = rd_le64(data + 0x88);
                            out->mtime_nsec = rd_le32(data + 0x90);
                            out->is_dir = (mode & 0170000u) == 0040000u;
                            out->is_symlink = (mode & 0170000u) == 0120000u;
                            found = true;
                            return false;
                        })) {
            return false;
        }
        return found;
    }

    bool dir_lookup_key_type(uint64_t dir_ino, uint8_t key_type,
                             const char* name, size_t nlen, uint64_t* child_ino) {
        bool found = false;
        const BtrfsKey min_k{dir_ino, key_type, 0};
        const BtrfsKey max_k{dir_ino, key_type, ~0ULL};
        (void)btree_scan(fs_tree_logical, min_k, max_k,
                         [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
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
                                     found = true;
                                     return false;
                                 }
                                 off += entry_sz;
                             }
                             return true;
                         });
        return found;
    }

    bool dir_lookup(uint64_t dir_ino, const char* name, size_t nlen, uint64_t* child_ino) {
        if (dir_lookup_key_type(dir_ino, kKeyDirIndex, name, nlen, child_ino)) return true;
        return dir_lookup_key_type(dir_ino, kKeyDirItem, name, nlen, child_ino);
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

    bool list_dir(uint64_t dir_ino, usr::Vec<char>& out) {
        out.clear();
        auto scan_type = [&](uint8_t key_type) {
            const BtrfsKey min_k{dir_ino, key_type, 0};
            const BtrfsKey max_k{dir_ino, key_type, ~0ULL};
            (void)btree_scan(fs_tree_logical, min_k, max_k,
                             [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
                                 size_t off = 0;
                                 while (off + kDirItemHeaderSize <= sz) {
                                     const uint16_t data_len = rd_le16(data + off + 0x19);
                                     const uint16_t name_len = rd_le16(data + off + 0x1B);
                                     const uint8_t ft = data[off + 0x1D];
                                     const size_t entry_sz = kDirItemHeaderSize + name_len + data_len;
                                     if (off + entry_sz > sz) break;
                                     if (name_len > 0) {
                                         const char* nm = reinterpret_cast<const char*>(data + off + kDirItemHeaderSize);
                                         if (!out.append(nm, name_len)) return false;
                                         if (ft == kFtDir && !out.push('/')) return false;
                                         if (!out.push('\0')) return false;
                                     }
                                     off += entry_sz;
                                 }
                                 return true;
                             });
        };
        scan_type(kKeyDirIndex);
        if (out.empty()) scan_type(kKeyDirItem);
        return !out.failed();
    }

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

        if (!btree_scan(fs_tree_logical, min_k, max_k,
                        [&](const BtrfsKey& k, const uint8_t* data, size_t sz) -> bool {
                            if (sz < kExtentInlineOffset) return true;
                            const uint64_t ram_bytes = rd_le64(data + 0x08);
                            const uint8_t compression = data[0x10];
                            const uint8_t encryption = data[0x11];
                            const uint16_t other_enc = rd_le16(data + 0x12);
                            const uint8_t ext_type = data[0x14];

                            uint64_t ext_start = k.offset;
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
                                // Compressed extent (zlib=1 or zstd=3): decode full extent into scratch buffer.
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
                                    if (disk_bytenr == 0) return true; // sparse hole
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
                                    : usr::decompress_zstd(csrc, csrc_len, raw_buf.data(), raw_buf.size(), &dec_len);
                                const uint64_t src_off = disk_offset + (ov_start - ext_start);
                                if (!dec_ok || src_off + ov_len > dec_len) {
                                    io_err = true;
                                    return false;
                                }
                                __builtin_memcpy(dst + dst_off, raw_buf.data() + src_off, ov_len);
                            }
                            return true;
                        })) {
            return false;
        }
        if (io_err) return false;
        *got_out = want;
        return true;
    }

    bool probe_and_mount(int32_t fd) {
        blk_fd = fd;
        for (size_t i = 0; i < kNodeCacheSlots; ++i) cache_valid[i] = false;
        chunks.clear();
        stripes.clear();

        uint8_t sb[kSuperblockSize]{};
        if (!read_phys(kSuperblockOffset, sb, sizeof(sb))) return false;
        if (rd_le64(sb + 0x40) != kSuperMagic) return false;

        root_tree_logical = rd_le64(sb + 0x50);
        chunk_tree_logical = rd_le64(sb + 0x58);
        total_bytes = rd_le64(sb + 0x70);
        bytes_used = rd_le64(sb + 0x78);
        root_dir_objectid = rd_le64(sb + 0x80);
        const uint64_t num_devices = rd_le64(sb + 0x88);
        if (num_devices > 1u) {
            usr::KlogLine(*ring).s("btrfs: native multi-device pools are not supported (use LVM2)");
            return false;
        }
        sectorsize = rd_le32(sb + 0x90);
        nodesize = rd_le32(sb + 0x94);
        const uint32_t sys_chunk_array_size = rd_le32(sb + 0xA0);

        if (sectorsize < 512u || sectorsize > 65536u || (sectorsize & (sectorsize - 1u)) != 0u) return false;
        if (nodesize < 4096u || nodesize > 65536u || (nodesize & (nodesize - 1u)) != 0u) return false;
        if (sys_chunk_array_size == 0 || sys_chunk_array_size > kSysChunkArrayMax) return false;

        if (!node_cache_buf.resize(kNodeCacheSlots * nodesize)) return false;
        if (!level_buf.resize(kMaxTreeLevel * nodesize)) return false;

        // Bootstrap logical-to-physical mappings from superblock sys_chunk_array.
        const uint8_t* arr = sb + kSysChunkArrayOff;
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

        // Walk the Chunk Tree to load all CHUNK_ITEMs.
        const BtrfsKey chunk_min{0, 0, 0};
        const BtrfsKey chunk_max{~0ULL, 255u, ~0ULL};
        if (!btree_scan(chunk_tree_logical, chunk_min, chunk_max,
                        [&](const BtrfsKey& k, const uint8_t* data, size_t sz) -> bool {
                            if (k.type == kKeyChunkItem) {
                                (void)add_chunk(k.offset, data, sz);
                            }
                            return true;
                        })) {
            return false;
        }

        // Locate the default FS subvolume tree (FS_TREE_OBJECTID = 5, ROOT_ITEM = 132).
        uint64_t best_gen = 0;
        bool found_fs_tree = false;
        const BtrfsKey root_min{kFsTreeObjectId, kKeyRootItem, 0};
        const BtrfsKey root_max{kFsTreeObjectId, kKeyRootItem, ~0ULL};
        if (!btree_scan(root_tree_logical, root_min, root_max,
                        [&](const BtrfsKey&, const uint8_t* data, size_t sz) -> bool {
                            if (sz < kRootItemMinSize) return true;
                            const uint64_t gen = rd_le64(data + 0xA0);
                            const uint64_t dirid = rd_le64(data + 0xA8);
                            const uint64_t bytenr = rd_le64(data + 0xB0);
                            if (bytenr != 0 && (!found_fs_tree || gen >= best_gen)) {
                                best_gen = gen;
                                fs_tree_logical = bytenr;
                                fs_root_dirid = dirid ? dirid : kFirstFreeObjectId;
                                found_fs_tree = true;
                            }
                            return true;
                        })) {
            return false;
        }
        if (!found_fs_tree) return false;

        if (!read_inode(fs_root_dirid, &root_inode)) {
            root_inode = BtrfsInode{};
            root_inode.ino = fs_root_dirid;
            root_inode.mode = 0040755u;
            root_inode.is_dir = true;
        }
        mounted = true;
        return true;
    }
};

void skip_mount(const char* mount_at, const char*& sub, size_t& len) {
    const size_t mlen = usr::cstr_len(mount_at);
    if (mlen > 0 && len >= mlen && __builtin_memcmp(sub, mount_at, mlen) == 0 &&
        (len == mlen || sub[mlen] == '/')) {
        sub += mlen;
        len -= mlen;
    }
    while (len > 0 && sub[0] == '/') { ++sub; --len; }
}

struct OpenFid {
    bool       used = false;
    bool       is_ctl = false;
    BtrfsInode inode{};
};

usr::OpenFiles<OpenFid> g_fids;
usr::ClientChains g_chains;

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    usr::init_heap(&ring);

    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, kBlkShmSize, 0, 100));
    uint8_t* shm_buf = shm_id > 0
        ? reinterpret_cast<uint8_t*>(usr::shm_map(ring, static_cast<uint32_t>(shm_id), kBlkShmSize))
        : nullptr;

    static BtrfsFs fs{};
    fs.ring = &ring;
    fs.blk_shm_id = static_cast<uint32_t>(shm_id);
    fs.blk_shm = shm_buf;

    const usr::MountArgs args(ring);
    const char* const at = args.at ? args.at : "/btrfs";
    const int32_t dev = args.open(ring);
    if (dev < 0 || !fs.probe_and_mount(dev)) usr::exit(ring, 1);

    auto serve = usr::make_sqe(abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(at),
        static_cast<uint32_t>(usr::cstr_len(at)), abi::kServePrefix | abi::kServeBatch | abi::kServeFiles |
        abi::kServeFsSpace | abi::kServeReadOnly, 103);
    usr::set_serve_fstype(serve, "btrfs");
    const int32_t ep_root = usr::ring_call(ring, serve);
    (void)ep_root;

    usr::Vec<char> dir_buf{};
    abi::IpcMsg msg{};
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv,
                                                             abi::kIpcRecvAny,
                                                             reinterpret_cast<uintptr_t>(&msg),
                                                             sizeof(msg), 0, 104));
        if (r <= 0) continue;

        int32_t reply_status = abi::kErrOk;
        abi::Sqe reply_sq = usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id, 0, 0, 0, 105);
        const uint32_t op = msg.op;
        const bool is_linked = (msg.reserved & abi::kIpcFlagLink) != 0;
        const bool use_last_fid = (msg.reserved & abi::kIpcFlagLastFid) != 0;
        usr::ClientChain* ch = (is_linked || use_last_fid) ? g_chains.get(msg.client_id) : nullptr;
        if (use_last_fid) msg.fid = ch ? ch->fid : 0u;

        if (!fs.mounted) {
            reply_status = abi::kErrNoEnt;
        } else if (ch && ch->err < 0) {
            if (op == static_cast<uint32_t>(abi::OpCode::kClose) && use_last_fid &&
                g_fids.open(ch->fid)) {
                g_fids.close(ch->fid);
                ch->fid = 0;
            }
            reply_status = ch->err;
        } else if (op == static_cast<uint32_t>(abi::OpCode::kOpen)) {
            if ((msg.file_offset & abi::kOpenWrite) != 0) {
                reply_status = abi::kErrPerm;
            } else {
                usr::IpcPathView pv(ring, msg);
                if (!pv.ok()) {
                    reply_status = abi::kErrInval;
                } else if (usr::is_fs_space(pv)) {
                    reply_status = usr::open_fs_space(msg.file_offset);
                } else {
                    const char* sub = pv.data();
                    size_t slen = pv.len();
                    skip_mount(at, sub, slen);
                    if (usr::str_eq(sub, slen, ".ctl")) {
                        const int32_t slot = g_fids.free_slot();
                        if (slot < 0) {
                            reply_status = abi::kErrNoMem;
                        } else {
                            g_fids[slot] = OpenFid{true, true, BtrfsInode{}};
                            reply_status = slot + 1;
                        }
                    } else {
                        BtrfsInode ent{};
                        if (!fs.resolve_path(sub, slen, &ent)) {
                            reply_status = abi::kErrNoEnt;
                        } else if (abi::must_create(msg.file_offset)) {
                            reply_status = abi::kErrExists;
                        } else {
                            const int32_t slot = g_fids.free_slot();
                            if (slot < 0) {
                                reply_status = abi::kErrNoMem;
                            } else {
                                g_fids[slot] = OpenFid{true, false, ent};
                                reply_status = slot + 1;
                            }
                        }
                    }
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kRead)) {
            const uint32_t fid = msg.fid;
            if (fid == usr::kFsSpaceFid) {
                char* dst = msg.shm_id ? map_client_shm(ring, msg.shm_id, msg.shm_offset, msg.len) : nullptr;
                const uint64_t total_blks = fs.total_bytes / fs.sectorsize;
                const uint64_t used_blks = fs.bytes_used / fs.sectorsize;
                const uint64_t free_blks = (total_blks > used_blks) ? (total_blks - used_blks) : 0ULL;
                reply_status = usr::read_fs_space(
                    msg, dst,
                    {.blocks = total_blks, .free_blocks = free_blks,
                     .available_blocks = free_blks, .block_size = fs.sectorsize},
                    args.dev);
            } else if (!g_fids.open(fid)) {
                reply_status = abi::kErrBadFd;
            } else if (msg.shm_id == 0 || msg.len == 0) {
                reply_status = abi::kErrInval;
            } else {
                char* dst = map_client_shm(ring, msg.shm_id, msg.shm_offset, msg.len);
                if (!dst) {
                    reply_status = abi::kErrInval;
                } else if (g_fids[fid - 1u].is_ctl) {
                    char info[160];
                    const size_t p = usr::fmt_buf(
                        info, "btrfs sectorsize=%u nodesize=%u chunks=%u total=%llu used=%llu\n",
                        fs.sectorsize, fs.nodesize, static_cast<unsigned>(fs.chunks.size()),
                        static_cast<unsigned long long>(fs.total_bytes),
                        static_cast<unsigned long long>(fs.bytes_used));
                    const size_t n = usr::read_slice(info, p, msg.file_offset, dst + msg.shm_offset, msg.len);
                    reply_status = static_cast<int32_t>(n);
                } else if (g_fids[fid - 1u].inode.is_dir) {
                    if (!fs.list_dir(g_fids[fid - 1u].inode.ino, dir_buf)) {
                        reply_status = abi::kErrNoMem;
                    } else {
                        const size_t n = usr::read_slice(dir_buf.data(), dir_buf.size(),
                                                         msg.file_offset, dst + msg.shm_offset, msg.len);
                        reply_status = static_cast<int32_t>(n);
                    }
                } else {
                    size_t got = 0;
                    if (!fs.read_file(g_fids[fid - 1u].inode, msg.file_offset,
                                      reinterpret_cast<uint8_t*>(dst + msg.shm_offset),
                                      msg.len, &got)) {
                        reply_status = abi::kErrIo;
                    } else {
                        if (got < msg.len) dst[msg.shm_offset + got] = '\0';
                        reply_status = static_cast<int32_t>(got);
                    }
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kClose)) {
            const uint32_t fid = msg.fid;
            g_fids.close(fid);
            if (use_last_fid && ch) ch->fid = 0;
        } else if (op == static_cast<uint32_t>(abi::OpCode::kStat)) {
            usr::IpcPathView pv(ring, msg);
            BtrfsInode ent{};
            bool is_ctl = false;
            bool found = g_fids.open(msg.fid);
            if (found) {
                ent = g_fids[msg.fid - 1u].inode;
                is_ctl = g_fids[msg.fid - 1u].is_ctl;
            } else if (msg.fid == 0 && pv.ok()) {
                const char* sub = pv.data();
                size_t slen = pv.len();
                skip_mount(at, sub, slen);
                if (usr::str_eq(sub, slen, ".ctl")) {
                    is_ctl = true;
                    found = true;
                } else {
                    found = fs.resolve_path(sub, slen, &ent);
                }
            }
            if (!found) {
                reply_status = abi::kErrNoEnt;
            } else {
                const uint32_t kind = is_ctl ? 4u : (ent.is_dir ? 2u : (ent.is_symlink ? 3u : 1u));
                const uint64_t size64 = (is_ctl || ent.is_dir) ? 0ULL : ent.size;
                const uint32_t size32 = (size64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : static_cast<uint32_t>(size64);
                abi::StatInfo st{};
                st.inode = static_cast<uint32_t>(ent.ino);
                st.kind = kind;
                st.size = size32;
                st.blocks = static_cast<uint32_t>((size64 + 511ULL) / 512ULL);
                if (msg.shm_id != 0 && (msg.reserved & abi::kIpcFlagPathShm) == 0) {
                    char* dst = map_client_shm(ring, msg.shm_id, msg.shm_offset, sizeof(st));
                    if (dst) {
                        __builtin_memcpy(dst + msg.shm_offset, &st, sizeof(st));
                    }
                }
                reply_status = static_cast<int32_t>((kind << 28) | (size32 & 0x0FFFFFFFu));
                if (!is_ctl) {
                    reply_sq.aux[0] = abi::kReplyStat;
                    reply_sq.aux[1] = static_cast<uint64_t>(((size32 >> 28) & 0xFu) | abi::kReplyStatMtime);
                    reply_sq.aux[2] = abi::kStatModeValid | (ent.mode & 0xFFFu);
                    reply_sq.offset = ent.mtime_sec;
                    reply_sq.len = ent.mtime_nsec;
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kWrite) ||
                   op == static_cast<uint32_t>(abi::OpCode::kMkdir) ||
                   op == static_cast<uint32_t>(abi::OpCode::kUnlink) ||
                   op == static_cast<uint32_t>(abi::OpCode::kRename) ||
                   op == static_cast<uint32_t>(abi::OpCode::kFtruncate)) {
            reply_status = abi::kErrPerm;
        } else {
            reply_status = abi::kErrNotImpl;
        }

        if (ch && ch->err == 0 && is_linked) {
            if (op == static_cast<uint32_t>(abi::OpCode::kOpen)) {
                if (reply_status >= 0) ch->fid = static_cast<uint32_t>(reply_status);
                else ch->err = reply_status;
            } else if (reply_status < 0) {
                ch->err = reply_status;
            }
        }
        if (ch && !is_linked) {
            ch->fid = 0;
            ch->err = 0;
        }

        reply_sq.op_flags = static_cast<uint32_t>(reply_status);
        usr::ring_call(ring, reply_sq);
    }
}
