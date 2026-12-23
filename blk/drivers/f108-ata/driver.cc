// Apple F108 (Performa 5200/6200) and Baboon (PowerBook M2) MMIO IDE/ATA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/blk_drv.h"
#include "scsi/scsi.h"
#include "usr/usr.h"

// Native Apple F108 / Baboon MMIO ATA/ATAPI PIO Block Driver:
// - Taskfile registers at 4-byte stride: +0x00..+0x1C
// - AltStatus / Device Control at +0x38 (or +0x20 if compact window)
// - Optional Baboon second channel (PowerBook expansion bay) at +0x80 (altstatus +0xB8)
// - 16-bit PIO data port with PowerPC big-endian byte-order handling matching Linux pata_of_platform

namespace blk {

namespace {

// Stride-4 ATA taskfile register byte offsets
constexpr uint32_t kAtaData     = 0x00u; // 16-bit data port
constexpr uint32_t kAtaFeatures = 0x04u; // wo: Features / ro: Error
constexpr uint32_t kAtaSecCnt   = 0x08u; // rw: Sector Count
constexpr uint32_t kAtaLbaLo    = 0x0Cu; // rw: LBA[7:0]
constexpr uint32_t kAtaLbaMid   = 0x10u; // rw: LBA[15:8]
constexpr uint32_t kAtaLbaHi    = 0x14u; // rw: LBA[23:16]
constexpr uint32_t kAtaDrive    = 0x18u; // rw: Drive/Head
constexpr uint32_t kAtaStatus   = 0x1Cu; // ro: Status / wo: Command
constexpr uint32_t kAtaCmd      = 0x1Cu;

// ATA Status register bits
constexpr uint8_t kStErr = 0x01u;
constexpr uint8_t kStDrq = 0x08u;
constexpr uint8_t kStDf  = 0x20u;
constexpr uint8_t kStBsy = 0x80u;

struct F108AtaDev {
    BlkDev            base{};
    volatile uint8_t* tf = nullptr;   // Taskfile base (+0x00..+0x1C)
    volatile uint8_t* ctrl = nullptr; // AltStatus / DevCtrl (+0x38 or +0x20)
    uint8_t           drive = 0u;     // 0 = master, 1 = slave
    bool              lba48 = false;
    bool              flush_cache = false;
    uint64_t          sectors = 0u;
};

inline void io_barrier() {
#if defined(__powerpc__) || defined(__PPC__)
    asm volatile("eieio" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

inline uint8_t tf_rd(volatile uint8_t* tf, uint32_t off) {
    const uint8_t v = tf[off];
    io_barrier();
    return v;
}

inline void tf_wr(volatile uint8_t* tf, uint32_t off, uint8_t v) {
    io_barrier();
    tf[off] = v;
    io_barrier();
}

inline uint8_t ctrl_rd(volatile uint8_t* ctrl) {
    const uint8_t v = *ctrl;
    io_barrier();
    return v;
}

inline void ctrl_wr(volatile uint8_t* ctrl, uint8_t v) {
    io_barrier();
    *ctrl = v;
    io_barrier();
}

// 400 ns delay via four alternate status reads
inline void ata_delay400(volatile uint8_t* ctrl) {
    (void)ctrl_rd(ctrl);
    (void)ctrl_rd(ctrl);
    (void)ctrl_rd(ctrl);
    (void)ctrl_rd(ctrl);
}

// 16-bit PIO data port transfers.
// On Apple F108/Baboon (PowerPC big-endian), the hardware wires ATA DD[7:0] (even byte) to
// CPU MSB D[0:7] and ATA DD[15:8] (odd byte) to CPU LSB D[8:15], identical to Linux _insw/_outsw.
// Copying the raw 16-bit halfword in host byte order puts sector bytes [B0, B1] directly in
// memory order; IDENTIFY DEVICE words are then decoded as little-endian via abi::rd_le16().
inline void ata_read_words(volatile uint8_t* tf, uint8_t* dst, size_t words) {
    auto* data16 = reinterpret_cast<volatile uint16_t*>(tf + kAtaData);
    io_barrier();
    for (size_t i = 0; i < words; ++i) {
        const uint16_t w = *data16;
        io_barrier();
        __builtin_memcpy(dst + i * 2u, &w, sizeof(w));
    }
}

inline void ata_write_words(volatile uint8_t* tf, const uint8_t* src, size_t words) {
    auto* data16 = reinterpret_cast<volatile uint16_t*>(tf + kAtaData);
    io_barrier();
    for (size_t i = 0; i < words; ++i) {
        uint16_t w = 0u;
        __builtin_memcpy(&w, src + i * 2u, sizeof(w));
        *data16 = w;
        io_barrier();
    }
}

bool ata_wait_not_busy(abi::IoRing& ring, volatile uint8_t* tf, uint32_t ms, uint8_t* out_st = nullptr) {
    for (uint32_t i = 0; i < 1024u; ++i) {
        const uint8_t st = tf_rd(tf, kAtaStatus);
        if ((st & kStBsy) == 0u) {
            if (out_st) *out_st = st;
            return true;
        }
        cpu_relax();
    }
    uint8_t st = 0u;
    const bool ok = wait_done(ring, nullptr, ms, [&] {
        st = tf_rd(tf, kAtaStatus);
        return (st & kStBsy) == 0u;
    });
    if (out_st) *out_st = st;
    return ok;
}

bool ata_wait_drq(abi::IoRing& ring, volatile uint8_t* tf, uint32_t ms, bool* timed_out = nullptr) {
    for (uint32_t i = 0; i < 1024u; ++i) {
        const uint8_t st = tf_rd(tf, kAtaStatus);
        if ((st & kStBsy) == 0u && (st & (kStErr | kStDf | kStDrq)) != 0u) {
            if (timed_out) *timed_out = false;
            return (st & (kStErr | kStDf)) == 0u;
        }
        cpu_relax();
    }
    uint8_t st = 0u;
    const bool ok = wait_done(ring, nullptr, ms, [&] {
        st = tf_rd(tf, kAtaStatus);
        return (st & kStBsy) == 0u && (st & (kStErr | kStDf | kStDrq)) != 0u;
    });
    if (timed_out) *timed_out = !ok;
    return ok && (st & (kStErr | kStDf)) == 0u;
}

void f108_reset(F108AtaDev* d, abi::IoRing& ring) {
    usr::KlogLine(ring).s("f108-ata: no answer from disk, resetting channel");
    ctrl_wr(d->ctrl, 0x06u); // SRST | nIEN
    for (int i = 0; i < 16; ++i) ata_delay400(d->ctrl);
    ctrl_wr(d->ctrl, 0x02u); // Clear SRST, keep nIEN
    usr::sleep_ms(ring, 3u);
    if (!ata_wait_not_busy(ring, d->tf, 10000u)) {
        usr::KlogLine(ring).s("f108-ata: channel did not come back after reset");
    }
}

void ata_setup_lba(volatile uint8_t* tf, volatile uint8_t* ctrl, uint8_t drive,
                   uint64_t lba, uint32_t sec_cnt, bool use_lba48) {
    if (use_lba48) {
        tf_wr(tf, kAtaDrive, static_cast<uint8_t>(0x40u | ((drive & 1u) << 4)));
        ata_delay400(ctrl);
        tf_wr(tf, kAtaSecCnt, static_cast<uint8_t>((sec_cnt >> 8) & 0xFFu));
        tf_wr(tf, kAtaLbaLo,  static_cast<uint8_t>((lba >> 24) & 0xFFu));
        tf_wr(tf, kAtaLbaMid, static_cast<uint8_t>((lba >> 32) & 0xFFu));
        tf_wr(tf, kAtaLbaHi,  static_cast<uint8_t>((lba >> 40) & 0xFFu));
        tf_wr(tf, kAtaSecCnt, static_cast<uint8_t>(sec_cnt & 0xFFu));
        tf_wr(tf, kAtaLbaLo,  static_cast<uint8_t>(lba & 0xFFu));
        tf_wr(tf, kAtaLbaMid, static_cast<uint8_t>((lba >> 8) & 0xFFu));
        tf_wr(tf, kAtaLbaHi,  static_cast<uint8_t>((lba >> 16) & 0xFFu));
    } else {
        tf_wr(tf, kAtaDrive, static_cast<uint8_t>(0xE0u | ((drive & 1u) << 4) | ((lba >> 24) & 0x0Fu)));
        ata_delay400(ctrl);
        tf_wr(tf, kAtaSecCnt, static_cast<uint8_t>(sec_cnt & 0xFFu));
        tf_wr(tf, kAtaLbaLo,  static_cast<uint8_t>(lba & 0xFFu));
        tf_wr(tf, kAtaLbaMid, static_cast<uint8_t>((lba >> 8) & 0xFFu));
        tf_wr(tf, kAtaLbaHi,  static_cast<uint8_t>((lba >> 16) & 0xFFu));
    }
}

bool f108_io_pio(F108AtaDev* d, abi::IoRing& ring, uint64_t sector, uint32_t sec_cnt,
                 bool is_write, uint8_t* buf) {
    const bool use_48 = d->lba48 && (sector + sec_cnt >= 0x10000000ULL || sec_cnt > 255u);
    auto idle = [&](uint8_t* st) {
        if (ata_wait_not_busy(ring, d->tf, kIoTimeoutMs, st)) return true;
        f108_reset(d, ring);
        return false;
    };

    if (!idle(nullptr)) return false;
    ata_setup_lba(d->tf, d->ctrl, d->drive, sector, sec_cnt, use_48);

    const uint8_t cmd = is_write ? (use_48 ? 0x34u : 0x30u) : (use_48 ? 0x24u : 0x20u);
    tf_wr(d->tf, kAtaCmd, cmd);
    ata_delay400(d->ctrl);

    for (uint32_t s = 0; s < sec_cnt; ++s) {
        bool late = false;
        if (!ata_wait_drq(ring, d->tf, kIoTimeoutMs, &late)) {
            if (late) f108_reset(d, ring);
            return false;
        }
        if (is_write) {
            ata_write_words(d->tf, buf + static_cast<size_t>(s) * 512u, 256u);
        } else {
            ata_read_words(d->tf, buf + static_cast<size_t>(s) * 512u, 256u);
        }
        ata_delay400(d->ctrl);
    }

    uint8_t st = 0u;
    if (!idle(&st) || (st & (kStErr | kStDf)) != 0u) return false;
    if (is_write && d->flush_cache) {
        tf_wr(d->tf, kAtaCmd, use_48 ? 0xEAu : 0xE7u); // FLUSH CACHE / FLUSH CACHE EXT
        ata_delay400(d->ctrl);
        if (!idle(&st) || (st & (kStErr | kStDf)) != 0u) return false;
    }
    return true;
}

bool f108_rw(BlkDev* self, abi::IoRing& ring, bool is_write, uint64_t sector, uint8_t* buf, size_t len) {
    auto* d = reinterpret_cast<F108AtaDev*>(self);
    if (!buf || len < 512u || (len & 511u) != 0u) return false;
    const uint32_t total_secs = static_cast<uint32_t>(len >> 9);
    if (d->sectors > 0u && (sector >= d->sectors || total_secs > d->sectors - sector)) return false;

    uint32_t done = 0u;
    while (done < total_secs) {
        const uint32_t chunk = (total_secs - done > 8u) ? 8u : (total_secs - done);
        if (!f108_io_pio(d, ring, sector + done, chunk, is_write, buf + static_cast<size_t>(done) * 512u)) {
            return false;
        }
        done += chunk;
    }
    return true;
}

bool f108_read_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, char* out_buf, size_t len) {
    return f108_rw(self, ring, false, sector, reinterpret_cast<uint8_t*>(out_buf), len);
}

bool f108_write_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, const char* in_buf, size_t len) {
    return f108_rw(self, ring, true, sector, reinterpret_cast<uint8_t*>(const_cast<char*>(in_buf)), len);
}

bool f108_sync(BlkDev* self, abi::IoRing& ring) {
    auto* d = reinterpret_cast<F108AtaDev*>(self);
    if (!d->flush_cache) return true;
    tf_wr(d->tf, kAtaDrive, static_cast<uint8_t>(0xE0u | ((d->drive & 1u) << 4)));
    ata_delay400(d->ctrl);
    tf_wr(d->tf, kAtaCmd, d->lba48 ? 0xEAu : 0xE7u);
    ata_delay400(d->ctrl);
    uint8_t st = 0u;
    if (ata_wait_not_busy(ring, d->tf, kIoTimeoutMs, &st)) return (st & (kStErr | kStDf)) == 0u;
    f108_reset(d, ring);
    return false;
}

void f108_release(BlkDev* self, abi::IoRing& /*ring*/) {
    usr::destroy(reinterpret_cast<F108AtaDev*>(self));
}

// ATAPI packet transport on F108/Baboon exposed as a scsi::ScsiHba for IDE CD-ROMs
struct F108AtapiHba {
    scsi::ScsiHba     base{};
    volatile uint8_t* tf = nullptr;
    volatile uint8_t* ctrl = nullptr;
    uint8_t           drive = 0u;
    uint8_t           pkt_words = 6u;
};

bool f108_atapi_exec_cdb(scsi::ScsiHba* self, abi::IoRing& ring, uint8_t target, uint8_t lun,
                         const uint8_t* cdb, uint8_t cdb_len, scsi::ScsiDir dir,
                         void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* a = reinterpret_cast<F108AtapiHba*>(self);
    if (out_status) *out_status = 0xFFu;
    if (target != 0u || lun != 0u || !cdb || cdb_len == 0u || cdb_len > 16u) return false;

    tf_wr(a->tf, kAtaDrive, static_cast<uint8_t>(0xA0u | ((a->drive & 1u) << 4)));
    ata_delay400(a->ctrl);
    if (!ata_wait_not_busy(ring, a->tf, 2000u)) return false;

    const uint32_t lim = (buf_len > 0u && buf_len < 0xFFFEu) ? ((buf_len + 1u) & ~1u) : 0xFFFEu;
    tf_wr(a->tf, kAtaFeatures, 0u);
    tf_wr(a->tf, kAtaSecCnt,   0u);
    tf_wr(a->tf, kAtaLbaLo,    0u);
    tf_wr(a->tf, kAtaLbaMid,   static_cast<uint8_t>(lim & 0xFFu));
    tf_wr(a->tf, kAtaLbaHi,    static_cast<uint8_t>(lim >> 8));
    tf_wr(a->tf, kAtaCmd,      0xA0u); // ATA PACKET
    ata_delay400(a->ctrl);

    if (!ata_wait_drq(ring, a->tf, 2000u)) {
        const uint8_t st = tf_rd(a->tf, kAtaStatus);
        if (out_status && (st & (kStErr | kStDf)) != 0u) *out_status = scsi::kScsiStatusCheckCondition;
        return false;
    }

    uint8_t pkt[16]{};
    __builtin_memcpy(pkt, cdb, cdb_len);
    ata_write_words(a->tf, pkt, a->pkt_words);

    auto* bytes = static_cast<uint8_t*>(buf);
    uint32_t off = 0u;
    for (;;) {
        uint8_t st = 0u;
        if (!ata_wait_not_busy(ring, a->tf, 5000u, &st)) return false;
        if ((st & (kStErr | kStDf)) != 0u) {
            if (out_status) *out_status = scsi::kScsiStatusCheckCondition;
            return false;
        }
        if ((st & kStDrq) == 0u) break;

        const uint32_t xfer = static_cast<uint32_t>(tf_rd(a->tf, kAtaLbaMid)) |
                              (static_cast<uint32_t>(tf_rd(a->tf, kAtaLbaHi)) << 8);
        if (xfer == 0u) break;
        const uint32_t words = (xfer + 1u) >> 1;
        for (uint32_t w = 0; w < words; ++w) {
            uint8_t pair[2]{};
            if (dir == scsi::ScsiDir::kOut) {
                if (bytes && off < buf_len) pair[0] = bytes[off];
                if (bytes && off + 1u < buf_len) pair[1] = bytes[off + 1u];
                ata_write_words(a->tf, pair, 1u);
            } else {
                ata_read_words(a->tf, pair, 1u);
                if (bytes && off < buf_len) bytes[off] = pair[0];
                if (bytes && off + 1u < buf_len) bytes[off + 1u] = pair[1];
            }
            off += 2u;
        }
    }

    if (out_status) *out_status = scsi::kScsiStatusGood;
    return true;
}

void f108_atapi_release(scsi::ScsiHba* self, abi::IoRing& /*ring*/) {
    usr::destroy(reinterpret_cast<F108AtapiHba*>(self));
}

bool identify_drive(abi::IoRing& ring, volatile uint8_t* tf, volatile uint8_t* ctrl, uint8_t drive,
                    uint64_t* out_sectors, bool* out_lba48, bool* out_flush, bool* out_atapi, uint8_t* out_pkt_words) {
    *out_atapi = false;
    *out_flush = false;
    *out_pkt_words = 6u;

    ctrl_wr(ctrl, 0x02u); // Disable IRQ (nIEN)
    tf_wr(tf, kAtaDrive, static_cast<uint8_t>(0xA0u | ((drive & 1u) << 4)));
    ata_delay400(ctrl);

    const uint8_t st0 = tf_rd(tf, kAtaStatus);
    if (st0 == 0xFFu || st0 == 0x00u) return false; // Floating / empty bus

    tf_wr(tf, kAtaSecCnt, 0u);
    tf_wr(tf, kAtaLbaLo,  0u);
    tf_wr(tf, kAtaLbaMid, 0u);
    tf_wr(tf, kAtaLbaHi,  0u);
    tf_wr(tf, kAtaCmd,    0xECu); // IDENTIFY DEVICE
    ata_delay400(ctrl);

    uint8_t st = tf_rd(tf, kAtaStatus);
    if (st == 0x00u || st == 0xFFu) return false;
    if (!ata_wait_not_busy(ring, tf, 2000u, &st)) return false;

    const uint8_t lm = tf_rd(tf, kAtaLbaMid);
    const uint8_t lh = tf_rd(tf, kAtaLbaHi);
    if ((lm == 0x14u && lh == 0xEBu) || (lm == 0x69u && lh == 0x96u)) {
        tf_wr(tf, kAtaCmd, 0xA1u); // IDENTIFY PACKET DEVICE
        ata_delay400(ctrl);
        if (!ata_wait_drq(ring, tf, 2000u)) return false;
        uint8_t raw[512]{};
        ata_read_words(tf, raw, 256u);
        const uint16_t w0 = abi::rd_le16(raw + 0u);
        if ((w0 & 0xC000u) != 0x8000u) return false;
        *out_atapi = true;
        *out_pkt_words = ((w0 & 0x03u) == 0x01u) ? 8u : 6u;
        *out_sectors = 0u;
        *out_lba48 = false;
        return true;
    }
    if (lm != 0u || lh != 0u) return false;

    if (!ata_wait_drq(ring, tf, 2000u)) return false;
    uint8_t raw[512]{};
    ata_read_words(tf, raw, 256u);

    // Decode little-endian 16-bit IDENTIFY words (handles big-endian PowerPC byte swapping)
    auto id_w = [&](size_t idx) -> uint16_t { return abi::rd_le16(raw + idx * 2u); };

    const uint16_t w83 = id_w(83u);
    const bool w83_valid = (w83 & 0xC000u) == 0x4000u;
    const bool has_lba48 = w83_valid && (w83 & (1u << 10)) != 0u;
    const bool has_flush = w83_valid && (w83 & ((1u << 12) | (1u << 13))) != 0u;
    uint64_t secs = static_cast<uint64_t>(id_w(60u)) | (static_cast<uint64_t>(id_w(61u)) << 16);
    if (has_lba48) {
        const uint64_t s48 = static_cast<uint64_t>(id_w(100u)) |
                             (static_cast<uint64_t>(id_w(101u)) << 16) |
                             (static_cast<uint64_t>(id_w(102u)) << 32) |
                             (static_cast<uint64_t>(id_w(103u)) << 48);
        if (s48 > secs) secs = s48;
    }
    if (secs == 0u) {
        // Fallback to CHS geometry for very old drives
        secs = static_cast<uint64_t>(id_w(1u)) * static_cast<uint64_t>(id_w(3u)) * static_cast<uint64_t>(id_w(6u));
    }
    if (secs == 0u) return false;
    *out_sectors = secs;
    *out_lba48   = has_lba48;
    *out_flush   = has_flush;
    return true;
}

} // namespace

BlkDev* probe_f108_ata(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va) return nullptr;
    usr::init_heap(&ring);

    auto* base_mmio = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(dev.mmio_va));
    const uint32_t ctrl_off = (dev.mmio_size == 0u || dev.mmio_size >= 0x3Cu) ? 0x38u : 0x20u;
    const bool is_baboon = usr::starts_with(dev.compat, "apple,baboon");
    const uint32_t num_ch = (is_baboon && (dev.mmio_size == 0u || dev.mmio_size >= 0xBCu)) ? 2u : 1u;

    struct Cand {
        volatile uint8_t* tf;
        volatile uint8_t* ctrl;
        uint8_t           drive;
        uint64_t          sectors;
        bool              lba48;
        bool              flush_cache;
        bool              atapi;
        uint8_t           pkt_words;
    };

    Cand first_ata{};
    bool has_ata = false;
    Cand first_atapi{};
    bool has_atapi = false;

    for (uint32_t ch = 0u; ch < num_ch && !has_ata; ++ch) {
        volatile uint8_t* tf = base_mmio + ch * 0x80u;
        volatile uint8_t* ctrl = tf + ctrl_off;
        for (uint8_t drv = 0u; drv < 2u; ++drv) {
            uint64_t secs = 0u;
            bool lba48 = false, flush_cache = false, atapi = false;
            uint8_t pkt_words = 6u;
            if (!identify_drive(ring, tf, ctrl, drv, &secs, &lba48, &flush_cache, &atapi, &pkt_words)) continue;
            Cand c{tf, ctrl, drv, secs, lba48, flush_cache, atapi, pkt_words};
            if (atapi) {
                if (!has_atapi) {
                    first_atapi = c;
                    has_atapi = true;
                }
            } else {
                first_ata = c;
                has_ata = true;
                break;
            }
        }
    }

    if (has_ata) {
        auto* d = usr::make<F108AtaDev>();
        if (!d) return nullptr;
        d->tf                  = first_ata.tf;
        d->ctrl                = first_ata.ctrl;
        d->drive               = first_ata.drive;
        d->lba48               = first_ata.lba48;
        d->flush_cache         = first_ata.flush_cache;
        d->sectors             = first_ata.sectors;
        d->base.name           = is_baboon ? "baboon-ata" : "f108-ata";
        d->base.sector_size    = 512u;
        d->base.sectors        = first_ata.sectors;
        d->base.max_dma_bytes  = 4096u;
        d->base.max_copy_bytes = 4096u;
        d->base.read_sector    = f108_read_sector;
        d->base.write_sector   = f108_write_sector;
        d->base.sync           = f108_sync;
        d->base.release        = f108_release;
        return &d->base;
    }

    if (has_atapi) {
        auto* hba = usr::make<F108AtapiHba>();
        if (!hba) return nullptr;
        hba->tf                 = first_atapi.tf;
        hba->ctrl               = first_atapi.ctrl;
        hba->drive              = first_atapi.drive;
        hba->pkt_words          = first_atapi.pkt_words;
        hba->base.name          = is_baboon ? "baboon-atapi" : "f108-atapi";
        hba->base.max_targets   = 1u;
        hba->base.host_id       = 7u;
        hba->base.max_cmd_bytes = 32768u;
        hba->base.max_dma_bytes = 32768u;
        hba->base.exec_cdb      = f108_atapi_exec_cdb;
        hba->base.release       = f108_atapi_release;
        return scsi::attach_scsi_adapter(&hba->base, ring);
    }

    return nullptr;
}

} // namespace blk
