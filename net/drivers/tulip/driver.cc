// DEC 21040 / 21041 / 21140 / 21142 / 21143 Tulip PCI Ethernet driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/nic.h"

// Digital Equipment Corporation (DEC) 21x4x Tulip / FasterNet PCI Ethernet driver
// supporting 21040, 21041, 21140, 21142, and 21143 (PReP Motorola PowerStack,
// CHRP, Alpha, x86, and QEMU -device tulip).
// Prefers BAR1 MMIO (CBMA) with BAR0 I/O port (CBIO) fallback on x86/x86_64.

namespace net {
namespace {

// Tulip Command and Status Registers (32-bit LE, 8-byte stride)
enum Csr : uintptr_t {
    kCsr0  = 0x00u, // Bus Mode
    kCsr1  = 0x08u, // Transmit Poll Demand
    kCsr2  = 0x10u, // Receive Poll Demand
    kCsr3  = 0x18u, // Receive List Base Address
    kCsr4  = 0x20u, // Transmit List Base Address
    kCsr5  = 0x28u, // Status (W1C interrupt flags)
    kCsr6  = 0x30u, // Operation Mode
    kCsr7  = 0x38u, // Interrupt Enable
    kCsr8  = 0x40u, // Missed Frames and Overflow Counter
    kCsr9  = 0x48u, // Boot ROM / Serial ROM / MII Management
    kCsr10 = 0x50u, // Boot ROM Programming Address
    kCsr11 = 0x58u, // General-Purpose Timer
    kCsr12 = 0x60u, // General-Purpose Port / SIA Status
    kCsr13 = 0x68u, // SIA Connectivity
    kCsr14 = 0x70u, // SIA Transmit and Receive
    kCsr15 = 0x78u, // SIA General
};

// PCI config space CFDD power management register (21041 / 21142 / 21143)
constexpr uint16_t kPciRegCfdd   = 0x40u;
constexpr uint32_t kCfddPmMask   = 0xC0000000u; // Sleep (31) | Snooze (30)

// CSR0 Bus Mode bits
constexpr uint32_t kCsr0SwReset  = 1u << 0;
constexpr uint32_t kCsr0Cal8     = 1u << 14;    // 8 longword cache alignment
constexpr uint32_t kCsr0Pbl8     = 8u << 8;     // 8 longword programmable burst length

// CSR5 / CSR7 Interrupt Status & Enable bits
constexpr uint32_t kCsr5TxIntr     = 1u << 0;
constexpr uint32_t kCsr5TxUflo     = 1u << 5;
constexpr uint32_t kCsr5RxIntr     = 1u << 6;
constexpr uint32_t kCsr5RxNoBuf    = 1u << 7;
constexpr uint32_t kCsr5RxDied     = 1u << 8;
constexpr uint32_t kCsr5SysErr     = 1u << 13;
constexpr uint32_t kCsr5AbnIntr    = 1u << 15;
constexpr uint32_t kCsr5NormIntr   = 1u << 16;
constexpr uint32_t kCsr5ProcMask   = 0x007E0000u; // TS (22:20) | RS (19:17)
constexpr uint32_t kCsr5W1cMask    = 0x0001FFFFu;
constexpr uint32_t kCsr7EnableMask = kCsr5NormIntr | kCsr5AbnIntr | kCsr5RxIntr |
                                     kCsr5RxNoBuf | kCsr5RxDied | kCsr5TxIntr |
                                     kCsr5TxUflo | kCsr5SysErr;

// CSR6 Operation Mode bits
constexpr uint32_t kCsr6RxOn        = 1u << 1;  // SR: Start/Stop Receive
constexpr uint32_t kCsr6Promisc     = 1u << 6;  // PR: Promiscuous Mode
constexpr uint32_t kCsr6PassMulti   = 1u << 7;  // PM: Pass All Multicast
constexpr uint32_t kCsr6FullDuplex  = 1u << 9;  // FD: Full Duplex
constexpr uint32_t kCsr6TxOn        = 1u << 13; // ST: Start/Stop Transmit
constexpr uint32_t kCsr6PortSelect  = 1u << 18; // PS: MII/SYM (1) vs 10Mbps SIA (0)
constexpr uint32_t kCsr6HeartBeatDis= 1u << 19; // HBD: Heartbeat Disable (MII/100M)
constexpr uint32_t kCsr6StoreFwd    = 1u << 21; // SF: Store and Forward (2114x)
constexpr uint32_t kCsr6TxThresh    = 1u << 22; // TTM: Transmit Threshold Mode (10M)
constexpr uint32_t kCsr6Pcs         = 1u << 23; // PCS: PCS Function
constexpr uint32_t kCsr6Scrambler   = 1u << 24; // SCR: Scrambler Mode
constexpr uint32_t kCsr6MustBeOne   = 1u << 25; // MBO: Reserved, must be 1 on 2114x

// CSR9 Serial EEPROM (93C46/93C56) bit-bang constants
constexpr uint32_t kEeCs        = 0x0001u;
constexpr uint32_t kEeClk       = 0x0002u;
constexpr uint32_t kEeDataWr    = 0x0004u;
constexpr uint32_t kEeDataRd    = 0x0008u;
constexpr uint32_t kEeEnb       = 0x4800u | kEeCs;
constexpr uint32_t kEeReadCmd   = 6u;

// CSR9 MII Management (MDIO) bit-bang constants
constexpr uint32_t kMdioClk     = 0x10000u;
constexpr uint32_t kMdioWr1     = 0x20000u;
constexpr uint32_t kMdioEnbIn   = 0x40000u;
constexpr uint32_t kMdioRd      = 0x80000u;

// MII registers
constexpr uint32_t kMiiBmsr     = 1u;
constexpr uint32_t kMiiPhysId1  = 2u;
constexpr uint32_t kMiiPhysId2  = 3u;
constexpr uint16_t kBmsrLinkUp  = 0x0004u;

// Descriptor status/control bits
constexpr uint32_t kDescOwn       = 1u << 31; // Owned by Tulip DMA
constexpr uint32_t kRxDescLast    = 1u << 8;  // LS: Last Descriptor
constexpr uint32_t kRxDescFirst   = 1u << 9;  // FS: First Descriptor
constexpr uint32_t kRxDescErr     = 1u << 15; // ES: Error Summary
constexpr uint32_t kDescEndRing   = 1u << 25; // RER / TER: End of Ring
constexpr uint32_t kTxDescSetup   = 1u << 27; // SET: Setup Packet
constexpr uint32_t kTxDescFirst   = 1u << 29; // FS: First Segment
constexpr uint32_t kTxDescLast    = 1u << 30; // LS: Last Segment
constexpr uint32_t kTxDescIntr    = 1u << 31; // IC: Interrupt on Completion

// Descriptor ring and DMA buffer layout (64 KiB contiguous <4 GiB)
constexpr uint32_t kRxRingSize    = 16u;
constexpr uint32_t kTxRingSize    = 16u;
constexpr uint32_t kBufStride     = 1536u;
constexpr uint32_t kSetupFrameLen = 192u;

struct alignas(16) TulipDesc {
    uint32_t status;
    uint32_t length;
    uint32_t buffer1;
    uint32_t buffer2;
};
static_assert(sizeof(TulipDesc) == 16, "Tulip descriptor must be 16 bytes");

struct TulipDma {
    alignas(16) TulipDesc rx[kRxRingSize];
    alignas(16) TulipDesc tx[kTxRingSize];
    alignas(16) uint32_t setup_frame[kSetupFrameLen / 4u];
    alignas(64) uint8_t rx_bufs[kRxRingSize][kBufStride];
    alignas(64) uint8_t tx_bufs[kTxRingSize][kBufStride];
};

#if defined(__i386__) || defined(__x86_64__)
inline uint32_t io_r32(uint16_t port) {
    uint32_t v = 0;
    asm volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline void io_w32(uint16_t port, uint32_t v) {
    asm volatile("outl %0, %1" : : "a"(v), "Nd"(port));
}
#endif

struct NicTulip {
    NicDev base{};
    uintptr_t mmio = 0;
    uint16_t io_port = 0;
    uint16_t device_id = 0;
    uint8_t rev = 0;
    bool use_mmio = false;
    bool irq_claimed = false;
    int32_t phy_addr = -1;
    uint32_t csr6 = 0;

    TulipDma* dma = nullptr;
    uint64_t dma_pa = 0;
    uint32_t rx_idx = 0;
    uint32_t tx_idx = 0;

    inline uint32_t r32(uintptr_t off) const {
        if (use_mmio) {
            return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(mmio + off));
        }
#if defined(__i386__) || defined(__x86_64__)
        return io_r32(static_cast<uint16_t>(io_port + off));
#else
        return 0u;
#endif
    }

    inline void w32(uintptr_t off, uint32_t v) const {
        if (use_mmio) {
            *reinterpret_cast<volatile uint32_t*>(mmio + off) = abi::cpu_to_le32(v);
        } else {
#if defined(__i386__) || defined(__x86_64__)
            io_w32(static_cast<uint16_t>(io_port + off), v);
#endif
        }
        nic_mb();
    }

    inline uint32_t dma_addr_of(const void* p) const {
        return static_cast<uint32_t>(dma_pa + reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(dma));
    }
};

uint32_t tulip_read_eeprom(const NicTulip& d, uint32_t location, uint32_t addr_len) {
    if (location >= (1u << addr_len)) return 0u;
    const uint32_t read_cmd = location | (kEeReadCmd << addr_len);
    uint32_t retval = 0u;

    d.w32(kCsr9, kEeEnb & ~kEeCs);
    d.w32(kCsr9, kEeEnb);

    for (int32_t i = static_cast<int32_t>(4u + addr_len); i >= 0; --i) {
        const uint32_t dataval = (read_cmd & (1u << static_cast<uint32_t>(i))) ? kEeDataWr : 0u;
        d.w32(kCsr9, kEeEnb | dataval);
        (void)d.r32(kCsr9);
        d.w32(kCsr9, kEeEnb | dataval | kEeClk);
        (void)d.r32(kCsr9);
        retval = (retval << 1) | ((d.r32(kCsr9) & kEeDataRd) ? 1u : 0u);
    }
    d.w32(kCsr9, kEeEnb);
    (void)d.r32(kCsr9);

    for (uint32_t i = 0; i < 16u; ++i) {
        d.w32(kCsr9, kEeEnb | kEeClk);
        (void)d.r32(kCsr9);
        retval = (retval << 1) | ((d.r32(kCsr9) & kEeDataRd) ? 1u : 0u);
        d.w32(kCsr9, kEeEnb);
        (void)d.r32(kCsr9);
    }

    d.w32(kCsr9, kEeEnb & ~kEeCs);
    return retval;
}

bool tulip_read_mac_21040(const NicTulip& d, uint8_t mac[6]) {
    d.w32(kCsr9, 0u); // Reset Ethernet Address ROM pointer
    for (uint32_t i = 0; i < 200u; ++i) nic_mb();
    for (uint32_t i = 0; i < 6u; ++i) {
        uint32_t v = 0x80000000u;
        for (uint32_t spin = 0; spin < 100000u; ++spin) {
            v = d.r32(kCsr9);
            if ((v & 0x80000000u) == 0u) break;
        }
        mac[i] = static_cast<uint8_t>(v & 0xFFu);
    }
    return nic_mac_valid(mac);
}

bool tulip_read_mac_srom(const NicTulip& d, uint8_t mac[6]) {
    const uint32_t addr_len = (tulip_read_eeprom(d, 0xFFu, 8u) & 0x40000u) ? 8u : 6u;
    uint8_t ee[128]{};
    for (uint32_t w = 0; w < 64u; ++w) {
        const uint32_t val = tulip_read_eeprom(d, w, addr_len);
        ee[w * 2u] = static_cast<uint8_t>(val & 0xFFu);
        ee[w * 2u + 1u] = static_cast<uint8_t>((val >> 8) & 0xFFu);
    }

    // Standard DEC SROM places the MAC at offset 20; legacy boards put it at offset 0 (mirrored at 16).
    uint32_t sa_off = 0u;
    for (uint32_t i = 0; i < 8u; ++i) {
        if (ee[i] != ee[16u + i]) {
            sa_off = 20u;
            break;
        }
    }

    for (uint32_t i = 0; i < 6u; ++i) mac[i] = ee[sa_off + i];
    if (nic_mac_valid(mac)) return true;

    const uint32_t alt_off = (sa_off == 20u) ? 0u : 20u;
    for (uint32_t i = 0; i < 6u; ++i) mac[i] = ee[alt_off + i];
    return nic_mac_valid(mac);
}

uint16_t tulip_mdio_read(const NicTulip& d, uint32_t phy, uint32_t reg) {
    const uint32_t cmd = (0xF6u << 10) | ((phy & 0x1Fu) << 5) | (reg & 0x1Fu);
    for (uint32_t i = 0; i < 33u; ++i) {
        d.w32(kCsr9, kMdioWr1);
        (void)d.r32(kCsr9);
        d.w32(kCsr9, kMdioWr1 | kMdioClk);
        (void)d.r32(kCsr9);
    }
    for (int32_t i = 15; i >= 0; --i) {
        const uint32_t bit = (cmd & (1u << static_cast<uint32_t>(i))) ? kMdioWr1 : 0u;
        d.w32(kCsr9, bit);
        (void)d.r32(kCsr9);
        d.w32(kCsr9, bit | kMdioClk);
        (void)d.r32(kCsr9);
    }
    uint32_t val = 0u;
    for (uint32_t i = 0; i < 19u; ++i) {
        d.w32(kCsr9, kMdioEnbIn);
        (void)d.r32(kCsr9);
        val = (val << 1) | ((d.r32(kCsr9) & kMdioRd) ? 1u : 0u);
        d.w32(kCsr9, kMdioEnbIn | kMdioClk);
        (void)d.r32(kCsr9);
    }
    return static_cast<uint16_t>((val >> 1) & 0xFFFFu);
}

int32_t tulip_probe_mii_phy(const NicTulip& d) {
    for (uint32_t phy = 0; phy < 32u; ++phy) {
        const uint16_t id1 = tulip_mdio_read(d, phy, kMiiPhysId1);
        const uint16_t id2 = tulip_mdio_read(d, phy, kMiiPhysId2);
        if ((id1 != 0x0000u && id1 != 0xFFFFu) || (id2 != 0x0000u && id2 != 0xFFFFu)) {
            return static_cast<int32_t>(phy);
        }
    }
    return -1;
}

void tulip_stop_rxtx(const NicTulip& d) {
    const uint32_t mode = d.r32(kCsr6);
    if ((mode & (kCsr6RxOn | kCsr6TxOn)) != 0u) {
        d.w32(kCsr6, mode & ~(kCsr6RxOn | kCsr6TxOn));
        for (uint32_t spin = 0; spin < 20000u && (d.r32(kCsr5) & kCsr5ProcMask) != 0u; ++spin) {
            nic_mb();
        }
    }
}

// Build a 192-byte Tulip perfect-filtering setup frame:
// slots 0..14 = broadcast (FF:FF:FF:FF:FF:FF), slot 15 = station MAC.
void tulip_build_setup_frame(NicTulip& d) {
    uint32_t* sf = d.dma->setup_frame;
    for (uint32_t i = 0; i < 15u * 3u; ++i) {
        sf[i] = abi::cpu_to_le32(0xFFFFFFFFu);
    }
    const uint8_t* m = d.base.mac;
    const uint32_t w0 = static_cast<uint32_t>(m[0]) | (static_cast<uint32_t>(m[1]) << 8);
    const uint32_t w1 = static_cast<uint32_t>(m[2]) | (static_cast<uint32_t>(m[3]) << 8);
    const uint32_t w2 = static_cast<uint32_t>(m[4]) | (static_cast<uint32_t>(m[5]) << 8);
    sf[45] = abi::cpu_to_le32(w0 | (w0 << 16));
    sf[46] = abi::cpu_to_le32(w1 | (w1 << 16));
    sf[47] = abi::cpu_to_le32(w2 | (w2 << 16));
}

void tulip_send_setup_frame(NicTulip& d) {
    tulip_build_setup_frame(d);

    const uint32_t idx = d.tx_idx;
    volatile TulipDesc& td = d.dma->tx[idx];
    const uint32_t saved_buf1 = td.buffer1;
    const uint32_t end_ring = (idx == kTxRingSize - 1u) ? kDescEndRing : 0u;

    td.buffer1 = abi::cpu_to_le32(d.dma_addr_of(d.dma->setup_frame));
    td.buffer2 = 0u;
    td.length = abi::cpu_to_le32(kSetupFrameLen | kTxDescSetup | kTxDescIntr | end_ring);
    nic_dma_wmb();
    td.status = abi::cpu_to_le32(kDescOwn);
    nic_dma_wmb();

    d.tx_idx = (idx + 1u) % kTxRingSize;
    d.w32(kCsr6, d.csr6 | kCsr6TxOn);
    d.w32(kCsr1, 0u);

    for (uint32_t spin = 0; spin < 200000u && (abi::le32_to_cpu(td.status) & kDescOwn) != 0u; ++spin) {
        nic_mb();
    }
    td.buffer1 = saved_buf1;
    td.length = abi::cpu_to_le32(end_ring);
    nic_dma_wmb();
}

void tulip_setup_media(NicTulip& d) {
    if (d.device_id == abi::kPciDevDec21040) {
        // 21040 internal SIA: reset SIA, suppress bogus pre-NWay FD interrupts, configure 10Base-T.
        d.w32(kCsr11, 0x6969u);
        d.w32(kCsr13, 0u);
        d.w32(kCsr14, 0xFFFFu);
        d.w32(kCsr15, 0x0000u);
        d.w32(kCsr13, 0x8F01u);
        d.csr6 = kCsr6PassMulti;
    } else if (d.device_id == abi::kPciDevDec21041) {
        // 21041 internal SIA: auto-negotiation (rev >= 0x20) or half-duplex 10Base-T.
        d.w32(kCsr13, 0u);
        d.w32(kCsr14, d.rev < 0x20u ? 0xFF3Fu : 0xFFFFu);
        d.w32(kCsr15, 0x0008u);
        d.w32(kCsr13, 0xEF01u);
        d.csr6 = kCsr6PassMulti;
    } else {
        // 21140 / 21142 / 21143: probe for external MII PHY, else use internal SIA/SYM.
        d.phy_addr = tulip_probe_mii_phy(d);
        if (d.phy_addr >= 0) {
            if (d.device_id == abi::kPciDevDec21142) {
                d.w32(kCsr13, 0u);
                d.w32(kCsr14, 0u);
                d.w32(kCsr15, 0x0008u);
            }
            d.csr6 = kCsr6MustBeOne | kCsr6StoreFwd | kCsr6PortSelect | kCsr6HeartBeatDis |
                     kCsr6FullDuplex | kCsr6PassMulti;
        } else if (d.device_id == abi::kPciDevDec21142) {
            // 21142/21143 internal SIA/NWay
            d.w32(kCsr13, 0u);
            d.w32(kCsr14, 0x7F3Fu);
            d.w32(kCsr15, 0x0008u);
            d.w32(kCsr13, 0x0001u);
            d.csr6 = kCsr6MustBeOne | kCsr6StoreFwd | kCsr6TxThresh | kCsr6FullDuplex | kCsr6PassMulti;
        } else {
            // 21140 non-MII 100Base-TX / SYM fallback
            d.csr6 = kCsr6MustBeOne | kCsr6Scrambler | kCsr6Pcs | kCsr6StoreFwd |
                     kCsr6PortSelect | kCsr6HeartBeatDis | kCsr6PassMulti;
        }
    }
}

void tulip_tx_frame(NicDev* self, abi::IoRing& /*ring*/, const uint8_t* frame, size_t len) {
    auto* d = reinterpret_cast<NicTulip*>(self);
    if (!frame || len == 0u || len > 1514u) return;

    const uint32_t idx = d->tx_idx;
    volatile TulipDesc& td = d->dma->tx[idx];
    for (uint32_t spin = 0; spin < 200000u && (abi::le32_to_cpu(td.status) & kDescOwn) != 0u; ++spin) {
        nic_mb();
    }
    if ((abi::le32_to_cpu(td.status) & kDescOwn) != 0u) return;

    const uint32_t send_len = nic_copy_pad_tx(d->dma->tx_bufs[idx], frame, len);
    const uint32_t end_ring = (idx == kTxRingSize - 1u) ? kDescEndRing : 0u;

    td.buffer1 = abi::cpu_to_le32(d->dma_addr_of(d->dma->tx_bufs[idx]));
    td.buffer2 = 0u;
    td.length = abi::cpu_to_le32((send_len & 0x7FFu) | kTxDescFirst | kTxDescLast | kTxDescIntr | end_ring);
    nic_dma_wmb();
    td.status = abi::cpu_to_le32(kDescOwn);
    nic_dma_wmb();

    d->tx_idx = (idx + 1u) % kTxRingSize;
    d->w32(kCsr1, 0u); // TX Poll Demand
}

bool tulip_rx_has_pending(const NicDev* self) {
    const auto* d = reinterpret_cast<const NicTulip*>(self);
    nic_dma_rmb();
    const volatile TulipDesc& rd = d->dma->rx[d->rx_idx];
    return (abi::le32_to_cpu(rd.status) & kDescOwn) == 0u;
}

void tulip_rearm_rx(NicTulip& d, uint32_t idx) {
    volatile TulipDesc& rd = d.dma->rx[idx];
    const uint32_t end_ring = (idx == kRxRingSize - 1u) ? kDescEndRing : 0u;
    rd.length = abi::cpu_to_le32((kBufStride & 0x7FFu) | end_ring);
    rd.buffer1 = abi::cpu_to_le32(d.dma_addr_of(d.dma->rx_bufs[idx]));
    rd.buffer2 = 0u;
    nic_dma_wmb();
    rd.status = abi::cpu_to_le32(kDescOwn);
    nic_dma_wmb();
}

bool tulip_rx_pop(NicDev* self, const volatile uint8_t** frame_out, uint32_t* len_out, uint32_t* token_out) {
    auto* d = reinterpret_cast<NicTulip*>(self);
    nic_dma_rmb();

    for (uint32_t tries = 0; tries < kRxRingSize; ++tries) {
        const uint32_t idx = d->rx_idx;
        const volatile TulipDesc& rd = d->dma->rx[idx];
        const uint32_t st = abi::le32_to_cpu(rd.status);
        if ((st & kDescOwn) != 0u) return false;

        d->rx_idx = (idx + 1u) % kRxRingSize;
        const uint32_t raw_len = (st >> 16) & 0x3FFFu;
        if ((st & kRxDescErr) == 0u &&
            (st & (kRxDescFirst | kRxDescLast)) == (kRxDescFirst | kRxDescLast) &&
            raw_len >= 18u && raw_len <= 1522u) {
            *frame_out = d->dma->rx_bufs[idx];
            *len_out = raw_len - 4u; // Strip 4-byte Ethernet FCS
            *token_out = idx;
            return true;
        }

        tulip_rearm_rx(*d, idx);
        d->w32(kCsr2, 0u);
    }
    return false;
}

void tulip_rx_repost(NicDev* self, uint32_t token) {
    auto* d = reinterpret_cast<NicTulip*>(self);
    if (token >= kRxRingSize) return;
    tulip_rearm_rx(*d, token);
    d->w32(kCsr2, 0u); // RX Poll Demand
}

void tulip_ack_irq(NicDev* self) {
    auto* d = reinterpret_cast<NicTulip*>(self);
    const uint32_t st = d->r32(kCsr5);
    const uint32_t w1c = st & kCsr5W1cMask;
    if (w1c != 0u) {
        d->w32(kCsr5, w1c);
    }
    if ((st & kCsr5RxNoBuf) != 0u) {
        d->w32(kCsr2, 0u);
    }
}

bool tulip_link_up(NicDev* self) {
    auto* d = reinterpret_cast<NicTulip*>(self);
    if (d->phy_addr >= 0) {
        (void)tulip_mdio_read(*d, static_cast<uint32_t>(d->phy_addr), kMiiBmsr);
        const uint16_t bmsr = tulip_mdio_read(*d, static_cast<uint32_t>(d->phy_addr), kMiiBmsr);
        if (bmsr != 0x0000u && bmsr != 0xFFFFu) {
            return (bmsr & kBmsrLinkUp) != 0u;
        }
    }
    return true;
}

int32_t tulip_set_promisc(NicDev* self, abi::IoRing& /*ring*/, bool on) {
    auto* d = reinterpret_cast<NicTulip*>(self);
    if (on) {
        d->csr6 |= kCsr6Promisc;
    } else {
        d->csr6 &= ~kCsr6Promisc;
    }
    d->w32(kCsr6, d->csr6 | kCsr6TxOn | kCsr6RxOn);
    const bool actual = (d->r32(kCsr6) & kCsr6Promisc) != 0u;
    return actual == on ? abi::kErrOk : abi::kErrIo;
}

void tulip_stop(NicDev* self, abi::IoRing& /*ring*/) {
    auto* d = reinterpret_cast<NicTulip*>(self);
    d->w32(kCsr7, 0u);
    tulip_stop_rxtx(*d);
    d->w32(kCsr5, kCsr5W1cMask);
    d->w32(kCsr0, kCsr0SwReset);
}

const char* tulip_chip_name(uint16_t device_id) {
    switch (device_id) {
        case abi::kPciDevDec21040: return "tulip-21040";
        case abi::kPciDevDec21041: return "tulip-21041";
        case abi::kPciDevDec21140: return "tulip-21140";
        case abi::kPciDevDec21142: return "tulip-21143";
        default:                   return "tulip";
    }
}

} // namespace

NicDev* probe_tulip_pci(abi::IoRing& ring, const abi::PciDevInfo& info) {
    NicProbe<NicTulip> probe(ring);
    if (!probe.dev) return nullptr;
    NicTulip& d = *probe.dev;

    // Prefer BAR1 MMIO (CBMA); fall back to BAR0 I/O port (CBIO) on x86/x86_64.
    if (abi::pci_bar_va(info, 1) != 0u) {
        d.mmio = abi::pci_bar_va(info, 1);
        d.use_mmio = true;
    } else if (abi::pci_bar_va(info, 0) != 0u) {
        d.mmio = abi::pci_bar_va(info, 0);
        d.use_mmio = true;
    } else {
#if defined(__i386__) || defined(__x86_64__)
        if (abi::pci_bar_port(info, 0) != 0u) {
            d.io_port = abi::pci_bar_port(info, 0);
            d.use_mmio = false;
        } else {
            return nullptr;
        }
#else
        return nullptr;
#endif
    }

    d.device_id = info.device;
    d.rev = info.rev;

    // Wake 21041 / 21142 / 21143 from PCI sleep/snooze mode before touching CSRs.
    if (d.device_id != abi::kPciDevDec21040 && info.vendor != 0u) {
        const uint32_t bdf = abi::pci_encode_bdf(info.bus, info.slot, info.func);
        (void)usr::pci_cfg_write_masked(ring, bdf, kPciRegCfdd, 0u, kCfddPmMask);
    }

    // 1. Software reset and enable PCI bus mastering.
    d.w32(kCsr7, 0u);
    d.w32(kCsr0, kCsr0SwReset);
    usr::sleep_ms(ring, 2u);
    d.w32(kCsr0, kCsr0Cal8 | kCsr0Pbl8);
    (void)d.r32(kCsr8); // Clear missed-frame counter
    usr::pci_dma_on(ring, info);

    // 2. Read MAC address from 21040 Address ROM or 21041/2114x Serial EEPROM.
    bool have_mac = (d.device_id == abi::kPciDevDec21040)
                        ? tulip_read_mac_21040(d, d.base.mac)
                        : tulip_read_mac_srom(d, d.base.mac);
    if (!have_mac) {
        nic_set_fallback_mac(d.base.mac, 0x41u);
    }

    // 3. Allocate contiguous <4 GiB DMA memory for RX/TX rings, setup frame, and packet buffers.
    uint64_t dma_pa = 0;
    const uintptr_t dma_va = nic_dma_alloc(&d.base, ring, static_cast<uint32_t>(sizeof(TulipDma)), &dma_pa, kDma32);
    if (!dma_va) return nullptr;
    d.dma = reinterpret_cast<TulipDma*>(dma_va);
    d.dma_pa = dma_pa;

    for (uint32_t i = 0; i < kRxRingSize; ++i) {
        tulip_rearm_rx(d, i);
    }
    for (uint32_t i = 0; i < kTxRingSize; ++i) {
        const uint32_t end_ring = (i == kTxRingSize - 1u) ? kDescEndRing : 0u;
        d.dma->tx[i].status = 0u;
        d.dma->tx[i].length = abi::cpu_to_le32(end_ring);
        d.dma->tx[i].buffer1 = abi::cpu_to_le32(d.dma_addr_of(d.dma->tx_bufs[i]));
        d.dma->tx[i].buffer2 = 0u;
    }
    nic_dma_wmb();

    // 4. Load descriptor ring base addresses and configure media/SIA/MII.
    d.w32(kCsr3, d.dma_addr_of(d.dma->rx));
    d.w32(kCsr4, d.dma_addr_of(d.dma->tx));
    tulip_setup_media(d);

    // 5. Transmit 192-byte perfect-filtering setup frame to load our station MAC + broadcast.
    tulip_send_setup_frame(d);

    // 6. Claim IRQ (if available), unmask interrupts, and start RX/TX engines.
    d.irq_claimed = info.irq != 0u && nic_claim_irq(&d.base, ring, info.irq);
    d.w32(kCsr5, kCsr5W1cMask);
    d.w32(kCsr7, d.irq_claimed ? kCsr7EnableMask : 0u);
    d.w32(kCsr6, d.csr6 | kCsr6TxOn | kCsr6RxOn);
    d.w32(kCsr2, 0u); // RX Poll Demand

    d.base.name = tulip_chip_name(d.device_id);
    d.base.rx_ring_size = kRxRingSize;
    d.base.tx_frame = tulip_tx_frame;
    d.base.rx_has_pending = tulip_rx_has_pending;
    d.base.rx_pop = tulip_rx_pop;
    d.base.rx_repost = tulip_rx_repost;
    d.base.ack_irq = tulip_ack_irq;
    d.base.link_up = tulip_link_up;
    d.base.set_promisc = tulip_set_promisc;
    d.base.stop = tulip_stop;

    usr::KlogLine(ring).s(d.base.name).s(": ready (").s(d.use_mmio ? "MMIO" : "PIO").s(")");
    return probe.done();
}

} // namespace net
