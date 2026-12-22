// SGI Octane (IP30) IOC3 Ethernet (EF) PCI NIC driver (PCI 10a9:0003)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/nic.h"

namespace net {
namespace {

// IOC3 Ethernet MMIO registers (relative to BAR0).
constexpr uintptr_t kEmcr   = 0x0000u; // Ethernet MAC Control
constexpr uintptr_t kEisr   = 0x0004u; // Ethernet Interrupt Status
constexpr uintptr_t kEier   = 0x0008u; // Ethernet Interrupt Enable
constexpr uintptr_t kErcsr  = 0x000Cu; // RX Control/Status
constexpr uintptr_t kErbrH  = 0x0010u; // RX Base Register High
constexpr uintptr_t kErbrL  = 0x0014u; // RX Base Register Low
constexpr uintptr_t kErbar  = 0x0018u; // RX Barrier
constexpr uintptr_t kErcir  = 0x001Cu; // RX Consumer Index
constexpr uintptr_t kErpir  = 0x0020u; // RX Producer Index
constexpr uintptr_t kEtcsr  = 0x0030u; // TX Control/Status
constexpr uintptr_t kEtbrH  = 0x0038u; // TX Base Register High
constexpr uintptr_t kEtbrL  = 0x003Cu; // TX Base Register Low
constexpr uintptr_t kEtcir  = 0x0040u; // TX Consumer Index
constexpr uintptr_t kEtpir  = 0x0044u; // TX Producer Index
constexpr uintptr_t kEmarH  = 0x0058u; // MAC Address High (bytes 4..5)
constexpr uintptr_t kEmarL  = 0x005Cu; // MAC Address Low (bytes 0..3)
constexpr uintptr_t kMicr   = 0x0064u; // MII Control
constexpr uintptr_t kMidr   = 0x0068u; // MII Data

// EMCR bits
constexpr uint32_t kEmcrDuplex  = 1u << 0;
constexpr uint32_t kEmcrTxEn    = 1u << 12;
constexpr uint32_t kEmcrTxDmaEn = 1u << 13;
constexpr uint32_t kEmcrRxEn    = 1u << 14;
constexpr uint32_t kEmcrRxDmaEn = 1u << 15;
constexpr uint32_t kEmcrPadEn   = 1u << 17;
constexpr uint32_t kEmcrRst     = 1u << 31;

// TX descriptor command bits
constexpr uint32_t kTxCmdValid    = 1u << 0;
constexpr uint32_t kTxCmdBuf0Val  = 1u << 3;
constexpr uint32_t kTxCmdDataLenShift = 20u;

// RX buffer header w0 bits
constexpr uint32_t kRxHdrValid    = 1u << 31;
constexpr uint32_t kRxHdrLenMask  = 0x07FFu;
constexpr uint32_t kRxHdrLenShift = 16u;

constexpr size_t kRxRingCount = 64u;
constexpr size_t kTxRingCount = 64u;
constexpr size_t kBufStride   = 2048u;

struct alignas(128) Ioc3TxDesc {
    uint32_t cmd;
    uint32_t bufcnt;
    uint64_t p1;
    uint64_t p2;
    uint8_t  pad[104];
};
static_assert(sizeof(Ioc3TxDesc) == 128u);

struct Ioc3Nic {
    NicDev      base{};
    uintptr_t   mmio = 0;
    uint64_t*   rx_ring = nullptr;
    uint64_t    rx_ring_pa = 0;
    uint8_t*    rx_bufs = nullptr;
    uint64_t    rx_bufs_pa = 0;
    Ioc3TxDesc* tx_ring = nullptr;
    uint64_t    tx_ring_pa = 0;
    uint8_t*    tx_bufs = nullptr;
    uint64_t    tx_bufs_pa = 0;
    uint32_t    rx_idx = 0;
    uint32_t    tx_idx = 0;
};

inline uint32_t r32(uintptr_t b, uintptr_t o) { return *reinterpret_cast<const volatile uint32_t*>(b + o); }
inline void w32(uintptr_t b, uintptr_t o, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(b + o) = v; nic_mb(); }

uint16_t mii_read(uintptr_t mmio, uint8_t phy, uint8_t reg) {
    w32(mmio, kMicr, (1u << 10) | (static_cast<uint32_t>(phy) << 5) | reg); // READTRIG
    for (uint32_t i = 0; i < 10000u; ++i) {
        if ((r32(mmio, kMicr) & (1u << 11)) == 0u) break; // BUSY
    }
    return static_cast<uint16_t>(r32(mmio, kMidr) & 0xFFFFu);
}

void ioc3_tx_frame(NicDev* self, abi::IoRing& /*ring*/, const uint8_t* frame, size_t len) {
    auto* d = reinterpret_cast<Ioc3Nic*>(self);
    if (!frame || len == 0 || len > 1514u) return;

    const uint32_t idx = d->tx_idx;
    uint8_t* buf = d->tx_bufs + static_cast<size_t>(idx) * kBufStride;
    const uint32_t tx_len = nic_copy_pad_tx(buf, frame, len);

    Ioc3TxDesc& desc = d->tx_ring[idx];
    desc.p1     = d->tx_bufs_pa + static_cast<uint64_t>(idx) * kBufStride;
    desc.p2     = 0;
    desc.bufcnt = tx_len;
    desc.cmd    = kTxCmdValid | kTxCmdBuf0Val | (tx_len << kTxCmdDataLenShift);
    nic_mb();

    d->tx_idx = (idx + 1u) % kTxRingCount;
    w32(d->mmio, kEtpir, d->tx_idx * sizeof(Ioc3TxDesc));
}

bool ioc3_rx_has_pending(const NicDev* self) {
    const auto* d = reinterpret_cast<const Ioc3Nic*>(self);
    const volatile uint32_t* hdr = reinterpret_cast<const volatile uint32_t*>(
        d->rx_bufs + static_cast<size_t>(d->rx_idx) * kBufStride);
    return (hdr[0] & kRxHdrValid) != 0u;
}

bool ioc3_rx_pop(NicDev* self, const volatile uint8_t** frame_out, uint32_t* len_out, uint32_t* token_out) {
    auto* d = reinterpret_cast<Ioc3Nic*>(self);
    const uint32_t idx = d->rx_idx;
    volatile uint8_t* buf = d->rx_bufs + static_cast<size_t>(idx) * kBufStride;
    const uint32_t w0 = *reinterpret_cast<const volatile uint32_t*>(buf);
    if ((w0 & kRxHdrValid) == 0u) return false;

    uint32_t flen = (w0 >> kRxHdrLenShift) & kRxHdrLenMask;
    if (flen >= 4u) flen -= 4u; // Strip trailing Ethernet FCS
    if (flen > 1518u) flen = 1518u;

    d->rx_idx = (idx + 1u) % kRxRingCount;
    *frame_out = buf + 8u; // Payload follows 8-byte IOC3 RX header
    *len_out   = flen;
    *token_out = idx;
    return true;
}

void ioc3_rx_repost(NicDev* self, uint32_t token) {
    auto* d = reinterpret_cast<Ioc3Nic*>(self);
    if (token >= kRxRingCount) return;
    volatile uint32_t* hdr = reinterpret_cast<volatile uint32_t*>(
        d->rx_bufs + static_cast<size_t>(token) * kBufStride);
    hdr[0] = 0u;
    hdr[1] = 0u;
    nic_mb();
    d->rx_ring[token] = d->rx_bufs_pa + static_cast<uint64_t>(token) * kBufStride;
    nic_mb();
    w32(d->mmio, kErpir, ((token + 1u) % kRxRingCount) * sizeof(uint64_t));
    ++d->base.rx_reposted;
}

void ioc3_ack_irq(NicDev* self) {
    auto* d = reinterpret_cast<Ioc3Nic*>(self);
    const uint32_t st = r32(d->mmio, kEisr);
    if (st) w32(d->mmio, kEisr, st);
}

bool ioc3_link_up(NicDev* self) {
    auto* d = reinterpret_cast<Ioc3Nic*>(self);
    const uint16_t bmsr = mii_read(d->mmio, 1u, 1u);
    if (bmsr == 0xFFFFu || bmsr == 0x0000u) return true; // No external PHY response
    return (bmsr & (1u << 2)) != 0u;
}

void ioc3_stop(NicDev* self, abi::IoRing& /*ring*/) {
    auto* d = reinterpret_cast<Ioc3Nic*>(self);
    w32(d->mmio, kEier, 0u);
    w32(d->mmio, kEmcr, kEmcrRst);
}

} // namespace

NicDev* probe_ioc3_eth_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 0);
    if (pinfo.vendor != abi::kPciVendSgi || pinfo.device != abi::kPciDevSgiIoc3 || mmio == 0) return nullptr;

    NicProbe<Ioc3Nic> holder(ring);
    if (!holder.dev) return nullptr;
    Ioc3Nic& d = *holder.dev;
    d.mmio = mmio;

    // Read MAC address programmed by SGI ARCS PROM in EMAR_L / EMAR_H before reset.
    const uint32_t mac_l = r32(mmio, kEmarL);
    const uint32_t mac_h = r32(mmio, kEmarH);
    d.base.mac[0] = static_cast<uint8_t>(mac_l & 0xFFu);
    d.base.mac[1] = static_cast<uint8_t>((mac_l >> 8) & 0xFFu);
    d.base.mac[2] = static_cast<uint8_t>((mac_l >> 16) & 0xFFu);
    d.base.mac[3] = static_cast<uint8_t>((mac_l >> 24) & 0xFFu);
    d.base.mac[4] = static_cast<uint8_t>(mac_h & 0xFFu);
    d.base.mac[5] = static_cast<uint8_t>((mac_h >> 8) & 0xFFu);
    if ((d.base.mac[0] | d.base.mac[1] | d.base.mac[2] | d.base.mac[3] | d.base.mac[4] | d.base.mac[5]) == 0u) {
        // Fallback locally-administered SGI OUI if PROM left EMAR zeroed.
        d.base.mac[0] = 0x08u; d.base.mac[1] = 0x00u; d.base.mac[2] = 0x69u;
        d.base.mac[3] = 0x02u; d.base.mac[4] = 0x30u; d.base.mac[5] = 0x01u;
    }

    // Allocate RX/TX rings and buffers in 32-bit DMA memory.
    const uintptr_t rx_ring_va = nic_dma_alloc(&d.base, ring, 4096u, &d.rx_ring_pa, kDma32);
    const uintptr_t rx_bufs_va = nic_dma_alloc(&d.base, ring, static_cast<uint32_t>(kRxRingCount * kBufStride), &d.rx_bufs_pa, kDma32);
    const uintptr_t tx_ring_va = nic_dma_alloc(&d.base, ring, static_cast<uint32_t>(kTxRingCount * sizeof(Ioc3TxDesc)), &d.tx_ring_pa, kDma32);
    const uintptr_t tx_bufs_va = nic_dma_alloc(&d.base, ring, static_cast<uint32_t>(kTxRingCount * kBufStride), &d.tx_bufs_pa, kDma32);
    if (!rx_ring_va || !rx_bufs_va || !tx_ring_va || !tx_bufs_va) return nullptr;

    d.rx_ring = reinterpret_cast<uint64_t*>(rx_ring_va);
    d.rx_bufs = reinterpret_cast<uint8_t*>(rx_bufs_va);
    d.tx_ring = reinterpret_cast<Ioc3TxDesc*>(tx_ring_va);
    d.tx_bufs = reinterpret_cast<uint8_t*>(tx_bufs_va);

    for (size_t i = 0; i < kRxRingCount; ++i) {
        d.rx_ring[i] = d.rx_bufs_pa + static_cast<uint64_t>(i) * kBufStride;
    }
    nic_mb();

    // Reset IOC3 Ethernet MAC.
    w32(mmio, kEmcr, kEmcrRst);
    for (uint32_t i = 0; i < 10000u; ++i) {
        if ((r32(mmio, kEmcr) & kEmcrRst) == 0u) break;
    }
    w32(mmio, kEier, 0u);
    w32(mmio, kEisr, ~0u);

    // Restore MAC address.
    w32(mmio, kEmarL,
        static_cast<uint32_t>(d.base.mac[0]) |
        (static_cast<uint32_t>(d.base.mac[1]) << 8) |
        (static_cast<uint32_t>(d.base.mac[2]) << 16) |
        (static_cast<uint32_t>(d.base.mac[3]) << 24));
    w32(mmio, kEmarH,
        static_cast<uint32_t>(d.base.mac[4]) |
        (static_cast<uint32_t>(d.base.mac[5]) << 8));

    usr::pci_dma_on(ring, pinfo);

    // Program RX/TX rings.
    w32(mmio, kErbrH, static_cast<uint32_t>(d.rx_ring_pa >> 32));
    w32(mmio, kErbrL, static_cast<uint32_t>(d.rx_ring_pa & 0xFFFFFFFFu));
    w32(mmio, kErbar, 0u);
    w32(mmio, kErcir, 0u);
    w32(mmio, kErpir, static_cast<uint32_t>((kRxRingCount - 1u) * sizeof(uint64_t)));
    w32(mmio, kErcsr, 0x00000040u); // RX threshold

    w32(mmio, kEtbrH, static_cast<uint32_t>(d.tx_ring_pa >> 32));
    w32(mmio, kEtbrL, static_cast<uint32_t>(d.tx_ring_pa & 0xFFFFFFFFu));
    w32(mmio, kEtcir, 0u);
    w32(mmio, kEtpir, 0u);
    w32(mmio, kEtcsr, 0x00000015u); // Standard IPG

    // Enable RX + TX + DMA + automatic padding.
    w32(mmio, kEmcr, kEmcrDuplex | kEmcrPadEn | kEmcrTxEn | kEmcrTxDmaEn | kEmcrRxEn | kEmcrRxDmaEn);

    d.base.name                = "ioc3-eth";
    d.base.bus                 = NicBus::kPci;
    d.base.unit                = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
    d.base.rx_ring_size        = kRxRingCount;
    d.base.needs_rx_poll_sleep = true;
    d.base.tx_frame            = ioc3_tx_frame;
    d.base.rx_has_pending      = ioc3_rx_has_pending;
    d.base.rx_pop              = ioc3_rx_pop;
    d.base.rx_repost           = ioc3_rx_repost;
    d.base.ack_irq             = ioc3_ack_irq;
    d.base.link_up             = ioc3_link_up;
    d.base.stop                = ioc3_stop;
    if (pinfo.irq != 0u) {
        (void)nic_claim_irq(&d.base, ring, pinfo.irq);
        w32(mmio, kEier, 0x00000001u); // RX threshold interrupt
    }

    usr::KlogLine(ring).s("[ioc3-eth] SGI Octane IOC3 Ethernet ready");
    return holder.done();
}

} // namespace net
