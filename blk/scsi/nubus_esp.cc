// NuBus PowerMac (PDM / Performa) and NeXT NCR53C9x ESP SCSI HBA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "scsi/scsi.h"
#include "usr/usr.h"

// Native NCR 53C9x / ESP Platform SCSI HBA Driver:
// - NuBus PowerMac PDM (6100/7100/8100): NCR53C94 (20 MHz) / 53CF94 (40 MHz), stride-16 regs, PIO + optional AMIC DMA
// - NuBus PowerMac Performa (5200/6200): NCR53C96 (16.5 MHz), stride-16 regs, PIO FIFO transfer
// - NeXT (Cube/Station/Turbo): NCR53C90/53C90A (20/25 MHz), stride-1 regs + NeXT SCSI control reg (+0x20), PIO transfer

namespace blk::scsi {

namespace {

// Logical NCR 53C9x ESP register indices (multiplied by reg_shift: 16 on NuBus, 1 on NeXT)
constexpr uint16_t kRegTcLow    = 0x00u; // rw: Transfer Count Low
constexpr uint16_t kRegTcMid    = 0x01u; // rw: Transfer Count Mid
constexpr uint16_t kRegFifo     = 0x02u; // rw: 16-byte FIFO Data
constexpr uint16_t kRegCmd      = 0x03u; // rw: Command
constexpr uint16_t kRegStat     = 0x04u; // ro: Status / wo: Bus ID
constexpr uint16_t kRegIntr     = 0x05u; // ro: Interrupt / wo: Selection Timeout
constexpr uint16_t kRegStep     = 0x06u; // ro: Sequence Step / wo: Sync Transfer Period
constexpr uint16_t kRegFifoFlg  = 0x07u; // ro: FIFO Flags / wo: Sync Offset
constexpr uint16_t kRegCfg1     = 0x08u; // rw: Configuration 1
constexpr uint16_t kRegClkConv  = 0x09u; // wo: Clock Conversion Factor
constexpr uint16_t kRegCfg2     = 0x0Bu; // rw: Configuration 2 (53C90A / 53C94 / 53C96)
constexpr uint16_t kRegCfg3     = 0x0Cu; // rw: Configuration 3 (53C94 / 53CF94 / 53C96)

// ESP Commands
constexpr uint8_t kCmdNop          = 0x00u;
constexpr uint8_t kCmdFlushFifo    = 0x01u;
constexpr uint8_t kCmdResetChip    = 0x02u;
constexpr uint8_t kCmdResetBus     = 0x03u;
constexpr uint8_t kCmdTransferInfo = 0x10u;
constexpr uint8_t kCmdInitComp     = 0x11u;
constexpr uint8_t kCmdMsgAccepted  = 0x12u;
constexpr uint8_t kCmdSelectAtn    = 0x42u;
constexpr uint8_t kCmdDmaBit       = 0x80u;

// ESP Status bits
constexpr uint8_t kStatPhaseMask   = 0x07u;
constexpr uint8_t kStatTcnt        = 0x10u;
constexpr uint8_t kStatIntr        = 0x80u;

// ESP Bus Phases (STAT & 0x07)
constexpr uint8_t kPhaseDataOut    = 0x00u;
constexpr uint8_t kPhaseDataIn     = 0x01u;
constexpr uint8_t kPhaseCmd        = 0x02u;
constexpr uint8_t kPhaseStatus     = 0x03u;
constexpr uint8_t kPhaseMsgOut     = 0x06u;
constexpr uint8_t kPhaseMsgIn      = 0x07u;

// ESP Interrupt bits
constexpr uint8_t kIntrDc          = 0x20u; // Disconnect / Selection timeout
constexpr uint8_t kIntrSr          = 0x80u; // SCSI bus reset detected

// ESP Config bits
constexpr uint8_t kCfg1SrrDisab    = 0x40u; // Disable SCSI reset reporting
constexpr uint8_t kCfg3Tem         = 0x01u; // Threshold-8 mode (53C94/53CF94)
constexpr uint8_t kCfg3Adma        = 0x02u; // Alternate DMA mode
constexpr uint8_t kCfg3Srb         = 0x04u; // Save residual byte
constexpr uint8_t kCfg3Fclk        = 0x08u; // Fast SCSI clock (>25 MHz on 53CF94)

// AMIC SCSI DMA control bits (PDM)
constexpr uint8_t kAmicDmaReset    = 0x01u;
constexpr uint8_t kAmicDmaRun      = 0x02u;
constexpr uint8_t kAmicDmaFlush    = 0x10u;
constexpr uint8_t kAmicDmaDir      = 0x40u; // 1 = Memory -> SCSI, 0 = SCSI -> Memory
constexpr uint8_t kAmicEspDmaCfg3  = kCfg3Tem | kCfg3Adma | kCfg3Srb;

// NeXT NCR53C90 external SCSI control register at +0x20
constexpr uint16_t kNextEspCtrl      = 0x20u;
constexpr uint8_t  kNextCtrlClk20Mhz = 0x80u;
constexpr uint8_t  kNextCtrlEnInt    = 0x20u;
constexpr uint8_t  kNextCtrlReset    = 0x02u;
constexpr uint8_t  kNextCtrlBase     = kNextCtrlClk20Mhz | kNextCtrlEnInt;

constexpr uint8_t  kEspFifoSize    = 16u;
constexpr uint32_t kEspMaxPioBytes = 65536u;
constexpr uint32_t kAmicBounceSize = 4096u;

enum class EspKind : uint8_t {
    kPdm,
    kPerforma,
    kNext,
};

struct NubusEspHba {
    ScsiHba           base{};
    volatile uint8_t* mmio = nullptr;
    volatile uint8_t* dma_base = nullptr; // Optional AMIC DMA base address reg (4 bytes BE)
    volatile uint8_t* dma_ctrl = nullptr; // Optional AMIC DMA control reg (1 byte)
    DmaMem            mem{};
    uint8_t*          bounce = nullptr;
    uint32_t          bounce_pa = 0;
    uint32_t          reg_stride = 16u;
    uint32_t          clock_hz = 20000000u;
    uint8_t           cfact = 4u;
    uint8_t           sel_timeo = 0x98u;
    uint8_t           cfg3_base = 0u;
    EspKind           kind = EspKind::kPdm;
};

inline void io_barrier() {
#if defined(__powerpc__) || defined(__PPC__)
    asm volatile("eieio" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

inline uint8_t reg_rd(const NubusEspHba& d, uint16_t reg) {
    const uint8_t v = d.mmio[static_cast<uint32_t>(reg) * d.reg_stride];
    io_barrier();
    return v;
}

inline void reg_wr(const NubusEspHba& d, uint16_t reg, uint8_t v) {
    io_barrier();
    d.mmio[static_cast<uint32_t>(reg) * d.reg_stride] = v;
    io_barrier();
}

inline void next_ctrl_wr(const NubusEspHba& d, uint8_t v) {
    io_barrier();
    d.mmio[kNextEspCtrl] = v;
    io_barrier();
}

void compute_clock_params(NubusEspHba& d, uint32_t raw_hz, uint32_t default_hz) {
    uint32_t hz = raw_hz;
    if (hz == 0u) hz = default_hz;
    else if (hz < 1000000u) hz *= 1000u; // Defensively handle kHz if passed

    uint32_t ccf = (hz + 4999999u) / 5000000u;
    if (ccf == 1u) ccf = 2u;
    if (hz <= 5000000u || ccf < 2u || ccf > 8u) {
        hz = 20000000u;
        ccf = 4u;
    }

    d.clock_hz = hz;
    d.cfact = (ccf == 8u) ? 0u : static_cast<uint8_t>(ccf);

    // Selection timeout = (250 ms * clock_hz) / (8192 * ccf)
    uint32_t timeo = (250u * (hz / 1000u)) / (8192u * ccf);
    if (timeo == 0u) timeo = 1u;
    if (timeo > 255u) timeo = 255u;
    d.sel_timeo = static_cast<uint8_t>(timeo);

    // 53CF94 (>25 MHz clock) needs FCLK in CFG3
    d.cfg3_base = (d.kind == EspKind::kPdm && hz > 25000000u) ? kCfg3Fclk : 0u;
}

bool amic_dma_wait_clear(abi::IoRing& ring, const NubusEspHba& d, uint8_t bits) {
    if (!d.dma_ctrl) return true;
    for (uint32_t i = 0; i < 4096u; ++i) {
        const uint8_t v = *d.dma_ctrl;
        io_barrier();
        if ((v & bits) == 0u) return true;
        cpu_relax();
    }
    return wait_done(ring, nullptr, 50u, [&] {
        const uint8_t v = *d.dma_ctrl;
        io_barrier();
        return (v & bits) == 0u;
    });
}

void amic_dma_stop(abi::IoRing& ring, const NubusEspHba& d) {
    if (!d.dma_ctrl) return;
    const uint8_t v = *d.dma_ctrl;
    io_barrier();
    *d.dma_ctrl = static_cast<uint8_t>(v & ~kAmicDmaRun);
    io_barrier();
    (void)amic_dma_wait_clear(ring, d, kAmicDmaRun);
}

void amic_dma_reset(abi::IoRing& ring, const NubusEspHba& d) {
    if (!d.dma_ctrl) return;
    io_barrier();
    *d.dma_ctrl = kAmicDmaReset;
    io_barrier();
    (void)amic_dma_wait_clear(ring, d, kAmicDmaRun);
}

// FIFO loopback presence test (essential on PDM where only 8100 has the second 53CF94)
bool esp_fifo_present(const NubusEspHba& d) {
    reg_wr(d, kRegCmd, kCmdFlushFifo);
    for (int i = 0; i < 64; ++i) (void)reg_rd(d, kRegStat);
    reg_wr(d, kRegFifo, 0x55u);
    reg_wr(d, kRegFifo, 0xAAu);
    const uint8_t cnt = reg_rd(d, kRegFifoFlg) & 0x1Fu;
    const uint8_t b0  = reg_rd(d, kRegFifo);
    const uint8_t b1  = reg_rd(d, kRegFifo);
    reg_wr(d, kRegCmd, kCmdFlushFifo);
    return cnt == 2u && b0 == 0x55u && b1 == 0xAAu;
}

void esp_reset(abi::IoRing& ring, const NubusEspHba& d, bool reset_bus) {
    if (d.kind == EspKind::kNext) {
        // Pulse NeXT external hardware reset and place glue logic in non-DMA PIO mode
        next_ctrl_wr(d, kNextCtrlClk20Mhz | kNextCtrlReset);
        for (int i = 0; i < 32; ++i) (void)reg_rd(d, kRegStat);
        next_ctrl_wr(d, kNextCtrlClk20Mhz);
        for (int i = 0; i < 32; ++i) (void)reg_rd(d, kRegStat);
        next_ctrl_wr(d, kNextCtrlBase);
    }
    if (d.dma_ctrl) amic_dma_reset(ring, d);

    reg_wr(d, kRegCmd, kCmdResetChip);
    reg_wr(d, kRegCmd, kCmdNop);
    reg_wr(d, kRegCfg1, static_cast<uint8_t>(kCfg1SrrDisab | (d.base.host_id & 0x07u)));
    reg_wr(d, kRegClkConv, d.cfact);
    if (d.kind != EspKind::kNext) {
        reg_wr(d, kRegCfg2, 0x00u);
        reg_wr(d, kRegCfg3, d.cfg3_base);
    }
    reg_wr(d, kRegStep, 0x05u);      // Transfer period (async default)
    reg_wr(d, kRegFifoFlg, 0x00u);   // Sync offset = 0 (asynchronous)
    reg_wr(d, kRegIntr, d.sel_timeo);
    reg_wr(d, kRegTcLow, 0x00u);
    reg_wr(d, kRegTcMid, 0x00u);
    reg_wr(d, kRegCmd, kCmdFlushFifo);

    if (reset_bus) {
        reg_wr(d, kRegCmd, kCmdResetBus);
        for (int i = 0; i < 64; ++i) (void)reg_rd(d, kRegStat);
    }
    (void)reg_rd(d, kRegIntr); // Clear any latched interrupt
}

bool esp_wait_intr(abi::IoRing& ring, const NubusEspHba& d, uint8_t* out_stat, uint8_t* out_intr) {
    // Fast inline poll avoids syscall overhead for byte-by-byte PIO transfers
    for (uint32_t i = 0; i < 1024u; ++i) {
        const uint8_t st = reg_rd(d, kRegStat);
        if ((st & kStatIntr) != 0u) {
            *out_stat = st;
            *out_intr = reg_rd(d, kRegIntr);
            return true;
        }
        cpu_relax();
    }

    uint8_t st = 0u;
    if (!wait_done(ring, nullptr, kIoTimeoutMs, [&] {
            st = reg_rd(d, kRegStat);
            return (st & kStatIntr) != 0u;
        })) {
        usr::KlogLine(ring).s(d.base.name).s(": no answer from target, resetting SCSI bus");
        esp_reset(ring, d, true);
        usr::sleep_ms(ring, 250u);
        return false;
    }
    *out_stat = st;
    *out_intr = reg_rd(d, kRegIntr);
    return true;
}

bool esp_amic_dma_xfer(abi::IoRing& ring, const NubusEspHba& d, bool to_mem,
                       uint8_t* buf, uint32_t len, uint8_t* st, uint8_t* ir) {
    if (!to_mem) {
        for (uint32_t i = 0; i < len; ++i) d.bounce[i] = buf[i];
        blk_mb();
    }

    amic_dma_reset(ring, d);
    d.dma_base[0] = static_cast<uint8_t>(d.bounce_pa >> 24);
    d.dma_base[1] = static_cast<uint8_t>(d.bounce_pa >> 16);
    d.dma_base[2] = static_cast<uint8_t>(d.bounce_pa >> 8);
    d.dma_base[3] = static_cast<uint8_t>(d.bounce_pa);
    io_barrier();
    *d.dma_ctrl = to_mem ? kAmicDmaRun : static_cast<uint8_t>(kAmicDmaDir | kAmicDmaRun);
    io_barrier();

    reg_wr(d, kRegCfg3, static_cast<uint8_t>(d.cfg3_base | kAmicEspDmaCfg3));
    reg_wr(d, kRegTcLow, static_cast<uint8_t>(len & 0xFFu));
    reg_wr(d, kRegTcMid, static_cast<uint8_t>((len >> 8) & 0xFFu));
    reg_wr(d, kRegCmd, static_cast<uint8_t>(kCmdTransferInfo | kCmdDmaBit));

    const bool ok = esp_wait_intr(ring, d, st, ir);
    if (!ok) {
        amic_dma_stop(ring, d);
        reg_wr(d, kRegCfg3, d.cfg3_base);
        return false;
    }

    if (to_mem) {
        // Flush partially filled 64-bit AMIC quadword to memory
        const uint8_t c = *d.dma_ctrl;
        io_barrier();
        *d.dma_ctrl = static_cast<uint8_t>(c | kAmicDmaFlush);
        io_barrier();
        (void)amic_dma_wait_clear(ring, d, kAmicDmaFlush);
        amic_dma_stop(ring, d);

        uint32_t resid = 0u;
        if ((*st & kStatTcnt) == 0u) {
            resid = static_cast<uint32_t>(reg_rd(d, kRegTcLow)) |
                    (static_cast<uint32_t>(reg_rd(d, kRegTcMid)) << 8);
        }
        if (resid > len) resid = len;
        uint32_t fifo = reg_rd(d, kRegFifoFlg) & 0x1Fu;
        const uint32_t moved = len - resid;
        if (fifo > moved) fifo = moved;
        uint32_t done = moved - fifo;

        blk_mb();
        const auto* src = reinterpret_cast<const volatile uint8_t*>(d.bounce);
        for (uint32_t i = 0; i < done; ++i) buf[i] = src[i];
        // Odd residual byte remains in ESP FIFO with 16-bit AMIC DMA
        while (done < moved) buf[done++] = reg_rd(d, kRegFifo);
    } else {
        amic_dma_stop(ring, d);
    }

    reg_wr(d, kRegCfg3, d.cfg3_base);
    return true;
}

bool esp_exec_cdb(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                  const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                  void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* d = reinterpret_cast<NubusEspHba*>(hba);
    if (out_status) *out_status = 0xFFu;
    if (!cdb || cdb_len == 0u || cdb_len > 12u || buf_len > kEspMaxPioBytes) return false;

    if (d->dma_ctrl) amic_dma_stop(ring, *d);
    if (d->kind == EspKind::kNext) next_ctrl_wr(*d, kNextCtrlBase);

    reg_wr(*d, kRegCmd, kCmdFlushFifo);
    reg_wr(*d, kRegStat, static_cast<uint8_t>(target & 0x07u));
    reg_wr(*d, kRegIntr, d->sel_timeo);

    // Push IDENTIFY (no disconnect: bit 6 = 0) + CDB into 16-byte ESP FIFO
    reg_wr(*d, kRegFifo, static_cast<uint8_t>(0x80u | (lun & 0x07u)));
    for (uint8_t i = 0; i < cdb_len; ++i) reg_wr(*d, kRegFifo, cdb[i]);
    reg_wr(*d, kRegCmd, kCmdSelectAtn);

    uint8_t st = 0u, ir = 0u;
    if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
    if ((ir & (kIntrDc | kIntrSr)) != 0u) return false; // No target (selection timeout) or bus reset

    uint8_t scsi_status = 0xFFu;
    bool got_status = false;
    uint32_t data_done = 0u;

    for (int steps = 0; steps < 64; ++steps) {
        const uint8_t phase = st & kStatPhaseMask;
        if (phase == kPhaseDataIn) {
            auto* dst = static_cast<uint8_t*>(buf);
            if (d->dma_base && d->bounce && dir == ScsiDir::kIn && dst &&
                data_done < buf_len && (buf_len - data_done) <= kAmicBounceSize) {
                const uint32_t chunk = buf_len - data_done;
                if (!esp_amic_dma_xfer(ring, *d, true, dst + data_done, chunk, &st, &ir)) return false;
                data_done += chunk;
            } else {
                // Non-DMA 16-byte ESP FIFO PIO DATA IN
                const uint32_t limit = buf_len + 4096u;
                for (uint32_t guard = 0; (st & kStatPhaseMask) == kPhaseDataIn && guard < limit; ++guard) {
                    reg_wr(*d, kRegCmd, kCmdTransferInfo);
                    if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
                    const uint8_t fcnt = reg_rd(*d, kRegFifoFlg) & 0x1Fu;
                    for (uint8_t i = 0; i < fcnt; ++i) {
                        const uint8_t b = reg_rd(*d, kRegFifo);
                        if (dst && dir == ScsiDir::kIn && data_done < buf_len) dst[data_done] = b;
                        ++data_done;
                    }
                    if ((ir & (kIntrDc | kIntrSr)) != 0u) break;
                }
            }
            if ((ir & (kIntrDc | kIntrSr)) != 0u) break;
        } else if (phase == kPhaseDataOut) {
            const auto* src = static_cast<const uint8_t*>(buf);
            if (d->dma_base && d->bounce && dir == ScsiDir::kOut && src &&
                data_done < buf_len && (buf_len - data_done) <= kAmicBounceSize) {
                const uint32_t chunk = buf_len - data_done;
                if (!esp_amic_dma_xfer(ring, *d, false, const_cast<uint8_t*>(src + data_done), chunk, &st, &ir)) {
                    return false;
                }
                data_done += chunk;
            } else {
                // Non-DMA 16-byte ESP FIFO PIO DATA OUT (up to 16 bytes per TI command)
                const uint32_t limit = buf_len + 4096u;
                for (uint32_t guard = 0; (st & kStatPhaseMask) == kPhaseDataOut && guard < limit; ++guard) {
                    const uint8_t fcnt = reg_rd(*d, kRegFifoFlg) & 0x1Fu;
                    const uint8_t space = (fcnt < kEspFifoSize) ? static_cast<uint8_t>(kEspFifoSize - fcnt) : 0u;
                    if (space > 0u) {
                        if (src && dir == ScsiDir::kOut && data_done < buf_len) {
                            uint32_t rem = buf_len - data_done;
                            uint8_t chunk = (rem < space) ? static_cast<uint8_t>(rem) : space;
                            for (uint8_t i = 0; i < chunk; ++i) reg_wr(*d, kRegFifo, src[data_done++]);
                        } else {
                            reg_wr(*d, kRegFifo, 0x00u);
                            ++data_done;
                        }
                    }
                    reg_wr(*d, kRegCmd, kCmdTransferInfo);
                    if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
                    if ((ir & (kIntrDc | kIntrSr)) != 0u) break;
                }
            }
            if ((ir & (kIntrDc | kIntrSr)) != 0u) break;
        } else if (phase == kPhaseCmd) {
            // Fallback if target requested COMMAND phase separately after selection
            reg_wr(*d, kRegCmd, kCmdFlushFifo);
            for (uint8_t i = 0; i < cdb_len; ++i) reg_wr(*d, kRegFifo, cdb[i]);
            reg_wr(*d, kRegCmd, kCmdTransferInfo);
            if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
            if ((ir & (kIntrDc | kIntrSr)) != 0u) break;
        } else if (phase == kPhaseMsgOut) {
            reg_wr(*d, kRegCmd, kCmdFlushFifo);
            reg_wr(*d, kRegFifo, 0x08u); // NOP message
            reg_wr(*d, kRegCmd, kCmdTransferInfo);
            if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
            if ((ir & (kIntrDc | kIntrSr)) != 0u) break;
        } else if (phase == kPhaseStatus) {
            // Initiator Command Complete reads Status + Command Complete MsgIn into FIFO
            reg_wr(*d, kRegCmd, kCmdFlushFifo);
            reg_wr(*d, kRegCmd, kCmdInitComp);
            if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
            const uint8_t fcnt = reg_rd(*d, kRegFifoFlg) & 0x1Fu;
            if (fcnt >= 1u) {
                scsi_status = reg_rd(*d, kRegFifo);
                got_status = true;
            }
            if (fcnt >= 2u) {
                (void)reg_rd(*d, kRegFifo); // Message In (0x00 Command Complete)
                reg_wr(*d, kRegCmd, kCmdMsgAccepted);
                (void)esp_wait_intr(ring, *d, &st, &ir);
                break;
            }
            if ((st & kStatPhaseMask) == kPhaseMsgIn && (ir & kIntrDc) == 0u) continue;
            reg_wr(*d, kRegCmd, kCmdMsgAccepted);
            (void)esp_wait_intr(ring, *d, &st, &ir);
            break;
        } else if (phase == kPhaseMsgIn) {
            reg_wr(*d, kRegCmd, kCmdTransferInfo);
            if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
            uint8_t msg = 0xFFu;
            const uint8_t fcnt = reg_rd(*d, kRegFifoFlg) & 0x1Fu;
            for (uint8_t i = 0; i < fcnt; ++i) {
                const uint8_t b = reg_rd(*d, kRegFifo);
                if (i == 0u) msg = b;
            }
            reg_wr(*d, kRegCmd, kCmdMsgAccepted);
            if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
            if ((ir & (kIntrDc | kIntrSr)) != 0u || msg == 0x00u) break;
        } else {
            break;
        }
    }

    if (out_status) *out_status = scsi_status;
    return got_status && (scsi_status == kScsiStatusGood);
}

void esp_release(ScsiHba* hba, abi::IoRing& ring) {
    auto* d = reinterpret_cast<NubusEspHba*>(hba);
    esp_reset(ring, *d, false);
    d->mem.free(ring);
    usr::destroy(d);
}

BlkDev* probe_esp_common(abi::IoRing& ring, const abi::PlatformDevInfo& dev,
                         EspKind kind, const char* name, uint32_t stride, uint32_t default_hz) {
    if (!dev.mmio_va) return nullptr;
    usr::init_heap(&ring);
    auto* hba = usr::make<NubusEspHba>();
    if (!hba) return nullptr;

    NubusEspHba& d = *hba;
    d.mmio       = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(dev.mmio_va));
    d.reg_stride = stride;
    d.kind       = kind;
    d.base.name          = name;
    d.base.max_targets   = 8u;
    d.base.host_id       = 7u;
    d.base.max_cmd_bytes = 4096u;
    d.base.max_dma_bytes = 4096u;
    d.base.exec_cdb      = esp_exec_cdb;
    d.base.release       = esp_release;

    compute_clock_params(d, dev.clock_hz, default_hz);

    if (kind == EspKind::kNext) {
        // Release external reset before FIFO presence check
        next_ctrl_wr(d, kNextCtrlClk20Mhz | kNextCtrlReset);
        for (int i = 0; i < 32; ++i) (void)reg_rd(d, kRegStat);
        next_ctrl_wr(d, kNextCtrlBase);
    }

    if (!esp_fifo_present(d)) {
        usr::destroy(hba);
        return nullptr;
    }

    // Optional AMIC DMA if the platform mapping includes the AMIC DMA registers (0x50F32000+)
    if (kind == EspKind::kPdm) {
        const bool is_fast_ch = (d.clock_hz > 25000000u);
        const uint32_t dma_base_off = is_fast_ch ? 0x21004u : 0x22000u;
        const uint32_t dma_ctrl_off = is_fast_ch ? 0x21009u : 0x22008u;
        if (dev.mmio_size > dma_ctrl_off && d.mem.alloc(ring, kAmicBounceSize, kDma32)) {
            d.dma_base  = d.mmio + dma_base_off;
            d.dma_ctrl  = d.mmio + dma_ctrl_off;
            d.bounce    = reinterpret_cast<uint8_t*>(d.mem.va);
            d.bounce_pa = static_cast<uint32_t>(d.mem.pa);
            d.base.dma32 = true;
        }
    }

    esp_reset(ring, d, true);
    usr::sleep_ms(ring, 250u); // Allow targets to settle after SCSI bus reset

    return attach_scsi_adapter(&d.base, ring);
}

} // namespace

BlkDev* probe_pdm_esp(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    return probe_esp_common(ring, dev, EspKind::kPdm, "pdm-esp", 16u, 20000000u);
}

BlkDev* probe_performa_esp(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    return probe_esp_common(ring, dev, EspKind::kPerforma, "performa-esp", 16u, 16500000u);
}

BlkDev* probe_next_esp(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    return probe_esp_common(ring, dev, EspKind::kNext, "next-esp", 1u, 20000000u);
}

} // namespace blk::scsi
