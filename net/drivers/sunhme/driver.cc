// Sun Happy Meal (HME / Cheerio) 10/100 PCI Ethernet driver (108e:1001)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/nic.h"

namespace net {
namespace {

// Global / SEB registers (BAR0 + 0x0000)
constexpr uintptr_t kGregSwReset    = 0x0000; // bit 0 = ETX reset, bit 1 = ERX reset
constexpr uintptr_t kGregCfg        = 0x0004; // burst size (0x02 = 32B)
constexpr uintptr_t kGregStat       = 0x0100; // Interrupt status (read clears)
constexpr uintptr_t kGregImask      = 0x0104; // Interrupt mask (1 = masked)
constexpr uint32_t  kGregStatRxDone = 1u << 16;
constexpr uint32_t  kGregStatTxDone = 1u << 24;

// ETX — External Transmitter registers (BAR0 + 0x2000)
constexpr uintptr_t kEtxPending     = 0x2000; // bit 0 = DMA wakeup
constexpr uintptr_t kEtxCfg         = 0x2004; // bit 0 = DMA enable, bits 9:1 = threshold, bit 10 = irq immed
constexpr uintptr_t kEtxRing        = 0x2008; // 32-bit PA of TX descriptor ring (2 KiB aligned)
constexpr uintptr_t kEtxRsize       = 0x202C; // (entries / 16) - 1

// ERX — External Receiver registers (BAR0 + 0x4000)
constexpr uintptr_t kErxCfg         = 0x4000; // bit 0 = DMA enable, bits 10:9 = ring size (1 = 64)
constexpr uintptr_t kErxRing        = 0x4004; // 32-bit PA of RX descriptor ring (2 KiB aligned)

// BigMAC registers (BAR0 + 0x6000)
constexpr uintptr_t kBmacXifCfg     = 0x6000; // bit 0 = output driver enable (MII mode)
constexpr uintptr_t kBmacTxSwReset  = 0x6208;
constexpr uintptr_t kBmacTxCfg      = 0x620C;
constexpr uint32_t  kTxCfgEnable    = 0x0001u;
constexpr uint32_t  kTxCfgFullDplx  = 0x0200u;
constexpr uintptr_t kBmacIpg1       = 0x6210;
constexpr uintptr_t kBmacIpg2       = 0x6214;
constexpr uintptr_t kBmacAlimit     = 0x6218;
constexpr uintptr_t kBmacSlot       = 0x621C;
constexpr uintptr_t kBmacPalen      = 0x6220;
constexpr uintptr_t kBmacPapat      = 0x6224;
constexpr uintptr_t kBmacTxSfd      = 0x6228;
constexpr uintptr_t kBmacJam        = 0x622C;
constexpr uintptr_t kBmacTxMax      = 0x6230;
constexpr uintptr_t kBmacTxMin      = 0x6234;

constexpr uintptr_t kBmacRxSwReset  = 0x6308;
constexpr uintptr_t kBmacRxCfg      = 0x630C;
constexpr uint32_t  kRxCfgEnable    = 0x0001u;
constexpr uint32_t  kRxCfgPromisc   = 0x0040u;
constexpr uint32_t  kRxCfgHashEn    = 0x0400u;
constexpr uintptr_t kBmacRxMax      = 0x6310;
constexpr uintptr_t kBmacRxMin      = 0x6314;
constexpr uintptr_t kBmacMacAddr2   = 0x6318; // mac[0..1]
constexpr uintptr_t kBmacMacAddr1   = 0x631C; // mac[2..3]
constexpr uintptr_t kBmacMacAddr0   = 0x6320; // mac[4..5]
constexpr uintptr_t kBmacRandSeed   = 0x6330;
constexpr uintptr_t kBmacHtable0    = 0x6340;

// MIF — MII Transceiver registers (BAR0 + 0x7000)
constexpr uintptr_t kTcvFrame       = 0x700C;
constexpr uintptr_t kTcvCfg         = 0x7010;
constexpr uint32_t  kTcvCfgPsel     = 1u << 0; // 0 = internal PHY 1, 1 = external MII PHY 0
constexpr uint32_t  kTcvCfgMdio1    = 1u << 9; // external transceiver present

// PCI Happy Meal 8-byte little-endian descriptor flags
constexpr uint32_t kTxdOwn          = 1u << 31;
constexpr uint32_t kTxdSop          = 1u << 30;
constexpr uint32_t kTxdEop          = 1u << 29;
constexpr uint32_t kRxdOwn          = 1u << 31;
constexpr uint32_t kRxdOverflow     = 1u << 30;

constexpr uint32_t kTxRingEntries   = 32u; // ETX_RSIZE = 1 (32 / 16 - 1)
constexpr uint32_t kRxRingEntries   = 64u; // ERX_CFG bits 10:9 = 1 (64)
constexpr uint32_t kTxBufSlots      = 8u;
constexpr uint32_t kBufStride       = 1536u;

struct alignas(8) HmeDesc {
    uint32_t flags;
    uint32_t addr;
};
static_assert(sizeof(HmeDesc) == 8u, "Sun HME descriptor must be 8 bytes");

struct SunHmeNic {
    NicDev base{};
    uintptr_t mmio = 0;
    bool has_phy = false;
    uint32_t phy_addr = 1u;
    bool full_duplex = true;
    volatile HmeDesc* tx_ring = nullptr;
    uint32_t tx_ring_pa = 0;
    volatile HmeDesc* rx_ring = nullptr;
    uint32_t rx_ring_pa = 0;
    volatile uint8_t* rx_buf = nullptr;
    uint32_t rx_buf_pa = 0;
    uint8_t* tx_buf = nullptr;
    uint32_t tx_buf_pa = 0;
    uint32_t tx_cur = 0;
    uint32_t rx_cur = 0;
};

inline uint32_t r32(uintptr_t base, uintptr_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(base + off));
}
inline void w32(uintptr_t base, uintptr_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_le32(v);
}

bool hme_mif_read(uintptr_t mmio, uint32_t phy, uint32_t reg, uint16_t* out) {
    const uint32_t cmd = (1u << 30) | (2u << 28) | ((phy & 0x1Fu) << 23) | ((reg & 0x1Fu) << 18) | (2u << 16);
    w32(mmio, kTcvFrame, cmd);
    for (uint32_t i = 0; i < 20000u; ++i) {
        const uint32_t v = r32(mmio, kTcvFrame);
        if ((v & (1u << 16)) != 0u) {
            *out = static_cast<uint16_t>(v & 0xFFFFu);
            return true;
        }
    }
    return false;
}

bool sunhme_link_up(NicDev* self) {
    auto* d = reinterpret_cast<SunHmeNic*>(self);
    if (!d->has_phy) return true;
    uint16_t bmsr = 0, adv = 0, lpa = 0;
    (void)hme_mif_read(d->mmio, d->phy_addr, 1u, &bmsr);
    if (!hme_mif_read(d->mmio, d->phy_addr, 1u, &bmsr) || bmsr == 0xFFFFu) return true;
    if ((bmsr & (1u << 2)) == 0u) return false;
    if (hme_mif_read(d->mmio, d->phy_addr, 4u, &adv) && hme_mif_read(d->mmio, d->phy_addr, 5u, &lpa)) {
        const uint16_t common = adv & lpa;
        const bool fd = (common & (1u << 8 | 1u << 6)) != 0u;
        if (fd != d->full_duplex) {
            d->full_duplex = fd;
            w32(d->mmio, kBmacTxCfg, kTxCfgEnable | (fd ? kTxCfgFullDplx : 0u));
        }
    }
    return true;
}

int32_t sunhme_set_promisc(NicDev* self, abi::IoRing&, bool on) {
    auto* d = reinterpret_cast<SunHmeNic*>(self);
    const uint32_t cfg = r32(d->mmio, kBmacRxCfg);
    if (cfg == ~0u) return abi::kErrIo;
    const uint32_t next = on ? (cfg | kRxCfgPromisc) : (cfg & ~kRxCfgPromisc);
    w32(d->mmio, kBmacRxCfg, next);
    return abi::kErrOk;
}

void sunhme_ack_irq(NicDev* self) {
    auto* d = reinterpret_cast<SunHmeNic*>(self);
    (void)r32(d->mmio, kGregStat);
}

void sunhme_tx_frame(NicDev* self, abi::IoRing& /*ring*/, const uint8_t* frame, size_t len) {
    auto* d = reinterpret_cast<SunHmeNic*>(self);
    if (!frame || len == 0 || len > 1518u) return;

    const uint32_t slot = d->tx_cur % kTxRingEntries;
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        nic_mb();
        if ((abi::le32_to_cpu(d->tx_ring[slot].flags) & kTxdOwn) == 0u) break;
    }
    if ((abi::le32_to_cpu(d->tx_ring[slot].flags) & kTxdOwn) != 0u) return;

    const uint32_t buf_idx = slot % kTxBufSlots;
    const uint32_t tx_len = nic_copy_pad_tx(d->tx_buf + static_cast<size_t>(buf_idx) * kBufStride, frame, len);

    d->tx_ring[slot].addr  = abi::cpu_to_le32(d->tx_buf_pa + buf_idx * kBufStride);
    nic_mb();
    d->tx_ring[slot].flags = abi::cpu_to_le32(kTxdOwn | kTxdSop | kTxdEop | (tx_len & 0x3FFFu));
    nic_mb();

    d->tx_cur = (slot + 1u) % kTxRingEntries;
    w32(d->mmio, kEtxPending, 1u);
    nic_mb();
}

bool sunhme_rx_has_pending(const NicDev* self) {
    const auto* d = reinterpret_cast<const SunHmeNic*>(self);
    nic_mb();
    return (abi::le32_to_cpu(d->rx_ring[d->rx_cur].flags) & kRxdOwn) == 0u;
}

void sunhme_rx_repost(NicDev* self, uint32_t token) {
    auto* d = reinterpret_cast<SunHmeNic*>(self);
    const uint32_t idx = token % kRxRingEntries;
    d->rx_ring[idx].addr  = abi::cpu_to_le32(d->rx_buf_pa + idx * kBufStride);
    nic_mb();
    d->rx_ring[idx].flags = abi::cpu_to_le32(kRxdOwn | ((kBufStride & 0x3FFFu) << 16));
    nic_mb();
    ++d->base.rx_reposted;
}

bool sunhme_rx_pop(NicDev* self, const volatile uint8_t** frame_out,
                   uint32_t* len_out, uint32_t* token_out) {
    auto* d = reinterpret_cast<SunHmeNic*>(self);
    nic_mb();
    const uint32_t idx = d->rx_cur;
    const uint32_t fl = abi::le32_to_cpu(d->rx_ring[idx].flags);
    if ((fl & kRxdOwn) != 0u) return false;

    const uint32_t pkt_len = (fl >> 16) & 0x3FFFu;
    d->rx_cur = (idx + 1u) % kRxRingEntries;
    if ((fl & kRxdOverflow) != 0u || pkt_len < 14u || pkt_len > kBufStride) {
        sunhme_rx_repost(self, idx);
        return false;
    }

    *frame_out = d->rx_buf + static_cast<size_t>(idx) * kBufStride;
    *len_out = pkt_len;
    *token_out = idx;
    return true;
}

} // namespace

NicDev* probe_sunhme_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 0);
    if (!mmio || pinfo.bar[0].map_size < 0x8000u) return nullptr;

    // 1. Save OpenBoot / PROM pre-programmed MAC address before reset.
    const uint32_t a2 = r32(mmio, kBmacMacAddr2);
    const uint32_t a1 = r32(mmio, kBmacMacAddr1);
    const uint32_t a0 = r32(mmio, kBmacMacAddr0);

    // 2. Global SEB software reset (ETX + ERX).
    w32(mmio, kGregImask, 0xFFFFFFFFu);
    w32(mmio, kGregSwReset, 0x03u);
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((r32(mmio, kGregSwReset) & 0x03u) == 0u) break;
    }
    usr::pci_dma_on(ring, pinfo);

    // 3. Allocate 32-bit DMA descriptor rings (2 KiB aligned) and RX/TX packet buffers.
    NicProbe<SunHmeNic> probe(ring);
    if (!probe.dev) return nullptr;
    SunHmeNic& d = *probe.dev;

    uint64_t ring_pa = 0, rx_pa = 0, tx_pa = 0;
    const uintptr_t ring_va = nic_dma_alloc(&d.base, ring, 4096u, &ring_pa, kDma32);
    const uintptr_t rx_va   = nic_dma_alloc(&d.base, ring, kRxRingEntries * kBufStride, &rx_pa, kDma32);
    const uintptr_t tx_va   = nic_dma_alloc(&d.base, ring, kTxBufSlots * kBufStride, &tx_pa, kDma32);
    if (!ring_va || !rx_va || !tx_va) return nullptr;

    d.mmio       = mmio;
    d.tx_ring    = reinterpret_cast<volatile HmeDesc*>(ring_va);
    d.tx_ring_pa = static_cast<uint32_t>(ring_pa);
    d.rx_ring    = reinterpret_cast<volatile HmeDesc*>(ring_va + 2048u);
    d.rx_ring_pa = static_cast<uint32_t>(ring_pa + 2048u);
    d.rx_buf     = reinterpret_cast<volatile uint8_t*>(rx_va);
    d.rx_buf_pa  = static_cast<uint32_t>(rx_pa);
    d.tx_buf     = reinterpret_cast<uint8_t*>(tx_va);
    d.tx_buf_pa  = static_cast<uint32_t>(tx_pa);

    d.base.mac[0] = static_cast<uint8_t>((a2 >> 8) & 0xFFu);
    d.base.mac[1] = static_cast<uint8_t>(a2 & 0xFFu);
    d.base.mac[2] = static_cast<uint8_t>((a1 >> 8) & 0xFFu);
    d.base.mac[3] = static_cast<uint8_t>(a1 & 0xFFu);
    d.base.mac[4] = static_cast<uint8_t>((a0 >> 8) & 0xFFu);
    d.base.mac[5] = static_cast<uint8_t>(a0 & 0xFFu);
    if (!nic_mac_valid(d.base.mac)) nic_set_fallback_mac(d.base.mac, 0x57u);

    for (uint32_t i = 0; i < kTxRingEntries; ++i) {
        d.tx_ring[i].flags = 0u;
        d.tx_ring[i].addr  = 0u;
    }
    for (uint32_t i = 0; i < kRxRingEntries; ++i) {
        d.rx_ring[i].addr  = abi::cpu_to_le32(d.rx_buf_pa + i * kBufStride);
        d.rx_ring[i].flags = abi::cpu_to_le32(kRxdOwn | ((kBufStride & 0x3FFFu) << 16));
    }
    nic_mb();

    // 4. Probe internal (PHY 1) vs external (PHY 0) MII transceiver.
    const uint32_t tcfg = r32(mmio, kTcvCfg);
    if ((tcfg & kTcvCfgMdio1) != 0u) {
        w32(mmio, kTcvCfg, tcfg | kTcvCfgPsel);
        d.phy_addr = 0u;
    } else {
        w32(mmio, kTcvCfg, tcfg & ~kTcvCfgPsel);
        d.phy_addr = 1u;
    }
    uint16_t bmsr = 0;
    if (hme_mif_read(mmio, d.phy_addr, 1u, &bmsr) && bmsr != 0u && bmsr != 0xFFFFu) {
        d.has_phy = true;
    }

    // 5. Program SEB, BigMAC, ETX, and ERX.
    w32(mmio, kGregCfg, 0x02u); // 32-byte burst
    w32(mmio, kBmacTxSwReset, 0u);
    w32(mmio, kBmacRxSwReset, 0u);
    w32(mmio, kBmacXifCfg, 0x01u); // Output driver enable, MII active

    w32(mmio, kBmacIpg1, 8u);
    w32(mmio, kBmacIpg2, 4u);
    w32(mmio, kBmacAlimit, 16u);
    w32(mmio, kBmacSlot, 0x40u);
    w32(mmio, kBmacPalen, 7u);
    w32(mmio, kBmacPapat, 0x55u);
    w32(mmio, kBmacTxSfd, 0xD5u);
    w32(mmio, kBmacJam, 4u);
    w32(mmio, kBmacTxMax, 1518u);
    w32(mmio, kBmacTxMin, 64u);
    w32(mmio, kBmacRxMax, 1518u);
    w32(mmio, kBmacRxMin, 64u);

    w32(mmio, kBmacMacAddr2, (static_cast<uint32_t>(d.base.mac[0]) << 8) | d.base.mac[1]);
    w32(mmio, kBmacMacAddr1, (static_cast<uint32_t>(d.base.mac[2]) << 8) | d.base.mac[3]);
    w32(mmio, kBmacMacAddr0, (static_cast<uint32_t>(d.base.mac[4]) << 8) | d.base.mac[5]);
    w32(mmio, kBmacRandSeed, ((static_cast<uint32_t>(d.base.mac[5]) << 8) | d.base.mac[4]) & 0x3FFu);
    for (uint32_t i = 0; i < 4u; ++i) w32(mmio, kBmacHtable0 + i * 4u, 0xFFFFu);

    w32(mmio, kEtxRing, d.tx_ring_pa);
    w32(mmio, kEtxRsize, (kTxRingEntries / 16u) - 1u);
    w32(mmio, kEtxCfg, 0x0001u | (0x10u << 1) | 0x0400u); // DMA enable, threshold=16, IRQ immed

    w32(mmio, kErxRing, d.rx_ring_pa);
    w32(mmio, kErxCfg, 0x0001u | (1u << 9)); // DMA enable, 64 RX descriptors, 0-byte offset

    w32(mmio, kBmacTxCfg, kTxCfgEnable | kTxCfgFullDplx);
    w32(mmio, kBmacRxCfg, kRxCfgEnable | kRxCfgHashEn);
    w32(mmio, kGregImask, ~(kGregStatRxDone | kGregStatTxDone));
    nic_mb();

    d.base.name = "sunhme";
    d.base.rx_ring_size = kRxRingEntries;
    d.base.needs_rx_poll_sleep = true;
    d.base.tx_frame = sunhme_tx_frame;
    d.base.rx_has_pending = sunhme_rx_has_pending;
    d.base.rx_pop = sunhme_rx_pop;
    d.base.rx_repost = sunhme_rx_repost;
    d.base.ack_irq = sunhme_ack_irq;
    d.base.set_promisc = sunhme_set_promisc;
    if (d.has_phy) d.base.link_up = sunhme_link_up;

    nic_claim_irq(&d.base, ring, pinfo.irq);
    {
        usr::KlogLine log(ring);
        log.s("sunhme: mac ");
        for (uint32_t i = 0; i < 6u; ++i) log.s(i ? ":" : "").x(d.base.mac[i], 2);
        log.s(" irq ").u(pinfo.irq);
    }
    return probe.done();
}

} // namespace net
