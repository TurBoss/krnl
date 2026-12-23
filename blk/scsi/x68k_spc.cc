// Sharp X68030 Fujitsu MB89352 SPC SCSI HBA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "scsi/scsi.h"
#include "usr/usr.h"

// Native Sharp X68030 internal SCSI and CZ-6BS1 expansion card driver:
// Fujitsu MB89352 SCSI Protocol Controller (SPC) mapped on odd bytes (stride 2,
// offsets 0x01..0x1F) using phase-driven programmed I/O via the 24-bit transfer
// counter and 8-byte DREG FIFO.

namespace blk::scsi {

namespace {

// Fujitsu MB89352 SPC register offsets (odd bytes at 2 * reg + 1)
constexpr uint16_t kSpcBdid = 0x01u; // Bus Device ID (write 0..7, reads back 1 << id)
constexpr uint16_t kSpcSctl = 0x03u; // SPC Control
constexpr uint16_t kSpcScmd = 0x05u; // Command
constexpr uint16_t kSpcTmod = 0x07u; // Transfer Mode
constexpr uint16_t kSpcInts = 0x09u; // Interrupt Sense (W1C)
constexpr uint16_t kSpcPsns = 0x0Bu; // Phase Sense (read)
constexpr uint16_t kSpcSdgc = 0x0Bu; // SPC Diagnostic Control (write)
constexpr uint16_t kSpcSsts = 0x0Du; // SPC Status
constexpr uint16_t kSpcSerr = 0x0Fu; // SPC Error Status
constexpr uint16_t kSpcPctl = 0x11u; // Phase Control
[[maybe_unused]] constexpr uint16_t kSpcMbc  = 0x13u; // Modified Byte Counter (read)
constexpr uint16_t kSpcDreg = 0x15u; // Data Register (8-byte FIFO)
constexpr uint16_t kSpcTemp = 0x17u; // Temporary Register
constexpr uint16_t kSpcTch  = 0x19u; // Transfer Counter High (bits 23..16)
constexpr uint16_t kSpcTcm  = 0x1Bu; // Transfer Counter Mid  (bits 15..8)
constexpr uint16_t kSpcTcl  = 0x1Du; // Transfer Counter Low  (bits 7..0)
[[maybe_unused]] constexpr uint16_t kSpcExbf = 0x1Fu; // External Buffer

// SCTL bits
constexpr uint8_t kSctlArbit = 0x10u; // Arbitration Enable
constexpr uint8_t kSctlReset = 0x80u; // Reset and Disable

// SCMD bits / commands
constexpr uint8_t kScmdPrgXfer  = 0x04u; // Program Transfer (PIO)
constexpr uint8_t kScmdRstOut   = 0x10u; // Assert SCSI RST line
constexpr uint8_t kScmdSelect   = 0x20u; // Select target
constexpr uint8_t kScmdTransfer = 0x80u; // Transfer data
constexpr uint8_t kScmdResetAck = 0xC0u; // Release ACK after MSG IN

// INTS bits
constexpr uint8_t kIntsReset    = 0x01u; // SCSI Reset Condition
constexpr uint8_t kIntsHardErr  = 0x02u; // SPC Hard Error
constexpr uint8_t kIntsTimeout  = 0x04u; // Selection Timeout
constexpr uint8_t kIntsService  = 0x08u; // Service Required (phase change)
constexpr uint8_t kIntsComplete = 0x10u; // Command Complete
constexpr uint8_t kIntsDisconn  = 0x20u; // Disconnected / Bus Free

// PSNS bits
constexpr uint8_t kPsnsPhase = 0x07u; // I/O | C/D | MSG phase lines
constexpr uint8_t kPsnsReq   = 0x80u; // Target REQ asserted

// SSTS bits
constexpr uint8_t kSstsEmpty = 0x01u; // DREG FIFO empty
constexpr uint8_t kSstsFull  = 0x02u; // DREG FIFO full

// PCTL bits
constexpr uint8_t kPctlBfie = 0x80u; // Bus Free Interrupt Enable

// SCSI bus phases (I/O, C/D, MSG)
constexpr uint8_t kPhaseDataOut = 0u;
constexpr uint8_t kPhaseDataIn  = 1u;
constexpr uint8_t kPhaseCommand = 2u;
constexpr uint8_t kPhaseStatus  = 3u;
constexpr uint8_t kPhaseMsgOut  = 6u;
constexpr uint8_t kPhaseMsgIn   = 7u;

constexpr uint8_t  kHostId          = 7u;
constexpr uint8_t  kMsgNop          = 0x08u;
constexpr uint32_t kSelectTc        = 0x2000u; // ~250 ms hardware selection timeout
constexpr uint32_t kCmdTimeoutMs    = 10000u;
constexpr uint32_t kResetSettleMs   = 250u;
constexpr uint32_t kMaxSpcCmdBytes  = 65536u;

struct X68kSpcHba {
    ScsiHba           base;
    volatile uint8_t* mmio = nullptr;
};

inline uint8_t reg_rd(const X68kSpcHba& d, uint16_t off) {
    return d.mmio[off];
}

inline void reg_wr(const X68kSpcHba& d, uint16_t off, uint8_t v) {
    d.mmio[off] = v;
}

inline void spc_set_tc(const X68kSpcHba& d, uint32_t count) {
    reg_wr(d, kSpcTch, static_cast<uint8_t>((count >> 16) & 0xFFu));
    reg_wr(d, kSpcTcm, static_cast<uint8_t>((count >> 8) & 0xFFu));
    reg_wr(d, kSpcTcl, static_cast<uint8_t>(count & 0xFFu));
}

void spc_init(const X68kSpcHba& d) {
    reg_wr(d, kSpcSctl, kSctlReset);
    reg_wr(d, kSpcBdid, kHostId);
    reg_wr(d, kSpcScmd, 0u);
    reg_wr(d, kSpcTmod, 0u);
    reg_wr(d, kSpcPctl, 0u);
    reg_wr(d, kSpcSdgc, 0u);
    spc_set_tc(d, 0u);
    reg_wr(d, kSpcSctl, kSctlArbit);
    reg_wr(d, kSpcInts, 0xFFu);
    blk_mb();
}

void spc_reset_bus(abi::IoRing& ring, const X68kSpcHba& d) {
    reg_wr(d, kSpcScmd, kScmdRstOut);
    usr::sleep_ms(ring, 1u); // >= 25 us SCSI RST pulse
    reg_wr(d, kSpcScmd, 0u);
    usr::sleep_ms(ring, kResetSettleMs);
    reg_wr(d, kSpcInts, 0xFFu);
}

enum class SelectResult : uint8_t {
    kOk,
    kNoTarget,
    kError,
};

SelectResult spc_select(abi::IoRing& ring, const X68kSpcHba& d, uint8_t target) {
    reg_wr(d, kSpcPctl, 0u);
    reg_wr(d, kSpcInts, 0xFFu);
    reg_wr(d, kSpcTemp, static_cast<uint8_t>((1u << target) | (1u << kHostId)));
    spc_set_tc(d, kSelectTc);
    reg_wr(d, kSpcScmd, kScmdSelect);

    constexpr uint8_t kSelMask = kIntsComplete | kIntsTimeout | kIntsHardErr | kIntsReset;
    uint8_t ints = 0;
    if (!wait_done(ring, nullptr, kCmdTimeoutMs, [&] {
            ints = reg_rd(d, kSpcInts);
            return (ints & kSelMask) != 0u;
        })) {
        return SelectResult::kError;
    }
    reg_wr(d, kSpcInts, ints);

    if ((ints & kIntsComplete) != 0u) return SelectResult::kOk;
    if ((ints & kIntsTimeout) != 0u) return SelectResult::kNoTarget;
    return SelectResult::kError;
}

// Programmed I/O transfer in the current SCSI phase.
// An early phase change (INTS_SERVICE) or disconnect terminates cleanly; returns false on
// hardware error or timeout.
bool spc_xfer(abi::IoRing& ring, const X68kSpcHba& d, uint8_t phase,
              uint8_t* rx_buf, const uint8_t* tx_buf, uint32_t len,
              uint32_t* out_done, Deadline& limit) {
    const bool is_in = (phase & 1u) != 0u;
    uint32_t done = 0;

    reg_wr(d, kSpcPctl, static_cast<uint8_t>(phase | kPctlBfie));
    spc_set_tc(d, len);
    reg_wr(d, kSpcInts, 0xFFu);
    reg_wr(d, kSpcScmd, static_cast<uint8_t>(kScmdTransfer | kScmdPrgXfer));

    constexpr uint8_t kEndMask = kIntsComplete | kIntsService | kIntsDisconn | kIntsHardErr | kIntsReset;
    uint32_t idle = 0;
    while (done < len) {
        const uint8_t ssts = reg_rd(d, kSpcSsts);
        if (is_in && (ssts & kSstsEmpty) == 0u) {
            const uint8_t b = reg_rd(d, kSpcDreg);
            if (rx_buf) rx_buf[done] = b;
            ++done;
            idle = 0;
            continue;
        }
        if (!is_in && (ssts & kSstsFull) == 0u) {
            reg_wr(d, kSpcDreg, tx_buf ? tx_buf[done] : 0u);
            ++done;
            idle = 0;
            continue;
        }
        if ((reg_rd(d, kSpcInts) & kEndMask) != 0u) break;
        cpu_relax();
        if ((++idle & 0x3FFu) == 0u) {
            usr::still_working(ring);
            if (limit.passed()) return false;
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0));
        }
    }

    uint8_t ints = 0;
    idle = 0;
    while (((ints = reg_rd(d, kSpcInts)) & kEndMask) == 0u) {
        cpu_relax();
        if ((++idle & 0x3FFu) == 0u) {
            usr::still_working(ring);
            if (limit.passed()) return false;
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0));
        }
    }

    // Drain any residual bytes buffered in the 8-byte FIFO before the target changed phase.
    while (is_in && done < len && (reg_rd(d, kSpcSsts) & kSstsEmpty) == 0u) {
        const uint8_t b = reg_rd(d, kSpcDreg);
        if (rx_buf) rx_buf[done] = b;
        ++done;
    }

    // Leave INTS_DISCONN latched for the outer phase loop to observe clean bus-free.
    reg_wr(d, kSpcInts, static_cast<uint8_t>(ints & ~kIntsDisconn));
    if (out_done) *out_done = done;
    return (ints & (kIntsHardErr | kIntsReset)) == 0u;
}

bool spc_exec_cdb(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                  const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                  void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* d = reinterpret_cast<X68kSpcHba*>(hba);
    if (!cdb || cdb_len == 0u || cdb_len > 16u) return false;
    if (target >= 8u || target == kHostId || lun != 0u) return false;
    if (buf_len > 0xFFFFFFu || (buf_len > 0u && !buf)) return false;

    const SelectResult sel = spc_select(ring, *d, target);
    if (sel == SelectResult::kNoTarget) return false;
    if (sel != SelectResult::kOk) {
        usr::KlogLine(ring).s("x68k-spc: selection error on target ").u(target).s(", resetting bus");
        spc_init(*d);
        spc_reset_bus(ring, *d);
        return false;
    }

    Deadline limit(ring, kCmdTimeoutMs);
    uint8_t scsi_status = 0xFFu;
    bool got_status = false;
    bool bus_error = false;
    uint32_t data_off = 0;
    uint32_t data_resid = buf_len;
    uint32_t idle = 0;

    for (;;) {
        const uint8_t psns = reg_rd(*d, kSpcPsns);
        const uint8_t ints = reg_rd(*d, kSpcInts);

        if ((ints & kIntsDisconn) != 0u) {
            reg_wr(*d, kSpcInts, ints);
            break;
        }
        if ((ints & (kIntsHardErr | kIntsReset)) != 0u) {
            bus_error = true;
            break;
        }
        if ((psns & kPsnsReq) == 0u) {
            cpu_relax();
            if ((++idle & 0x3FFu) == 0u) {
                usr::still_working(ring);
                if (limit.passed()) {
                    bus_error = true;
                    break;
                }
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0));
            }
            continue;
        }
        idle = 0;

        const uint8_t phase = psns & kPsnsPhase;
        bool ok = false;
        uint32_t moved = 0;

        switch (phase) {
        case kPhaseCommand:
            ok = spc_xfer(ring, *d, kPhaseCommand, nullptr, cdb, cdb_len, &moved, limit);
            break;
        case kPhaseDataIn:
            if (dir != ScsiDir::kIn || data_resid == 0u) {
                bus_error = true;
                break;
            }
            ok = spc_xfer(ring, *d, kPhaseDataIn, static_cast<uint8_t*>(buf) + data_off,
                          nullptr, data_resid, &moved, limit);
            data_off += moved;
            data_resid -= moved;
            break;
        case kPhaseDataOut:
            if (dir != ScsiDir::kOut || data_resid == 0u) {
                bus_error = true;
                break;
            }
            ok = spc_xfer(ring, *d, kPhaseDataOut, nullptr,
                          static_cast<const uint8_t*>(buf) + data_off, data_resid, &moved, limit);
            data_off += moved;
            data_resid -= moved;
            break;
        case kPhaseStatus:
            ok = spc_xfer(ring, *d, kPhaseStatus, &scsi_status, nullptr, 1u, &moved, limit);
            if (ok && moved == 1u) got_status = true;
            break;
        case kPhaseMsgIn: {
            uint8_t msg = 0;
            ok = spc_xfer(ring, *d, kPhaseMsgIn, &msg, nullptr, 1u, &moved, limit);
            // The MB89352 holds ACK asserted on the last MSG IN byte until SCMD_RESET_ACK;
            // the target only releases the bus after ACK is deasserted.
            reg_wr(*d, kSpcScmd, kScmdResetAck);
            break;
        }
        case kPhaseMsgOut: {
            const uint8_t nop = kMsgNop;
            ok = spc_xfer(ring, *d, kPhaseMsgOut, nullptr, &nop, 1u, &moved, limit);
            break;
        }
        default:
            bus_error = true;
            break;
        }

        if (bus_error || !ok) {
            bus_error = true;
            break;
        }
    }

    if (bus_error) {
        const uint8_t serr = reg_rd(*d, kSpcSerr);
        usr::KlogLine(ring).s("x68k-spc: command error/timeout on target ").u(target).s(" serr=0x").x(serr, 2).s(", resetting bus");
        spc_init(*d);
        spc_reset_bus(ring, *d);
        return false;
    }

    if (out_status) *out_status = scsi_status;
    return got_status && (scsi_status == kScsiStatusGood);
}

void spc_release(ScsiHba* hba, abi::IoRing& /*ring*/) {
    auto* d = reinterpret_cast<X68kSpcHba*>(hba);
    reg_wr(*d, kSpcSctl, kSctlReset);
    usr::destroy(d);
}

} // namespace

BlkDev* probe_x68k_spc(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va) return nullptr;
    auto* mmio = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(dev.mmio_va));

    // Probe presence: writing the initiator ID to BDID reads back as (1 << id).
    // Handles absent CZ-6BS1 expansion slots cleanly.
    mmio[kSpcBdid] = kHostId;
    if (mmio[kSpcBdid] != static_cast<uint8_t>(1u << kHostId)) return nullptr;

    usr::init_heap(&ring);
    auto* hba = usr::make<X68kSpcHba>();
    if (!hba) return nullptr;
    X68kSpcHba& d = *hba;
    d.mmio = mmio;

    spc_init(d);
    spc_reset_bus(ring, d);

    d.base.name          = "x68k-spc";
    d.base.max_targets   = 8u;
    d.base.host_id       = kHostId;
    d.base.max_cmd_bytes = kMaxSpcCmdBytes;
    d.base.exec_cdb      = spc_exec_cdb;
    d.base.release       = spc_release;
    return attach_scsi_adapter(&d.base, ring);
}

} // namespace blk::scsi
