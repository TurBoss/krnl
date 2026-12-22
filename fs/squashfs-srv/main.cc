// SquashFS v4 read-only filesystem server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "common/fs_space.h"
#include "common/mount_args.h"
#include "common/open_files.h"
#include "common/ring_client.h"
#include "common/vec.h"

namespace {

using abi::rd_le16;
using abi::rd_le32;
using abi::rd_le64;

constexpr uint32_t kSqfsMagic            = 0x73717368u; // "hsqs"
constexpr uint16_t kSqfsCompGzip         = 1u;
constexpr uint32_t kSqfsMetaBlockSize    = 8192u;
constexpr uint16_t kSqfsMetaUncompressed = 0x8000u;
constexpr uint32_t kSqfsDataUncompressed = 0x01000000u;
constexpr uint32_t kSqfsDataSizeMask     = 0x00FFFFFFu;
constexpr uint32_t kSqfsNoFragment       = 0xFFFFFFFFu;
constexpr uint64_t kSqfsInvalidTable     = 0xFFFFFFFFFFFFFFFFULL;

// Inode types
constexpr uint16_t kInodeBasicDir     = 1u;
constexpr uint16_t kInodeBasicFile    = 2u;
constexpr uint16_t kInodeBasicSymlink = 3u;
constexpr uint16_t kInodeExtDir       = 8u;
constexpr uint16_t kInodeExtFile      = 9u;
constexpr uint16_t kInodeExtSymlink   = 10u;

char* map_client_shm(abi::IoRing& ring, uint32_t shm_id, uint32_t off = 0, uint32_t len = 0) {
    static usr::ClientShmWindow w{};
    return w.map(ring, shm_id, off, len);
}

bool name_eq(const char* a, size_t alen, const char* b, size_t blen) {
    if (alen != blen) return false;
    for (size_t i = 0; i < alen; ++i) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

bool name_eq_cstr(const char* a, size_t alen, const char* b) {
    return name_eq(a, alen, b, usr::cstr_len(b));
}

// ---------------------------------------------------------------------------
// Minimal freestanding RFC 1951 (DEFLATE) + RFC 1950 (zlib) inflater
// ---------------------------------------------------------------------------

struct BitReader {
    const uint8_t* src;
    size_t         len;
    size_t         pos;
    uint64_t       bitbuf;
    uint32_t       bitcnt;

    void fill() {
        while (bitcnt <= 56u && pos < len) {
            bitbuf |= static_cast<uint64_t>(src[pos++]) << bitcnt;
            bitcnt += 8u;
        }
    }

    bool read_bits(uint32_t n, uint32_t* out) {
        if (n == 0u) {
            *out = 0u;
            return true;
        }
        if (bitcnt < n) {
            fill();
            if (bitcnt < n) return false;
        }
        *out = static_cast<uint32_t>(bitbuf & ((1ULL << n) - 1ULL));
        bitbuf >>= n;
        bitcnt -= n;
        return true;
    }

    void align_byte() {
        const uint32_t drop = bitcnt & 7u;
        bitbuf >>= drop;
        bitcnt -= drop;
        const size_t whole = bitcnt >> 3;
        pos -= whole;
        bitbuf = 0u;
        bitcnt = 0u;
    }
};

struct HuffTable {
    static constexpr uint32_t kMaxBits = 15u;
    uint16_t count[kMaxBits + 1u];
    uint16_t symbol[288];

    bool build(const uint8_t* lengths, uint32_t num_syms) {
        for (uint32_t i = 0; i <= kMaxBits; ++i) count[i] = 0u;
        for (uint32_t i = 0; i < num_syms; ++i) {
            if (lengths[i] > kMaxBits) return false;
            if (lengths[i] != 0u) ++count[lengths[i]];
        }
        int32_t left = 1;
        for (uint32_t len = 1u; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= static_cast<int32_t>(count[len]);
            if (left < 0) return false;
        }
        uint16_t offs[kMaxBits + 1u];
        offs[1] = 0u;
        for (uint32_t len = 1u; len < kMaxBits; ++len) {
            offs[len + 1u] = static_cast<uint16_t>(offs[len] + count[len]);
        }
        for (uint32_t i = 0; i < num_syms; ++i) {
            if (lengths[i] != 0u) {
                symbol[offs[lengths[i]]++] = static_cast<uint16_t>(i);
            }
        }
        return true;
    }

    bool decode(BitReader& br, uint16_t* out) const {
        int32_t code = 0;
        int32_t first = 0;
        int32_t index = 0;
        for (uint32_t len = 1u; len <= kMaxBits; ++len) {
            uint32_t b = 0u;
            if (!br.read_bits(1u, &b)) return false;
            code |= static_cast<int32_t>(b);
            const int32_t cnt = static_cast<int32_t>(count[len]);
            if (code - cnt < first) {
                *out = symbol[index + (code - first)];
                return true;
            }
            index += cnt;
            first = (first + cnt) << 1;
            code <<= 1;
        }
        return false;
    }
};

bool inflate_codes(BitReader& br, const HuffTable& litlen, const HuffTable& dist,
                   uint8_t* dst, size_t dst_cap, size_t* dst_pos) {
    static constexpr uint16_t kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr uint16_t kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static constexpr uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    for (;;) {
        uint16_t sym = 0u;
        if (!litlen.decode(br, &sym)) return false;
        if (sym < 256u) {
            if (*dst_pos >= dst_cap) return false;
            dst[(*dst_pos)++] = static_cast<uint8_t>(sym);
        } else if (sym == 256u) {
            return true;
        } else if (sym <= 285u) {
            const uint32_t li = sym - 257u;
            uint32_t extra = 0u;
            if (!br.read_bits(kLenExtra[li], &extra)) return false;
            const size_t length = static_cast<size_t>(kLenBase[li]) + extra;

            uint16_t dsym = 0u;
            if (!dist.decode(br, &dsym) || dsym >= 30u) return false;
            uint32_t dextra = 0u;
            if (!br.read_bits(kDistExtra[dsym], &dextra)) return false;
            const size_t distance = static_cast<size_t>(kDistBase[dsym]) + dextra;

            if (distance == 0u || distance > *dst_pos || *dst_pos + length > dst_cap) return false;
            for (size_t i = 0; i < length; ++i) {
                dst[*dst_pos] = dst[*dst_pos - distance];
                ++(*dst_pos);
            }
        } else {
            return false;
        }
    }
}

uint32_t adler32(const uint8_t* data, size_t len) {
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    for (size_t i = 0; i < len; ++i) {
        s1 += data[i];
        if (s1 >= 65521u) s1 -= 65521u;
        s2 += s1;
        if (s2 >= 65521u) s2 -= 65521u;
    }
    return (s2 << 16) | s1;
}

bool zlib_inflate(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_cap, size_t* out_len) {
    if (src_len < 6u) return false;
    const uint8_t cmf = src[0];
    const uint8_t flg = src[1];
    if ((cmf & 0x0Fu) != 8u || (cmf >> 4) > 7u) return false;
    if ((((static_cast<uint16_t>(cmf) << 8) | flg) % 31u) != 0u) return false;
    if ((flg & 0x20u) != 0u) return false; // preset dictionary unsupported

    BitReader br{src + 2, src_len - 2u, 0u, 0u, 0u};
    size_t dst_pos = 0u;
    uint32_t bfinal = 0u;

    do {
        uint32_t btype = 0u;
        if (!br.read_bits(1u, &bfinal) || !br.read_bits(2u, &btype)) return false;
        if (btype == 0u) {
            br.align_byte();
            if (br.pos + 4u > br.len) return false;
            const uint16_t blen = rd_le16(br.src + br.pos);
            const uint16_t nlen = rd_le16(br.src + br.pos + 2u);
            br.pos += 4u;
            if (static_cast<uint16_t>(blen ^ 0xFFFFu) != nlen) return false;
            if (br.pos + blen > br.len || dst_pos + blen > dst_cap) return false;
            for (size_t i = 0; i < blen; ++i) dst[dst_pos++] = br.src[br.pos++];
        } else if (btype == 1u) {
            uint8_t ll_lens[288];
            uint8_t d_lens[30];
            for (uint32_t i = 0u; i <= 143u; ++i) ll_lens[i] = 8u;
            for (uint32_t i = 144u; i <= 255u; ++i) ll_lens[i] = 9u;
            for (uint32_t i = 256u; i <= 279u; ++i) ll_lens[i] = 7u;
            for (uint32_t i = 280u; i <= 287u; ++i) ll_lens[i] = 8u;
            for (uint32_t i = 0u; i < 30u; ++i) d_lens[i] = 5u;
            HuffTable litlen{}, dist{};
            if (!litlen.build(ll_lens, 288u) || !dist.build(d_lens, 30u)) return false;
            if (!inflate_codes(br, litlen, dist, dst, dst_cap, &dst_pos)) return false;
        } else if (btype == 2u) {
            uint32_t hlit = 0u, hdist = 0u, hclen = 0u;
            if (!br.read_bits(5u, &hlit) || !br.read_bits(5u, &hdist) || !br.read_bits(4u, &hclen)) {
                return false;
            }
            hlit += 257u;
            hdist += 1u;
            hclen += 4u;
            if (hlit > 286u || hdist > 30u) return false;

            static constexpr uint8_t kOrder[19] = {
                16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
            };
            uint8_t cl_lens[19]{};
            for (uint32_t i = 0u; i < hclen; ++i) {
                uint32_t v = 0u;
                if (!br.read_bits(3u, &v)) return false;
                cl_lens[kOrder[i]] = static_cast<uint8_t>(v);
            }
            HuffTable cl_tbl{};
            if (!cl_tbl.build(cl_lens, 19u)) return false;

            uint8_t lens[286u + 30u]{};
            const uint32_t total = hlit + hdist;
            uint32_t idx = 0u;
            while (idx < total) {
                uint16_t sym = 0u;
                if (!cl_tbl.decode(br, &sym)) return false;
                if (sym < 16u) {
                    lens[idx++] = static_cast<uint8_t>(sym);
                } else {
                    uint8_t val = 0u;
                    uint32_t rep = 0u;
                    if (sym == 16u) {
                        if (idx == 0u) return false;
                        val = lens[idx - 1u];
                        if (!br.read_bits(2u, &rep)) return false;
                        rep += 3u;
                    } else if (sym == 17u) {
                        if (!br.read_bits(3u, &rep)) return false;
                        rep += 3u;
                    } else if (sym == 18u) {
                        if (!br.read_bits(7u, &rep)) return false;
                        rep += 11u;
                    } else {
                        return false;
                    }
                    if (idx + rep > total) return false;
                    for (uint32_t r = 0u; r < rep; ++r) lens[idx++] = val;
                }
            }
            HuffTable litlen{}, dist{};
            if (!litlen.build(lens, hlit) || !dist.build(lens + hlit, hdist)) return false;
            if (!inflate_codes(br, litlen, dist, dst, dst_cap, &dst_pos)) return false;
        } else {
            return false;
        }
    } while (bfinal == 0u);

    br.align_byte();
    if (br.pos + 4u <= br.len) {
        const uint32_t expected = abi::rd_be32(br.src + br.pos);
        if (adler32(dst, dst_pos) != expected) return false;
    }

    *out_len = dst_pos;
    return true;
}

// ---------------------------------------------------------------------------
// SquashFS v4 structures & filesystem driver
// ---------------------------------------------------------------------------

struct SqfsSuperblock {
    uint32_t inodes;
    uint32_t block_size;
    uint32_t fragments;
    uint16_t compression_id;
    uint16_t block_log;
    uint16_t flags;
    uint16_t major;
    uint16_t minor;
    uint64_t root_inode;
    uint64_t bytes_used;
    uint64_t inode_table_start;
    uint64_t directory_table_start;
    uint64_t fragment_table_start;
};

struct SqfsInode {
    uint64_t ref;
    uint32_t ino;
    uint16_t type;
    uint16_t mode;
    uint64_t size;

    // Directory fields
    uint32_t dir_block_index;
    uint16_t dir_block_offset;

    // Regular file fields
    uint64_t blocks_start;
    uint32_t frag_index;
    uint32_t frag_offset;
    uint32_t num_blocks;
    uint64_t block_sizes_blk_off;
    uint32_t block_sizes_byte_off;

    // Symlink fields
    uint64_t sym_blk_off;
    uint32_t sym_byte_off;

    bool is_dir() const { return type == kInodeBasicDir || type == kInodeExtDir; }
    bool is_file() const { return type == kInodeBasicFile || type == kInodeExtFile; }
    bool is_symlink() const { return type == kInodeBasicSymlink || type == kInodeExtSymlink; }
};

struct MetaCacheSlot {
    bool     valid;
    uint64_t disk_off;
    uint64_t next_disk_off;
    uint32_t decoded_len;
    uint32_t age;
    uint8_t  data[kSqfsMetaBlockSize];
};

struct SquashFs {
    abi::IoRing*   ring;
    int32_t        blk_fd;
    uint32_t       shm_id;
    char*          shm_buf;
    SqfsSuperblock sb;
    SqfsInode      root;
    bool           mounted;

    // 8-slot 2048-byte raw disk block cache inside 16 KiB SHM.
    static constexpr size_t kDiskSlots = 8u;
    uint64_t disk_lba[kDiskSlots];
    uint32_t disk_age[kDiskSlots];
    bool     disk_valid[kDiskSlots];
    uint32_t disk_clock;

    // 8-slot decoded 8 KiB metadata block LRU cache.
    static constexpr size_t kMetaSlots = 8u;
    MetaCacheSlot meta_cache[kMetaSlots];
    uint32_t      meta_clock;

    // 1-slot decoded data/fragment block cache.
    bool             data_valid;
    uint64_t         data_disk_off;
    uint32_t         data_disk_size;
    size_t           data_decoded_len;
    usr::Vec<uint8_t> data_buf;
    usr::Vec<uint8_t> scratch_buf;

    const uint8_t* read_disk_lba(uint64_t lba2k) {
        for (size_t i = 0; i < kDiskSlots; ++i) {
            if (disk_valid[i] && disk_lba[i] == lba2k) {
                disk_age[i] = ++disk_clock;
                return reinterpret_cast<const uint8_t*>(shm_buf) + i * 2048u;
            }
        }
        size_t victim = 0;
        uint32_t oldest = 0xFFFFFFFFu;
        for (size_t i = 0; i < kDiskSlots; ++i) {
            if (!disk_valid[i]) { victim = i; break; }
            if (disk_age[i] < oldest) { oldest = disk_age[i]; victim = i; }
        }
        abi::Sqe sq = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(blk_fd),
                                    0, 2048u, 0, 300);
        sq.flags = abi::kSqeFlagShm;
        sq.aux[0] = shm_id;
        sq.offset = static_cast<uint32_t>(victim) * 2048u;
        sq.aux[1] = lba2k << 11;
        int32_t r = abi::kErrAgain;
        while (r == abi::kErrAgain) r = usr::ring_call(*ring, sq);
        if (r < 0) return nullptr;
        disk_valid[victim] = true;
        disk_lba[victim] = lba2k;
        disk_age[victim] = ++disk_clock;
        return reinterpret_cast<const uint8_t*>(shm_buf) + victim * 2048u;
    }

    bool read_disk_bytes(uint64_t offset, uint8_t* dst, size_t len) {
        size_t done = 0u;
        while (done < len) {
            const uint64_t cur = offset + done;
            const uint64_t lba = cur >> 11;
            const size_t boff = static_cast<size_t>(cur & 2047u);
            size_t chunk = 2048u - boff;
            if (chunk > len - done) chunk = len - done;
            const uint8_t* blk = read_disk_lba(lba);
            if (!blk) return false;
            for (size_t i = 0; i < chunk; ++i) dst[done + i] = blk[boff + i];
            done += chunk;
        }
        return true;
    }

    bool decompress_payload(const uint8_t* src, size_t src_len, bool uncompressed,
                            uint8_t* dst, size_t dst_cap, size_t* out_len) {
        if (uncompressed) {
            if (src_len > dst_cap) return false;
            for (size_t i = 0; i < src_len; ++i) dst[i] = src[i];
            *out_len = src_len;
            return true;
        }
        if (sb.compression_id != kSqfsCompGzip) return false;
        return zlib_inflate(src, src_len, dst, dst_cap, out_len);
    }

    const MetaCacheSlot* read_meta_block(uint64_t disk_off) {
        for (size_t i = 0; i < kMetaSlots; ++i) {
            if (meta_cache[i].valid && meta_cache[i].disk_off == disk_off) {
                meta_cache[i].age = ++meta_clock;
                return &meta_cache[i];
            }
        }
        uint8_t hdr_bytes[2];
        if (!read_disk_bytes(disk_off, hdr_bytes, 2u)) return nullptr;
        const uint16_t hdr = rd_le16(hdr_bytes);
        const bool uncompressed = (hdr & kSqfsMetaUncompressed) != 0u;
        const uint32_t dsize = hdr & 0x7FFFu;
        if (dsize == 0u || dsize > kSqfsMetaBlockSize) return nullptr;

        if (!scratch_buf.resize(dsize)) return nullptr;
        if (!read_disk_bytes(disk_off + 2u, scratch_buf.data(), dsize)) return nullptr;

        size_t victim = 0u;
        uint32_t oldest = 0xFFFFFFFFu;
        for (size_t i = 0; i < kMetaSlots; ++i) {
            if (!meta_cache[i].valid) { victim = i; break; }
            if (meta_cache[i].age < oldest) { oldest = meta_cache[i].age; victim = i; }
        }
        MetaCacheSlot& slot = meta_cache[victim];
        slot.valid = false;
        size_t decoded = 0u;
        if (!decompress_payload(scratch_buf.data(), dsize, uncompressed,
                                slot.data, kSqfsMetaBlockSize, &decoded)) {
            return nullptr;
        }
        slot.valid = true;
        slot.disk_off = disk_off;
        slot.next_disk_off = disk_off + 2u + dsize;
        slot.decoded_len = static_cast<uint32_t>(decoded);
        slot.age = ++meta_clock;
        return &slot;
    }

    bool read_meta_stream(uint64_t table_start, uint64_t* blk_off, uint32_t* byte_off,
                          uint8_t* dst, size_t len) {
        size_t done = 0u;
        while (done < len) {
            const MetaCacheSlot* m = read_meta_block(table_start + *blk_off);
            if (!m) return false;
            if (*byte_off >= m->decoded_len) {
                if (m->next_disk_off <= table_start + *blk_off) return false;
                *blk_off = m->next_disk_off - table_start;
                *byte_off -= m->decoded_len;
                continue;
            }
            size_t avail = m->decoded_len - *byte_off;
            size_t take = (len - done < avail) ? (len - done) : avail;
            for (size_t i = 0; i < take; ++i) dst[done + i] = m->data[*byte_off + i];
            *byte_off += static_cast<uint32_t>(take);
            done += take;
            if (*byte_off == m->decoded_len) {
                *blk_off = m->next_disk_off - table_start;
                *byte_off = 0u;
            }
        }
        return true;
    }

    bool read_inode(uint64_t ref, SqfsInode* out) {
        *out = SqfsInode{};
        out->ref = ref;
        uint64_t blk_off = ref >> 16;
        uint32_t byte_off = static_cast<uint32_t>(ref & 0xFFFFu);
        if (byte_off >= kSqfsMetaBlockSize) return false;

        uint8_t hdr[16];
        if (!read_meta_stream(sb.inode_table_start, &blk_off, &byte_off, hdr, sizeof(hdr))) {
            return false;
        }
        out->type = rd_le16(hdr + 0);
        out->mode = rd_le16(hdr + 2);
        out->ino  = rd_le32(hdr + 12);

        if (out->type == kInodeBasicDir) {
            uint8_t b[16];
            if (!read_meta_stream(sb.inode_table_start, &blk_off, &byte_off, b, sizeof(b))) return false;
            out->dir_block_index  = rd_le32(b + 0);
            out->size             = rd_le16(b + 8);
            out->dir_block_offset = rd_le16(b + 10);
            return true;
        }
        if (out->type == kInodeExtDir) {
            uint8_t b[24];
            if (!read_meta_stream(sb.inode_table_start, &blk_off, &byte_off, b, sizeof(b))) return false;
            out->size             = rd_le32(b + 4);
            out->dir_block_index  = rd_le32(b + 8);
            out->dir_block_offset = rd_le16(b + 18);
            return true;
        }
        if (out->type == kInodeBasicFile) {
            uint8_t b[16];
            if (!read_meta_stream(sb.inode_table_start, &blk_off, &byte_off, b, sizeof(b))) return false;
            out->blocks_start         = rd_le32(b + 0);
            out->frag_index           = rd_le32(b + 4);
            out->frag_offset          = rd_le32(b + 8);
            out->size                 = rd_le32(b + 12);
            out->block_sizes_blk_off  = blk_off;
            out->block_sizes_byte_off = byte_off;
            out->num_blocks = (out->frag_index == kSqfsNoFragment)
                ? static_cast<uint32_t>((out->size + sb.block_size - 1u) >> sb.block_log)
                : static_cast<uint32_t>(out->size >> sb.block_log);
            return true;
        }
        if (out->type == kInodeExtFile) {
            uint8_t b[40];
            if (!read_meta_stream(sb.inode_table_start, &blk_off, &byte_off, b, sizeof(b))) return false;
            out->blocks_start         = rd_le64(b + 0);
            out->size                 = rd_le64(b + 8);
            out->frag_index           = rd_le32(b + 28);
            out->frag_offset          = rd_le32(b + 32);
            out->block_sizes_blk_off  = blk_off;
            out->block_sizes_byte_off = byte_off;
            out->num_blocks = (out->frag_index == kSqfsNoFragment)
                ? static_cast<uint32_t>((out->size + sb.block_size - 1u) >> sb.block_log)
                : static_cast<uint32_t>(out->size >> sb.block_log);
            return true;
        }
        if (out->type == kInodeBasicSymlink || out->type == kInodeExtSymlink) {
            uint8_t b[8];
            if (!read_meta_stream(sb.inode_table_start, &blk_off, &byte_off, b, sizeof(b))) return false;
            out->size         = rd_le32(b + 4);
            out->sym_blk_off  = blk_off;
            out->sym_byte_off = byte_off;
            return true;
        }
        return true;
    }

    bool probe_and_mount(int32_t fd) {
        blk_fd = fd;
        for (size_t i = 0; i < kDiskSlots; ++i) disk_valid[i] = false;
        for (size_t i = 0; i < kMetaSlots; ++i) meta_cache[i].valid = false;
        data_valid = false;

        uint8_t raw[96];
        if (!read_disk_bytes(0u, raw, sizeof(raw))) return false;
        if (rd_le32(raw + 0) != kSqfsMagic) return false;

        sb.inodes                = rd_le32(raw + 4);
        sb.block_size            = rd_le32(raw + 12);
        sb.fragments             = rd_le32(raw + 16);
        sb.compression_id        = rd_le16(raw + 20);
        sb.block_log             = rd_le16(raw + 22);
        sb.flags                 = rd_le16(raw + 24);
        sb.major                 = rd_le16(raw + 28);
        sb.minor                 = rd_le16(raw + 30);
        sb.root_inode            = rd_le64(raw + 32);
        sb.bytes_used            = rd_le64(raw + 40);
        sb.inode_table_start     = rd_le64(raw + 64);
        sb.directory_table_start = rd_le64(raw + 72);
        sb.fragment_table_start  = rd_le64(raw + 80);

        if (sb.major != 4u || sb.minor != 0u) return false;
        if (sb.block_log < 12u || sb.block_log > 20u) return false;
        if ((1u << sb.block_log) != sb.block_size) return false;
        if (!data_buf.resize(sb.block_size)) return false;

        if (!read_inode(sb.root_inode, &root) || !root.is_dir()) return false;
        mounted = true;
        return true;
    }

    bool dir_lookup(const SqfsInode& dir, const char* name, size_t nlen, SqfsInode* out) {
        if (!dir.is_dir() || dir.size < 3u) return false;
        const size_t dir_bytes = static_cast<size_t>(dir.size - 3u);
        uint64_t blk_off = dir.dir_block_index;
        uint32_t byte_off = dir.dir_block_offset;
        size_t consumed = 0u;

        while (consumed < dir_bytes) {
            if (consumed + 12u > dir_bytes) return false;
            uint8_t dh[12];
            if (!read_meta_stream(sb.directory_table_start, &blk_off, &byte_off, dh, sizeof(dh))) {
                return false;
            }
            consumed += 12u;
            const uint32_t count = rd_le32(dh + 0) + 1u;
            const uint32_t start_block = rd_le32(dh + 4);
            if (count > 256u) return false;

            for (uint32_t i = 0u; i < count && consumed < dir_bytes; ++i) {
                if (consumed + 8u > dir_bytes) return false;
                uint8_t de[8];
                if (!read_meta_stream(sb.directory_table_start, &blk_off, &byte_off, de, sizeof(de))) {
                    return false;
                }
                consumed += 8u;
                const uint16_t off = rd_le16(de + 0);
                const size_t elen = static_cast<size_t>(rd_le16(de + 6)) + 1u;
                if (elen > 256u || consumed + elen > dir_bytes) return false;
                char ename[256];
                if (!read_meta_stream(sb.directory_table_start, &blk_off, &byte_off,
                                      reinterpret_cast<uint8_t*>(ename), elen)) {
                    return false;
                }
                consumed += elen;
                if (name_eq(ename, elen, name, nlen)) {
                    const uint64_t child_ref = (static_cast<uint64_t>(start_block) << 16) | off;
                    return read_inode(child_ref, out);
                }
            }
        }
        return false;
    }

    bool resolve_path(const char* rel, size_t rlen, SqfsInode* out) {
        while (rlen > 0 && rel[0] == '/') { ++rel; --rlen; }
        while (rlen > 0 && rel[rlen - 1] == '/') --rlen;
        if (rlen == 0 || (rlen == 1 && rel[0] == '.')) {
            *out = root;
            return true;
        }
        SqfsInode cur = root;
        size_t p = 0u;
        while (p < rlen) {
            while (p < rlen && rel[p] == '/') ++p;
            if (p >= rlen) break;
            const size_t start = p;
            while (p < rlen && rel[p] != '/') ++p;
            if (!cur.is_dir()) return false;
            SqfsInode next{};
            if (!dir_lookup(cur, rel + start, p - start, &next)) return false;
            cur = next;
        }
        *out = cur;
        return true;
    }

    bool list_dir(const SqfsInode& dir, usr::Vec<char>& out) {
        out.clear();
        if (!dir.is_dir() || dir.size < 3u) return true;
        const size_t dir_bytes = static_cast<size_t>(dir.size - 3u);
        uint64_t blk_off = dir.dir_block_index;
        uint32_t byte_off = dir.dir_block_offset;
        size_t consumed = 0u;

        while (consumed < dir_bytes) {
            if (consumed + 12u > dir_bytes) break;
            uint8_t dh[12];
            if (!read_meta_stream(sb.directory_table_start, &blk_off, &byte_off, dh, sizeof(dh))) {
                return false;
            }
            consumed += 12u;
            const uint32_t count = rd_le32(dh + 0) + 1u;
            if (count > 256u) break;

            for (uint32_t i = 0u; i < count && consumed < dir_bytes; ++i) {
                if (consumed + 8u > dir_bytes) return true;
                uint8_t de[8];
                if (!read_meta_stream(sb.directory_table_start, &blk_off, &byte_off, de, sizeof(de))) {
                    return false;
                }
                consumed += 8u;
                const uint16_t etype = rd_le16(de + 4);
                const size_t elen = static_cast<size_t>(rd_le16(de + 6)) + 1u;
                if (elen > 256u || consumed + elen > dir_bytes) return true;
                char ename[256];
                if (!read_meta_stream(sb.directory_table_start, &blk_off, &byte_off,
                                      reinterpret_cast<uint8_t*>(ename), elen)) {
                    return false;
                }
                consumed += elen;
                if (!out.empty() && !out.push('\0')) return false;
                if (!out.append(ename, elen)) return false;
                if ((etype == kInodeBasicDir || etype == kInodeExtDir) && !out.push('/')) return false;
            }
        }
        return true;
    }

    const uint8_t* read_data_block(uint64_t disk_off, uint32_t raw_size, size_t* out_len) {
        const bool uncompressed = (raw_size & kSqfsDataUncompressed) != 0u;
        const uint32_t dsize = raw_size & kSqfsDataSizeMask;
        if (data_valid && data_disk_off == disk_off && data_disk_size == raw_size) {
            *out_len = data_decoded_len;
            return data_buf.data();
        }
        if (dsize == 0u || dsize > sb.block_size) return nullptr;
        if (!scratch_buf.resize(dsize)) return nullptr;
        if (!read_disk_bytes(disk_off, scratch_buf.data(), dsize)) return nullptr;

        size_t decoded = 0u;
        if (!decompress_payload(scratch_buf.data(), dsize, uncompressed,
                                data_buf.data(), sb.block_size, &decoded)) {
            return nullptr;
        }
        data_valid = true;
        data_disk_off = disk_off;
        data_disk_size = raw_size;
        data_decoded_len = decoded;
        *out_len = decoded;
        return data_buf.data();
    }

    bool lookup_fragment(uint32_t frag_idx, uint64_t* start_out, uint32_t* size_out) {
        if (sb.fragment_table_start == kSqfsInvalidTable || frag_idx >= sb.fragments) return false;
        const uint32_t meta_idx = frag_idx / 512u;
        const uint32_t entry_idx = frag_idx % 512u;
        uint8_t ptr_raw[8];
        if (!read_disk_bytes(sb.fragment_table_start + static_cast<uint64_t>(meta_idx) * 8u,
                             ptr_raw, sizeof(ptr_raw))) {
            return false;
        }
        const uint64_t meta_disk_off = rd_le64(ptr_raw);
        const MetaCacheSlot* m = read_meta_block(meta_disk_off);
        const uint32_t off = entry_idx * 16u;
        if (!m || off + 16u > m->decoded_len) return false;
        *start_out = rd_le64(m->data + off);
        *size_out  = rd_le32(m->data + off + 8u);
        return true;
    }

    bool read_file(const SqfsInode& ino, uint64_t offset, uint8_t* dst, size_t len, size_t* got_out) {
        *got_out = 0u;
        if (offset >= ino.size || len == 0u) return true;
        size_t to_read = len;
        if (to_read > ino.size - offset) to_read = static_cast<size_t>(ino.size - offset);

        if (ino.is_symlink()) {
            uint64_t blk_off = ino.sym_blk_off;
            uint32_t byte_off = ino.sym_byte_off;
            // Skip up to offset bytes in the metadata stream
            uint8_t skip[64];
            size_t rem_skip = static_cast<size_t>(offset);
            while (rem_skip > 0u) {
                size_t chunk = rem_skip < sizeof(skip) ? rem_skip : sizeof(skip);
                if (!read_meta_stream(sb.inode_table_start, &blk_off, &byte_off, skip, chunk)) {
                    return false;
                }
                rem_skip -= chunk;
            }
            if (!read_meta_stream(sb.inode_table_start, &blk_off, &byte_off, dst, to_read)) {
                return false;
            }
            *got_out = to_read;
            return true;
        }

        if (!ino.is_file()) return false;

        // Read the file's block_sizes table up to the last full block needed.
        const uint32_t first_blk = static_cast<uint32_t>(offset >> sb.block_log);
        const uint32_t last_blk  = static_cast<uint32_t>((offset + to_read - 1u) >> sb.block_log);
        const uint32_t need_blks = (last_blk < ino.num_blocks) ? (last_blk + 1u) : ino.num_blocks;

        usr::Vec<uint32_t> blk_sizes;
        if (need_blks > 0u) {
            if (!blk_sizes.resize(need_blks)) return false;
            uint64_t mblk = ino.block_sizes_blk_off;
            uint32_t moff = ino.block_sizes_byte_off;
            for (uint32_t i = 0u; i < need_blks; ++i) {
                uint8_t b[4];
                if (!read_meta_stream(sb.inode_table_start, &mblk, &moff, b, 4u)) return false;
                blk_sizes[i] = rd_le32(b);
            }
        }

        uint64_t cur_disk_off = ino.blocks_start;
        for (uint32_t i = 0u; i < first_blk && i < need_blks; ++i) {
            cur_disk_off += blk_sizes[i] & kSqfsDataSizeMask;
        }

        size_t copied = 0u;
        uint32_t cur_blk = first_blk;
        while (copied < to_read) {
            const uint64_t pos = offset + copied;
            const uint32_t boff = static_cast<uint32_t>(pos & (sb.block_size - 1u));
            size_t chunk = sb.block_size - boff;
            if (chunk > to_read - copied) chunk = to_read - copied;

            if (cur_blk < ino.num_blocks) {
                const uint32_t raw_sz = blk_sizes[cur_blk];
                const uint32_t dsz = raw_sz & kSqfsDataSizeMask;
                if (dsz == 0u) {
                    // Sparse block: zero-filled.
                    for (size_t i = 0; i < chunk; ++i) dst[copied + i] = 0u;
                } else {
                    size_t decoded = 0u;
                    const uint8_t* bp = read_data_block(cur_disk_off, raw_sz, &decoded);
                    if (!bp || boff + chunk > decoded) return false;
                    for (size_t i = 0; i < chunk; ++i) dst[copied + i] = bp[boff + i];
                }
                cur_disk_off += dsz;
                ++cur_blk;
            } else {
                // Tail in fragment block.
                uint64_t fstart = 0u;
                uint32_t fraw_sz = 0u;
                if (!lookup_fragment(ino.frag_index, &fstart, &fraw_sz)) return false;
                size_t decoded = 0u;
                const uint8_t* fp = read_data_block(fstart, fraw_sz, &decoded);
                const size_t foff = static_cast<size_t>(ino.frag_offset) + boff;
                if (!fp || foff + chunk > decoded) return false;
                for (size_t i = 0; i < chunk; ++i) dst[copied + i] = fp[foff + i];
            }
            copied += chunk;
        }

        *got_out = copied;
        return true;
    }
};

struct OpenFid {
    bool      used;
    bool      is_ctl;
    SqfsInode ino;
};

usr::OpenFiles<OpenFid> g_fids;
usr::ClientChains g_chains;

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    usr::init_heap(&ring);

    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 16384u, 0, 100));
    char* shm_buf = shm_id > 0
        ? reinterpret_cast<char*>(usr::shm_map(ring, static_cast<uint32_t>(shm_id), 16384u))
        : nullptr;

    static SquashFs fs{};
    fs.ring = &ring;
    fs.shm_id = static_cast<uint32_t>(shm_id);
    fs.shm_buf = shm_buf;

    const usr::MountArgs args(ring);
    const char* const at = args.at ? args.at : "/squashfs";
    const int32_t dev = args.open(ring);
    if (dev < 0 || !fs.probe_and_mount(dev)) usr::exit(ring, 1);
    fs.blk_fd = dev;

    auto serve = usr::make_sqe(abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(at),
        static_cast<uint32_t>(usr::cstr_len(at)),
        abi::kServePrefix | abi::kServeBatch | abi::kServeFiles |
        abi::kServeFsSpace | abi::kServeReadOnly, 103);
    serve.aux[0] = static_cast<uint32_t>(abi::FsType::kSquashfs);
    const int32_t ep_root = usr::ring_call(ring, serve);

    abi::IpcMsg msg;
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv,
                                                             static_cast<uint32_t>(ep_root),
                                                             reinterpret_cast<uintptr_t>(&msg),
                                                             sizeof(msg), 0, 104));
        if (r <= 0) continue;

        int32_t reply_status = abi::kErrOk;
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
                SqfsInode ino{};
                if (usr::is_fs_space(pv)) {
                    reply_status = usr::open_fs_space(msg.file_offset);
                } else if (!pv.ok()) {
                    reply_status = abi::kErrInval;
                } else if (fs.resolve_path(pv.data(), pv.len(), &ino)) {
                    if (abi::must_create(msg.file_offset)) {
                        reply_status = abi::kErrExists;
                    } else {
                        const int32_t slot = g_fids.free_slot();
                        if (slot < 0) {
                            reply_status = abi::kErrNoMem;
                        } else {
                            g_fids[slot] = OpenFid{true, false, ino};
                            reply_status = slot + 1;
                        }
                    }
                } else if (name_eq_cstr(pv.data(), pv.len(), ".ctl") ||
                           name_eq_cstr(pv.data(), pv.len(), "ctl")) {
                    const int32_t slot = g_fids.free_slot();
                    if (slot < 0) {
                        reply_status = abi::kErrNoMem;
                    } else {
                        g_fids[slot] = OpenFid{true, true, SqfsInode{}};
                        reply_status = slot + 1;
                    }
                } else {
                    reply_status = abi::kErrNoEnt;
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kRead)) {
            const uint32_t fid = msg.fid;
            if (fid == usr::kFsSpaceFid) {
                char* dst = msg.shm_id ? map_client_shm(ring, msg.shm_id, msg.shm_offset, msg.len) : nullptr;
                const uint64_t blocks = (fs.sb.bytes_used + fs.sb.block_size - 1u) >> fs.sb.block_log;
                reply_status = usr::read_fs_space(msg, dst,
                    {.blocks = blocks, .inodes = fs.sb.inodes, .block_size = fs.sb.block_size},
                    args.dev);
            } else if (!g_fids.open(fid)) {
                reply_status = abi::kErrBadFd;
            } else {
                char* dst = (msg.shm_id != 0) ? map_client_shm(ring, msg.shm_id, msg.shm_offset, msg.len) : nullptr;
                if (!dst) {
                    reply_status = abi::kErrInval;
                } else if (g_fids[fid - 1].is_ctl) {
                    char info[128]{};
                    const size_t n = usr::fmt_buf(
                        info, "squashfs v%u.%u inodes=%u bsz=%u comp=%u flags=0x%x bytes=%llu\n",
                        static_cast<unsigned>(fs.sb.major), static_cast<unsigned>(fs.sb.minor),
                        fs.sb.inodes, fs.sb.block_size, static_cast<unsigned>(fs.sb.compression_id),
                        static_cast<unsigned>(fs.sb.flags),
                        static_cast<unsigned long long>(fs.sb.bytes_used));
                    reply_status = static_cast<int32_t>(
                        usr::read_slice(info, n, msg.file_offset, dst + msg.shm_offset, msg.len));
                } else {
                    const SqfsInode& ino = g_fids[fid - 1].ino;
                    if (ino.is_dir()) {
                        usr::Vec<char> lbuf;
                        if (!fs.list_dir(ino, lbuf)) {
                            reply_status = abi::kErrIo;
                        } else {
                            size_t start = 0u;
                            const size_t n = usr::read_window(lbuf.size(), msg.file_offset, msg.len, &start);
                            for (size_t i = 0; i < n; ++i) dst[msg.shm_offset + i] = lbuf[start + i];
                            if (n < msg.len) dst[msg.shm_offset + n] = '\0';
                            reply_status = static_cast<int32_t>(n);
                        }
                    } else {
                        size_t got = 0u;
                        if (!fs.read_file(ino, msg.file_offset,
                                          reinterpret_cast<uint8_t*>(dst + msg.shm_offset),
                                          msg.len, &got)) {
                            reply_status = abi::kErrIo;
                        } else {
                            if (got < msg.len) dst[msg.shm_offset + got] = '\0';
                            reply_status = static_cast<int32_t>(got);
                        }
                    }
                }
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kClose)) {
            const uint32_t fid = msg.fid;
            g_fids.close(fid);
            if (use_last_fid && ch) ch->fid = 0;
        } else if (op == static_cast<uint32_t>(abi::OpCode::kStat)) {
            usr::IpcPathView pv(ring, msg);
            SqfsInode ino{};
            bool is_ctl = false;
            bool found = false;
            if (g_fids.open(msg.fid)) {
                found = true;
                is_ctl = g_fids[msg.fid - 1].is_ctl;
                ino = g_fids[msg.fid - 1].ino;
            } else if (msg.fid == 0 && pv.ok()) {
                if (fs.resolve_path(pv.data(), pv.len(), &ino)) {
                    found = true;
                } else if (name_eq_cstr(pv.data(), pv.len(), ".ctl") ||
                           name_eq_cstr(pv.data(), pv.len(), "ctl")) {
                    found = true;
                    is_ctl = true;
                }
            }
            if (!found) {
                reply_status = abi::kErrNoEnt;
            } else {
                const uint32_t kind = is_ctl ? 4u : (ino.is_dir() ? 2u : (ino.is_symlink() ? 3u : 1u));
                const uint32_t size = (is_ctl || ino.is_dir()) ? 0u : static_cast<uint32_t>(ino.size);
                abi::StatInfo st{};
                st.inode = ino.ino;
                st.kind = kind;
                st.size = size;
                st.blocks = (size + 511u) / 512u;
                if (msg.shm_id != 0 && (msg.reserved & abi::kIpcFlagPathShm) == 0) {
                    char* dst = map_client_shm(ring, msg.shm_id, msg.shm_offset, sizeof(st));
                    if (dst) {
                        const auto* s = reinterpret_cast<const uint8_t*>(&st);
                        for (size_t i = 0; i < sizeof(st); ++i) dst[msg.shm_offset + i] = static_cast<char>(s[i]);
                    }
                }
                reply_status = static_cast<int32_t>((kind << 28) | (size & 0x0FFFFFFFu));
            }
        } else if (op == static_cast<uint32_t>(abi::OpCode::kWrite) ||
                   op == static_cast<uint32_t>(abi::OpCode::kMkdir) ||
                   op == static_cast<uint32_t>(abi::OpCode::kUnlink) ||
                   op == static_cast<uint32_t>(abi::OpCode::kRename)) {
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

        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                           0, 0, static_cast<uint32_t>(reply_status), 105));
    }
}
