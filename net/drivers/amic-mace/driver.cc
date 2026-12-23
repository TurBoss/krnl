// Apple NuBus PowerMac PDM Am79C940 MACE Ethernet driver (PIO + AMIC DMA)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "common/klog.h"
#include "drivers/nic.h"

// Am79C940 MACE (Medium Access Control for Ethernet) controller as used on
// NuBus Power Macintosh PDM systems (6100, 7100, 8100).
// Supports stride-16 MACE registers at dev.mmio_va with full AMIC DMA ring
// operation when the AMIC DMA register window is included in dev.mmio_va,
// and direct MACE FIFO PIO operation when only the MACE block is mapped.

namespace net {
namespace {

// Am79C940 MACE registers (byte-wide, 16-byte stride)
constexpr uintptr_t kRegRcvFifo   = 0x000u; // Receive FIFO
constexpr uintptr_t kRegXmtFifo   = 0x010u; // Transmit FIFO
constexpr uintptr_t kRegXmtFc     = 0x020u; // Transmit Frame Control
constexpr uintptr_t kRegXmtFs     = 0x030u; // Transmit Frame Status
constexpr uintptr_t kRegXmtRc     = 0x040u; // Transmit Retry Count
constexpr uintptr_t kRegRcvFc     = 0x050u; // Receive Frame Control
constexpr uintptr_t kRegRcvFs     = 0x060u; // Receive Frame Status (4-byte sequence)
constexpr uintptr_t kRegFifoFc    = 0x070u; // FIFO Frame Count
constexpr uintptr_t kRegIr        = 0x080u; // Interrupt Register (clear on read)
constexpr uintptr_t kRegImr       = 0x090u; // Interrupt Mask Register (1 = masked)
constexpr uintptr_t kRegPr        = 0x0A0u; // Poll Register
constexpr uintptr_t kRegBiucc     = 0x0B0u; // Bus Interface Unit Config Control
constexpr uintptr_t kRegFifocc    = 0x0C0u; // FIFO Config Control
constexpr uintptr_t kRegMaccc     = 0x0D0u; // MAC Config Control
constexpr uintptr_t kRegPlscc     = 0x0E0u; // Physical Layer Signalling Config Control
constexpr uintptr_t kRegChipIdLo  = 0x100u; // Chip ID LSB
constexpr uintptr_t kRegChipIdHi  = 0x110u; // Chip ID MSB
constexpr uintptr_t kRegIac       = 0x120u; // Internal Address Config
constexpr uintptr_t kRegLadrf     = 0x140u; // Logical Address Filter (8 bytes)
constexpr uintptr_t kRegPadr      = 0x150u; // Physical Address (6 bytes)
constexpr uintptr_t kRegMpc       = 0x180u; // Missed Packet Count (clear on read)
constexpr uintptr_t kRegRntpc     = 0x1A0u; // Runt Packet Count (clear on read)
constexpr uintptr_t kRegRcvcc     = 0x1B0u; // Receive Collision Count (clear on read)
constexpr uintptr_t kRegUtr       = 0x1D0u; // User Test Register
constexpr uint32_t  kMaceMinSize  = 0x200u;

// XMTFC bits
constexpr uint8_t kXmtFcAutoPad   = 0x01u;

// PR bits
constexpr uint8_t kPrXmtSv        = 0x80u;
constexpr uint8_t kPrTdtReq       = 0x40u;
constexpr uint8_t kPrRdtReq       = 0x20u;

// IR / IMR bits
constexpr uint8_t kIrRcvInt       = 0x02u;
constexpr uint8_t kIrXmtInt       = 0x01u;

// BIUCC bits
constexpr uint8_t kBiuccXmtsp64   = 0x20u;
constexpr uint8_t kBiuccSwRst     = 0x01u;

// FIFOCC bits
constexpr uint8_t kFifoccXmtFw16  = 0x40u;
constexpr uint8_t kFifoccRcvFw64  = 0x20u;
constexpr uint8_t kFifoccXmtFwu   = 0x08u;
constexpr uint8_t kFifoccRcvFwu   = 0x04u;

// MACCC bits
constexpr uint8_t kMacccProm      = 0x80u;
constexpr uint8_t kMacccEnXmt     = 0x02u;
constexpr uint8_t kMacccEnRcv     = 0x01u;

// PLSCC bits
constexpr uint8_t kPlsccPortAui   = 0x00u;

// IAC bits
constexpr uint8_t kIacAddrChg     = 0x80u;
constexpr uint8_t kIacPhyAddr     = 0x04u;
constexpr uint8_t kIacLogAddr     = 0x02u;

// UTR bits
constexpr uint8_t kUtrRtrd        = 0x40u;

// RCVFS status bits
constexpr uint16_t kRsCountMask   = 0x0FFFu;

// Chip revision with broken ADDRCHG handshaking
constexpr uint16_t kBrokenAddrChgRev = 0x0941u;

// AMIC DMA register offsets relative to MACE base (0x50F0A000) when the full
// AMIC I/O window is mapped (>= 0x29000 bytes).
constexpr uintptr_t kAmicDmaBaseOff = 0x27000u; // 0x50F31000: 256 KiB DMA base (BE32)
constexpr uintptr_t kAmicTxDmaOff   = 0x27C20u; // 0x50F31C20: TX DMA control/status
constexpr uintptr_t kAmicRxDmaOff   = 0x28028u; // 0x50F32028: RX DMA control/status block
constexpr uint32_t  kAmicWindowMin  = 0x29000u;

// AMIC Ethernet DMA registers relative to rxdma (0x50F32028)
constexpr uintptr_t kDmaRcvCs       = 0x00u;
constexpr uintptr_t kDmaRcvHp       = 0x08u;
constexpr uintptr_t kDmaRcvTp       = 0x0Cu;
constexpr uintptr_t kDmaXmtBcHi(uint32_t set) { return 0x1Cu + 0x10u * set; }
constexpr uintptr_t kDmaXmtBcLo(uint32_t set) { return 0x1Du + 0x10u * set; }

// AMIC DMA control/status bits
constexpr uint8_t kDmaIf            = 0x80u;
constexpr uint8_t kDmaOverrun       = 0x40u;
constexpr uint8_t kDmaIe            = 0x08u;
constexpr uint8_t kDmaRun           = 0x02u;
constexpr uint8_t kDmaRst           = 0x01u;

// AMIC 256 KiB DMA buffer area layout (must be 256 KiB aligned)
constexpr uint32_t kAmicDmaSize     = 0x40000u; // 256 KiB
constexpr uint32_t kAmicRxOff       = 0x00000u;
constexpr uint32_t kAmicRxSize      = 0x0C000u; // 192 x 256-byte pages
constexpr uint32_t kAmicTxOff       = 0x14000u;
constexpr uint32_t kRxPageSize      = 256u;
constexpr uint32_t kRxHdrSize       = 8u;
constexpr uint32_t kTxSet           = 1u;       // Only set 1 used (MkLinux reports lockups with both)
constexpr uint32_t kTxSetSize       = 0x800u;

struct NicAmicMace {
    NicDev base{};
    uintptr_t mace_base = 0;
    uintptr_t dma_base_reg = 0;
    uintptr_t txdma = 0;
    uintptr_t rxdma = 0;

    bool use_dma = false;
    bool irq_claimed = false;
    bool promisc = false;
    bool rx_overrun = false;
    bool tx_active = false;
    uint16_t chipid = 0;

    uint8_t* dma_rx_cpu = nullptr;
    uint8_t* dma_tx_cpu = nullptr;
    uint32_t rx_pages = 0;

    uint8_t rx_copy[1536]{};
    uint8_t tx_pad[1536]{};

    inline uint8_t r8(uintptr_t off) const {
        return *reinterpret_cast<const volatile uint8_t*>(mace_base + off);
    }
    inline void w8(uintptr_t off, uint8_t v) const {
        *reinterpret_cast<volatile uint8_t*>(mace_base + off) = v;
        nic_mb();
    }
    inline uint8_t dma_r8(uintptr_t addr) const {
        return *reinterpret_cast<const volatile uint8_t*>(addr);
    }
    inline void dma_w8(uintptr_t addr, uint8_t v) const {
        *reinterpret_cast<volatile uint8_t*>(addr) = v;
        nic_mb();
    }
};

inline uint8_t bitrev8(uint8_t v) {
    v = static_cast<uint8_t>(((v & 0xF0u) >> 4) | ((v & 0x0Fu) << 4));
    v = static_cast<uint8_t>(((v & 0xCCu) >> 2) | ((v & 0x33u) << 2));
    return static_cast<uint8_t>(((v & 0xAAu) >> 1) | ((v & 0x55u) << 1));
}

bool mace_read_prom(uintptr_t prom_va, uint8_t mac[6]) {
    constexpr uintptr_t kPromStride = 0x10u;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 8u; ++i) {
        const uint8_t v = bitrev8(*reinterpret_cast<const volatile uint8_t*>(prom_va + 1u + i * kPromStride));
        if (i < 6u) mac[i] = v;
        sum ^= v;
    }
    return sum == 0xFFu && nic_mac_valid(mac);
}

void mace_read_padr(const NicAmicMace& d, uint8_t mac[6]) {
    if (d.chipid == kBrokenAddrChgRev) {
        d.w8(kRegIac, kIacPhyAddr);
    } else {
        d.w8(kRegIac, kIacAddrChg | kIacPhyAddr);
        for (uint32_t i = 0; i < 2000u && (d.r8(kRegIac) & kIacAddrChg) != 0u; ++i) nic_mb();
    }
    for (uint32_t i = 0; i < 6u; ++i) mac[i] = d.r8(kRegPadr);
    if (d.chipid != kBrokenAddrChgRev) d.w8(kRegIac, 0u);
}

void mace_load_addr(const NicAmicMace& d, uint8_t which, const uint8_t* bytes, uint32_t n) {
    if (d.chipid == kBrokenAddrChgRev) {
        d.w8(kRegIac, which);
    } else {
        d.w8(kRegIac, static_cast<uint8_t>(kIacAddrChg | which));
        for (uint32_t i = 0; i < 2000u && (d.r8(kRegIac) & kIacAddrChg) != 0u; ++i) nic_mb();
    }
    const uintptr_t reg = (which == kIacPhyAddr) ? kRegPadr : kRegLadrf;
    for (uint32_t i = 0; i < n; ++i) d.w8(reg, bytes[i]);
    if (d.chipid != kBrokenAddrChgRev) d.w8(kRegIac, 0u);
}

uint8_t mace_maccc_val(const NicAmicMace& d) {
    return static_cast<uint8_t>(kMacccEnXmt | kMacccEnRcv | (d.promisc ? kMacccProm : 0u));
}

void mace_reset(NicAmicMace& d) {
    if (d.use_dma) {
        d.dma_w8(d.rxdma + kDmaRcvCs, kDmaRst);
        d.dma_w8(d.txdma, kDmaRst);
    }
    d.w8(kRegMaccc, 0u);
    d.w8(kRegBiucc, kBiuccSwRst);
    for (uint32_t i = 0; i < 20000u && (d.r8(kRegBiucc) & kBiuccSwRst) != 0u; ++i) nic_mb();
    d.w8(kRegImr, 0xFFu);
    (void)d.r8(kRegIr);
    d.rx_overrun = false;
    d.tx_active = false;
}

void mace_rx_reset_dma(NicAmicMace& d) {
    const uint8_t maccc = d.r8(kRegMaccc);
    d.w8(kRegMaccc, static_cast<uint8_t>(maccc & ~kMacccEnRcv));
    d.dma_w8(d.rxdma + kDmaRcvCs, kDmaRst);
    d.w8(kRegFifocc, static_cast<uint8_t>((d.r8(kRegFifocc) & ~kFifoccXmtFwu) | kFifoccRcvFwu));
    d.dma_w8(d.rxdma + kDmaRcvCs, kDmaIf | kDmaOverrun);
    d.dma_w8(d.rxdma + kDmaRcvTp, d.dma_r8(d.rxdma + kDmaRcvHp));
    d.rx_overrun = false;
    d.w8(kRegMaccc, maccc);
    d.dma_w8(d.rxdma + kDmaRcvCs, static_cast<uint8_t>(kDmaRun | (d.irq_claimed ? kDmaIe : 0u)));
}

void mace_hw_init(NicAmicMace& d) {
    mace_reset(d);

    d.w8(kRegUtr, kUtrRtrd);
    d.w8(kRegBiucc, kBiuccXmtsp64);
    d.w8(kRegXmtFc, kXmtFcAutoPad);
    d.w8(kRegRcvFc, 0u);
    d.w8(kRegFifocc, kFifoccXmtFw16 | kFifoccRcvFw64 | kFifoccXmtFwu | kFifoccRcvFwu);
    d.w8(kRegPlscc, kPlsccPortAui);

    mace_load_addr(d, kIacPhyAddr, d.base.mac, 6u);
    static constexpr uint8_t kAllMulti[8] = {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu};
    mace_load_addr(d, kIacLogAddr, kAllMulti, 8u);

    if (d.use_dma) {
        d.dma_w8(d.rxdma + kDmaRcvCs, kDmaIf | kDmaOverrun);
        d.dma_w8(d.txdma, kDmaIf);
        d.dma_w8(d.rxdma + kDmaRcvTp, d.dma_r8(d.rxdma + kDmaRcvHp));
        d.rx_overrun = false;
        d.dma_w8(d.rxdma + kDmaRcvCs, static_cast<uint8_t>(kDmaRun | (d.irq_claimed ? kDmaIe : 0u)));
    }

    d.w8(kRegMaccc, mace_maccc_val(d));
    if (d.irq_claimed) {
        // In DMA mode receive is signalled by AMIC RX DMA; in PIO mode unmask RX/TX IRQs.
        d.w8(kRegImr, d.use_dma ? kIrRcvInt : static_cast<uint8_t>(~(kIrRcvInt | kIrXmtInt)));
    } else {
        d.w8(kRegImr, 0xFFu);
    }
}

void mace_drain_tx_status(const NicAmicMace& d) {
    // MACE holds status of up to two frames; always read XMTRC before XMTFS.
    for (uint32_t i = 0; i < 4u && (d.r8(kRegPr) & kPrXmtSv) != 0u; ++i) {
        (void)d.r8(kRegXmtRc);
        (void)d.r8(kRegXmtFs);
    }
}

void amic_mace_tx_poll(NicDev* self) {
    auto* d = reinterpret_cast<NicAmicMace*>(self);
    if (d->use_dma && d->tx_active) {
        const uint8_t cs = d->dma_r8(d->txdma);
        if ((cs & kDmaIf) != 0u || (cs & kDmaRun) == 0u) {
            d->dma_w8(d->txdma, kDmaIf);
            d->dma_w8(d->rxdma + kDmaXmtBcHi(kTxSet), 0u);
            d->dma_w8(d->rxdma + kDmaXmtBcLo(kTxSet), 0u);
            d->tx_active = false;
        }
    }
    mace_drain_tx_status(*d);
}

void amic_mace_tx_frame(NicDev* self, abi::IoRing& /*ring*/, const uint8_t* frame, size_t len) {
    auto* d = reinterpret_cast<NicAmicMace*>(self);
    if (!frame || len == 0u || len > 1514u) return;

    if (d->use_dma) {
        if (d->tx_active) {
            for (uint32_t spin = 0; spin < 200000u; ++spin) {
                const uint8_t cs = d->dma_r8(d->txdma);
                if ((cs & kDmaIf) != 0u || (cs & kDmaRun) == 0u) {
                    d->dma_w8(d->txdma, kDmaIf);
                    d->dma_w8(d->rxdma + kDmaXmtBcHi(kTxSet), 0u);
                    d->dma_w8(d->rxdma + kDmaXmtBcLo(kTxSet), 0u);
                    d->tx_active = false;
                    break;
                }
                nic_mb();
            }
            if (d->tx_active) {
                d->dma_w8(d->txdma, kDmaRst);
                d->tx_active = false;
            }
        }

        const uint32_t send_len = nic_copy_pad_tx(d->dma_tx_cpu + kTxSet * kTxSetSize, frame, len);
        nic_dma_wmb();
        d->dma_w8(d->rxdma + kDmaXmtBcHi(kTxSet), static_cast<uint8_t>((send_len >> 8) & 0xFFu));
        d->dma_w8(d->rxdma + kDmaXmtBcLo(kTxSet), static_cast<uint8_t>(send_len & 0xFFu));
        d->tx_active = true;
        d->dma_w8(d->txdma, static_cast<uint8_t>(kDmaRun | (d->irq_claimed ? kDmaIe : 0u)));
        return;
    }

    // MACE FIFO PIO transmit path
    const uint32_t send_len = nic_copy_pad_tx(d->tx_pad, frame, len);
    for (uint32_t i = 0; i < send_len; ++i) {
        for (uint32_t spin = 0; spin < 50000u && (d->r8(kRegPr) & kPrTdtReq) == 0u; ++spin) {
            nic_mb();
        }
        d->w8(kRegXmtFifo, d->tx_pad[i]);
    }
    for (uint32_t spin = 0; spin < 100000u && (d->r8(kRegPr) & kPrXmtSv) == 0u; ++spin) {
        nic_mb();
    }
    mace_drain_tx_status(*d);
}

bool amic_mace_rx_has_pending(const NicDev* self) {
    const auto* d = reinterpret_cast<const NicAmicMace*>(self);
    nic_dma_rmb();
    if (d->use_dma) {
        const uint8_t cs = d->dma_r8(d->rxdma + kDmaRcvCs);
        const uint8_t tp = d->dma_r8(d->rxdma + kDmaRcvTp);
        const uint8_t hp = d->dma_r8(d->rxdma + kDmaRcvHp);
        return tp != hp || (cs & kDmaOverrun) != 0u;
    }
    const uint8_t fifofc = d->r8(kRegFifoFc);
    return ((fifofc >> 4) & 0x0Fu) != 0u || (d->r8(kRegPr) & kPrRdtReq) != 0u;
}

bool amic_mace_rx_pop(NicDev* self, const volatile uint8_t** frame_out, uint32_t* len_out, uint32_t* token_out) {
    auto* d = reinterpret_cast<NicAmicMace*>(self);
    nic_dma_rmb();

    if (d->use_dma) {
        const uint32_t ring_bytes = d->rx_pages * kRxPageSize;
        const uint8_t cs = d->dma_r8(d->rxdma + kDmaRcvCs);
        bool full = false;
        if ((cs & kDmaOverrun) != 0u && !d->rx_overrun) {
            d->rx_overrun = true;
            full = true;
        }

        uint32_t tail = d->dma_r8(d->rxdma + kDmaRcvTp);
        while (full || tail != d->dma_r8(d->rxdma + kDmaRcvHp)) {
            full = false;
            if (tail >= d->rx_pages) {
                mace_rx_reset_dma(*d);
                return false;
            }
            const uint32_t off = tail * kRxPageSize;
            const uint16_t status = abi::be16_to_cpu(*reinterpret_cast<const volatile uint16_t*>(d->dma_rx_cpu + off));
            const uint32_t raw_len = status & kRsCountMask;
            if ((status & ~kRsCountMask) != 0u || raw_len < 18u || raw_len > 1522u) {
                mace_rx_reset_dma(*d);
                return false;
            }

            const uint32_t payload_len = raw_len - 4u; // Strip 4-byte FCS
            const uint32_t data_off = off + kRxHdrSize;
            const uint32_t first = (payload_len < (ring_bytes - data_off)) ? payload_len : (ring_bytes - data_off);
            for (uint32_t i = 0; i < first; ++i) {
                d->rx_copy[i] = static_cast<const volatile uint8_t*>(d->dma_rx_cpu)[data_off + i];
            }
            for (uint32_t i = first; i < payload_len; ++i) {
                d->rx_copy[i] = static_cast<const volatile uint8_t*>(d->dma_rx_cpu)[i - first];
            }

            const uint32_t pages = (kRxHdrSize + raw_len + kRxPageSize - 1u) / kRxPageSize;
            const uint32_t next_tail = (tail + pages) % d->rx_pages;

            *frame_out = d->rx_copy;
            *len_out = payload_len;
            *token_out = next_tail;
            return true;
        }

        if (d->rx_overrun) {
            d->rx_overrun = false;
            const uint8_t ovr = static_cast<uint8_t>(d->dma_r8(d->rxdma + kDmaRcvCs) & kDmaOverrun);
            d->dma_w8(d->rxdma + kDmaRcvCs, static_cast<uint8_t>(ovr | kDmaRun | (d->irq_claimed ? kDmaIe : 0u)));
        }
        return false;
    }

    // MACE FIFO PIO receive path
    if (!amic_mace_rx_has_pending(self)) return false;

    uint32_t count = 0;
    while (count < sizeof(d->rx_copy) && (d->r8(kRegPr) & kPrRdtReq) != 0u) {
        d->rx_copy[count++] = d->r8(kRegRcvFifo);
    }

    // Read 4-byte MACE Receive Frame Status sequence (RCVCNT[7:0], STATUS|RCVCNT[11:8], RNTPC, RCVCC).
    const uint8_t s0 = d->r8(kRegRcvFs);
    const uint8_t s1 = d->r8(kRegRcvFs);
    (void)d->r8(kRegRcvFs);
    (void)d->r8(kRegRcvFs);
    const uint16_t status = static_cast<uint16_t>(s0) | (static_cast<uint16_t>(s1) << 8);
    const uint32_t raw_len = status & kRsCountMask;
    const uint32_t frame_bytes = (raw_len >= 18u && raw_len <= count) ? raw_len : count;

    if ((status & ~kRsCountMask) != 0u || frame_bytes < 18u || frame_bytes > 1522u) {
        return false;
    }

    *frame_out = d->rx_copy;
    *len_out = frame_bytes - 4u; // Strip 4-byte FCS
    *token_out = 0u;
    return true;
}

void amic_mace_rx_repost(NicDev* self, uint32_t token) {
    auto* d = reinterpret_cast<NicAmicMace*>(self);
    if (!d->use_dma) return;
    if (token < d->rx_pages) {
        d->dma_w8(d->rxdma + kDmaRcvTp, static_cast<uint8_t>(token));
    }
    if (d->rx_overrun && d->dma_r8(d->rxdma + kDmaRcvTp) == d->dma_r8(d->rxdma + kDmaRcvHp)) {
        d->rx_overrun = false;
        const uint8_t ovr = static_cast<uint8_t>(d->dma_r8(d->rxdma + kDmaRcvCs) & kDmaOverrun);
        d->dma_w8(d->rxdma + kDmaRcvCs, static_cast<uint8_t>(ovr | kDmaRun | (d->irq_claimed ? kDmaIe : 0u)));
    }
}

void amic_mace_ack_irq(NicDev* self) {
    auto* d = reinterpret_cast<NicAmicMace*>(self);
    (void)d->r8(kRegIr);
    (void)d->r8(kRegMpc);
    (void)d->r8(kRegRntpc);
    (void)d->r8(kRegRcvcc);
    mace_drain_tx_status(*d);

    if (d->use_dma) {
        const uint8_t rcs = d->dma_r8(d->rxdma + kDmaRcvCs);
        if ((rcs & kDmaIf) != 0u) {
            d->dma_w8(d->rxdma + kDmaRcvCs,
                      static_cast<uint8_t>(kDmaIf | (rcs & kDmaRun) | (d->irq_claimed ? kDmaIe : 0u)));
        }
        amic_mace_tx_poll(self);
    }
}

bool amic_mace_link_up(NicDev* /*self*/) {
    // AAUI transceiver port provides no hardware link indication.
    return true;
}

int32_t amic_mace_set_promisc(NicDev* self, abi::IoRing& /*ring*/, bool on) {
    auto* d = reinterpret_cast<NicAmicMace*>(self);
    d->promisc = on;
    d->w8(kRegMaccc, mace_maccc_val(*d));
    const bool actual = (d->r8(kRegMaccc) & kMacccProm) != 0u;
    return actual == on ? abi::kErrOk : abi::kErrIo;
}

void amic_mace_stop(NicDev* self, abi::IoRing& /*ring*/) {
    auto* d = reinterpret_cast<NicAmicMace*>(self);
    mace_reset(*d);
}

} // namespace

NicDev* probe_amic_mace(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va || dev.mmio_size < kMaceMinSize) return nullptr;

    NicProbe<NicAmicMace> probe(ring);
    if (!probe.dev) return nullptr;
    NicAmicMace& d = *probe.dev;

    d.mace_base = static_cast<uintptr_t>(dev.mmio_va);
    d.chipid = static_cast<uint16_t>((static_cast<uint16_t>(d.r8(kRegChipIdHi)) << 8) | d.r8(kRegChipIdLo));
    if (d.chipid == 0xFFFFu) return nullptr;

    // Determine MAC address: platform dev.mac -> MACE PADR (preserved before reset) -> fallback.
    bool have_mac = false;
    if (nic_mac_valid(dev.mac)) {
        for (uint32_t i = 0; i < 6u; ++i) d.base.mac[i] = dev.mac[i];
        have_mac = true;
    }
    if (!have_mac) {
        uint8_t padr[6]{};
        mace_read_padr(d, padr);
        if (nic_mac_valid(padr)) {
            for (uint32_t i = 0; i < 6u; ++i) d.base.mac[i] = padr[i];
            have_mac = true;
        }
    }
    if (!have_mac) {
        // Check if an optional PROM window was placed immediately after MACE (+0x200).
        if (dev.mmio_size >= 0x280u && mace_read_prom(d.mace_base + 0x200u, d.base.mac)) {
            have_mac = true;
        }
    }
    if (!have_mac) {
        nic_set_fallback_mac(d.base.mac, 0x40u);
    }

    // Enable AMIC DMA ring if the AMIC DMA register window is mapped inside dev.mmio_va.
    if (dev.mmio_size >= kAmicWindowMin) {
        uint64_t raw_pa = 0;
        const uintptr_t raw_va = nic_dma_alloc(&d.base, ring, kAmicDmaSize * 2u, &raw_pa, kDma32);
        if (raw_va != 0u) {
            const uint64_t aligned_pa = (raw_pa + (kAmicDmaSize - 1u)) & ~static_cast<uint64_t>(kAmicDmaSize - 1u);
            const uintptr_t aligned_va = raw_va + static_cast<uintptr_t>(aligned_pa - raw_pa);

            d.dma_base_reg = d.mace_base + kAmicDmaBaseOff;
            d.txdma = d.mace_base + kAmicTxDmaOff;
            d.rxdma = d.mace_base + kAmicRxDmaOff;

            // Program the 256 KiB aligned AMIC DMA base address byte-wise (big-endian).
            const uint32_t base32 = static_cast<uint32_t>(aligned_pa);
            for (uint32_t i = 0; i < 4u; ++i) {
                d.dma_w8(d.dma_base_reg + i, static_cast<uint8_t>(base32 >> (24u - 8u * i)));
            }

            d.dma_rx_cpu = reinterpret_cast<uint8_t*>(aligned_va + kAmicRxOff);
            d.dma_tx_cpu = reinterpret_cast<uint8_t*>(aligned_va + kAmicTxOff);
            d.rx_pages = kAmicRxSize / kRxPageSize;
            d.use_dma = true;
        }
    }

    d.irq_claimed = dev.irq != 0u && nic_claim_irq(&d.base, ring, dev.irq);
    mace_hw_init(d);

    d.base.name = "amic-mace";
    d.base.rx_ring_size = d.use_dma ? d.rx_pages : 16u;
    d.base.tx_frame = amic_mace_tx_frame;
    d.base.tx_poll = amic_mace_tx_poll;
    d.base.rx_has_pending = amic_mace_rx_has_pending;
    d.base.rx_pop = amic_mace_rx_pop;
    d.base.rx_repost = amic_mace_rx_repost;
    d.base.ack_irq = amic_mace_ack_irq;
    d.base.link_up = amic_mace_link_up;
    d.base.set_promisc = amic_mace_set_promisc;
    d.base.stop = amic_mace_stop;

    usr::KlogLine(ring).s("amic-mace: MACE ").x(d.chipid, 4).s(d.use_dma ? " (AMIC DMA)" : " (FIFO PIO)");
    return probe.done();
}

} // namespace net
