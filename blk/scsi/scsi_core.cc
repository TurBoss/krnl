// Generic SCSI disk command and inquiry/capacity core
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "scsi/scsi.h"
#include "common/klog.h"
#include "common/mem.h"
#include "common/vec.h"

namespace blk::scsi {
namespace {

struct ScsiDiskDev {
    BlkDev   base;
    ScsiHba* hba = nullptr;
    uint8_t  target = 0;
    uint8_t  lun = 0;
    uint32_t block_size = 512u; // native device block size (512 for disks, 2048 for CD-ROM)
    bool     read_only = false;
    uint64_t sectors = 0;       // capacity in 512-byte block-layer sectors
    uint64_t cache_lba = ~0ULL; // cached native block LBA for sub-block reads
    uint8_t  cache[2048]{};
    usr::Vec<ScsiCmd> cmds{};   // one per command of the queue
};

constexpr uint8_t kSenseNotReady = 0x02u, kSenseIllegalRequest = 0x05u;
constexpr uint8_t kAscNotReady   = 0x04u;
constexpr uint8_t kAscNoMedium   = 0x3Au;

struct Sense {
    uint8_t key, asc, ascq;
};

Sense parse_sense(const uint8_t* s) {
    const uint8_t code = s[0] & 0x7Fu;
    if (code == 0x70u || code == 0x71u) return Sense{static_cast<uint8_t>(s[2] & 0xFu), s[12], s[13]};
    if (code == 0x72u || code == 0x73u) return Sense{static_cast<uint8_t>(s[1] & 0xFu), s[2], s[3]};
    return Sense{0u, 0u, 0u};
}

ScsiCmd make_cmd(const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir, void* buf, uint32_t len) {
    ScsiCmd c{};
    __builtin_memcpy(c.cdb, cdb, cdb_len);
    c.cdb_len = cdb_len;
    c.dir = dir;
    c.buf = buf;
    c.len = len;
    c.status = 0xFFu;
    return c;
}

ScsiCmd make_rw(bool is_write, uint64_t lba, uint32_t count, void* buf, uint32_t block_size = 512u) {
    uint8_t cdb[16]{};
    const bool large = lba + count > 0x100000000ull;
    cdb[0] = large ? (is_write ? kScsiOpWrite16 : kScsiOpRead16) : (is_write ? kScsiOpWrite10 : kScsiOpRead10);
    if (large) {
        abi::wr_be64(cdb + 2, lba);
        abi::wr_be32(cdb + 10, count);
    } else {
        abi::wr_be32(cdb + 2, static_cast<uint32_t>(lba));
        abi::wr_be16(cdb + 7, static_cast<uint16_t>(count));
    }
    return make_cmd(cdb, large ? 16u : 10u, is_write ? ScsiDir::kOut : ScsiDir::kIn, buf, count * block_size);
}

// Runs a command, again after a check condition (a reset or a new medium) or when a reset has aborted it.
bool scsi_exec(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun, ScsiCmd& c) {
    for (int tries = 0; tries < 3; ++tries) {
        c.status = 0xFFu;
        c.moved = 0u;
        __builtin_memset(c.sense, 0, sizeof(c.sense));
        if (hba->exec_queue) {
            hba->exec_queue(hba, ring, target, lun, &c, 1u);
            if (c.status == kScsiStatusGood) return true;
            if (c.status != kScsiStatusCheckCondition && c.status != kScsiStatusTaskAborted) return false;
            continue;
        }
        if (hba->exec_cdb(hba, ring, target, lun, c.cdb, c.cdb_len, c.dir, c.buf, c.len, &c.status) &&
            c.status == kScsiStatusGood) {
            c.moved = c.len;
            return true;
        }
        if (c.status != kScsiStatusCheckCondition) return false;
        uint8_t sense_cdb[6] = {kScsiOpRequestSense, 0u, 0u, 0u, 18u, 0u};
        uint8_t st2 = 0xFFu;
        (void)hba->exec_cdb(hba, ring, target, lun, sense_cdb, 6u, ScsiDir::kIn, c.sense, 18u, &st2);
    }
    return false;
}

bool in_range(const ScsiDiskDev* d, uint64_t sector, uint32_t count) {
    if (sector + count > 0x100000000ull && !d->hba->cdb16) return false;
    return !d->sectors || (sector < d->sectors && count <= d->sectors - sector);
}

bool scsi_rw_2048(ScsiDiskDev* d, abi::IoRing& ring, uint64_t sector, char* buf, size_t len) {
    const uint32_t max_blk = d->hba->max_cmd_bytes >= 2048u ? (d->hba->max_cmd_bytes / 2048u) : 1u;
    uint64_t cur_sec = sector;
    size_t done = 0;
    while (done < len) {
        const size_t rem = len - done;
        // Fast path: 2048-byte aligned sector and >= 2048 bytes remaining
        if ((cur_sec & 3u) == 0u && rem >= 2048u) {
            uint32_t blks = static_cast<uint32_t>(rem / 2048u);
            if (blks > max_blk) blks = max_blk;
            if (blks > 0xFFFFu) blks = 0xFFFFu;
            const uint64_t lba = cur_sec >> 2;
            ScsiCmd c = make_rw(false, lba, blks, buf + done, 2048u);
            if (!scsi_exec(d->hba, ring, d->target, d->lun, c)) return false;
            const size_t bytes = static_cast<size_t>(blks) * 2048u;
            done += bytes;
            cur_sec += static_cast<uint64_t>(blks) * 4u;
            continue;
        }
        // Sub-block read via single-block 2048-byte cache
        const uint64_t lba = cur_sec >> 2;
        if (d->cache_lba != lba) {
            ScsiCmd c = make_rw(false, lba, 1u, d->cache, 2048u);
            if (!scsi_exec(d->hba, ring, d->target, d->lun, c)) return false;
            d->cache_lba = lba;
        }
        const uint32_t sub = static_cast<uint32_t>(cur_sec & 3u);
        const uint32_t take_secs = static_cast<uint32_t>((rem / 512u) < (4u - sub) ? (rem / 512u) : (4u - sub));
        const size_t bytes = static_cast<size_t>(take_secs) * 512u;
        __builtin_memcpy(buf + done, d->cache + static_cast<size_t>(sub) * 512u, bytes);
        done += bytes;
        cur_sec += take_secs;
    }
    return true;
}

bool scsi_rw(ScsiDiskDev* d, abi::IoRing& ring, bool is_write, uint64_t sector, char* buf, size_t len) {
    if (!d->hba || !buf || len < 512u || (len & 511u) != 0 || (len / 512u) > 0xFFFFu || !in_range(d, sector, static_cast<uint32_t>(len / 512u))) {
        return false;
    }
    if (is_write && d->read_only) return false;
    if (d->block_size == 2048u) {
        return !is_write && scsi_rw_2048(d, ring, sector, buf, len);
    }
    const uint32_t total = static_cast<uint32_t>(len);
    if (!d->hba->exec_queue) {
        ScsiCmd c = make_rw(is_write, sector, total / 512u, buf);
        return scsi_exec(d->hba, ring, d->target, d->lun, c);
    }
    for (uint32_t off = 0; off < total;) {
        size_t n = 0;
        for (; n < d->cmds.size() && off < total; ++n) {
            const uint32_t chunk = total - off < d->hba->max_cmd_bytes ? total - off : d->hba->max_cmd_bytes;
            d->cmds[n] = make_rw(is_write, sector + off / 512u, chunk / 512u, buf + off);
            off += chunk;
        }
        d->hba->exec_queue(d->hba, ring, d->target, d->lun, d->cmds.data(), n);
        for (size_t i = 0; i < n; ++i) {
            ScsiCmd& c = d->cmds[i];
            if (c.status == kScsiStatusGood && c.moved == c.len) continue;
            if (!scsi_exec(d->hba, ring, d->target, d->lun, c) || c.moved != c.len) return false;
        }
    }
    return true;
}

bool scsi_read_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, char* out_buf, size_t len) {
    return scsi_rw(reinterpret_cast<ScsiDiskDev*>(self), ring, false, sector, out_buf, len);
}

bool scsi_write_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, const char* in_buf, size_t len) {
    return scsi_rw(reinterpret_cast<ScsiDiskDev*>(self), ring, true, sector, const_cast<char*>(in_buf), len);
}

bool scsi_exec_sg_retry(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                        const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                        const SgSeg* segs, size_t seg_count) {
    for (int tries = 0; tries < 3; ++tries) {
        uint8_t status = 0xFFu;
        if (hba->exec_cdb_sg(hba, ring, target, lun, cdb, cdb_len, dir, segs, seg_count, &status) &&
            status == kScsiStatusGood) {
            return true;
        }
        if (status == kScsiStatusCheckCondition) {
            // Clear Unit Attention via REQUEST SENSE (18 bytes) and retry
            uint8_t sense_cdb[6] = {kScsiOpRequestSense, 0u, 0u, 0u, 18u, 0u};
            uint8_t sense_buf[18]{};
            uint8_t st2 = 0xFFu;
            (void)hba->exec_cdb(hba, ring, target, lun, sense_cdb, 6u, ScsiDir::kIn, sense_buf, 18u, &st2);
        } else {
            return false;
        }
    }
    return false;
}

bool scsi_io_direct_sg(BlkDev* self, abi::IoRing& ring, bool is_write, uint64_t sector,
                       const SgSeg* segs, size_t seg_count) {
    auto* d = reinterpret_cast<ScsiDiskDev*>(self);
    if (!d->hba || !d->hba->exec_cdb_sg || !segs || seg_count == 0u || seg_count > 128u ||
        sector > 0xFFFFFFFFULL) {
        return false;
    }

    const uint32_t max_bytes =
        (d->hba->max_dma_bytes >= 512u && d->hba->max_dma_bytes <= 0x01FFFE00u)
            ? d->hba->max_dma_bytes : 65536u;
    uint32_t total_bytes = 0u;
    for (size_t i = 0; i < seg_count; ++i) {
        if (segs[i].phys_addr == 0u || segs[i].byte_len == 0u || segs[i].byte_len > max_bytes - total_bytes) {
            return false;
        }
        total_bytes += segs[i].byte_len;
    }
    if (total_bytes < 512u || (total_bytes & 511u) != 0u) return false;
    const uint32_t cnt32 = total_bytes >> 9;
    if (cnt32 == 0u || cnt32 > 0xFFFFu) return false;
    const uint16_t cnt = static_cast<uint16_t>(cnt32);
    if (!in_range(d, sector, cnt)) return false;

    const ScsiCmd c = make_rw(is_write, sector, cnt, nullptr);
    return scsi_exec_sg_retry(d->hba, ring, d->target, d->lun, c.cdb, c.cdb_len, c.dir, segs, seg_count);
}

bool scsi_io_direct_batch(BlkDev* self, abi::IoRing& ring, const DirectReq* reqs, size_t count) {
    if (!reqs || count == 0u) return false;
    bool all_ok = true;
    for (size_t i = 0; i < count; ++i) {
        const SgSeg seg{reqs[i].phys_buf, reqs[i].byte_len};
        if (!scsi_io_direct_sg(self, ring, reqs[i].is_write, reqs[i].sector, &seg, 1u)) {
            all_ok = false;
        }
    }
    return all_ok;
}

// Waits for a unit that is getting ready, for a drive until its disks turn. False if it has no medium.
bool wait_ready(ScsiHba* hba, abi::IoRing& ring, uint8_t target) {
    constexpr uint32_t kReadyMs = 30000u, kStepMs = 100u;
    bool started = false;
    for (uint32_t ms = 0;; ms += kStepMs) {
        const uint8_t ready[6] = {kScsiOpTestUnitReady, 0u, 0u, 0u, 0u, 0u};
        ScsiCmd c = make_cmd(ready, 6u, ScsiDir::kNone, nullptr, 0u);
        if (scsi_exec(hba, ring, target, 0u, c)) return true;
        const Sense s = parse_sense(c.sense);
        if (s.asc == kAscNoMedium) return false;
        if (s.key != kSenseNotReady || s.asc != kAscNotReady || ms >= kReadyMs) return true; // READ CAPACITY decides
        if (s.ascq == 0x02u && !started) { // initializing command required
            const uint8_t start[6] = {kScsiOpStartStopUnit, 1u, 0u, 0u, 1u, 0u};
            c = make_cmd(start, 6u, ScsiDir::kNone, nullptr, 0u);
            (void)scsi_exec(hba, ring, target, 0u, c);
            started = true;
        } else if (s.ascq != 0x01u && !started) {
            return true;
        }
        usr::sleep_ms(ring, kStepMs);
        if (ms % 1000u == 0u) usr::still_working(ring);
    }
}

bool read_capacity(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint64_t* sectors, uint32_t* block) {
    uint8_t cap[32]{};
    const uint8_t cdb10[10] = {kScsiOpReadCapacity10};
    ScsiCmd c = make_cmd(cdb10, 10u, ScsiDir::kIn, cap, 8u);
    if (!scsi_exec(hba, ring, target, 0u, c) || c.moved < 8u) return false;
    const uint32_t last = abi::rd_be32(cap);
    *block = abi::rd_be32(cap + 4);
    *sectors = static_cast<uint64_t>(last) + 1u;
    if (last != 0xFFFFFFFFu || !hba->cdb16) return true;
    uint8_t cdb16[16] = {kScsiOpServiceIn16, kScsiSaReadCapacity16};
    cdb16[13] = sizeof(cap);
    c = make_cmd(cdb16, 16u, ScsiDir::kIn, cap, sizeof(cap));
    if (!scsi_exec(hba, ring, target, 0u, c) || c.moved < 12u) return false;
    *sectors = abi::rd_be64(cap) + 1u;
    *block = abi::rd_be32(cap + 8);
    return true;
}

bool scsi_sync(BlkDev* self, abi::IoRing& ring) {
    auto* d = reinterpret_cast<ScsiDiskDev*>(self);
    const uint8_t cdb[10] = {kScsiOpSyncCache10};
    ScsiCmd c = make_cmd(cdb, 10u, ScsiDir::kNone, nullptr, 0u);
    return scsi_exec(d->hba, ring, d->target, d->lun, c) || parse_sense(c.sense).key == kSenseIllegalRequest; // has no cache
}

void scsi_release(BlkDev* self, abi::IoRing& ring) {
    auto* d = reinterpret_cast<ScsiDiskDev*>(self);
    d->hba->release(d->hba, ring);
    usr::destroy(d);
}

} // namespace

BlkDev* attach_scsi_disk(ScsiHba* hba, abi::IoRing& ring) {
    if (!hba || (!hba->exec_cdb && !hba->exec_queue)) return nullptr;

    for (uint8_t t = 0; t < hba->max_targets; ++t) {
        if (t == hba->host_id) continue;

        const uint8_t inq_cdb[6] = {kScsiOpInquiry, 0u, 0u, 0u, 36u, 0u};
        uint8_t inq[36]{};
        ScsiCmd c = make_cmd(inq_cdb, 6u, ScsiDir::kIn, inq, sizeof(inq));
        if (!scsi_exec(hba, ring, t, 0u, c) || !c.moved) continue;
        // Peripheral Device Type: 0x00 = Direct-Access Disk, 0x05 = CD/DVD-ROM
        const uint8_t pdt = inq[0] & 0x1Fu;
        const uint8_t qual = (inq[0] >> 5) & 0x07u;
        if (qual != 0u || (pdt != 0x00u && pdt != 0x05u)) continue;
        const bool is_cdrom = (pdt == 0x05u);

        uint64_t native_blocks = 0;
        uint32_t block = 0;
        if (!wait_ready(hba, ring, t) || !read_capacity(hba, ring, t, &native_blocks, &block)) continue;
        if (block == 0u) block = is_cdrom ? 2048u : 512u;
        if (block != 512u && block != 2048u) {
            usr::KlogLine(ring).s(hba->name).s(": device with sectors of ").u(block).s(" bytes is not supported");
            continue;
        }

        auto* d = usr::make<ScsiDiskDev>();
        if (!d || (hba->exec_queue && !d->cmds.resize(hba->queue_depth))) {
            usr::destroy(d);
            return nullptr;
        }
        d->hba                 = hba;
        d->target              = t;
        d->block_size          = block;
        d->read_only           = is_cdrom;
        d->sectors             = native_blocks * (block / 512u);
        d->base.name           = hba->name;
        d->base.max_dma_bytes  = hba->max_dma_bytes;
        d->base.max_copy_bytes = block == 2048u
                                     ? (hba->max_cmd_bytes >= 2048u ? (hba->max_cmd_bytes & ~2047u) : 2048u)
                                     : hba->max_cmd_bytes * (hba->exec_queue ? hba->queue_depth : 1u);
        d->base.read_sector    = scsi_read_sector;
        d->base.write_sector   = is_cdrom ? nullptr : scsi_write_sector;
        d->base.dma32          = hba->dma32;
        d->base.sync           = is_cdrom ? nullptr : scsi_sync;
        if (hba->release) d->base.release = scsi_release;
        if (hba->exec_cdb_sg != nullptr && block == 512u && !is_cdrom) {
            d->base.io_direct_sg    = scsi_io_direct_sg;
            d->base.io_direct_batch = scsi_io_direct_batch;
        }
        return &d->base;
    }
    return nullptr;
}

BlkDev* attach_scsi_adapter(ScsiHba* hba, abi::IoRing& ring) {
    BlkDev* dev = attach_scsi_disk(hba, ring);
    if (!dev) hba->release(hba, ring);
    return dev;
}

} // namespace blk::scsi
