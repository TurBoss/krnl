// UDF (ECMA-167 / ISO 13346) read-only filesystem server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/fs_space.h"
#include "common/mount_args.h"
#include "common/open_files.h"
#include "common/ring_client.h"
#include "abi/endian.h"

namespace {

using abi::rd_le16;
using abi::rd_le32;
using abi::rd_le64;

constexpr uint16_t kTagAvdp = 2u;   // Anchor Volume Descriptor Pointer
constexpr uint16_t kTagPd   = 5u;   // Partition Descriptor
constexpr uint16_t kTagLvd  = 6u;   // Logical Volume Descriptor
constexpr uint16_t kTagTd   = 8u;   // Terminating Descriptor
constexpr uint16_t kTagFsd  = 256u; // File Set Descriptor
constexpr uint16_t kTagFid  = 257u; // File Identifier Descriptor
constexpr uint16_t kTagAed  = 258u; // Allocation Extent Descriptor
constexpr uint16_t kTagFe   = 261u; // File Entry
constexpr uint16_t kTagEfe  = 266u; // Extended File Entry

constexpr uint8_t kFileTypeDir     = 4u;
constexpr uint8_t kFileTypeFile    = 5u;
constexpr uint8_t kFileTypeSymlink = 12u;

constexpr uint8_t kFidDeleted = 0x04u;
constexpr uint8_t kFidParent  = 0x08u;

constexpr uint32_t kAdShort  = 0u;
constexpr uint32_t kAdLong   = 1u;
constexpr uint32_t kAdInline = 3u;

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

bool valid_tag(const uint8_t* p, uint16_t expected_id) {
    if (rd_le16(p) != expected_id) return false;
    uint32_t sum = 0;
    for (size_t i = 0; i < 16u; ++i) {
        if (i != 4u) sum += p[i];
    }
    return (sum & 0xFFu) == p[4];
}

// Append a Unicode code point (BMP) as UTF-8 into out[pos..cap-1].
void append_utf8(char* out, size_t cap, size_t& pos, uint16_t cp) {
    if (cp < 0x80u) {
        if (pos + 1u < cap) out[pos++] = static_cast<char>(cp);
    } else if (cp < 0x800u) {
        if (pos + 2u < cap) {
            out[pos++] = static_cast<char>(0xC0u | (cp >> 6));
            out[pos++] = static_cast<char>(0x80u | (cp & 0x3Fu));
        }
    } else {
        if (pos + 3u < cap) {
            out[pos++] = static_cast<char>(0xE0u | (cp >> 12));
            out[pos++] = static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
            out[pos++] = static_cast<char>(0x80u | (cp & 0x3Fu));
        }
    }
}

// Decode OSTA Compressed Unicode (CS0: comp_id 8 or 16) into UTF-8.
size_t decode_cs0(const uint8_t* src, size_t slen, char* out, size_t cap) {
    size_t pos = 0;
    if (slen == 0 || cap == 0) return 0;
    const uint8_t comp_id = src[0];
    if (comp_id == 8u) {
        for (size_t i = 1; i < slen; ++i) {
            append_utf8(out, cap, pos, src[i]);
        }
    } else if (comp_id == 16u) {
        for (size_t i = 1; i + 1u < slen; i += 2u) {
            const uint16_t cp = static_cast<uint16_t>((static_cast<uint16_t>(src[i]) << 8) | src[i + 1u]);
            append_utf8(out, cap, pos, cp);
        }
    }
    out[pos] = '\0';
    return pos;
}

struct UdfEntry {
    uint32_t icb_lbn;
    uint64_t info_len;
    uint32_t unique_id;
    uint8_t  file_type; // 4=dir, 5=file, 12=symlink
    uint8_t  ad_type;   // icb_flags & 7
    uint32_t ad_off;
    uint32_t ad_len;

    bool is_dir() const { return file_type == kFileTypeDir; }
    bool is_symlink() const { return file_type == kFileTypeSymlink; }
};

struct UdfFs {
    abi::IoRing* ring;
    int32_t  blk_fd;
    uint32_t shm_id;
    char*    shm_buf;

    uint32_t sector_size;
    uint32_t block_size;
    uint32_t part_start; // in logical sectors
    uint32_t part_len;   // in logical blocks
    uint32_t fsd_lbn;
    UdfEntry root;
    bool     mounted;

    // 8-slot 4096-byte block cache inside 32 KiB SHM (covers 512/1024/2048/4096-byte blocks).
    static constexpr size_t kCacheSlots = 8;
    static constexpr uint32_t kSlotSize = 4096u;
    uint64_t cache_off[kCacheSlots];
    uint32_t cache_len[kCacheSlots];
    uint32_t cache_age[kCacheSlots];
    bool     cache_valid[kCacheSlots];
    uint32_t cache_clock;

    void invalidate_cache() {
        for (size_t i = 0; i < kCacheSlots; ++i) cache_valid[i] = false;
    }

    const uint8_t* read_bytes_cached(uint64_t byte_off, uint32_t len) {
        if (!shm_buf || len == 0 || len > kSlotSize) return nullptr;
        for (size_t i = 0; i < kCacheSlots; ++i) {
            if (cache_valid[i] && cache_off[i] == byte_off && cache_len[i] == len) {
                cache_age[i] = ++cache_clock;
                return reinterpret_cast<const uint8_t*>(shm_buf) + i * kSlotSize;
            }
        }
        size_t victim = 0;
        uint32_t oldest = 0xFFFFFFFFu;
        for (size_t i = 0; i < kCacheSlots; ++i) {
            if (!cache_valid[i]) { victim = i; break; }
            if (cache_age[i] < oldest) { oldest = cache_age[i]; victim = i; }
        }
        abi::Sqe sq = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(blk_fd),
                                    0, len, 0, 300);
        sq.flags = abi::kSqeFlagShm;
        sq.aux[0] = shm_id;
        sq.offset = static_cast<uint32_t>(victim) * kSlotSize;
        sq.aux[1] = byte_off;
        int32_t r = abi::kErrAgain;
        while (r == abi::kErrAgain) r = usr::ring_call(*ring, sq);
        if (r < 0) return nullptr;
        cache_valid[victim] = true;
        cache_off[victim] = byte_off;
        cache_len[victim] = len;
        cache_age[victim] = ++cache_clock;
        return reinterpret_cast<const uint8_t*>(shm_buf) + victim * kSlotSize;
    }

    const uint8_t* read_sector(uint32_t sec) {
        return read_bytes_cached(static_cast<uint64_t>(sec) * sector_size, sector_size);
    }

    const uint8_t* read_part_block(uint32_t lbn) {
        const uint64_t base = static_cast<uint64_t>(part_start) * sector_size;
        return read_bytes_cached(base + static_cast<uint64_t>(lbn) * block_size, block_size);
    }

    bool parse_icb(uint32_t lbn, UdfEntry* out) {
        const uint8_t* blk = read_part_block(lbn);
        if (!blk) return false;
        const uint16_t tag_id = rd_le16(blk);
        uint32_t ea_off = 0;
        uint32_t hdr_size = 0;
        uint32_t uid_off = 0;
        if (tag_id == kTagFe && valid_tag(blk, kTagFe)) {
            uid_off = 160u;
            ea_off = 168u;
            hdr_size = 176u;
        } else if (tag_id == kTagEfe && valid_tag(blk, kTagEfe)) {
            uid_off = 200u;
            ea_off = 208u;
            hdr_size = 216u;
        } else {
            return false;
        }
        if (hdr_size > block_size) return false;
        const uint8_t ftype = blk[27];
        if (ftype != kFileTypeDir && ftype != kFileTypeFile && ftype != kFileTypeSymlink) {
            return false;
        }
        const uint16_t icb_flags = rd_le16(blk + 34);
        const uint32_t l_ea = rd_le32(blk + ea_off);
        const uint32_t l_ad = rd_le32(blk + ea_off + 4u);
        const uint64_t ad_off = static_cast<uint64_t>(hdr_size) + l_ea;
        if (ad_off > block_size) return false;
        uint32_t clamped_ad = l_ad;
        if (ad_off + clamped_ad > block_size) {
            clamped_ad = static_cast<uint32_t>(block_size - ad_off);
        }
        out->icb_lbn   = lbn;
        out->info_len  = rd_le64(blk + 56);
        out->unique_id = static_cast<uint32_t>(rd_le64(blk + uid_off));
        out->file_type = ftype;
        out->ad_type   = static_cast<uint8_t>(icb_flags & 7u);
        out->ad_off    = static_cast<uint32_t>(ad_off);
        out->ad_len    = clamped_ad;
        return true;
    }

    bool parse_vds(uint32_t vds_loc, uint32_t vds_len) {
        if (vds_len < sector_size) return false;
        uint32_t nsec = vds_len / sector_size;
        if (nsec > 256u) nsec = 256u;
        bool got_pd = false;
        bool got_lvd = false;
        for (uint32_t i = 0; i < nsec; ++i) {
            const uint8_t* d = read_sector(vds_loc + i);
            if (!d) break;
            const uint16_t tag_id = rd_le16(d);
            if (tag_id == kTagTd && valid_tag(d, kTagTd)) break;
            if (tag_id == kTagPd && valid_tag(d, kTagPd)) {
                part_start = rd_le32(d + 188);
                part_len   = rd_le32(d + 192);
                got_pd = true;
            } else if (tag_id == kTagLvd && valid_tag(d, kTagLvd)) {
                const uint32_t lbs = rd_le32(d + 212);
                if (lbs == 512u || lbs == 1024u || lbs == 2048u || lbs == 4096u) {
                    block_size = lbs;
                    fsd_lbn = rd_le32(d + 252);
                    got_lvd = true;
                }
            }
        }
        return got_pd && got_lvd && part_len > 0;
    }

    bool try_mount_sector_size(uint32_t ssz) {
        sector_size = ssz;
        invalidate_cache();
        static constexpr uint32_t kAvdpLocs[2] = {256u, 512u};
        for (uint32_t loc : kAvdpLocs) {
            const uint8_t* avdp = read_sector(loc);
            if (!avdp) continue;
            if (!valid_tag(avdp, kTagAvdp)) continue;
            if (rd_le32(avdp + 12) != loc) continue;

            const uint32_t mvds_len = rd_le32(avdp + 16);
            const uint32_t mvds_loc = rd_le32(avdp + 20);
            const uint32_t rvds_len = rd_le32(avdp + 24);
            const uint32_t rvds_loc = rd_le32(avdp + 28);

            if (!parse_vds(mvds_loc, mvds_len) && !parse_vds(rvds_loc, rvds_len)) {
                continue;
            }

            invalidate_cache();
            const uint8_t* fsd = read_part_block(fsd_lbn);
            if (!fsd || !valid_tag(fsd, kTagFsd) || block_size < 416u) continue;
            const uint32_t root_icb_lbn = rd_le32(fsd + 404);
            if (!parse_icb(root_icb_lbn, &root) || !root.is_dir()) continue;
            mounted = true;
            return true;
        }
        return false;
    }

    bool probe_and_mount(int32_t fd) {
        blk_fd = fd;
        mounted = false;
        if (try_mount_sector_size(2048u)) return true;
        if (try_mount_sector_size(512u)) return true;
        return false;
    }

    // Read bytes from an ICB's data stream (inline, short ADs, long ADs, plus AED chaining).
    size_t read_file_data(const UdfEntry& ent, uint64_t off, uint8_t* dst, size_t want) {
        if (off >= ent.info_len || want == 0) return 0;
        const uint64_t avail = ent.info_len - off;
        if (want > avail) want = static_cast<size_t>(avail);

        // Copy the FE/EFE block into a local buffer so reading data blocks cannot evict it.
        static uint8_t icb_buf[kSlotSize];
        const uint8_t* fe = read_part_block(ent.icb_lbn);
        if (!fe) return 0;
        for (uint32_t i = 0; i < block_size; ++i) icb_buf[i] = fe[i];

        if (ent.ad_type == kAdInline) {
            const uint64_t lim = ent.ad_len;
            if (off >= lim) return 0;
            size_t n = static_cast<size_t>(lim - off);
            if (n > want) n = want;
            for (size_t i = 0; i < n; ++i) {
                dst[i] = icb_buf[ent.ad_off + static_cast<size_t>(off) + i];
            }
            return n;
        }

        const uint32_t ad_size = (ent.ad_type == kAdShort) ? 8u
                               : (ent.ad_type == kAdLong)  ? 16u : 0u;
        if (ad_size == 0) return 0;

        const uint8_t* ad_ptr = icb_buf + ent.ad_off;
        uint32_t ad_rem = ent.ad_len;
        uint64_t cur_pos = 0;
        size_t copied = 0;
        uint32_t aed_hops = 0;

        while (copied < want && ad_rem >= ad_size) {
            const uint32_t raw_len = rd_le32(ad_ptr);
            const uint32_t ext_type = raw_len >> 30;
            const uint32_t ext_len = raw_len & 0x3FFFFFFFu;
            const uint32_t ext_lbn = rd_le32(ad_ptr + 4u);
            ad_ptr += ad_size;
            ad_rem -= ad_size;

            if (ext_len == 0) break;

            if (ext_type == 3u) {
                // Continuation to an Allocation Extent Descriptor (tag 258).
                if (++aed_hops > 64u) break;
                const uint8_t* aed = read_part_block(ext_lbn);
                if (!aed || !valid_tag(aed, kTagAed)) break;
                for (uint32_t i = 0; i < block_size; ++i) icb_buf[i] = aed[i];
                uint32_t next_len = rd_le32(icb_buf + 20u);
                if (24u + next_len > block_size) next_len = block_size - 24u;
                ad_ptr = icb_buf + 24u;
                ad_rem = next_len;
                continue;
            }

            const uint64_t ext_end = cur_pos + ext_len;
            const uint64_t target = off + copied;
            if (target < ext_end) {
                uint64_t in_ext = target - cur_pos;
                size_t chunk = static_cast<size_t>(ext_end - target);
                if (chunk > want - copied) chunk = want - copied;

                if (ext_type == 0u) {
                    size_t done = 0;
                    while (done < chunk) {
                        const uint32_t blk_idx = static_cast<uint32_t>((in_ext + done) / block_size);
                        const uint32_t blk_off = static_cast<uint32_t>((in_ext + done) % block_size);
                        size_t step = block_size - blk_off;
                        if (step > chunk - done) step = chunk - done;
                        const uint8_t* bp = read_part_block(ext_lbn + blk_idx);
                        if (!bp) return copied;
                        for (size_t i = 0; i < step; ++i) {
                            dst[copied + done + i] = bp[blk_off + i];
                        }
                        done += step;
                    }
                } else {
                    // Sparse / unrecorded extent reads as zeros.
                    for (size_t i = 0; i < chunk; ++i) dst[copied + i] = 0u;
                }
                copied += chunk;
            }
            cur_pos = ext_end;
        }
        return copied;
    }

    // Decode ECMA-167 symlink path components into a POSIX path string.
    size_t read_symlink(const UdfEntry& ent, char* out, size_t cap) {
        static uint8_t raw[1024];
        const size_t rlen = read_file_data(ent, 0, raw, sizeof(raw));
        size_t pos = 0;
        size_t off = 0;
        while (off + 4u <= rlen) {
            const uint8_t ctype = raw[off];
            const uint8_t clen = raw[off + 1u];
            if (off + 4u + clen > rlen) break;
            if (ctype == 1u || ctype == 2u) {
                if (pos + 1u < cap) out[pos++] = '/';
            } else if (ctype == 3u) {
                if (pos > 0 && out[pos - 1u] != '/' && pos + 1u < cap) out[pos++] = '/';
                if (pos + 2u < cap) { out[pos++] = '.'; out[pos++] = '.'; }
            } else if (ctype == 4u) {
                if (pos > 0 && out[pos - 1u] != '/' && pos + 1u < cap) out[pos++] = '/';
                if (pos + 1u < cap) out[pos++] = '.';
            } else if (ctype == 5u && clen > 0) {
                if (pos > 0 && out[pos - 1u] != '/' && pos + 1u < cap) out[pos++] = '/';
                char comp[256]{};
                const size_t n = decode_cs0(raw + off + 4u, clen, comp, sizeof(comp));
                for (size_t i = 0; i < n && pos + 1u < cap; ++i) out[pos++] = comp[i];
            } else {
                break;
            }
            off += 4u + clen;
        }
        if (pos == 0 && rlen > 0) {
            for (size_t i = 0; i < rlen && pos + 1u < cap; ++i) out[pos++] = static_cast<char>(raw[i]);
        }
        if (pos < cap) out[pos] = '\0';
        return pos;
    }

    bool dir_lookup(const UdfEntry& dir, const char* name, size_t nlen, UdfEntry* out) {
        uint64_t off = 0;
        uint8_t hdr[38];
        uint8_t fi_buf[256];
        char decoded[384];
        while (off + 38u <= dir.info_len) {
            if (read_file_data(dir, off, hdr, 38u) < 38u) break;
            if (!valid_tag(hdr, kTagFid)) break;
            const uint8_t chars = hdr[18];
            const uint8_t l_fi  = hdr[19];
            const uint32_t icb_lbn = rd_le32(hdr + 24u);
            const uint16_t l_iu = rd_le16(hdr + 36u);
            const uint64_t rec_len = (static_cast<uint64_t>(38u) + l_iu + l_fi + 3u) & ~3ULL;
            if (rec_len == 0 || off + 38u + l_iu + l_fi > dir.info_len) break;

            if ((chars & (kFidDeleted | kFidParent)) == 0 && l_fi > 0) {
                if (read_file_data(dir, off + 38u + l_iu, fi_buf, l_fi) == l_fi) {
                    const size_t dlen = decode_cs0(fi_buf, l_fi, decoded, sizeof(decoded));
                    if (name_eq(decoded, dlen, name, nlen)) {
                        return parse_icb(icb_lbn, out);
                    }
                }
            }
            off += rec_len;
        }
        return false;
    }

    bool resolve_path(const char* rel, size_t rlen, UdfEntry* out) {
        while (rlen > 0 && rel[0] == '/') { ++rel; --rlen; }
        while (rlen > 0 && rel[rlen - 1u] == '/') --rlen;
        if (rlen == 0 || (rlen == 1u && rel[0] == '.')) {
            *out = root;
            return true;
        }
        UdfEntry cur = root;
        size_t p = 0;
        while (p < rlen) {
            while (p < rlen && rel[p] == '/') ++p;
            if (p >= rlen) break;
            const size_t start = p;
            while (p < rlen && rel[p] != '/') ++p;
            if (!cur.is_dir()) return false;
            UdfEntry next{};
            if (!dir_lookup(cur, rel + start, p - start, &next)) return false;
            cur = next;
        }
        *out = cur;
        return true;
    }

    size_t list_dir(const UdfEntry& dir, char* out, size_t cap) {
        size_t pos = 0;
        uint64_t off = 0;
        uint8_t hdr[38];
        uint8_t fi_buf[256];
        char decoded[384];
        while (off + 38u <= dir.info_len) {
            if (read_file_data(dir, off, hdr, 38u) < 38u) break;
            if (!valid_tag(hdr, kTagFid)) break;
            const uint8_t chars = hdr[18];
            const uint8_t l_fi  = hdr[19];
            const uint16_t l_iu = rd_le16(hdr + 36u);
            const uint64_t rec_len = (static_cast<uint64_t>(38u) + l_iu + l_fi + 3u) & ~3ULL;
            if (rec_len == 0 || off + 38u + l_iu + l_fi > dir.info_len) break;

            if ((chars & (kFidDeleted | kFidParent)) == 0 && l_fi > 0) {
                if (read_file_data(dir, off + 38u + l_iu, fi_buf, l_fi) == l_fi) {
                    const size_t dlen = decode_cs0(fi_buf, l_fi, decoded, sizeof(decoded));
                    if (dlen > 0) {
                        if (pos > 0 && pos + 1u < cap) out[pos++] = '\0';
                        for (size_t k = 0; k < dlen && pos + 2u < cap; ++k) out[pos++] = decoded[k];
                        if ((chars & 0x02u) != 0 && pos + 1u < cap) out[pos++] = '/';
                    }
                }
            }
            off += rec_len;
        }
        return pos;
    }
};

struct OpenFid {
    bool     used;
    bool     is_ctl;
    UdfEntry ent;
};

usr::OpenFiles<OpenFid> g_fids;
usr::ClientChains g_chains;

bool is_ctl_path(const char* p, size_t len) {
    while (len > 0 && p[0] == '/') { ++p; --len; }
    while (len > 0 && p[len - 1u] == '/') --len;
    return name_eq(p, len, ".ctl", 4u);
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    usr::init_heap(&ring);

    constexpr uint32_t kCacheShmBytes = UdfFs::kCacheSlots * UdfFs::kSlotSize;
    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, kCacheShmBytes, 0, 100));
    char* shm_buf = shm_id > 0 ? reinterpret_cast<char*>(usr::shm_map(ring, static_cast<uint32_t>(shm_id), kCacheShmBytes)) : nullptr;

    static UdfFs fs{};
    fs.ring = &ring;
    fs.shm_id = static_cast<uint32_t>(shm_id);
    fs.shm_buf = shm_buf;

    // Serves nothing but the volume that mount names.
    const usr::MountArgs args(ring);
    const char* const at = args.at ? args.at : "/udf";
    const int32_t dev = args.open(ring);
    if (dev < 0 || !fs.probe_and_mount(dev)) usr::exit(ring, 1);
    fs.blk_fd = dev;

    auto serve = usr::make_sqe(abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(at),
        static_cast<uint32_t>(usr::cstr_len(at)), abi::kServePrefix | abi::kServeBatch | abi::kServeFiles |
        abi::kServeFsSpace | abi::kServeReadOnly, 103);
    serve.aux[0] = static_cast<uint32_t>(abi::FsType::kUnknown);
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
                UdfEntry ent{};
                if (usr::is_fs_space(pv)) {
                    reply_status = usr::open_fs_space(msg.file_offset);
                } else if (!pv.ok()) {
                    reply_status = abi::kErrInval;
                } else if (is_ctl_path(pv.data(), pv.len())) {
                    const int32_t slot = g_fids.free_slot();
                    if (slot < 0) {
                        reply_status = abi::kErrNoMem;
                    } else {
                        g_fids[slot] = OpenFid{true, true, UdfEntry{}};
                        reply_status = slot + 1;
                    }
                } else if (!fs.resolve_path(pv.data(), pv.len(), &ent)) {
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
        } else if (op == static_cast<uint32_t>(abi::OpCode::kRead)) {
            const uint32_t fid = msg.fid;
            if (fid == usr::kFsSpaceFid) {
                char* dst = msg.shm_id ? map_client_shm(ring, msg.shm_id, msg.shm_offset, msg.len) : nullptr;
                reply_status = usr::read_fs_space(msg, dst,
                    {.blocks = fs.part_len, .block_size = fs.block_size}, args.dev);
            } else if (!g_fids.open(fid)) {
                reply_status = abi::kErrBadFd;
            } else {
                char* dst = (msg.shm_id != 0) ? map_client_shm(ring, msg.shm_id, msg.shm_offset, msg.len) : nullptr;
                if (!dst) {
                    reply_status = abi::kErrInval;
                } else if (g_fids[fid - 1u].is_ctl) {
                    char info[128];
                    const size_t ilen = usr::fmt_buf(info, "udf ssz=%u bsz=%u part=%u blocks=%u\n",
                                                     fs.sector_size, fs.block_size, fs.part_start, fs.part_len);
                    reply_status = static_cast<int32_t>(
                        usr::read_slice(info, ilen, msg.file_offset, dst + msg.shm_offset, msg.len));
                } else {
                    const UdfEntry& e = g_fids[fid - 1u].ent;
                    if (e.is_dir()) {
                        static char lbuf[4096];
                        const size_t lpos = fs.list_dir(e, lbuf, sizeof(lbuf));
                        size_t start = 0;
                        const size_t n = usr::read_window(lpos, msg.file_offset, msg.len, &start);
                        for (size_t i = 0; i < n; ++i) dst[msg.shm_offset + i] = lbuf[start + i];
                        if (n < msg.len) dst[msg.shm_offset + n] = '\0';
                        reply_status = static_cast<int32_t>(n);
                    } else if (e.is_symlink()) {
                        static char sbuf[1024];
                        const size_t slen = fs.read_symlink(e, sbuf, sizeof(sbuf));
                        reply_status = static_cast<int32_t>(
                            usr::read_slice(sbuf, slen, msg.file_offset, dst + msg.shm_offset, msg.len));
                    } else {
                        const size_t got = fs.read_file_data(
                            e, msg.file_offset,
                            reinterpret_cast<uint8_t*>(dst + msg.shm_offset), msg.len);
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
            UdfEntry ent{};
            bool is_ctl = false;
            bool found = g_fids.open(msg.fid);
            if (found) {
                is_ctl = g_fids[msg.fid - 1u].is_ctl;
                ent = g_fids[msg.fid - 1u].ent;
            } else if (msg.fid == 0 && pv.ok()) {
                if (is_ctl_path(pv.data(), pv.len())) {
                    is_ctl = true;
                    found = true;
                } else {
                    found = fs.resolve_path(pv.data(), pv.len(), &ent);
                }
            }
            if (!found) {
                reply_status = abi::kErrNoEnt;
            } else {
                const uint32_t kind = is_ctl ? 4u : ent.is_dir() ? 2u : ent.is_symlink() ? 3u : 1u;
                const uint32_t size = (is_ctl || ent.is_dir()) ? 0u : static_cast<uint32_t>(ent.info_len);
                abi::StatInfo st{};
                st.inode = is_ctl ? 0u : (ent.unique_id ? ent.unique_id : ent.icb_lbn);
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

        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                           0, 0, static_cast<uint32_t>(reply_status), 105));
    }
}
