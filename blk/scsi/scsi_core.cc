// Generic SCSI disk command and inquiry/capacity core
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "scsi/scsi.h"
#include "scsi/mmc.h"
#include "scsi/ssc.h"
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
    uint32_t block_size = 512u; // native device block size (512, 2048, or 4096 bytes)
    bool     read_only = false;
    bool     is_optical = false;
    mmc::DiscInfo disc{};
    uint64_t sectors = 0;       // capacity in native block_size sectors
    bool     loaded = false;    // the values of the medium are those of the one that is in
    bool     changed = false;   // the disk that blk-srv has is not in the drive any more
    bool     reloaded = false;  // a look has taken up the next medium already
    bool     odd_medium = false;
    usr::Vec<ScsiCmd> cmds{};   // one per command of the queue
};

constexpr uint8_t kSenseNotReady = 0x02u, kSenseIllegalRequest = 0x05u;
constexpr uint8_t kAscNotReady   = 0x04u;
constexpr uint8_t kAscNoMedium   = 0x3Au;
constexpr uint8_t kAscNewMedium  = 0x28u;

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

bool exec_once(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun, ScsiCmd& c) {
    c.status = 0xFFu;
    c.moved = 0u;
    __builtin_memset(c.sense, 0, sizeof(c.sense));
    if (hba->exec_queue) {
        hba->exec_queue(hba, ring, target, lun, &c, 1u);
        return c.status == kScsiStatusGood;
    }
    hba->sense_valid = false;
    if (hba->exec_cdb(hba, ring, target, lun, c.cdb, c.cdb_len, c.dir, c.buf, c.len, &c.status) &&
        c.status == kScsiStatusGood) {
        c.moved = c.len;
        return true;
    }
    if (c.status != kScsiStatusCheckCondition) return false;
    if (hba->sense_valid) {
        __builtin_memcpy(c.sense, hba->sense, sizeof(c.sense));
        return false;
    }
    uint8_t sense_cdb[6] = {kScsiOpRequestSense, 0u, 0u, 0u, 18u, 0u};
    uint8_t st2 = 0xFFu;
    (void)hba->exec_cdb(hba, ring, target, lun, sense_cdb, 6u, ScsiDir::kIn, c.sense, 18u, &st2);
    return false;
}

bool medium_gone(const uint8_t* sense) {
    const Sense s = parse_sense(sense);
    return s.asc == kAscNoMedium || s.asc == kAscNewMedium;
}

// Runs a command, again after a check condition (a reset or a new medium) or when a reset has aborted it.
bool scsi_exec(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun, ScsiCmd& c, bool* changed = nullptr) {
    for (int tries = 0; tries < 3; ++tries) {
        if (exec_once(hba, ring, target, lun, c)) return true;
        if (changed && c.status == kScsiStatusCheckCondition && medium_gone(c.sense)) *changed = true;
        if (c.status != kScsiStatusCheckCondition && !(hba->exec_queue && c.status == kScsiStatusTaskAborted)) return false;
    }
    return false;
}

bool in_range(const ScsiDiskDev* d, uint64_t sector, uint32_t count) {
    if (sector + count > 0x100000000ull && !d->hba->cdb16) return false;
    return !d->sectors || (sector < d->sectors && count <= d->sectors - sector);
}

bool scsi_rw(ScsiDiskDev* d, abi::IoRing& ring, bool is_write, uint64_t sector, char* buf, size_t len) {
    const uint32_t bs = d->block_size;
    if (!d->hba || !buf || len < bs || (len & (bs - 1u)) != 0 || (len / bs) > 0xFFFFu || !in_range(d, sector, static_cast<uint32_t>(len / bs))) {
        return false;
    }
    if (is_write && d->read_only) return false;
    const uint32_t total = static_cast<uint32_t>(len);
    const uint32_t max_chunk = d->hba->max_cmd_bytes >= bs ? (d->hba->max_cmd_bytes & ~(bs - 1u)) : bs;
    if (!d->hba->exec_queue) {
        for (uint32_t off = 0; off < total;) {
            const uint32_t chunk = total - off < max_chunk ? total - off : max_chunk;
            ScsiCmd c = make_rw(is_write, sector + off / bs, chunk / bs, buf + off, bs);
            if (!scsi_exec(d->hba, ring, d->target, d->lun, c, &d->changed)) return false;
            off += chunk;
        }
        return true;
    }
    for (uint32_t off = 0; off < total;) {
        size_t n = 0;
        for (; n < d->cmds.size() && off < total; ++n) {
            const uint32_t chunk = total - off < max_chunk ? total - off : max_chunk;
            d->cmds[n] = make_rw(is_write, sector + off / bs, chunk / bs, buf + off, bs);
            off += chunk;
        }
        d->hba->exec_queue(d->hba, ring, d->target, d->lun, d->cmds.data(), n);
        for (size_t i = 0; i < n; ++i) {
            ScsiCmd& c = d->cmds[i];
            if (c.status == kScsiStatusGood && c.moved == c.len) continue;
            if (c.status == kScsiStatusCheckCondition && medium_gone(c.sense)) d->changed = true;
            if (!scsi_exec(d->hba, ring, d->target, d->lun, c, &d->changed) || c.moved != c.len) return false;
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
                        const SgSeg* segs, size_t seg_count, bool* changed) {
    for (int tries = 0; tries < 3; ++tries) {
        uint8_t status = 0xFFu;
        hba->sense_valid = false;
        if (hba->exec_cdb_sg(hba, ring, target, lun, cdb, cdb_len, dir, segs, seg_count, &status) &&
            status == kScsiStatusGood) {
            return true;
        }
        if (status == kScsiStatusCheckCondition) {
            // Clear Unit Attention via REQUEST SENSE (18 bytes) and retry
            uint8_t sense_cdb[6] = {kScsiOpRequestSense, 0u, 0u, 0u, 18u, 0u};
            uint8_t sense_buf[18]{};
            uint8_t st2 = 0xFFu;
            if (hba->sense_valid) __builtin_memcpy(sense_buf, hba->sense, sizeof(sense_buf));
            else (void)hba->exec_cdb(hba, ring, target, lun, sense_cdb, 6u, ScsiDir::kIn, sense_buf, 18u, &st2);
            if (medium_gone(sense_buf)) *changed = true;
        } else {
            return false;
        }
    }
    return false;
}

bool scsi_io_direct_sg(BlkDev* self, abi::IoRing& ring, bool is_write, uint64_t sector,
                       const SgSeg* segs, size_t seg_count) {
    auto* d = reinterpret_cast<ScsiDiskDev*>(self);
    const uint32_t bs = d->block_size;
    if (!d->hba || !d->hba->exec_cdb_sg || !segs || seg_count == 0u || seg_count > 128u ||
        (is_write && d->read_only) || sector > 0xFFFFFFFFULL) {
        return false;
    }

    const uint32_t max_bytes =
        (d->hba->max_dma_bytes >= bs && d->hba->max_dma_bytes <= 0x01FFFE00u)
            ? (d->hba->max_dma_bytes & ~(bs - 1u)) : 65536u;
    uint32_t total_bytes = 0u;
    for (size_t i = 0; i < seg_count; ++i) {
        if (segs[i].phys_addr == 0u || segs[i].byte_len == 0u || segs[i].byte_len > max_bytes - total_bytes) {
            return false;
        }
        total_bytes += segs[i].byte_len;
    }
    if (total_bytes < bs || (total_bytes & (bs - 1u)) != 0u) return false;
    const uint32_t cnt32 = total_bytes / bs;
    if (cnt32 == 0u || cnt32 > 0xFFFFu) return false;
    const uint16_t cnt = static_cast<uint16_t>(cnt32);
    if (!in_range(d, sector, cnt)) return false;

    const ScsiCmd c = make_rw(is_write, sector, cnt, nullptr, bs);
    return scsi_exec_sg_retry(d->hba, ring, d->target, d->lun, c.cdb, c.cdb_len, c.dir, segs, seg_count, &d->changed);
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

bool read_capacity(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint64_t* sectors, uint32_t* block, bool* lbpme = nullptr) {
    if (lbpme) *lbpme = false;
    uint8_t cap[32]{};
    if (hba->cdb16) {
        uint8_t cdb16[16] = {kScsiOpServiceIn16, kScsiSaReadCapacity16};
        cdb16[13] = sizeof(cap);
        ScsiCmd c16 = make_cmd(cdb16, 16u, ScsiDir::kIn, cap, sizeof(cap));
        if (scsi_exec(hba, ring, target, 0u, c16) && c16.moved >= 12u) {
            *sectors = abi::rd_be64(cap) + 1u;
            *block = abi::rd_be32(cap + 8);
            if (lbpme && c16.moved >= 15u) *lbpme = (cap[14] & 0x80u) != 0u; // LBPME (UNMAP supported)
            return true;
        }
    }
    const uint8_t cdb10[10] = {kScsiOpReadCapacity10};
    ScsiCmd c = make_cmd(cdb10, 10u, ScsiDir::kIn, cap, 8u);
    if (!scsi_exec(hba, ring, target, 0u, c) || c.moved < 8u) return false;
    const uint32_t last = abi::rd_be32(cap);
    *block = abi::rd_be32(cap + 4);
    *sectors = static_cast<uint64_t>(last) + 1u;
    return true;
}

bool scsi_discard(BlkDev* self, abi::IoRing& ring, uint64_t sector, uint64_t count) {
    auto* d = reinterpret_cast<ScsiDiskDev*>(self);
    if (d->read_only) return false;
    while (count > 0u) {
        const uint32_t chunk = (count > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : static_cast<uint32_t>(count);
        uint8_t param[24]{};
        abi::wr_be16(param + 0u, 22u); // UNMAP Data Length
        abi::wr_be16(param + 2u, 16u); // UNMAP Block Descriptor Data Length
        abi::wr_be64(param + 8u, sector);
        abi::wr_be32(param + 16u, chunk);
        const uint8_t cdb[10] = {kScsiOpUnmap, 0u, 0u, 0u, 0u, 0u, 0u, 0u, sizeof(param), 0u};
        ScsiCmd c = make_cmd(cdb, 10u, ScsiDir::kOut, param, sizeof(param));
        if (!scsi_exec(d->hba, ring, d->target, d->lun, c)) return false;
        sector += chunk;
        count -= chunk;
    }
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
    ScsiHba* hba = d->hba;
    usr::destroy(d);
    if (--hba->units == 0u && hba->release) hba->release(hba, ring);
}

bool cmd_starts_with(const char* s, size_t len, const char* pre) {
    size_t i = 0;
    while (pre[i] != '\0') {
        if (i >= len || s[i] != pre[i]) return false;
        ++i;
    }
    return true;
}

bool scsi_read_cdda(BlkDev* self, abi::IoRing& ring, uint32_t lba, void* out_buf, uint32_t sectors) {
    auto* d = reinterpret_cast<ScsiDiskDev*>(self);
    if (!d->is_optical || !out_buf || sectors == 0u) return false;
    auto exec_raw = [&](const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir, void* buf, uint32_t blen) -> bool {
        ScsiCmd c = make_cmd(cdb, cdb_len, dir, buf, blen);
        return scsi_exec(d->hba, ring, d->target, d->lun, c);
    };
    const uint32_t max_per_cmd = d->hba->max_cmd_bytes / mmc::kCddaFrameBytes;
    const uint32_t step_limit = (max_per_cmd > 0u && max_per_cmd < 16u) ? max_per_cmd : 16u;
    auto* dst = static_cast<uint8_t*>(out_buf);
    uint32_t done = 0;
    while (done < sectors) {
        const uint32_t chunk = (sectors - done < step_limit) ? (sectors - done) : step_limit;
        if (!mmc::read_cdda(exec_raw, lba + done, chunk, dst + static_cast<size_t>(done) * mmc::kCddaFrameBytes)) {
            return false;
        }
        done += chunk;
    }
    return true;
}

bool scsi_optical_cmd(BlkDev* self, abi::IoRing& ring, const char* cmd, size_t len,
                      char* out, size_t out_cap, size_t* out_len) {
    auto* d = reinterpret_cast<ScsiDiskDev*>(self);
    if (!d->is_optical || !cmd || len == 0) return false;
    if (out_len) *out_len = 0;

    auto exec_raw = [&](const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir, void* buf, uint32_t blen) -> bool {
        ScsiCmd c = make_cmd(cdb, cdb_len, dir, buf, blen);
        return scsi_exec(d->hba, ring, d->target, d->lun, c);
    };

    auto set_reply = [&](const char* msg) {
        if (!out || out_cap == 0) return;
        size_t n = 0;
        while (msg[n] != '\0' && n + 1u < out_cap) { out[n] = msg[n]; ++n; }
        out[n] = '\0';
        if (out_len) *out_len = n;
    };

    if (cmd_starts_with(cmd, len, "info")) {
        mmc::probe_disc(exec_raw, d->disc);
        if (d->disc.writable) {
            d->read_only = false;
            d->base.write_sector = scsi_write_sector;
            d->base.sync = scsi_sync;
            if (d->disc.free_blocks > d->sectors) {
                d->sectors = d->disc.free_blocks;
                d->base.sectors = d->sectors;
            }
        }
        if (out && out_cap > 32u) {
            size_t p = 0;
            auto app_s = [&](const char* s) {
                while (*s && p + 1u < out_cap) out[p++] = *s++;
            };
            auto app_u = [&](uint64_t v) {
                char tmp[24];
                const size_t n = usr::append_uint(tmp, 0, v);
                for (size_t i = 0; i < n && p + 1u < out_cap; ++i) out[p++] = tmp[i];
            };
            app_s("profile="); app_s(mmc::profile_name(d->disc.profile));
            app_s(" status="); app_s(mmc::status_name(d->disc.disc_status));
            app_s(" writable="); app_u(d->disc.writable ? 1u : 0u);
            app_s(" erasable="); app_u(d->disc.erasable ? 1u : 0u);
            app_s(" nwa="); app_u(d->disc.nwa);
            app_s(" free_blocks="); app_u(d->disc.free_blocks);
            app_s(" bs="); app_u(d->block_size);
            out[p] = '\0';
            if (out_len) *out_len = p;
        }
        return true;
    }
    if (cmd_starts_with(cmd, len, "toc")) {
        mmc::Toc toc{};
        if (!mmc::read_toc(exec_raw, toc)) {
            set_reply("toc_failed");
            return false;
        }
        if (out && out_cap > 32u) {
            size_t p = 0;
            auto app_s = [&](const char* s) {
                while (*s && p + 1u < out_cap) out[p++] = *s++;
            };
            auto app_u = [&](uint64_t v) {
                char tmp[24];
                const size_t n = usr::append_uint(tmp, 0, v);
                for (size_t i = 0; i < n && p + 1u < out_cap; ++i) out[p++] = tmp[i];
            };
            const bool accurate = mmc::read_accurate_stream(exec_raw);
            app_s("tracks="); app_u(toc.count);
            app_s(accurate ? " accurate=1" : " accurate=0");
            for (uint32_t i = 0; i < toc.count; ++i) {
                const auto& t = toc.tracks[i];
                if (p + 24u >= out_cap) break;
                app_s(" t"); app_u(t.number);
                app_s("="); app_u(t.start_lba);
                app_s(":"); app_u(t.length);
                app_s(t.is_audio ? ":audio" : ":data");
            }
            out[p] = '\0';
            if (out_len) *out_len = p;
        }
        return true;
    }
    if (cmd_starts_with(cmd, len, "prepare")) {
        mmc::probe_disc(exec_raw, d->disc);
        const bool sao = (len >= 11u && cmd_starts_with(cmd + 8u, len - 8u, "sao"));
        if (!mmc::prepare_write(exec_raw, d->disc, sao)) {
            set_reply("prepare_failed");
            return false;
        }
        d->read_only = false;
        d->base.write_sector = scsi_write_sector;
        d->base.sync = scsi_sync;
        if (d->disc.free_blocks > d->sectors) {
            d->sectors = d->disc.free_blocks;
            d->base.sectors = d->sectors;
        }
        set_reply(sao ? "prepared=sao" : "prepared=tao");
        return true;
    }
    if (cmd_starts_with(cmd, len, "finalize")) {
        if (!mmc::finalize_disc(exec_raw, d->disc)) {
            set_reply("finalize_failed");
            return false;
        }
        mmc::probe_disc(exec_raw, d->disc);
        set_reply("finalized=ok");
        return true;
    }
    if (cmd_starts_with(cmd, len, "blank")) {
        const bool full = (len >= 10u && cmd_starts_with(cmd + 6u, len - 6u, "full"));
        if (!mmc::blank_disc(exec_raw, full)) {
            set_reply("blank_failed");
            return false;
        }
        mmc::probe_disc(exec_raw, d->disc);
        if (d->disc.free_blocks > 0u) {
            d->sectors = d->disc.free_blocks;
            d->base.sectors = d->sectors;
        }
        set_reply(full ? "blanked=full" : "blanked=fast");
        return true;
    }
    if (cmd_starts_with(cmd, len, "eject")) {
        const bool ok = mmc::set_tray(exec_raw, true);
        if (ok && d->loaded) d->changed = true, d->loaded = false;
        set_reply(ok ? "tray=ejected" : "eject_failed");
        return ok;
    }
    if (cmd_starts_with(cmd, len, "load")) {
        const bool ok = mmc::set_tray(exec_raw, false);
        set_reply(ok ? "tray=loaded" : "load_failed");
        return ok;
    }
    return false;
}

// Takes up the medium that is in: its size, and whether it can be written.
bool load_medium(ScsiDiskDev* d, abi::IoRing& ring) {
    ScsiHba* hba = d->hba;
    uint64_t native_blocks = 0;
    uint32_t block = 0;
    mmc::DiscInfo disc{};
    bool lbpme = false;
    const bool got_cap = read_capacity(hba, ring, d->target, &native_blocks, &block, &lbpme);
    if (d->is_optical) {
        auto exec_raw = [&](const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir, void* buf, uint32_t blen) -> bool {
            ScsiCmd mc = make_cmd(cdb, cdb_len, dir, buf, blen);
            return scsi_exec(hba, ring, d->target, d->lun, mc);
        };
        mmc::probe_disc(exec_raw, disc);
        if (!got_cap || native_blocks == 0u) {
            native_blocks = disc.free_blocks;
            block = 2048u;
        }
    } else if (!got_cap) {
        return false;
    }
    if (block == 0u) block = d->is_optical ? 2048u : 512u;
    if (block != 512u && block != 2048u && block != 4096u) {
        if (!d->odd_medium) usr::KlogLine(ring).s(hba->name).s(": device with sectors of ").u(block).s(" bytes is not supported");
        d->odd_medium = true;
        return false;
    }
    const bool ro = d->is_optical && !disc.writable;
    d->block_size          = block;
    d->read_only           = ro;
    d->disc                = disc;
    d->sectors             = native_blocks;
    d->base.sector_size    = block;
    d->base.sectors        = native_blocks;
    const uint32_t cmd_max = hba->max_cmd_bytes >= block ? (hba->max_cmd_bytes & ~(block - 1u)) : block;
    d->base.max_copy_bytes = cmd_max * (hba->exec_queue ? hba->queue_depth : 1u);
    d->base.write_sector   = ro ? nullptr : scsi_write_sector;
    d->base.sync           = ro ? nullptr : scsi_sync;
    d->base.discard        = !d->is_optical && lbpme ? scsi_discard : nullptr;
    d->loaded = true;
    return true;
}

bool scsi_media_changed(BlkDev* self) { return reinterpret_cast<ScsiDiskDev*>(self)->changed; }

// The drive is not asked here: a look or a command that found the medium gone has left the answer.
bool scsi_media_ready(BlkDev* self, abi::IoRing&, bool online) {
    auto* d = reinterpret_cast<ScsiDiskDev*>(self);
    if (!online) {
        d->reloaded = false;
        return d->loaded && !d->changed;
    }
    if (!d->changed && d->loaded) return true;
    d->loaded = d->reloaded;
    d->changed = false;
    return false;
}

// Asks the drive once: a medium that is gone or new retires the disk, one that is in is taken up.
void scsi_media_look(BlkDev* self, abi::IoRing& ring) {
    auto* d = reinterpret_cast<ScsiDiskDev*>(self);
    const uint8_t ready[6] = {kScsiOpTestUnitReady, 0u, 0u, 0u, 0u, 0u};
    ScsiCmd c = make_cmd(ready, 6u, ScsiDir::kNone, nullptr, 0u);
    bool good = false, gone = false;
    // A drive tells of a change in steps: no medium, then a new one, then ready.
    for (int tries = 0; tries < 3 && !good; ++tries) {
        good = exec_once(d->hba, ring, d->target, d->lun, c);
        if (good || !medium_gone(c.sense)) break;
        gone = true;
    }
    if (gone && d->loaded) d->changed = true;
    if (!good) {
        if (gone) d->loaded = false;
        if (parse_sense(c.sense).asc == kAscNoMedium) d->odd_medium = false;
        return;
    }
    if (d->changed || !d->loaded) {
        d->loaded = false;
        d->reloaded = load_medium(d, ring);
    }
}

ScsiDiskDev* make_unit(ScsiHba* hba, uint8_t target, bool is_optical) {
    auto* d = usr::make<ScsiDiskDev>();
    if (!d || (hba->exec_queue && !d->cmds.resize(hba->queue_depth))) {
        usr::destroy(d);
        return nullptr;
    }
    d->hba                = hba;
    d->target             = target;
    d->is_optical         = is_optical;
    d->block_size         = is_optical ? 2048u : 512u;
    d->read_only          = is_optical;
    d->base.name          = hba->name;
    d->base.sector_size   = d->block_size;
    d->base.max_dma_bytes = hba->max_dma_bytes;
    d->base.read_sector   = scsi_read_sector;
    d->base.dma32         = hba->dma32;
    if (is_optical) {
        d->base.optical_cmd   = scsi_optical_cmd;
        d->base.read_cdda     = scsi_read_cdda;
        d->base.media_changed = scsi_media_changed;
        d->base.media_ready   = scsi_media_ready;
        d->base.media_look    = scsi_media_look;
    }
    if (hba->release) {
        d->base.release     = scsi_release;
        d->base.own_release = true;
    }
    if (hba->exec_cdb_sg != nullptr) {
        d->base.io_direct_sg    = scsi_io_direct_sg;
        d->base.io_direct_batch = scsi_io_direct_batch;
    }
    return d;
}

struct ScsiTapeDev {
    BlkDev    base;
    ScsiHba*  hba = nullptr;
    uint8_t   target = 0;
    ssc::Tape tape{};
    TapeOps   ops{};
    DmaMem    bounce{}; // records go through it where the adapter moves more with addresses than by copy
};

// One try per command: a tape command that is sent again would move the tape twice.
struct TapeExec {
    ScsiTapeDev*  d;
    abi::IoRing&  ring;
    ssc::Reply operator()(const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir, void* buf, uint32_t len) {
        ScsiCmd c = make_cmd(cdb, cdb_len, dir, buf, len);
        ScsiHba* hba = d->hba;
        if (!len || !d->bounce.bytes || buf != reinterpret_cast<void*>(d->bounce.va)) {
            (void)exec_once(hba, ring, d->target, 0u, c);
            return ssc::reply_of(c);
        }
        const SgSeg seg{d->bounce.pa, len};
        hba->sense_valid = false;
        (void)hba->exec_cdb_sg(hba, ring, d->target, 0u, cdb, cdb_len, dir, &seg, 1u, &c.status);
        if (c.status != kScsiStatusCheckCondition) return ssc::reply_of(c);
        if (hba->sense_valid) {
            __builtin_memcpy(c.sense, hba->sense, sizeof(c.sense));
        } else {
            const uint8_t sense_cdb[6] = {kScsiOpRequestSense, 0u, 0u, 0u, 18u, 0u};
            uint8_t st2 = 0xFFu;
            (void)hba->exec_cdb(hba, ring, d->target, 0u, sense_cdb, 6u, ScsiDir::kIn, c.sense, 18u, &st2);
        }
        return ssc::reply_of(c);
    }
};

ScsiTapeDev* tape_of(BlkDev* self) { return reinterpret_cast<ScsiTapeDev*>(self); }

int32_t tape_open(BlkDev* self, abi::IoRing& ring) {
    TapeExec exec{tape_of(self), ring};
    return ssc::open(exec, tape_of(self)->tape);
}

int32_t tape_read(BlkDev* self, abi::IoRing& ring, char* buf, uint32_t len) {
    ScsiTapeDev* d = tape_of(self);
    TapeExec exec{d, ring};
    if (len > d->ops.max_record) return abi::kErrInval;
    if (!d->bounce.bytes) return ssc::read(exec, d->tape, buf, len);
    const int32_t r = ssc::read(exec, d->tape, reinterpret_cast<char*>(d->bounce.va), len);
    if (r > 0) __builtin_memcpy(buf, reinterpret_cast<const char*>(d->bounce.va), static_cast<size_t>(r));
    return r;
}

int32_t tape_write(BlkDev* self, abi::IoRing& ring, const char* buf, uint32_t len) {
    ScsiTapeDev* d = tape_of(self);
    TapeExec exec{d, ring};
    if (len > d->ops.max_record) return abi::kErrInval;
    if (!d->bounce.bytes) return ssc::write(exec, d->tape, buf, len);
    __builtin_memcpy(reinterpret_cast<char*>(d->bounce.va), buf, len);
    return ssc::write(exec, d->tape, reinterpret_cast<const char*>(d->bounce.va), len);
}

uint32_t tape_block(BlkDev* self) { return tape_of(self)->tape.block; }

int32_t tape_close(BlkDev* self, abi::IoRing& ring, bool rewind) {
    TapeExec exec{tape_of(self), ring};
    return ssc::close(exec, tape_of(self)->tape, rewind);
}

int32_t tape_command(BlkDev* self, abi::IoRing& ring, const char* cmd, size_t len, char* out, size_t out_cap) {
    ScsiTapeDev* d = tape_of(self);
    TapeExec exec{d, ring};
    ssc::Tape& t = d->tape;
    if (out && out_cap) out[0] = '\0';
    size_t word = 0;
    while (word < len && cmd[word] != ' ') ++word;
    auto is = [&](const char* name) { return usr::cstr_len(name) == word && __builtin_memcmp(cmd, name, word) == 0; };
    uint32_t count = 1u;
    size_t i = word;
    while (i < len && cmd[i] == ' ') ++i;
    if (i < len) {
        count = 0u;
        for (; i < len && cmd[i] >= '0' && cmd[i] <= '9' && count < 0x800000u; ++i) count = count * 10u + static_cast<uint32_t>(cmd[i] - '0');
        if (i != len || count >= 0x800000u) return abi::kErrInval;
    }
    const auto n = static_cast<int32_t>(count);
    if (is("rewind")) return ssc::move(exec, t, ssc::Move::kRewind);
    if (is("offline")) return ssc::move(exec, t, ssc::Move::kUnload);
    if (is("load")) return ssc::move(exec, t, ssc::Move::kLoad);
    if (is("retension")) return ssc::move(exec, t, ssc::Move::kRetension);
    if (is("erase")) return ssc::move(exec, t, ssc::Move::kErase);
    if (is("fsf")) return ssc::space(exec, t, ssc::kSpaceFilemarks, n);
    if (is("bsf")) return ssc::space(exec, t, ssc::kSpaceFilemarks, -n);
    if (is("fsr")) return ssc::space(exec, t, ssc::kSpaceBlocks, n);
    if (is("bsr")) return ssc::space(exec, t, ssc::kSpaceBlocks, -n);
    if (is("eod")) return ssc::space(exec, t, ssc::kSpaceEndOfData, 0);
    if (is("weof")) return ssc::write_filemarks(exec, t, count);
    if (!is("status")) return abi::kErrInval;
    const int32_t st = ssc::ready(exec);
    size_t p = 0;
    auto app_s = [&](const char* s) {
        while (out && *s && p + 1u < out_cap) out[p++] = *s++;
    };
    auto app_u = [&](uint64_t v) {
        char tmp[24];
        const size_t digits = usr::append_uint(tmp, 0, v);
        for (size_t k = 0; out && k < digits && p + 1u < out_cap; ++k) out[p++] = tmp[k];
    };
    app_s(st == abi::kErrOk ? "ready" : st == abi::kErrBusy ? "busy" : st == abi::kErrNoMedium ? "empty" : "error");
    if (st == abi::kErrOk) {
        const ssc::Position pos = ssc::position(exec);
        if (pos.known) {
            app_s(" block="); app_u(pos.block);
            if (pos.at_start) app_s(" bot");
            if (pos.at_end) app_s(" eot");
        }
        if (t.end_of_data) app_s(" eod");
        if (t.protect) app_s(" protected");
        app_s(" record=");
        if (t.block) app_u(t.block);
        else app_s("variable");
    }
    if (out && out_cap) out[p] = '\0';
    return abi::kErrOk;
}

void tape_release(BlkDev* self, abi::IoRing& ring) {
    ScsiTapeDev* d = tape_of(self);
    ScsiHba* hba = d->hba;
    d->bounce.free(ring);
    usr::destroy(d);
    if (--hba->units == 0u && hba->release) hba->release(hba, ring);
}

BlkDev* make_tape(ScsiHba* hba, abi::IoRing& ring, uint8_t target) {
    constexpr uint32_t kBounceBytes = 65536u;
    auto* d = usr::make<ScsiTapeDev>();
    if (!d) return nullptr;
    d->hba = hba;
    d->target = target;
    uint32_t most = hba->max_cmd_bytes;
    if (hba->exec_cdb_sg && hba->max_dma_bytes > most && d->bounce.alloc(ring, kBounceBytes, hba->dma32 ? kDma32 : 0u))
        most = hba->max_dma_bytes < kBounceBytes ? hba->max_dma_bytes : kBounceBytes;
    d->ops = TapeOps{tape_open, tape_read, tape_write, tape_close, tape_command, tape_block, most};
    d->base.name = hba->name;
    d->base.tape = &d->ops;
    if (hba->release) {
        d->base.release     = tape_release;
        d->base.own_release = true;
    }
    return &d->base;
}

} // namespace

BlkDev* attach_scsi_disk(ScsiHba* hba, abi::IoRing& ring) {
    if (!hba || (!hba->exec_cdb && !hba->exec_queue)) return nullptr;

    BlkDev* first = nullptr;
    BlkDev* last = nullptr;
    for (uint8_t t = 0; t < hba->max_targets; ++t) {
        if (t == hba->host_id) continue;

        const uint8_t inq_cdb[6] = {kScsiOpInquiry, 0u, 0u, 0u, 36u, 0u};
        uint8_t inq[36]{};
        ScsiCmd c = make_cmd(inq_cdb, 6u, ScsiDir::kIn, inq, sizeof(inq));
        if (!scsi_exec(hba, ring, t, 0u, c) || !c.moved) continue;
        // Peripheral Device Type: 0x00 = Direct-Access Disk, 0x01 = tape, 0x05 = CD/DVD-ROM
        const uint8_t pdt = inq[0] & 0x1Fu;
        const uint8_t qual = (inq[0] >> 5) & 0x07u;
        if (qual != 0u || (pdt != 0x00u && pdt != 0x01u && pdt != 0x05u)) continue;
        const bool is_cdrom = (pdt == 0x05u);
        if (pdt == 0x01u) {
            BlkDev* tape = make_tape(hba, ring, t);
            if (!tape) break;
            tape->unit = hba->units++;
            if (last) last->next_unit = tape;
            else first = tape;
            last = tape;
            continue;
        }

        ScsiDiskDev* d = make_unit(hba, t, is_cdrom);
        if (!d) break;
        // An optical drive is a unit without a disc, too.
        if (!(wait_ready(hba, ring, t) && load_medium(d, ring)) && !is_cdrom) {
            usr::destroy(d);
            continue;
        }
        d->base.unit = hba->units++;
        if (last) last->next_unit = &d->base;
        else first = &d->base;
        last = &d->base;
    }
    return first;
}

BlkDev* attach_scsi_adapter(ScsiHba* hba, abi::IoRing& ring) {
    BlkDev* dev = attach_scsi_disk(hba, ring);
    if (!dev) hba->release(hba, ring);
    return dev;
}

} // namespace blk::scsi
