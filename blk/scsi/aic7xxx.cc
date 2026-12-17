// Adaptec AHA-2940 / AIC-7xxx PCI SCSI HBA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "scsi/scsi.h"
#include "usr/usr.h"

// Native Adaptec AHA-2940 / AIC-78xx (aic7xxx) SCSI HBA Driver
// (PCI vendor 0x9004 / 0x9005, BAR1 MMIO).
// Uses host-paused sequencer control of the AIC-78xx SCSI core registers
// (SCSISEQ, SCSISIGI/O, SCSIDATL, SSTAT0/1) — zero external firmware microcode needed.

namespace blk::scsi {
namespace {

// Adaptec AIC-78xx MMIO register offsets (BAR1)
constexpr uintptr_t kAicScsiSeq  = 0x00; // SCSI Sequence Control (ENSELO=0x40, SCSIRSTO=0x01)
constexpr uintptr_t kAicSxfCtl0  = 0x01; // SCSI Transfer Control 0 (SPIOEN=0x08, CLRSTCNT=0x10)
constexpr uintptr_t kAicSxfCtl1  = 0x02; // SCSI Transfer Control 1 (ENSTIMER=0x04, ENSPCHK=0x20)
constexpr uintptr_t kAicScsiSigI = 0x03; // SCSI Signals In (CDI=0x80, IOI=0x40, MSGI=0x20, REQI=0x08, BSYI=0x02)
constexpr uintptr_t kAicScsiSigO = 0x03; // SCSI Signals Out (CDO/IOO/MSGO phase match bits)
constexpr uintptr_t kAicScsiRate = 0x04; // SCSI Transfer Rate (0 = async)
constexpr uintptr_t kAicScsiId   = 0x05; // Target ID [7:4] | Host ID [3:0]
constexpr uintptr_t kAicScsiDatL = 0x06; // SCSI Latched Data (triggers REQ/ACK handshake!)
constexpr uintptr_t kAicSstat0   = 0x0B; // SCSI Status 0 (SELDO=0x40, SPIORDY=0x02)
constexpr uintptr_t kAicClrSint0 = 0x0B; // Clear SCSI Interrupts 0
constexpr uintptr_t kAicSstat1   = 0x0C; // SCSI Status 1 (SELTO=0x80, BUSFREE=0x08, REQINIT=0x01)
constexpr uintptr_t kAicClrSint1 = 0x0C; // Clear SCSI Interrupts 1
constexpr uintptr_t kAicSimode0  = 0x10;
constexpr uintptr_t kAicSimode1  = 0x11;
constexpr uintptr_t kAicSeqCtl   = 0x60; // Sequencer Control
constexpr uintptr_t kAicHcntrl   = 0x87; // Host Control (PAUSE=0x04, PAUSEACK=0x04, CHIPRST=0x01)

// Phase encodings (bits 7:5 of SCSISIGI: CD | IO | MSG)
constexpr uint8_t kPhaseMask   = 0xE0u;
constexpr uint8_t kPhaseDataOut = 0x00u;
constexpr uint8_t kPhaseDataIn  = 0x40u;
constexpr uint8_t kPhaseCmd     = 0x80u;
constexpr uint8_t kPhaseStatus  = 0xC0u;
constexpr uint8_t kPhaseMsgOut  = 0xA0u;
constexpr uint8_t kPhaseMsgIn   = 0xE0u;

struct AicHba {
    ScsiHba   base;
    uintptr_t mmio = 0;
};

inline uint8_t r8(uintptr_t b, uintptr_t o) { return *reinterpret_cast<volatile uint8_t*>(b + o); }
inline void w8(uintptr_t b, uintptr_t o, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(b + o) = v; blk_mb(); }

// Waits for a phase of the target; false once it has left the bus or does not answer.
bool aic_wait_req(abi::IoRing& ring, uintptr_t mmio, uint8_t* out_sig) {
    bool gone = false;
    return wait_done(ring, nullptr, kIoTimeoutMs, [&] {
        gone = (r8(mmio, kAicSstat1) & 0x08u) != 0u; // BUSFREE
        *out_sig = r8(mmio, kAicScsiSigI);
        return gone || (*out_sig & 0x08u) != 0u; // REQI
    }) && !gone;
}

bool aic_xfer_byte(abi::IoRing& ring, uintptr_t mmio, uint8_t phase, bool is_in, uint8_t* byte) {
    w8(mmio, kAicScsiSigO, phase);
    bool gone = false;
    if (!wait_done(ring, nullptr, kIoTimeoutMs, [&] {
            if ((r8(mmio, kAicSstat0) & 0x02u) != 0u) return true; // SPIORDY
            return gone = (r8(mmio, kAicSstat1) & 0x08u) != 0u;    // BUSFREE
        }) || gone) return false;
    if (is_in) {
        *byte = r8(mmio, kAicScsiDatL);
    } else {
        w8(mmio, kAicScsiDatL, *byte);
    }
    return true;
}

void aic_reset_bus(abi::IoRing& ring, uintptr_t mmio) {
    w8(mmio, kAicScsiSeq, 0x01u); // SCSIRSTO, at least 25 us
    usr::sleep_ms(ring, 1u);
    w8(mmio, kAicScsiSeq, 0x00u);
    w8(mmio, kAicClrSint0, 0xFFu);
    w8(mmio, kAicClrSint1, 0xFFu);
    usr::sleep_ms(ring, 250u); // targets may take that long to accept a selection
}

bool aic_exec_cdb(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                  const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                  void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* d = reinterpret_cast<AicHba*>(hba);
    if (!cdb || cdb_len == 0u || cdb_len > 16u) return false;
    const uintptr_t mmio = d->mmio;

    // Clear stale interrupts, configure async PIO + target/host ID
    w8(mmio, kAicClrSint0, 0xFFu);
    w8(mmio, kAicClrSint1, 0xFFu);
    w8(mmio, kAicScsiRate, 0x00u); // Async
    w8(mmio, kAicSxfCtl0,  0x08u); // SPIOEN
    w8(mmio, kAicSxfCtl1,  0x04u); // ENSTIMER
    w8(mmio, kAicScsiId,   static_cast<uint8_t>(((target & 0x0Fu) << 4) | (d->base.host_id & 0x0Fu)));

    // Assert ATN + ENSELO to select target
    w8(mmio, kAicScsiSigO, 0x10u); // ATNO
    w8(mmio, kAicScsiSeq,  0x40u); // ENSELO

    bool selected = false;
    (void)wait_done(ring, nullptr, 1000u, [&] {
        selected = (r8(mmio, kAicSstat0) & 0x40u) != 0u;              // SELDO
        return selected || (r8(mmio, kAicSstat1) & 0x80u) != 0u;      // SELTO (no target)
    });
    w8(mmio, kAicScsiSeq,  0x00u);
    w8(mmio, kAicClrSint0, 0x40u);
    w8(mmio, kAicClrSint1, 0x80u);
    if (!selected) {
        w8(mmio, kAicScsiSigO, 0x00u);
        return false;
    }

    uint8_t scsi_status = 0xFFu;
    bool got_status = false;
    bool complete = false;
    uint32_t data_pos = 0;
    auto* bytes = static_cast<uint8_t*>(buf);

    // Drive SCSI bus phases until BUSFREE
    for (uint32_t steps = 0; steps < 65536u; ++steps) {
        uint8_t sig = 0;
        if (!aic_wait_req(ring, mmio, &sig)) break;
        const uint8_t phase = sig & kPhaseMask;
        if (phase == kPhaseMsgOut) {
            uint8_t msg = static_cast<uint8_t>(0x80u | (lun & 0x07u)); // IDENTIFY
            if (!aic_xfer_byte(ring, mmio, kPhaseMsgOut, false, &msg)) break;
        } else if (phase == kPhaseCmd) {
            for (uint8_t i = 0; i < cdb_len; ++i) {
                uint8_t b = cdb[i];
                if (!aic_xfer_byte(ring, mmio, kPhaseCmd, false, &b)) break;
            }
        } else if (phase == kPhaseDataIn) {
            uint8_t b = 0;
            if (!aic_xfer_byte(ring, mmio, kPhaseDataIn, true, &b)) break;
            if (dir == ScsiDir::kIn && bytes && data_pos < buf_len) bytes[data_pos++] = b;
        } else if (phase == kPhaseDataOut) {
            uint8_t b = (dir == ScsiDir::kOut && bytes && data_pos < buf_len) ? bytes[data_pos++] : 0u;
            if (!aic_xfer_byte(ring, mmio, kPhaseDataOut, false, &b)) break;
        } else if (phase == kPhaseStatus) {
            if (!aic_xfer_byte(ring, mmio, kPhaseStatus, true, &scsi_status)) break;
            got_status = true;
        } else if (phase == kPhaseMsgIn) {
            uint8_t msg = 0;
            if (!aic_xfer_byte(ring, mmio, kPhaseMsgIn, true, &msg)) break;
            if (msg == 0x00u) { // Command Complete
                complete = true;
                break;
            }
        } else {
            break;
        }
    }

    w8(mmio, kAicScsiSigO, 0x00u);
    w8(mmio, kAicSxfCtl0,  0x00u);
    if (!complete && (r8(mmio, kAicSstat1) & 0x08u) == 0u) { // the target still holds the bus, and the command
        usr::KlogLine(ring).s("aic7xxx: the disk does not finish the command, resetting the bus");
        aic_reset_bus(ring, mmio);
    }
    if (out_status) *out_status = scsi_status;
    return got_status && (scsi_status == kScsiStatusGood);
}

void aic_release(ScsiHba* hba, abi::IoRing& /*ring*/) {
    auto* d = reinterpret_cast<AicHba*>(hba);
    w8(d->mmio, kAicHcntrl, 0x05u); // PAUSE | CHIPRST
    usr::destroy(d);
}

} // namespace

BlkDev* probe_aic7xxx_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    // BAR0 = I/O, BAR1 = memory-mapped registers.
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 1) ? abi::pci_bar_va(pinfo, 1) : abi::pci_bar_va(pinfo, 0);
    if ((pinfo.vendor != 0x9004u && pinfo.vendor != 0x9005u) || mmio == 0) return nullptr;
    if (pinfo.cls != abi::kPciClassStorage || pinfo.sub != 0x00u) return nullptr;

    usr::init_heap(&ring);
    auto* hba = usr::make<AicHba>();
    if (!hba) return nullptr;
    AicHba& d = *hba;
    d.mmio = mmio;

    // Chip reset & pause internal RISC sequencer
    w8(d.mmio, kAicHcntrl, 0x05u); // PAUSE | CHIPRST
    for (uint32_t spin = 0; spin < 100000u; ++spin) {
        if ((r8(d.mmio, kAicHcntrl) & 0x04u) != 0u) break;
    }
    w8(d.mmio, kAicHcntrl, 0x04u); // Keep sequencer paused (host-controlled SCSI core)
    w8(d.mmio, kAicSeqCtl, 0x00u);
    w8(d.mmio, kAicSimode0, 0x00u);
    w8(d.mmio, kAicSimode1, 0x00u);

    aic_reset_bus(ring, d.mmio);

    d.base.name        = "aic7xxx";
    d.base.max_targets = 8u;
    d.base.host_id     = 7u;
    d.base.exec_cdb    = aic_exec_cdb;
    d.base.release     = aic_release;
    return attach_scsi_adapter(&d.base, ring);
}

} // namespace blk::scsi
