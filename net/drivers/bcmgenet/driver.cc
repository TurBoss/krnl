// Broadcom GENET v5 Gigabit Ethernet driver (Raspberry Pi 4B / BCM2711)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "common/klog.h"
#include "drivers/nic.h"

namespace net {
namespace {

// GENET v5 register offsets (BCM2711 base 0xFD580000, 64 KiB)
constexpr uint32_t kSysRevCtrl        = 0x0000u;
constexpr uint32_t kSysPortCtrl       = 0x0004u;
constexpr uint32_t kSysRbufFlushCtrl  = 0x0008u;
constexpr uint32_t kSysTbufFlushCtrl  = 0x000Cu;
constexpr uint32_t kExtRgmiiOobCtrl   = 0x008Cu;

constexpr uint32_t kIntrl2Stat        = 0x0200u;
constexpr uint32_t kIntrl2Clear       = 0x0208u;
constexpr uint32_t kIntrl2MaskSet     = 0x0210u;
constexpr uint32_t kIntrl2MaskClear   = 0x0214u;
constexpr uint32_t kIrqRxDmaDone      = 1u << 13;

constexpr uint32_t kRbufCtrl          = 0x0300u;
constexpr uint32_t kRbufTbufSizeCtrl  = 0x03B4u;

constexpr uint32_t kUmacBase          = 0x0800u;
constexpr uint32_t kUmacCmd           = kUmacBase + 0x008u;
constexpr uint32_t kUmacMac0          = kUmacBase + 0x00Cu;
constexpr uint32_t kUmacMac1          = kUmacBase + 0x010u;
constexpr uint32_t kUmacMaxFrameLen   = kUmacBase + 0x014u;
constexpr uint32_t kUmacMibCtrl       = kUmacBase + 0x580u;
constexpr uint32_t kUmacMdioCmd       = kUmacBase + 0x614u;

constexpr uint32_t kCmdTxEn           = 1u << 0;
constexpr uint32_t kCmdRxEn           = 1u << 1;
constexpr uint32_t kCmdSpeedShift     = 2u;
constexpr uint32_t kCmdPromisc        = 1u << 4;
constexpr uint32_t kCmdPadEn          = 1u << 5;
constexpr uint32_t kCmdSwReset        = 1u << 13;
constexpr uint32_t kCmdLclLoop        = 1u << 15;
constexpr uint32_t kCmdRxPauseIgn     = 1u << 28;
constexpr uint32_t kCmdTxPauseIgn     = 1u << 29;

constexpr uint32_t kMdioStartBusy     = 1u << 29;
constexpr uint32_t kMdioReadFail      = 1u << 28;
constexpr uint32_t kMdioRd            = 2u << 26;

// Default Ring 16 descriptors & ring control (GENET v5: 12-byte descriptors)
constexpr uint32_t kRdmaDescBase      = 0x2000u;
constexpr uint32_t kRdmaRing16        = 0x3000u; // 0x2000 + 0x0C00 + 16 * 0x40
constexpr uint32_t kRdmaGlobal        = 0x3040u; // 0x2000 + 0x1040

constexpr uint32_t kTdmaDescBase      = 0x4000u;
constexpr uint32_t kTdmaRing16        = 0x5000u; // 0x4000 + 0x0C00 + 16 * 0x40
constexpr uint32_t kTdmaGlobal        = 0x5040u; // 0x4000 + 0x1040

// Ring register offsets (relative to Ring 16 base)
constexpr uint32_t kRingWritePtr      = 0x00u; // RDMA: write ptr; TDMA: read ptr
constexpr uint32_t kRingIdxA          = 0x08u; // RDMA: prod_index; TDMA: cons_index
constexpr uint32_t kRingIdxB          = 0x0Cu; // RDMA: cons_index; TDMA: prod_index
constexpr uint32_t kRingBufSize       = 0x10u;
constexpr uint32_t kRingStartAddr     = 0x14u;
constexpr uint32_t kRingEndAddr       = 0x1Cu;
constexpr uint32_t kRingMbufThresh    = 0x24u;
constexpr uint32_t kRingFlowOrXon     = 0x28u;
constexpr uint32_t kRingPtrB          = 0x2Cu; // RDMA: read ptr; TDMA: write ptr

constexpr uint32_t kDmaDescLenShift   = 16u;
constexpr uint32_t kDmaDescLenMask    = 0x0FFFu;
constexpr uint32_t kDmaEop            = 1u << 13;
constexpr uint32_t kDmaSop            = 1u << 14;
constexpr uint32_t kDmaTxAppendCrc    = 1u << 6;
constexpr uint32_t kDmaTxQtagMask     = 0x3Fu << 7;
constexpr uint32_t kDmaRxErrMask      = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4);

constexpr uint32_t kRxCount           = 64u;
constexpr uint32_t kTxCount           = 32u;
constexpr uint32_t kBufBytes          = 2048u;
constexpr uint32_t kPhyAddr           = 1u; // BCM54213PE on Raspberry Pi 4B

struct GenetDma {
    alignas(64) uint8_t rx[kRxCount][kBufBytes];
    alignas(64) uint8_t tx[kTxCount][kBufBytes];
};

struct Genet {
    NicDev base;
    volatile uint32_t* regs;
    GenetDma* dma;
    uint64_t dma_pa;
    uint32_t rx_cons;
    uint32_t tx_prod;

    uint32_t r32(uint32_t off) const { return abi::le32_to_cpu(regs[off / 4u]); }
    void w32(uint32_t off, uint32_t v) { regs[off / 4u] = abi::cpu_to_le32(v); }
};

Genet& self(NicDev* n) { return *reinterpret_cast<Genet*>(n); }
const Genet& self(const NicDev* n) { return *reinterpret_cast<const Genet*>(n); }

int mdio_read(Genet& g, uint32_t reg) {
    const uint32_t cmd = kMdioStartBusy | kMdioRd | ((kPhyAddr & 0x1Fu) << 21) | ((reg & 0x1Fu) << 16);
    g.w32(kUmacMdioCmd, cmd);
    for (uint32_t i = 0; i < 20000u; ++i) {
        const uint32_t v = g.r32(kUmacMdioCmd);
        if (!(v & kMdioStartBusy)) return (v & kMdioReadFail) ? -1 : static_cast<int>(v & 0xFFFFu);
    }
    return -1;
}

bool link_up(NicDev* nic) {
    auto& g = self(nic);
    const int bmsr = mdio_read(g, 1u);
    if (bmsr < 0 || !(bmsr & (1u << 2))) return false;
    // Read BCM54213PE Auxiliary Control/Status (reg 0x19) for negotiated speed/duplex.
    const int aux = mdio_read(g, 0x19u);
    uint32_t speed = 2u; // default 1000 Mbps
    if (aux >= 0) {
        const uint32_t mode = (static_cast<uint32_t>(aux) >> 8) & 7u;
        if (mode == 1u || mode == 2u) speed = 0u;      // 10M
        else if (mode == 3u || mode == 5u) speed = 1u; // 100M
        else if (mode == 6u || mode == 7u) speed = 2u; // 1000M
    }
    const uint32_t cur = g.r32(kUmacCmd);
    const uint32_t next = (cur & ~(3u << kCmdSpeedShift)) | (speed << kCmdSpeedShift);
    if (cur != next) g.w32(kUmacCmd, next);
    return true;
}

int32_t set_promisc(NicDev* nic, abi::IoRing&, bool on) {
    auto& g = self(nic);
    const uint32_t cur = g.r32(kUmacCmd);
    g.w32(kUmacCmd, on ? (cur | kCmdPromisc) : (cur & ~kCmdPromisc));
    return abi::kErrOk;
}

void tx_frame(NicDev* nic, abi::IoRing&, const uint8_t* frame, size_t len) {
    auto& g = self(nic);
    if (!len || len > 1518u) return;
    const uint32_t cons = g.r32(kTdmaRing16 + kRingIdxA) & 0xFFFFu;
    if (((g.tx_prod - cons) & 0xFFFFu) >= kTxCount) return;

    const uint32_t idx = g.tx_prod % kTxCount;
    const size_t padded = len < 60u ? 60u : len;
    uint8_t* buf = g.dma->tx[idx];
    nic_fast_copy(buf, frame, len);
    for (size_t i = len; i < padded; ++i) buf[i] = 0;
    nic_mb();

    const uint64_t pa = g.dma_pa + __builtin_offsetof(GenetDma, tx) + static_cast<uint64_t>(idx) * kBufBytes;
    const uint32_t desc = kTdmaDescBase + idx * 12u;
    g.w32(desc + 4u, static_cast<uint32_t>(pa));
    g.w32(desc + 8u, static_cast<uint32_t>(pa >> 32));
    g.w32(desc + 0u, (static_cast<uint32_t>(padded) << kDmaDescLenShift) | kDmaSop | kDmaEop |
                         kDmaTxAppendCrc | kDmaTxQtagMask);
    nic_mb();
    g.tx_prod = (g.tx_prod + 1u) & 0xFFFFu;
    g.w32(kTdmaRing16 + kRingIdxB, g.tx_prod);
}

bool rx_pending(const NicDev* nic) {
    const auto& g = self(nic);
    const uint32_t prod = g.r32(kRdmaRing16 + kRingIdxA) & 0xFFFFu;
    return prod != (g.rx_cons & 0xFFFFu);
}

bool rx_pop(NicDev* nic, const volatile uint8_t** frame, uint32_t* len, uint32_t* token) {
    auto& g = self(nic);
    const uint32_t prod = g.r32(kRdmaRing16 + kRingIdxA) & 0xFFFFu;
    while (prod != (g.rx_cons & 0xFFFFu)) {
        const uint32_t idx = g.rx_cons % kRxCount;
        const uint32_t st = g.r32(kRdmaDescBase + idx * 12u);
        g.rx_cons = (g.rx_cons + 1u) & 0xFFFFu;
        const uint32_t n = (st >> kDmaDescLenShift) & kDmaDescLenMask;
        // RBUF_ALIGN_2B adds 2-byte padding before Ethernet header; strip 2B pad and 4B FCS.
        if (!(st & kDmaRxErrMask) && n >= 18u && n <= kBufBytes) {
            nic_mb();
            *frame = g.dma->rx[idx] + 2u;
            *len = n - 2u;
            *token = idx;
            return true;
        }
        g.w32(kRdmaRing16 + kRingIdxB, g.rx_cons);
    }
    return false;
}

void rx_repost(NicDev* nic, uint32_t /*token*/) {
    auto& g = self(nic);
    g.w32(kRdmaRing16 + kRingIdxB, g.rx_cons);
}

void ack_irq(NicDev* nic) {
    auto& g = self(nic);
    const uint32_t st = g.r32(kIntrl2Stat);
    if (st) g.w32(kIntrl2Clear, st);
}

void init_rings(Genet& g) {
    // Disable RDMA and TDMA before programming descriptors.
    g.w32(kRdmaGlobal + 0x04u, 0u);
    g.w32(kTdmaGlobal + 0x04u, 0u);
    g.w32(kRdmaGlobal + 0x0Cu, 0x08u); // SCB burst size
    g.w32(kTdmaGlobal + 0x0Cu, 0x08u);

    // Program RX descriptors for Ring 16 (indices 0..kRxCount-1).
    for (uint32_t i = 0; i < kRxCount; ++i) {
        const uint64_t pa = g.dma_pa + __builtin_offsetof(GenetDma, rx) + static_cast<uint64_t>(i) * kBufBytes;
        const uint32_t desc = kRdmaDescBase + i * 12u;
        g.w32(desc + 0u, 0u);
        g.w32(desc + 4u, static_cast<uint32_t>(pa));
        g.w32(desc + 8u, static_cast<uint32_t>(pa >> 32));
    }
    g.rx_cons = 0;
    g.tx_prod = 0;

    g.w32(kRdmaRing16 + kRingIdxA, 0u);
    g.w32(kRdmaRing16 + kRingIdxB, 0u);
    g.w32(kRdmaRing16 + kRingBufSize, (kRxCount << 16) | kBufBytes);
    g.w32(kRdmaRing16 + kRingStartAddr, 0u);
    g.w32(kRdmaRing16 + kRingEndAddr, kRxCount * 3u - 1u);
    g.w32(kRdmaRing16 + kRingFlowOrXon, (5u << 16) | (kRxCount - 16u));
    g.w32(kRdmaRing16 + kRingWritePtr, 0u);
    g.w32(kRdmaRing16 + kRingPtrB, 0u);

    g.w32(kTdmaRing16 + kRingIdxA, 0u);
    g.w32(kTdmaRing16 + kRingIdxB, 0u);
    g.w32(kTdmaRing16 + kRingBufSize, (kTxCount << 16) | kBufBytes);
    g.w32(kTdmaRing16 + kRingStartAddr, 0u);
    g.w32(kTdmaRing16 + kRingEndAddr, kTxCount * 3u - 1u);
    g.w32(kTdmaRing16 + kRingMbufThresh, 1u);
    g.w32(kTdmaRing16 + kRingFlowOrXon, 0u);
    g.w32(kTdmaRing16 + kRingWritePtr, 0u);
    g.w32(kTdmaRing16 + kRingPtrB, 0u);

    g.w32(kRdmaGlobal + 0x00u, 1u << 16);
    g.w32(kTdmaGlobal + 0x00u, 1u << 16);
    g.w32(kRdmaGlobal + 0x04u, (1u << 17) | 1u); // RING16_EN | DMA_EN
    g.w32(kTdmaGlobal + 0x04u, (1u << 17) | 1u);
}

} // namespace

NicDev* probe_bcmgenet(abi::IoRing& ring, const abi::PlatformDevInfo& info) {
    if (!info.mmio_va || info.mmio_size < 0x6000u) return nullptr;
    auto* regs = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(info.mmio_va));
    const uint32_t rev = abi::le32_to_cpu(regs[kSysRevCtrl / 4u]);
    const uint32_t major = (rev >> 24) & 0xFu;
    if (major != 6u) return nullptr; // GENET v5 reports major revision 6 (QEMU unimplemented reads 0)

    NicProbe<Genet> probe(ring);
    if (!probe.dev) return nullptr;
    Genet& g = *probe.dev;
    g.regs = regs;

    // Determine MAC address: prefer firmware/DTB info.mac, else read existing UMAC registers.
    bool have_mac = false;
    for (uint8_t b : info.mac) if (b != 0) have_mac = true;
    if (have_mac) {
        for (size_t i = 0; i < 6u; ++i) g.base.mac[i] = info.mac[i];
    } else {
        const uint32_t m0 = g.r32(kUmacMac0);
        const uint32_t m1 = g.r32(kUmacMac1);
        g.base.mac[0] = static_cast<uint8_t>(m0 >> 24);
        g.base.mac[1] = static_cast<uint8_t>(m0 >> 16);
        g.base.mac[2] = static_cast<uint8_t>(m0 >> 8);
        g.base.mac[3] = static_cast<uint8_t>(m0);
        g.base.mac[4] = static_cast<uint8_t>(m1 >> 8);
        g.base.mac[5] = static_cast<uint8_t>(m1);
    }

    uint64_t pa = 0;
    g.dma = reinterpret_cast<GenetDma*>(nic_dma_alloc(&g.base, ring, sizeof(GenetDma), &pa, kDma32));
    if (!g.dma) return nullptr;
    g.dma_pa = pa;

    // Mask & clear interrupts, reset UMAC and RBUF/TBUF.
    g.w32(kIntrl2MaskSet, 0xFFFFFFFFu);
    g.w32(kIntrl2Clear, 0xFFFFFFFFu);
    g.w32(kSysRbufFlushCtrl, 2u);
    g.w32(kSysRbufFlushCtrl, 0u);
    g.w32(kSysTbufFlushCtrl, 1u);
    g.w32(kSysTbufFlushCtrl, 0u);
    g.w32(kUmacCmd, kCmdSwReset | kCmdLclLoop);
    g.w32(kUmacCmd, 0u);
    g.w32(kUmacMibCtrl, 7u);
    g.w32(kUmacMibCtrl, 0u);

    // Configure external RGMII GPHY, 2-byte RX alignment, MAC address, and max frame length.
    g.w32(kSysPortCtrl, 3u); // PORT_MODE_EXT_GPHY
    g.w32(kExtRgmiiOobCtrl, (g.r32(kExtRgmiiOobCtrl) & ~(1u << 5)) | (1u << 6) | (1u << 16) | (1u << 4));
    g.w32(kRbufCtrl, 1u << 1); // RBUF_ALIGN_2B
    g.w32(kRbufTbufSizeCtrl, 1u);
    g.w32(kUmacMaxFrameLen, 1536u);
    g.w32(kUmacMac0, (static_cast<uint32_t>(g.base.mac[0]) << 24) | (static_cast<uint32_t>(g.base.mac[1]) << 16) |
                         (static_cast<uint32_t>(g.base.mac[2]) << 8) | g.base.mac[3]);
    g.w32(kUmacMac1, (static_cast<uint32_t>(g.base.mac[4]) << 8) | g.base.mac[5]);

    init_rings(g);
    g.w32(kUmacCmd, kCmdTxEn | kCmdRxEn | (2u << kCmdSpeedShift) | kCmdPadEn | kCmdRxPauseIgn | kCmdTxPauseIgn);

    g.base.name = "bcmgenet";
    g.base.rx_ring_size = kRxCount;
    g.base.tx_frame = tx_frame;
    g.base.rx_has_pending = rx_pending;
    g.base.rx_pop = rx_pop;
    g.base.rx_repost = rx_repost;
    g.base.ack_irq = ack_irq;
    g.base.link_up = link_up;
    g.base.set_promisc = set_promisc;
    g.base.stop = [](NicDev* nic, abi::IoRing&) {
        auto& dev = self(nic);
        dev.w32(kIntrl2MaskSet, 0xFFFFFFFFu);
        dev.w32(kUmacCmd, 0u);
        dev.w32(kRdmaGlobal + 0x04u, 0u);
        dev.w32(kTdmaGlobal + 0x04u, 0u);
    };
    if (info.irq && nic_claim_irq(&g.base, ring, info.irq)) g.w32(kIntrl2MaskClear, kIrqRxDmaDone);
    (void)link_up(&g.base);
    usr::KlogLine(ring).s("bcmgenet: GENET v5 Gigabit Ethernet ready");
    return probe.done();
}

} // namespace net
