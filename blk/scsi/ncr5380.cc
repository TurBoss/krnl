// NuBus PowerBook M2 (5300/1400/2300) NCR5380 SCSI HBA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "scsi/scsi.h"
#include "usr/usr.h"

// Native Macintosh / NuBus PowerBook M2 NCR5380 SCSI HBA Driver:
// - Registers at stride-16 offsets (reg << 4)
// - Full SCSI arbitration, target selection with ATN, and phase-driven REQ/ACK PIO

namespace blk::scsi {

namespace {

// NCR5380 logical register indices (each shifted left by 4 -> 16-byte stride)
constexpr uint16_t kRegData     = 0u; // ro: Current SCSI Data / wo: Output Data
constexpr uint16_t kRegIcr      = 1u; // rw: Initiator Command Register
constexpr uint16_t kRegMode     = 2u; // rw: Mode Register
constexpr uint16_t kRegTcr      = 3u; // rw: Target Command Register
constexpr uint16_t kRegStat     = 4u; // ro: Current SCSI Bus Status / wo: Select Enable
constexpr uint16_t kRegResetIrq = 7u; // ro: Reset Parity/Interrupt / wo: Start DMA Init Recv

// Initiator Command Register (ICR) bits
constexpr uint8_t kIcrAssertData = 0x01u;
constexpr uint8_t kIcrAssertAtn  = 0x02u;
constexpr uint8_t kIcrAssertSel  = 0x04u;
constexpr uint8_t kIcrAssertBsy  = 0x08u;
constexpr uint8_t kIcrAssertAck  = 0x10u;
constexpr uint8_t kIcrArbLost    = 0x20u; // ro
constexpr uint8_t kIcrArbProg    = 0x40u; // ro
constexpr uint8_t kIcrAssertRst  = 0x80u;

// Mode Register (MR) bits
constexpr uint8_t kMrArbitrate   = 0x01u;

// Current SCSI Bus Status Register (SR) bits
constexpr uint8_t kSrSel         = 0x02u;
constexpr uint8_t kSrIo          = 0x04u;
constexpr uint8_t kSrCd          = 0x08u;
constexpr uint8_t kSrMsg         = 0x10u;
constexpr uint8_t kSrReq         = 0x20u;
constexpr uint8_t kSrBsy         = 0x40u;

// SCSI bus phases encoded in STATUS_REG
constexpr uint8_t kPhaseMask     = kSrMsg | kSrCd | kSrIo; // 0x1C
constexpr uint8_t kPhaseDataOut  = 0x00u;
constexpr uint8_t kPhaseDataIn   = kSrIo;
constexpr uint8_t kPhaseCmdOut   = kSrCd;
constexpr uint8_t kPhaseStatIn   = kSrCd | kSrIo;
constexpr uint8_t kPhaseMsgOut   = kSrMsg | kSrCd;
constexpr uint8_t kPhaseMsgIn    = kSrMsg | kSrCd | kSrIo;

constexpr uint32_t kSelectTimeoutMs = 250u;
constexpr uint32_t kBusFreeTimeoutMs = 500u;

struct Ncr5380Hba {
    ScsiHba           base{};
    volatile uint8_t* mmio = nullptr;
    uint8_t           id_mask = 0x80u;
    uint8_t           id_higher_mask = 0x00u;
};

inline void io_barrier() {
#if defined(__powerpc__) || defined(__PPC__)
    asm volatile("eieio" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

inline uint8_t reg_rd(const Ncr5380Hba& d, uint16_t reg) {
    const uint8_t v = d.mmio[static_cast<uint32_t>(reg) << 4];
    io_barrier();
    return v;
}

inline void reg_wr(const Ncr5380Hba& d, uint16_t reg, uint8_t v) {
    io_barrier();
    d.mmio[static_cast<uint32_t>(reg) << 4] = v;
    io_barrier();
}

// Short MMIO-paced delay (~1..4 us on Whitney/NuBus I/O bus) for SCSI deskew/arbitration timing
inline void bus_delay_us(const Ncr5380Hba& d, uint32_t us) {
    const uint32_t reads = us * 8u;
    for (uint32_t i = 0; i < reads; ++i) (void)reg_rd(d, kRegStat);
}

inline uint8_t phase_sr_to_tcr(uint8_t phase) {
    return static_cast<uint8_t>((phase >> 2) & 0x07u);
}

bool poll_reg(abi::IoRing& ring, const Ncr5380Hba& d, uint16_t reg, uint8_t mask, uint8_t want, uint32_t ms) {
    for (uint32_t i = 0; i < 1024u; ++i) {
        if ((reg_rd(d, reg) & mask) == want) return true;
        cpu_relax();
    }
    return wait_done(ring, nullptr, ms, [&] { return (reg_rd(d, reg) & mask) == want; });
}

void ncr5380_reset_bus(abi::IoRing& ring, const Ncr5380Hba& d) {
    reg_wr(d, kRegMode, 0x00u);
    reg_wr(d, kRegTcr, 0x00u);
    reg_wr(d, kRegStat, 0x00u); // SELECT_ENABLE = 0
    reg_wr(d, kRegIcr, kIcrAssertRst);
    usr::sleep_ms(ring, 1u); // SCSI-2 requires >= 25 us RST pulse
    reg_wr(d, kRegIcr, 0x00u);
    (void)reg_rd(d, kRegResetIrq);
    usr::sleep_ms(ring, 250u); // Allow targets to settle after bus reset
}

bool ncr5380_probe_chip(const Ncr5380Hba& d) {
    // Check that the register window is populated (not floating 0xFF) and TCR is writable
    reg_wr(d, kRegIcr, 0x00u);
    reg_wr(d, kRegMode, 0x00u);
    reg_wr(d, kRegStat, 0x00u);
    reg_wr(d, kRegTcr, 0x05u);
    const uint8_t t1 = reg_rd(d, kRegTcr) & 0x07u;
    reg_wr(d, kRegTcr, 0x02u);
    const uint8_t t2 = reg_rd(d, kRegTcr) & 0x07u;
    reg_wr(d, kRegTcr, 0x00u);
    (void)reg_rd(d, kRegResetIrq);
    return t1 == 0x05u && t2 == 0x02u;
}

bool ncr5380_select(abi::IoRing& ring, const Ncr5380Hba& d, uint8_t target) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (!poll_reg(ring, d, kRegStat, kSrBsy | kSrSel, 0x00u, kBusFreeTimeoutMs)) {
            ncr5380_reset_bus(ring, d);
            continue;
        }

        // TCR must be 0 so NCR5380 drives the data bus during arbitration/selection
        reg_wr(d, kRegTcr, 0x00u);
        reg_wr(d, kRegStat, 0x00u); // Disable reselection interrupts
        reg_wr(d, kRegData, d.id_mask);
        reg_wr(d, kRegMode, kMrArbitrate);

        if (!poll_reg(ring, d, kRegIcr, kIcrArbProg, kIcrArbProg, kSelectTimeoutMs)) {
            reg_wr(d, kRegMode, 0x00u);
            continue;
        }

        // SCSI-2 arbitration delay >= 2.4 us
        bus_delay_us(d, 3u);

        if ((reg_rd(d, kRegIcr) & kIcrArbLost) != 0u ||
            (reg_rd(d, kRegData) & d.id_higher_mask) != 0u ||
            (reg_rd(d, kRegIcr) & kIcrArbLost) != 0u) {
            reg_wr(d, kRegMode, 0x00u);
            continue;
        }

        // Won arbitration: assert SEL + BSY, wait bus clear + bus settle (>= 1.2 us)
        reg_wr(d, kRegIcr, static_cast<uint8_t>(kIcrAssertSel | kIcrAssertBsy));
        bus_delay_us(d, 2u);

        // Drive host ID | target ID on data bus and assert ATN for IDENTIFY message
        reg_wr(d, kRegData, static_cast<uint8_t>(d.id_mask | (1u << (target & 0x07u))));
        reg_wr(d, kRegIcr, static_cast<uint8_t>(kIcrAssertBsy | kIcrAssertData | kIcrAssertAtn | kIcrAssertSel));
        reg_wr(d, kRegMode, 0x00u);
        reg_wr(d, kRegStat, 0x00u);

        // Two deskew delays before releasing BSY
        bus_delay_us(d, 1u);
        reg_wr(d, kRegIcr, static_cast<uint8_t>(kIcrAssertData | kIcrAssertAtn | kIcrAssertSel));
        // Wait deskew delay so we don't sample our own falling BSY
        bus_delay_us(d, 1u);

        // Wait up to 250 ms for target to assert BSY
        if (!poll_reg(ring, d, kRegStat, kSrBsy, kSrBsy, kSelectTimeoutMs)) {
            reg_wr(d, kRegIcr, 0x00u);
            reg_wr(d, kRegData, 0x00u);
            return false; // No target at this ID
        }

        // Two deskew delays after detecting target BSY, then release SEL and DATA (keep ATN)
        bus_delay_us(d, 1u);
        reg_wr(d, kRegIcr, kIcrAssertAtn);
        return true;
    }

    reg_wr(d, kRegMode, 0x00u);
    reg_wr(d, kRegIcr, 0x00u);
    return false;
}

// Handshake a single byte in the current phase. Returns false on timeout or phase change before REQ.
bool ncr5380_xfer_byte(abi::IoRing& ring, const Ncr5380Hba& d, uint8_t phase,
                       uint8_t* byte, bool keep_atn, bool* phase_changed) {
    *phase_changed = false;

    // Wait for REQ asserted while BSY stays asserted
    uint8_t sr = 0u;
    bool ready = false;
    for (uint32_t i = 0; i < 1024u; ++i) {
        sr = reg_rd(d, kRegStat);
        if ((sr & kSrBsy) == 0u || (sr & kSrReq) != 0u) {
            ready = true;
            break;
        }
        cpu_relax();
    }
    if (!ready) {
        ready = wait_done(ring, nullptr, kIoTimeoutMs, [&] {
            sr = reg_rd(d, kRegStat);
            return (sr & kSrBsy) == 0u || (sr & kSrReq) != 0u;
        });
    }
    if (!ready) return false;
    if ((sr & kSrBsy) == 0u || (sr & kPhaseMask) != phase) {
        *phase_changed = true;
        return false;
    }

    const bool is_in = (phase & kSrIo) != 0u;
    if (!is_in) {
        reg_wr(d, kRegData, *byte);
        const uint8_t base_icr = static_cast<uint8_t>(kIcrAssertData | (keep_atn ? kIcrAssertAtn : 0u));
        reg_wr(d, kRegIcr, base_icr);
        reg_wr(d, kRegIcr, static_cast<uint8_t>(base_icr | kIcrAssertAck));
    } else {
        *byte = reg_rd(d, kRegData);
        reg_wr(d, kRegIcr, kIcrAssertAck);
    }

    // Wait for target to negate REQ
    if (!poll_reg(ring, d, kRegStat, kSrReq, 0x00u, kIoTimeoutMs)) return false;

    // Drop ACK (and keep ATN only if requested during multi-byte MSGOUT)
    reg_wr(d, kRegIcr, keep_atn ? kIcrAssertAtn : 0x00u);
    return true;
}

bool ncr5380_exec_cdb(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                      const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                      void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* d = reinterpret_cast<Ncr5380Hba*>(hba);
    if (out_status) *out_status = 0xFFu;
    if (!cdb || cdb_len == 0u || cdb_len > 12u) return false;

    if (!ncr5380_select(ring, *d, target)) return false;

    uint8_t scsi_status = 0xFFu;
    bool got_status = false;
    bool identified = false;
    bool timed_out = false;
    uint32_t data_done = 0u;

    for (int steps = 0; steps < 64; ++steps) {
        // Wait for REQ or bus-free (BSY deasserted)
        uint8_t sr = 0u;
        bool got_event = false;
        for (uint32_t i = 0; i < 1024u; ++i) {
            sr = reg_rd(*d, kRegStat);
            if ((sr & kSrBsy) == 0u || (sr & kSrReq) != 0u) {
                got_event = true;
                break;
            }
            cpu_relax();
        }
        if (!got_event) {
            got_event = wait_done(ring, nullptr, kIoTimeoutMs, [&] {
                sr = reg_rd(*d, kRegStat);
                return (sr & kSrBsy) == 0u || (sr & kSrReq) != 0u;
            });
        }
        if (!got_event) {
            timed_out = true;
            break;
        }
        if ((sr & kSrBsy) == 0u) break; // Target disconnected (bus free)

        const uint8_t phase = sr & kPhaseMask;
        reg_wr(*d, kRegTcr, phase_sr_to_tcr(phase));

        bool pchanged = false;
        if (phase == kPhaseMsgOut) {
            // Send 1-byte IDENTIFY (no disconnect) or NOP; drop ATN before ACK
            uint8_t msg = identified ? 0x08u : static_cast<uint8_t>(0x80u | (lun & 0x07u));
            identified = true;
            if (!ncr5380_xfer_byte(ring, *d, phase, &msg, false, &pchanged) && !pchanged) {
                timed_out = true;
                break;
            }
        } else if (phase == kPhaseCmdOut) {
            for (uint8_t i = 0; i < cdb_len; ++i) {
                uint8_t b = cdb[i];
                if (!ncr5380_xfer_byte(ring, *d, phase, &b, false, &pchanged)) {
                    if (!pchanged) timed_out = true;
                    break;
                }
            }
            if (timed_out) break;
        } else if (phase == kPhaseDataIn) {
            auto* dst = static_cast<uint8_t*>(buf);
            const uint32_t limit = buf_len + 4096u;
            for (uint32_t guard = 0; guard < limit; ++guard) {
                uint8_t b = 0u;
                if (!ncr5380_xfer_byte(ring, *d, phase, &b, false, &pchanged)) {
                    if (!pchanged) timed_out = true;
                    break;
                }
                if (dst && dir == ScsiDir::kIn && data_done < buf_len) dst[data_done] = b;
                ++data_done;
            }
            if (timed_out) break;
        } else if (phase == kPhaseDataOut) {
            const auto* src = static_cast<const uint8_t*>(buf);
            const uint32_t limit = buf_len + 4096u;
            for (uint32_t guard = 0; guard < limit; ++guard) {
                uint8_t b = (src && dir == ScsiDir::kOut && data_done < buf_len) ? src[data_done] : 0x00u;
                if (!ncr5380_xfer_byte(ring, *d, phase, &b, false, &pchanged)) {
                    if (!pchanged) timed_out = true;
                    break;
                }
                ++data_done;
            }
            if (timed_out) break;
        } else if (phase == kPhaseStatIn) {
            uint8_t st_byte = 0xFFu;
            if (!ncr5380_xfer_byte(ring, *d, phase, &st_byte, false, &pchanged)) {
                if (!pchanged) timed_out = true;
                break;
            }
            scsi_status = st_byte;
            got_status = true;
        } else if (phase == kPhaseMsgIn) {
            uint8_t msg = 0xFFu;
            if (!ncr5380_xfer_byte(ring, *d, phase, &msg, false, &pchanged)) {
                if (!pchanged) timed_out = true;
                break;
            }
            if (msg == 0x00u) {
                // Command Complete: wait briefly for target to release BSY
                (void)poll_reg(ring, *d, kRegStat, kSrBsy, 0x00u, 50u);
                break;
            }
        } else {
            break;
        }
    }

    reg_wr(*d, kRegIcr, 0x00u);
    reg_wr(*d, kRegTcr, 0x00u);
    reg_wr(*d, kRegMode, 0x00u);
    (void)reg_rd(*d, kRegResetIrq);

    if (timed_out) {
        usr::KlogLine(ring).s("m2-ncr5380: target timeout, resetting SCSI bus");
        ncr5380_reset_bus(ring, *d);
        return false;
    }

    if (out_status) *out_status = scsi_status;
    return got_status && (scsi_status == kScsiStatusGood);
}

void ncr5380_release(ScsiHba* hba, abi::IoRing& /*ring*/) {
    auto* d = reinterpret_cast<Ncr5380Hba*>(hba);
    reg_wr(*d, kRegIcr, 0x00u);
    reg_wr(*d, kRegMode, 0x00u);
    reg_wr(*d, kRegTcr, 0x00u);
    reg_wr(*d, kRegStat, 0x00u);
    (void)reg_rd(*d, kRegResetIrq);
    usr::destroy(d);
}

} // namespace

BlkDev* probe_m2_scsi(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va) return nullptr;
    usr::init_heap(&ring);
    auto* hba = usr::make<Ncr5380Hba>();
    if (!hba) return nullptr;

    Ncr5380Hba& d = *hba;
    d.mmio = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(dev.mmio_va));
    d.base.name          = "m2-ncr5380";
    d.base.max_targets   = 8u;
    d.base.host_id       = 7u;
    d.base.max_cmd_bytes = 4096u;
    d.base.max_dma_bytes = 4096u;
    d.base.exec_cdb      = ncr5380_exec_cdb;
    d.base.release       = ncr5380_release;
    d.id_mask            = static_cast<uint8_t>(1u << d.base.host_id);
    d.id_higher_mask     = static_cast<uint8_t>(~((1u << (d.base.host_id + 1u)) - 1u));

    if (!ncr5380_probe_chip(d)) {
        usr::destroy(hba);
        return nullptr;
    }

    ncr5380_reset_bus(ring, d);
    return attach_scsi_adapter(&d.base, ring);
}

} // namespace blk::scsi
