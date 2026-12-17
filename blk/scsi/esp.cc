// NCR/AMD 53C9x Classic ESP SCSI HBA driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "scsi/scsi.h"

// Native Classic NCR 53C9x / ESP + AMD Am53C974 PCscsi / Tekram DC-390 HBA Driver
// (PCI 1022:2020, BAR0 I/O: ESP regs at 0x00..0x3F stride 4, PCscsi DMA at 0x40..0x5F).

namespace blk::scsi {

#if defined(__x86_64__) || defined(__i386__)
namespace {

// Classic ESP register offsets (4-byte stride on Am53C974)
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

// Am53C974 PCscsi DMA engine registers (32-bit I/O)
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
    ScsiHba  base;
    uint16_t io = 0;
    uint8_t* dma = nullptr;
    uint32_t dma_pa = 0;
};

EspHba g_esp{};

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

bool esp_wait_intr(uint16_t io, uint8_t* out_stat, uint8_t* out_intr) {
    for (uint32_t spin = 0; spin < 500000u; ++spin) {
        const uint8_t st = inb(static_cast<uint16_t>(io + kEspStat));
        if ((st & 0x80u) != 0u) {
            const uint8_t ir = inb(static_cast<uint16_t>(io + kEspIntr));
            if (out_stat) *out_stat = st;
            if (out_intr) *out_intr = ir;
            return true;
        }
    }
    return false;
}

bool esp_exec_cdb(ScsiHba* hba, abi::IoRing& /*ring*/, uint8_t target, uint8_t lun,
                  const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                  void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* d = reinterpret_cast<EspHba*>(hba);
    if (!cdb || cdb_len == 0u || cdb_len > 12u || buf_len > 4096u) return false;
    const uint16_t io = d->io;

    outl(static_cast<uint16_t>(io + kDmaCmd), 0x00u); // Idle DMA
    outb(static_cast<uint16_t>(io + kEspCmd), kCmdFlushFifo);
    outb(static_cast<uint16_t>(io + kEspStat), target & 0x07u);
    outb(static_cast<uint16_t>(io + kEspIntr), 0x99u); // Selection timeout

    // Push IDENTIFY message + CDB into 16-byte ESP FIFO
    outb(static_cast<uint16_t>(io + kEspFifo), static_cast<uint8_t>(0x80u | (lun & 0x07u)));
    for (uint8_t i = 0; i < cdb_len; ++i) {
        outb(static_cast<uint16_t>(io + kEspFifo), cdb[i]);
    }
    outb(static_cast<uint16_t>(io + kEspCmd), kCmdSelectAtn);

    uint8_t st = 0, ir = 0;
    if (!esp_wait_intr(io, &st, &ir)) return false;
    if ((ir & 0x20u) != 0u) return false; // Disconnected / selection timeout (no target)

    uint8_t scsi_status = 0xFFu;
    bool got_status = false;

    for (int steps = 0; steps < 16; ++steps) {
        const uint8_t phase = st & 0x07u;
        if (phase == 0u || phase == 1u) {
            // DATA OUT (0) or DATA IN (1) via Am53C974 PCscsi DMA
            if (buf_len == 0u || !buf) break;
            if (phase == 0u && dir == ScsiDir::kOut) {
                const auto* src = static_cast<const uint8_t*>(buf);
                for (uint32_t i = 0; i < buf_len; ++i) d->dma[i] = src[i];
                blk_mb();
            }
            const uint32_t dir_bit = (phase == 1u) ? 0x80u : 0x00u;
            outl(static_cast<uint16_t>(io + kDmaCmd), dir_bit | 0x00u); // IDLE
            outl(static_cast<uint16_t>(io + kDmaStc), buf_len);
            outl(static_cast<uint16_t>(io + kDmaSpa), d->dma_pa);

            outb(static_cast<uint16_t>(io + kEspTclo),  static_cast<uint8_t>(buf_len & 0xFFu));
            outb(static_cast<uint16_t>(io + kEspTcmid), static_cast<uint8_t>((buf_len >> 8) & 0xFFu));
            outb(static_cast<uint16_t>(io + kEspTchi),  static_cast<uint8_t>((buf_len >> 16) & 0xFFu));
            outb(static_cast<uint16_t>(io + kEspCmd),   static_cast<uint8_t>(kCmdTransferInfo | kCmdDmaBit));
            outl(static_cast<uint16_t>(io + kDmaCmd),   dir_bit | 0x03u); // START DMA

            if (!esp_wait_intr(io, &st, &ir)) {
                outl(static_cast<uint16_t>(io + kDmaCmd), 0x00u);
                return false;
            }
            outl(static_cast<uint16_t>(io + kDmaCmd), 0x00u);
            blk_mb();
            if (phase == 1u && dir == ScsiDir::kIn) {
                auto* dst = static_cast<uint8_t*>(buf);
                const auto* src = reinterpret_cast<const volatile uint8_t*>(d->dma);
                for (uint32_t i = 0; i < buf_len; ++i) dst[i] = src[i];
            }
            if ((ir & 0x20u) != 0u) break;
        } else if (phase == 3u) {
            // STATUS phase -> INIT_CMD_COMPLETE reads Status + MsgIn into FIFO
            outb(static_cast<uint16_t>(io + kEspCmd), kCmdFlushFifo);
            outb(static_cast<uint16_t>(io + kEspCmd), kCmdInitComp);
            if (!esp_wait_intr(io, &st, &ir)) return false;
            const uint8_t fcnt = inb(static_cast<uint16_t>(io + kEspFifoFlg)) & 0x1Fu;
            if (fcnt >= 1u) {
                scsi_status = inb(static_cast<uint16_t>(io + kEspFifo));
                got_status = true;
            }
            if (fcnt >= 2u) (void)inb(static_cast<uint16_t>(io + kEspFifo)); // MsgIn (0x00 Command Complete)
            outb(static_cast<uint16_t>(io + kEspCmd), kCmdMsgAccepted);
            (void)esp_wait_intr(io, &st, &ir);
            break;
        } else if (phase == 7u) {
            // MSG IN phase
            outb(static_cast<uint16_t>(io + kEspCmd), kCmdTransferInfo);
            if (!esp_wait_intr(io, &st, &ir)) return false;
            (void)inb(static_cast<uint16_t>(io + kEspFifo));
            outb(static_cast<uint16_t>(io + kEspCmd), kCmdMsgAccepted);
            if (!esp_wait_intr(io, &st, &ir)) return false;
            if ((ir & 0x20u) != 0u) break;
        } else {
            break;
        }
    }

    if (out_status) *out_status = scsi_status;
    return got_status && (scsi_status == kScsiStatusGood);
}

} // namespace

BlkDev* probe_esp_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (pinfo.vendor != 0x1022u || pinfo.device != 0x2020u) return nullptr;
    if (abi::pci_bar_port(pinfo, 0) == 0u) return nullptr;

    EspHba& d = g_esp;
    d = EspHba{};
    d.io = static_cast<uint16_t>(abi::pci_bar_port(pinfo, 0) & 0xFFFCu);

    // Allocate 4 KiB contiguous <4 GiB DMA bounce buffer
    uint64_t pa = 0;
    const uintptr_t va = blk_dma_va_base();
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, 4096u, 0, 127);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    if (usr::ring_call(ring, sqe) != 0 || pa == 0 || pa + 4096u > 0xFFFFFFFFULL) return nullptr;
    d.dma    = reinterpret_cast<uint8_t*>(va);
    d.dma_pa = static_cast<uint32_t>(pa);

    // Reset ESP chip & SCSI bus
    outl(static_cast<uint16_t>(d.io + kDmaCmd), 0x00u);
    outb(static_cast<uint16_t>(d.io + kEspCmd), kCmdResetChip);
    usr::pci_dma_on(ring, pinfo);
    outb(static_cast<uint16_t>(d.io + kEspCmd), kCmdNop);
    outb(static_cast<uint16_t>(d.io + kEspCfg1), 0x47u);    // Disable SCSI reset intr + host ID 7
    outb(static_cast<uint16_t>(d.io + kEspClkConv), 0x02u); // 40 MHz clock factor
    outb(static_cast<uint16_t>(d.io + kEspCfg2), 0x40u);    // SCSI-2 features
    outb(static_cast<uint16_t>(d.io + kEspCfg3), 0x00u);
    outb(static_cast<uint16_t>(d.io + kEspSyncp), 0x05u);
    outb(static_cast<uint16_t>(d.io + kEspFifoFlg), 0x00u); // Async transfer
    outb(static_cast<uint16_t>(d.io + kEspCmd), kCmdResetBus);
    (void)inb(static_cast<uint16_t>(d.io + kEspIntr));

    d.base.name        = "esp-scsi";
    d.base.max_targets = 8u;
    d.base.host_id     = 7u;
    d.base.exec_cdb    = esp_exec_cdb;
    return attach_scsi_disk(&d.base, ring);
}
#else
BlkDev* probe_esp_pci(abi::IoRing& /*ring*/, const abi::PciDevInfo& /*pinfo*/) {
    return nullptr;
}
#endif

} // namespace blk::scsi
