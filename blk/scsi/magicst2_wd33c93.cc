// Samsung MAGIC Station II WD33C93 SCSI HBA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/magicst2_dma.h"
#include "scsi/scsi.h"
#include "usr/usr.h"

// The WD33C93 runs each command as one Select-with-ATN-and-Transfer: selection, IDENTIFY, CDB, data, status
// and the final message. The data phase runs by DMA: 82380 channel 1 moves the bytes between the chip and the DMA
// buffer SRAM, as in the firmware and the Linux driver. Without the controller they go through the data register.

namespace blk::scsi {

namespace {

// Bus interface: the address register selects an internal register and counts up after each access
constexpr uint32_t kPortAddr = 0x0u; // write: address, read: auxiliary status
constexpr uint32_t kPortData = 0x8u;

constexpr uint8_t kAuxInt = 0x80u, kAuxLci = 0x40u, kAuxBsy = 0x20u, kAuxDbr = 0x01u;

constexpr uint8_t kRegOwnId = 0x00u;   // host ID at reset, CDB length for Select-and-Transfer
constexpr uint8_t kRegControl = 0x01u; // followed by the timeout period and the CDB
constexpr uint8_t kRegTargetLun = 0x0Fu; // holds the status byte when the command completes
constexpr uint8_t kRegPhase = 0x10u;
constexpr uint8_t kRegCount = 0x12u; // 24 bit, MSB first
constexpr uint8_t kRegDestId = 0x15u;
constexpr uint8_t kRegStatus = 0x17u; // reading it clears the interrupt
constexpr uint8_t kRegCommand = 0x18u;
constexpr uint8_t kRegData = 0x19u;

constexpr uint8_t kControlPolled = 0x08u; // no DMA, ending disconnect interrupt
constexpr uint8_t kControlBurst = 0x28u;  // demand mode DMA, ending disconnect interrupt
constexpr uint8_t kTimeoutPeriod = 0x20u; // selection timeout, as the firmware
constexpr uint8_t kDestDataIn = 0x40u;

constexpr uint8_t kCmdReset = 0x00u;
constexpr uint8_t kCmdSelAtnXfer = 0x08u;
constexpr uint8_t kCmdXferInfoByte = 0xA0u; // Transfer Info, single byte

constexpr uint8_t kStResetDone = 0x00u, kStResetDoneAdv = 0x01u;
constexpr uint8_t kStSatDone = 0x16u;
constexpr uint8_t kStTimeout = 0x42u;
constexpr uint8_t kStPhaseMask = 0x0Fu, kStPhaseStatus = 0x0Bu; // REQ with the status phase on the bus
constexpr uint8_t kPhaseStatusReceived = 0x50u;

constexpr uint8_t  kHostId = 7u;
constexpr uint32_t kCmdTimeoutMs = 10000u;
constexpr uint32_t kPolledCmdBytes = 65536u;

struct Wd33c93Hba {
    ScsiHba           base;
    volatile uint8_t* mmio = nullptr;
    magicst2::Dma     dma;
    uint32_t          dma_bytes = 0; // largest data phase by DMA, 0: polled
    IrqLine           irq;
};

inline uint8_t aux(const Wd33c93Hba& d) { return d.mmio[kPortAddr]; }

inline uint8_t reg_rd(const Wd33c93Hba& d, uint8_t reg) {
    d.mmio[kPortAddr] = reg;
    return d.mmio[kPortData];
}

inline void reg_wr(const Wd33c93Hba& d, uint8_t reg, uint8_t v) {
    d.mmio[kPortAddr] = reg;
    d.mmio[kPortData] = v;
}

// A command written while the chip takes an interrupt is ignored (LCI) and has to be written again.
void command(const Wd33c93Hba& d, uint8_t cmd) {
    do {
        reg_wr(d, kRegCommand, cmd);
    } while (aux(d) & kAuxLci);
}

// Waits for the interrupt of the running command and returns its status; false on a timeout.
bool wait_int(abi::IoRing& ring, const Wd33c93Hba& d, Deadline& limit, uint8_t* status) {
    uint32_t idle = 0;
    while (!(aux(d) & kAuxInt)) {
        cpu_relax();
        if ((++idle & 0x3FFu) == 0u) {
            usr::still_working(ring);
            if (limit.passed()) return false;
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0));
        }
    }
    *status = reg_rd(d, kRegStatus);
    return true;
}

bool wd_reset(abi::IoRing& ring, const Wd33c93Hba& d) {
    Deadline limit(ring, kCmdTimeoutMs);
    uint8_t st = 0;
    while (aux(d) & kAuxInt) (void)reg_rd(d, kRegStatus);
    reg_wr(d, kRegOwnId, kHostId);
    command(d, kCmdReset);
    if (!wait_int(ring, d, limit, &st)) return false;
    return st == kStResetDone || st == kStResetDoneAdv;
}

uint32_t count_left(const Wd33c93Hba& d) {
    d.mmio[kPortAddr] = kRegCount;
    uint32_t n = d.mmio[kPortData];
    n = n << 8 | d.mmio[kPortData];
    return n << 8 | d.mmio[kPortData];
}

bool wd_exec_cdb(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                 const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                 void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* d = reinterpret_cast<Wd33c93Hba*>(hba);
    if (!cdb || cdb_len == 0u || cdb_len > 12u) return false;
    if (target >= 8u || target == kHostId || lun > 7u) return false;
    if (buf_len > 0xFFFFFFu || (buf_len > 0u && !buf)) return false;

    const bool dma = buf_len > 0u && buf_len <= d->dma_bytes;
    Deadline limit(ring, kCmdTimeoutMs);
    uint32_t idle = 0;
    while (aux(*d) & kAuxBsy) {
        cpu_relax();
        if ((++idle & 0x3FFu) == 0u && limit.passed()) return false;
    }
    while (aux(*d) & kAuxInt) (void)reg_rd(*d, kRegStatus);

    if (dma) {
        if (dir == ScsiDir::kOut) d->dma.to_sram(magicst2::kSramScsi, buf, buf_len);
        d->dma.start(magicst2::kSramScsi, buf_len, dir == ScsiDir::kOut);
    }
    reg_wr(*d, kRegOwnId, cdb_len);
    d->mmio[kPortAddr] = kRegControl;
    d->mmio[kPortData] = dma ? kControlBurst : kControlPolled;
    d->mmio[kPortData] = kTimeoutPeriod;
    for (uint8_t i = 0; i < cdb_len; ++i) d->mmio[kPortData] = cdb[i];
    reg_wr(*d, kRegTargetLun, lun);
    reg_wr(*d, kRegPhase, 0u);
    d->mmio[kPortAddr] = kRegCount;
    d->mmio[kPortData] = static_cast<uint8_t>(buf_len >> 16);
    d->mmio[kPortData] = static_cast<uint8_t>(buf_len >> 8);
    d->mmio[kPortData] = static_cast<uint8_t>(buf_len);
    reg_wr(*d, kRegDestId, static_cast<uint8_t>(target | (dir == ScsiDir::kIn ? kDestDataIn : 0u)));
    command(*d, kCmdSelAtnXfer);

    auto* data = static_cast<uint8_t*>(buf);
    uint32_t done = 0;
    uint8_t st = 0, scsi_status = 0xFFu;
    bool early_status = false, resumed = false, failed = false;
    idle = 0;
    for (;;) {
        // the chip moves the data by itself; its next interrupt ends the command or reports another phase
        if (dma && !early_status && !wait_done(ring, &d->irq, kCmdTimeoutMs, [&] { return (aux(*d) & kAuxInt) != 0u; })) {
            failed = true;
            break;
        }
        const uint8_t a = aux(*d);
        if (a & kAuxInt) {
            st = reg_rd(*d, kRegStatus);
            if (st == kStSatDone) break;
            // the target went to the status phase before the count ran out: take the byte, then let the chip finish
            if (!early_status && (st & kStPhaseMask) == kStPhaseStatus) {
                early_status = true;
                if (dma) {
                    d->dma.stop();
                    reg_wr(*d, kRegControl, kControlPolled);
                }
                d->mmio[kPortAddr] = kRegCount;
                for (int i = 0; i < 3; ++i) d->mmio[kPortData] = 0u;
                command(*d, kCmdXferInfoByte);
                continue;
            }
            if (early_status && scsi_status != 0xFFu && !resumed) {
                resumed = true;
                reg_wr(*d, kRegPhase, kPhaseStatusReceived);
                command(*d, kCmdSelAtnXfer);
                continue;
            }
            failed = true;
            break;
        }
        if (a & kAuxDbr) {
            d->mmio[kPortAddr] = kRegData;
            if (early_status) {
                scsi_status = d->mmio[kPortData];
            } else if (dir == ScsiDir::kIn) {
                const uint8_t b = d->mmio[kPortData];
                if (done < buf_len) data[done] = b;
                ++done;
            } else {
                d->mmio[kPortData] = done < buf_len ? data[done] : 0u;
                ++done;
            }
            idle = 0;
            continue;
        }
        cpu_relax();
        if ((++idle & 0x3FFu) == 0u) {
            usr::still_working(ring);
            if (limit.passed()) {
                failed = true;
                break;
            }
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0));
        }
    }

    uint32_t left = 0;
    if (dma) {
        d->dma.stop();
        left = d->dma.residue();
        if (left > buf_len) left = buf_len;
    }
    if (failed) {
        // nobody answers the selection of an empty ID
        if (st != kStTimeout) {
            usr::KlogLine(ring).s("wd33c93: target ").u(target).s(" status=0x").x(st, 2).s(" left=").u(count_left(*d)).s(", reset");
            (void)wd_reset(ring, *d);
            // a data phase the controller moved nothing of: the next commands run polled
            if (dma && st == 0u && left == buf_len) {
                d->dma_bytes = 0u;
                d->base.max_cmd_bytes = kPolledCmdBytes;
                usr::KlogLine(ring).s("wd33c93: no DMA transfer, polled from now on");
            }
        }
        return false;
    }
    if (dma && dir == ScsiDir::kIn) d->dma.from_sram(buf, magicst2::kSramScsi, buf_len - left);
    if (!early_status) scsi_status = reg_rd(*d, kRegTargetLun);
    if (out_status) *out_status = scsi_status;
    return scsi_status == kScsiStatusGood;
}

void wd_release(ScsiHba* hba, abi::IoRing& ring) {
    auto* d = reinterpret_cast<Wd33c93Hba*>(hba);
    (void)wd_reset(ring, *d);
    usr::destroy(d);
}

} // namespace

BlkDev* probe_magicst2_wd33c93(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va) return nullptr;
    usr::init_heap(&ring);
    auto* hba = usr::make<Wd33c93Hba>();
    if (!hba) return nullptr;
    Wd33c93Hba& d = *hba;
    d.mmio = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(dev.mmio_va));
    if (!wd_reset(ring, d)) {
        usr::KlogLine(ring).s("wd33c93: no reset interrupt");
        usr::destroy(hba);
        return nullptr;
    }
    d.base.name          = "wd33c93";
    d.base.max_targets   = 8u;
    d.base.host_id       = kHostId;
    d.base.max_cmd_bytes = kPolledCmdBytes;
    if (d.dma.attach(ring, magicst2::kDmaScsi) && d.dma.self_test(magicst2::kSramScsi)) {
        d.dma_bytes = d.dma.sram_bytes() < magicst2::kSramScsiBytes ? d.dma.sram_bytes() : magicst2::kSramScsiBytes;
        d.base.max_cmd_bytes = d.dma_bytes;
        d.irq.claim(ring, dev.irq);
    }
    usr::KlogLine(ring).s("wd33c93: ").s(d.dma_bytes ? "DMA through the buffer SRAM" : "polled transfers, no 82380 DMA");
    d.base.exec_cdb      = wd_exec_cdb;
    d.base.release       = wd_release;
    return attach_scsi_adapter(&d.base, ring);
}

} // namespace blk::scsi
