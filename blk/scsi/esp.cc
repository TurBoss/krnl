// NCR/AMD 53C9x Classic ESP SCSI HBA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "scsi/scsi.h"
#include "usr/usr.h"

// Native Classic NCR 53C9x / ESP HBA Driver:
// - PCI AMD Am53C974 PCscsi / Tekram DC-390 (1022:2020, BAR0 I/O: ESP regs at 0x00..0x3F stride 4, PCscsi DMA at 0x40..0x5F)
// - Platform MMIO NCR 53C9x / Sun4m SBus ESP (MMIO regs at 0x00..0x3F stride 4, PIO FIFO transfers)

namespace blk::scsi {

namespace {

// Classic ESP register offsets (4-byte stride on Am53C974 and Sun4m SBus ESP)
constexpr uint16_t kEspTclo    = 0x00;
constexpr uint16_t kEspTcmid   = 0x04;
constexpr uint16_t kEspFifo    = 0x08;
constexpr uint16_t kEspCmd     = 0x0C;
constexpr uint16_t kEspStat    = 0x10; // read: STAT, write: BUSID
constexpr uint16_t kEspIntr    = 0x14; // read: INTR, write: SEL_TIMEOUT
constexpr uint16_t kEspSyncp   = 0x18;
constexpr uint16_t kEspFifoFlg = 0x1C; // read: FIFO_FLAGS, write: SYNCO
constexpr uint16_t kEspCfg1    = 0x20;
constexpr uint16_t kEspClkConv = 0x24;
constexpr uint16_t kEspCfg2    = 0x2C;
constexpr uint16_t kEspCfg3    = 0x30;
constexpr uint16_t kEspTchi    = 0x38;

// Am53C974 PCscsi DMA engine registers (32-bit I/O, PCI variant only)
constexpr uint16_t kDmaCmd     = 0x40;
constexpr uint16_t kDmaStc     = 0x44;
constexpr uint16_t kDmaSpa     = 0x48;

// ESP commands
constexpr uint8_t kCmdNop          = 0x00u;
constexpr uint8_t kCmdFlushFifo    = 0x01u;
constexpr uint8_t kCmdResetChip    = 0x02u;
constexpr uint8_t kCmdResetBus     = 0x03u;
constexpr uint8_t kCmdTransferInfo = 0x10u;
constexpr uint8_t kCmdInitComp     = 0x11u;
constexpr uint8_t kCmdMsgAccepted  = 0x12u;
constexpr uint8_t kCmdSelectAtn    = 0x42u;
constexpr uint8_t kCmdDmaBit       = 0x80u;

struct EspHba {
    ScsiHba           base;
    volatile uint8_t* mmio = nullptr;
    uint16_t          io = 0;
    DmaMem            mem;
    uint8_t*          dma = nullptr;
    uint32_t          dma_pa = 0;
};

#if defined(__x86_64__) || defined(__i386__)
inline uint8_t inb(uint16_t port) {
    uint8_t v = 0;
    asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline void outb(uint16_t port, uint8_t v) {
    asm volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}
inline void outl(uint16_t port, uint32_t v) {
    asm volatile("outl %0, %1" : : "a"(v), "Nd"(port));
}
#endif

inline uint8_t reg_rd(const EspHba& d, uint16_t off) {
    if (d.mmio) return d.mmio[off];
#if defined(__x86_64__) || defined(__i386__)
    return inb(static_cast<uint16_t>(d.io + off));
#else
    return 0;
#endif
}

inline void reg_wr(const EspHba& d, uint16_t off, uint8_t v) {
    if (d.mmio) {
        d.mmio[off] = v;
        return;
    }
#if defined(__x86_64__) || defined(__i386__)
    outb(static_cast<uint16_t>(d.io + off), v);
#else
    (void)v;
#endif
}

inline void dma_wr(const EspHba& d, uint16_t off, uint32_t v) {
#if defined(__x86_64__) || defined(__i386__)
    if (!d.mmio) outl(static_cast<uint16_t>(d.io + off), v);
#else
    (void)d; (void)off; (void)v;
#endif
}

// Resets chip and SCSI bus, which ends a command and its DMA
void esp_reset(const EspHba& d) {
    dma_wr(d, kDmaCmd, 0x00u);
    reg_wr(d, kEspCmd, kCmdResetChip);
    reg_wr(d, kEspCmd, kCmdNop);
    reg_wr(d, kEspCfg1, 0x47u);    // Disable SCSI reset intr + host ID 7
    reg_wr(d, kEspClkConv, 0x02u); // 40 MHz clock factor
    reg_wr(d, kEspCfg2, 0x40u);    // SCSI-2 features
    reg_wr(d, kEspCfg3, 0x00u);
    reg_wr(d, kEspSyncp, 0x05u);
    reg_wr(d, kEspFifoFlg, 0x00u); // Async transfer
    reg_wr(d, kEspCmd, kCmdResetBus);
    (void)reg_rd(d, kEspIntr);
}

bool esp_wait_intr(abi::IoRing& ring, const EspHba& d, uint8_t* out_stat, uint8_t* out_intr) {
    uint8_t st = 0;
    if (!wait_done(ring, nullptr, kIoTimeoutMs, [&] { return ((st = reg_rd(d, kEspStat)) & 0x80u) != 0u; })) {
        usr::KlogLine(ring).s("esp-scsi: no answer from the disk, resetting the bus");
        esp_reset(d);
        usr::sleep_ms(ring, 250u); // targets may take that long to accept a selection
        return false;
    }
    *out_stat = st;
    *out_intr = reg_rd(d, kEspIntr);
    return true;
}

bool esp_exec_cdb(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                  const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                  void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* d = reinterpret_cast<EspHba*>(hba);
    if (!cdb || cdb_len == 0u || cdb_len > 12u || buf_len > 4096u) return false;

    dma_wr(*d, kDmaCmd, 0x00u); // Idle DMA
    reg_wr(*d, kEspCmd, kCmdFlushFifo);
    reg_wr(*d, kEspStat, target & 0x07u);
    reg_wr(*d, kEspIntr, 0x99u); // Selection timeout

    // Push IDENTIFY message + CDB into 16-byte ESP FIFO
    reg_wr(*d, kEspFifo, static_cast<uint8_t>(0x80u | (lun & 0x07u)));
    for (uint8_t i = 0; i < cdb_len; ++i) {
        reg_wr(*d, kEspFifo, cdb[i]);
    }
    reg_wr(*d, kEspCmd, kCmdSelectAtn);

    uint8_t st = 0, ir = 0;
    if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
    if ((ir & 0x20u) != 0u) return false; // Disconnected / selection timeout (no target)

    uint8_t scsi_status = 0xFFu;
    bool got_status = false;

    for (int steps = 0; steps < 16; ++steps) {
        const uint8_t phase = st & 0x07u;
        if (phase == 0u || phase == 1u) {
            if (!d->mmio) {
                // DATA OUT (0) or DATA IN (1) via Am53C974 PCscsi DMA
                if (buf_len == 0u || !buf) break;
                if (phase == 0u && dir == ScsiDir::kOut) {
                    const auto* src = static_cast<const uint8_t*>(buf);
                    for (uint32_t i = 0; i < buf_len; ++i) d->dma[i] = src[i];
                    blk_mb();
                }
                const uint32_t dir_bit = (phase == 1u) ? 0x80u : 0x00u;
                dma_wr(*d, kDmaCmd, dir_bit | 0x00u); // IDLE
                dma_wr(*d, kDmaStc, buf_len);
                dma_wr(*d, kDmaSpa, d->dma_pa);

                reg_wr(*d, kEspTclo,  static_cast<uint8_t>(buf_len & 0xFFu));
                reg_wr(*d, kEspTcmid, static_cast<uint8_t>((buf_len >> 8) & 0xFFu));
                reg_wr(*d, kEspTchi,  static_cast<uint8_t>((buf_len >> 16) & 0xFFu));
                reg_wr(*d, kEspCmd,   static_cast<uint8_t>(kCmdTransferInfo | kCmdDmaBit));
                dma_wr(*d, kDmaCmd,   dir_bit | 0x03u); // START DMA

                if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
                dma_wr(*d, kDmaCmd, 0x00u);
                blk_mb();
                if (phase == 1u && dir == ScsiDir::kIn) {
                    auto* dst = static_cast<uint8_t*>(buf);
                    const auto* src = reinterpret_cast<const volatile uint8_t*>(d->dma);
                    for (uint32_t i = 0; i < buf_len; ++i) dst[i] = src[i];
                }
            } else if (phase == 1u) {
                // DATA IN via non-DMA PIO FIFO
                auto* dst = static_cast<uint8_t*>(buf);
                uint32_t done = 0;
                while ((st & 0x07u) == 1u) {
                    reg_wr(*d, kEspCmd, kCmdTransferInfo);
                    if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
                    const uint8_t fcnt = reg_rd(*d, kEspFifoFlg) & 0x1Fu;
                    for (uint8_t i = 0; i < fcnt; ++i) {
                        const uint8_t b = reg_rd(*d, kEspFifo);
                        if (dst && dir == ScsiDir::kIn && done < buf_len) dst[done] = b;
                        ++done;
                    }
                    if ((ir & 0x20u) != 0u) break;
                }
            } else {
                // DATA OUT via non-DMA PIO FIFO
                const auto* src = static_cast<const uint8_t*>(buf);
                uint32_t done = 0;
                while ((st & 0x07u) == 0u) {
                    const uint8_t b = (src && dir == ScsiDir::kOut && done < buf_len) ? src[done] : 0u;
                    ++done;
                    reg_wr(*d, kEspFifo, b);
                    reg_wr(*d, kEspCmd, kCmdTransferInfo);
                    if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
                    if ((ir & 0x20u) != 0u) break;
                }
            }
            if ((ir & 0x20u) != 0u) break;
        } else if (phase == 3u) {
            // STATUS phase -> INIT_CMD_COMPLETE reads Status + MsgIn into FIFO
            reg_wr(*d, kEspCmd, kCmdFlushFifo);
            reg_wr(*d, kEspCmd, kCmdInitComp);
            if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
            const uint8_t fcnt = reg_rd(*d, kEspFifoFlg) & 0x1Fu;
            if (fcnt >= 1u) {
                scsi_status = reg_rd(*d, kEspFifo);
                got_status = true;
            }
            if (fcnt >= 2u) (void)reg_rd(*d, kEspFifo); // MsgIn (0x00 Command Complete)
            reg_wr(*d, kEspCmd, kCmdMsgAccepted);
            (void)esp_wait_intr(ring, *d, &st, &ir);
            break;
        } else if (phase == 7u) {
            // MSG IN phase
            reg_wr(*d, kEspCmd, kCmdTransferInfo);
            if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
            (void)reg_rd(*d, kEspFifo);
            reg_wr(*d, kEspCmd, kCmdMsgAccepted);
            if (!esp_wait_intr(ring, *d, &st, &ir)) return false;
            if ((ir & 0x20u) != 0u) break;
        } else {
            break;
        }
    }

    if (out_status) *out_status = scsi_status;
    return got_status && (scsi_status == kScsiStatusGood);
}

void esp_release(ScsiHba* hba, abi::IoRing& ring) {
    auto* d = reinterpret_cast<EspHba*>(hba);
    esp_reset(*d);
    d->mem.free(ring);
    usr::destroy(d);
}

} // namespace

BlkDev* probe_esp_platform(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va) return nullptr;
    usr::init_heap(&ring);
    auto* hba = usr::make<EspHba>();
    if (!hba) return nullptr;
    EspHba& d = *hba;
    d.mmio = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(dev.mmio_va));

    esp_reset(d);

    d.base.name        = "esp-scsi";
    d.base.max_targets = 8u;
    d.base.host_id     = 7u;
    d.base.exec_cdb    = esp_exec_cdb;
    d.base.release     = esp_release;
    return attach_scsi_adapter(&d.base, ring);
}

#if defined(__x86_64__) || defined(__i386__)
BlkDev* probe_esp_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (pinfo.vendor != 0x1022u || pinfo.device != 0x2020u) return nullptr;
    if (abi::pci_bar_port(pinfo, 0) == 0u) return nullptr;

    usr::init_heap(&ring);
    auto* hba = usr::make<EspHba>();
    if (!hba) return nullptr;
    EspHba& d = *hba;
    d.io = static_cast<uint16_t>(abi::pci_bar_port(pinfo, 0) & 0xFFFCu);

    if (!d.mem.alloc(ring, 4096u, kDma32)) { // bounce buffer
        usr::destroy(hba);
        return nullptr;
    }
    d.dma    = reinterpret_cast<uint8_t*>(d.mem.va);
    d.dma_pa = static_cast<uint32_t>(d.mem.pa);

    esp_reset(d);
    usr::pci_dma_on(ring, pinfo);

    d.base.name        = "esp-scsi";
    d.base.max_targets = 8u;
    d.base.host_id     = 7u;
    d.base.exec_cdb    = esp_exec_cdb;
    d.base.release     = esp_release;
    return attach_scsi_adapter(&d.base, ring);
}
#else
BlkDev* probe_esp_pci(abi::IoRing& /*ring*/, const abi::PciDevInfo& /*pinfo*/) {
    return nullptr;
}
#endif

} // namespace blk::scsi
