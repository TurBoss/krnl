// Realtek RTL8111/RTL8168 PCIe Gigabit Ethernet driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nic.h"

// Realtek RTL8111 / RTL8168 / RTL8169 / RTL8101E PCIe Gigabit/Fast Ethernet driver.
// Uses 16-byte C+ descriptor rings (8 RX + 8 TX, 256-byte aligned) over BAR2/BAR0 MMIO.

namespace net {
namespace {

// Register offsets (MMIO)
constexpr uintptr_t kRegMac0      = 0x00; // MAC bytes 0..3
constexpr uintptr_t kRegMac4      = 0x04; // MAC bytes 4..5
constexpr uintptr_t kRegMar0      = 0x08; // Multicast filter 0..3
constexpr uintptr_t kRegMar4      = 0x0C; // Multicast filter 4..7
constexpr uintptr_t kRegTnpdsLo   = 0x20; // TX Normal Priority Descriptor Start Lo
constexpr uintptr_t kRegTnpdsHi   = 0x24; // TX Normal Priority Descriptor Start Hi
constexpr uintptr_t kRegThpdsLo   = 0x28; // TX High Priority Descriptor Start Lo
constexpr uintptr_t kRegThpdsHi   = 0x2C; // TX High Priority Descriptor Start Hi
constexpr uintptr_t kRegCmd       = 0x37; // Command register (8-bit)
constexpr uintptr_t kRegTpPoll    = 0x38; // Transmit Priority Polling (8-bit)
constexpr uintptr_t kRegImr       = 0x3C; // Interrupt Mask Register (16-bit)
constexpr uintptr_t kRegIsr       = 0x3E; // Interrupt Status Register (16-bit, W1C)
constexpr uintptr_t kRegTcr       = 0x40; // Transmit Configuration Register (32-bit)
constexpr uintptr_t kRegRcr       = 0x44; // Receive Configuration Register (32-bit)
constexpr uintptr_t kRegCr9346    = 0x50; // 93C46 / Config register unlock (8-bit)
constexpr uintptr_t kRegConfig2   = 0x53; // Config2 (bit 7 = ClkReqEn)
constexpr uintptr_t kRegConfig3   = 0x54; // Config3 (bit 1 = Rdy_to_L23)
constexpr uintptr_t kRegConfig5   = 0x56; // Config5 (bit 0 = ASPM_en)
constexpr uintptr_t kRegCsiDr     = 0x64; // PCIe Config Space Interface Data (32-bit)
constexpr uintptr_t kRegCsiAr     = 0x68; // PCIe Config Space Interface Address (32-bit)
constexpr uintptr_t kRegPhyStatus = 0x6C; // PHY Status (bit 1 = LinkStatus)
constexpr uintptr_t kRegEriDr     = 0x70; // Extended Register Interface Data
constexpr uintptr_t kRegEriAr     = 0x74; // Extended Register Interface Address
constexpr uintptr_t kRegEphyAr    = 0x80; // PCIe EPHY Access Register (32-bit)
constexpr uintptr_t kRegOcpDr     = 0xB0; // MAC OCP Data/Address Register (RTL8168g/h+)
constexpr uintptr_t kRegDllpr     = 0xD0; // DLLPR power-saving control (RTL8168g/h+)
constexpr uintptr_t kRegMcu       = 0xD3; // MCU / OOB control register (RTL8168g/h+)
constexpr uintptr_t kRegRms       = 0xDA; // Rx Packet Maximum Size (16-bit)
constexpr uintptr_t kRegCPlusCmd  = 0xE0; // C+ Command Register (16-bit)
constexpr uintptr_t kRegIntrMit   = 0xE2; // Interrupt Mitigation (16-bit)
constexpr uintptr_t kRegRdsarLo   = 0xE4; // RX Descriptor Start Address Lo
constexpr uintptr_t kRegRdsarHi   = 0xE8; // RX Descriptor Start Address Hi
constexpr uintptr_t kRegMtps      = 0xEC; // Max Transmit Packet Size (8-bit, *128B)
constexpr uintptr_t kRegMisc      = 0xF0; // MISC register (32-bit, RTL8168g/h+)
constexpr uintptr_t kRegMisc1     = 0xF2; // MISC_1 register (8-bit, RTL8168g/h+)
constexpr uint32_t  kMiscRxdvGate = 1u << 19; // RXDV_GATED_EN (must clear on 8168g/h/ep/fp)

// Command register bits
constexpr uint8_t kCmdTe          = 1u << 2; // Transmitter Enable
constexpr uint8_t kCmdRe          = 1u << 3; // Receiver Enable
constexpr uint8_t kCmdRst         = 1u << 4; // Software Reset

// TPPoll bits
constexpr uint8_t kTpPollNpq      = 1u << 6; // Normal Priority Queue doorbell

// CR9346 modes
constexpr uint8_t kCr9346Normal   = 0x00u;
constexpr uint8_t kCr9346Unlock   = 0xC0u;

// ISR / IMR bits
constexpr uint16_t kIrqRok        = 1u << 0; // Receive OK
constexpr uint16_t kIrqTok        = 1u << 2; // Transmit OK
constexpr uint16_t kIrqRdu        = 1u << 4; // Rx Descriptor Unavailable
constexpr uint16_t kIrqFovw       = 1u << 6; // Rx FIFO Overflow

// 16-byte C+ TX/RX descriptor flags (opts1)
constexpr uint32_t kDescOwn       = 1u << 31; // Owned by NIC
constexpr uint32_t kDescEor       = 1u << 30; // End of Ring
constexpr uint32_t kDescFs        = 1u << 29; // First Segment (TX)
constexpr uint32_t kDescLs        = 1u << 28; // Last Segment (TX)
constexpr uint32_t kDescRxRes     = 1u << 21; // Receive Error Summary (RX)
constexpr uint32_t kDescRxCrc     = 1u << 19; // CRC Error (RX)
constexpr uint32_t kDescLenMask   = 0x3FFFu;

[[maybe_unused]] constexpr uint32_t kMaxRxRingSize = 256u;
constexpr uint32_t kTxRingSize    = 16u;
constexpr uint32_t kRxBufStride   = 2048u;
constexpr uint32_t kTxBufStride   = 1536u;

struct alignas(16) RtlDesc {
    uint32_t opts1;
    uint32_t opts2;
    uint64_t addr;
};
static_assert(sizeof(RtlDesc) == 16, "RTL8111 descriptor must be 16 bytes");

struct Rtl8111Dev {
    NicDev    base;
    uintptr_t mmio = 0;
    uintptr_t rxq_va = 0;
    uint64_t  rxq_pa = 0;
    uintptr_t txq_va = 0;
    uint64_t  txq_pa = 0;
    uintptr_t pkt_va = 0;
    uint64_t  pkt_pa = 0;
    uintptr_t pkt2_va = 0;
    uint64_t  pkt2_pa = 0;
    uintptr_t tx_pkt_va = 0;
    uint64_t  tx_pkt_pa = 0;
    uint32_t  rx_ring_size = 16u;
    uint32_t  tx_cur = 0;
    uint32_t  tx_dirty = 0;    // oldest submitted descriptor not yet seen completed
    uint32_t  tx_inflight = 0; // descriptors submitted since tx_dirty
    uint32_t  rx_cur = 0;
};

Rtl8111Dev g_rtl8111{};

inline uint8_t r8(uintptr_t mmio, uintptr_t off) {
    return *reinterpret_cast<volatile uint8_t*>(mmio + off);
}
inline uint16_t r16(uintptr_t mmio, uintptr_t off) {
    return abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(mmio + off));
}
inline uint32_t r32(uintptr_t mmio, uintptr_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(mmio + off));
}
inline void w8(uintptr_t mmio, uintptr_t off, uint8_t v) {
    *reinterpret_cast<volatile uint8_t*>(mmio + off) = v;
    nic_mb();
}
inline void w16(uintptr_t mmio, uintptr_t off, uint16_t v) {
    *reinterpret_cast<volatile uint16_t*>(mmio + off) = abi::cpu_to_le16(v);
    nic_mb();
}
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(mmio + off) = abi::cpu_to_le32(v);
    nic_mb();
}

uint32_t rtl_eri_read(uintptr_t mmio, uint32_t addr) {
    w32(mmio, kRegEriAr, 0x0000F000u | (addr & 0xFFFu));
    for (uint32_t i = 0; i < 10000u; ++i) {
        if ((r32(mmio, kRegEriAr) & 0x80000000u) != 0u) break;
    }
    return r32(mmio, kRegEriDr);
}

void rtl_eri_write_mask(uintptr_t mmio, uint32_t addr, uint32_t byte_mask, uint32_t val) {
    w32(mmio, kRegEriDr, val);
    w32(mmio, kRegEriAr, 0x80000000u | ((byte_mask & 0xFu) << 12) | (addr & 0xFFFu));
    for (uint32_t i = 0; i < 10000u; ++i) {
        if ((r32(mmio, kRegEriAr) & 0x80000000u) == 0u) break;
    }
}

void rtl_eri_write(uintptr_t mmio, uint32_t addr, uint32_t val) {
    rtl_eri_write_mask(mmio, addr, 0xFu, val);
}

void rtl_eri_set_bits(uintptr_t mmio, uint32_t addr, uint32_t bits) {
    rtl_eri_write(mmio, addr, rtl_eri_read(mmio, addr) | bits);
}

void rtl_eri_clear_bits(uintptr_t mmio, uint32_t addr, uint32_t bits) {
    rtl_eri_write(mmio, addr, rtl_eri_read(mmio, addr) & ~bits);
}

// Linux r8169_main.c:rtl_reset_packet_filter — toggles ERI 0xDC bit 0 on RTL8168g/h+.
void rtl_reset_packet_filter(uintptr_t mmio) {
    const uint32_t v = rtl_eri_read(mmio, 0xDCu);
    rtl_eri_write(mmio, 0xDCu, v & ~1u);
    rtl_eri_write(mmio, 0xDCu, v | 1u);
}

// Linux r8169_main.c:rtl_set_fifo_size — required when TXCFG_AUTO_FIFO is set on RTL8168g/h+.
void rtl_set_fifo_size(uintptr_t mmio, uint16_t rx_stat, uint16_t tx_stat, uint16_t rx_dyn, uint16_t tx_dyn) {
    rtl_eri_write(mmio, 0xC8u, (static_cast<uint32_t>(rx_stat) << 16) | rx_dyn);
    rtl_eri_write(mmio, 0xE8u, (static_cast<uint32_t>(tx_stat) << 16) | tx_dyn);
}

uint16_t rtl_mac_ocp_read(uintptr_t mmio, uint32_t reg) {
    w32(mmio, kRegOcpDr, (reg & 0xFFFFu) << 15);
    return static_cast<uint16_t>(r32(mmio, kRegOcpDr) & 0xFFFFu);
}

void rtl_mac_ocp_write(uintptr_t mmio, uint32_t reg, uint16_t val) {
    w32(mmio, kRegOcpDr, 0x80000000u | ((reg & 0xFFFFu) << 15) | val);
}

void rtl_mac_ocp_modify(uintptr_t mmio, uint32_t reg, uint16_t clear_mask, uint16_t set_mask) {
    const uint16_t v = rtl_mac_ocp_read(mmio, reg);
    rtl_mac_ocp_write(mmio, reg, static_cast<uint16_t>((v & ~clear_mask) | set_mask));
}

void rtl_wait_ll_share_fifo_ready(uintptr_t mmio) {
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((r8(mmio, kRegMcu) & (1u << 1)) != 0u) break; // LINK_LIST_RDY
        nic_mb();
    }
}

uint16_t rtl_ephy_read(uintptr_t mmio, uint32_t reg) {
    w32(mmio, kRegEphyAr, (reg & 0x1Fu) << 16);
    for (uint32_t i = 0; i < 10000u; ++i) {
        const uint32_t v = r32(mmio, kRegEphyAr);
        if ((v & 0x80000000u) != 0u) return static_cast<uint16_t>(v & 0xFFFFu);
    }
    return 0xFFFFu;
}

void rtl_ephy_write(uintptr_t mmio, uint32_t reg, uint16_t val) {
    w32(mmio, kRegEphyAr, 0x80000000u | ((reg & 0x1Fu) << 16) | val);
    for (uint32_t i = 0; i < 10000u; ++i) {
        if ((r32(mmio, kRegEphyAr) & 0x80000000u) == 0u) break;
    }
}

uint32_t rtl_csi_read(uintptr_t mmio, uint32_t addr, uint32_t func) {
    w32(mmio, kRegCsiAr, (addr & 0xFFFu) | 0x0000F000u | ((func & 0x7u) << 16));
    for (uint32_t i = 0; i < 10000u; ++i) {
        if ((r32(mmio, kRegCsiAr) & 0x80000000u) != 0u) return r32(mmio, kRegCsiDr);
    }
    return ~0u;
}

void rtl_csi_write(uintptr_t mmio, uint32_t addr, uint32_t val, uint32_t func) {
    w32(mmio, kRegCsiDr, val);
    w32(mmio, kRegCsiAr, 0x80000000u | (addr & 0xFFFu) | 0x0000F000u | ((func & 0x7u) << 16));
    for (uint32_t i = 0; i < 10000u; ++i) {
        if ((r32(mmio, kRegCsiAr) & 0x80000000u) == 0u) break;
    }
}

void rtl_csi_mod(uintptr_t mmio, uint32_t addr, uint32_t mask, uint32_t set, uint32_t func) {
    const uint32_t v = rtl_csi_read(mmio, addr, func);
    rtl_csi_write(mmio, addr, (v & ~mask) | set, func);
}

void rtl_sleep_ms(abi::IoRing& ring, uint32_t ms) {
    int32_t sr = abi::kErrAgain;
    while (sr == abi::kErrAgain) {
        sr = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, ms, 114));
    }
}

// Linux r8169_main.c:rtl_enable_rxdvgate + rtl_wait_txrx_fifo_empty
void rtl_enable_rxdvgate(abi::IoRing& ring, uintptr_t mmio) {
    w32(mmio, kRegMisc, r32(mmio, kRegMisc) | kMiscRxdvGate);
    rtl_sleep_ms(ring, 2u);
    for (uint32_t i = 0; i < 42u; ++i) {
        if ((r32(mmio, kRegTcr) & (1u << 11)) != 0u) break; // TXCFG_EMPTY
        rtl_sleep_ms(ring, 1u);
    }
    for (uint32_t i = 0; i < 42u; ++i) {
        if ((r8(mmio, kRegMcu) & 0x30u) == 0x30u) break; // TX_EMPTY | RX_EMPTY
        rtl_sleep_ms(ring, 1u);
    }
}

// Linux r8169_main.c:rtl_hw_aspm_clkreq_enable(tp, false) for RTL8168h
void rtl_hw_aspm_clkreq_disable(uintptr_t mmio) {
    rtl_mac_ocp_modify(mmio, 0xE092u, 0x00FFu, 0u);
    w8(mmio, kRegConfig2, static_cast<uint8_t>(r8(mmio, kRegConfig2) & ~(1u << 7))); // ~ClkReqEn
    w8(mmio, kRegConfig5, static_cast<uint8_t>(r8(mmio, kRegConfig5) & ~(1u << 0))); // ~ASPM_en
}

// Linux r8169_main.c:rtl_hw_start_8168h_1 — exact RTL8168h (VER_46, xid=0x541) MAC/ERI/OCP/EPHY init.
void rtl_hw_start_8168h_1(uintptr_t mmio, uint32_t pci_func) {
    static constexpr struct { uint8_t reg; uint16_t mask; uint16_t bits; } kEphy[] = {
        { 0x1Eu, 0x0800u, 0x0001u },
        { 0x1Du, 0x0000u, 0x0800u },
        { 0x05u, 0xFFFFu, 0x2089u },
        { 0x06u, 0xFFFFu, 0x5881u },
        { 0x04u, 0xFFFFu, 0x854Au },
        { 0x01u, 0xFFFFu, 0x068Bu },
    };
    for (const auto& e : kEphy) {
        const uint16_t w = static_cast<uint16_t>((rtl_ephy_read(mmio, e.reg) & ~e.mask) | e.bits);
        rtl_ephy_write(mmio, e.reg, w);
    }
    rtl_set_fifo_size(mmio, 0x08u, 0x10u, 0x02u, 0x06u);
    rtl_eri_write_mask(mmio, 0xCCu, 0x1u, 0x38u);
    rtl_eri_write_mask(mmio, 0xD0u, 0x1u, 0x48u);
    rtl_csi_mod(mmio, 0x070Cu, 0xFF000000u, 0x27u << 24, pci_func); // rtl_set_def_aspm_entry_latency
    rtl_reset_packet_filter(mmio);
    rtl_eri_set_bits(mmio, 0xDCu, 0x001Cu);
    rtl_eri_write_mask(mmio, 0x5F0u, 0x3u, 0x4F87u);
    w32(mmio, kRegMisc, r32(mmio, kRegMisc) & ~kMiscRxdvGate);
    rtl_eri_write_mask(mmio, 0xC0u, 0x3u, 0x0000u);
    rtl_eri_write_mask(mmio, 0xB8u, 0x3u, 0x0000u);
    w8(mmio, kRegDllpr, static_cast<uint8_t>(r8(mmio, kRegDllpr) & ~((1u << 6) | (1u << 7))));
    w8(mmio, kRegMisc1, static_cast<uint8_t>(r8(mmio, kRegMisc1) & ~(1u << 6)));
    rtl_eri_clear_bits(mmio, 0x1B0u, 1u << 12);
    w8(mmio, kRegConfig3, static_cast<uint8_t>(r8(mmio, kRegConfig3) & ~(1u << 1))); // Rdy_to_L23
    rtl_mac_ocp_modify(mmio, 0xE056u, 0x00F0u, 0x0000u);
    rtl_mac_ocp_modify(mmio, 0xE052u, 0x6000u, 0x8008u);
    rtl_mac_ocp_modify(mmio, 0xE0D6u, 0x01FFu, 0x017Fu);
    rtl_mac_ocp_modify(mmio, 0xD420u, 0x0FFFu, 0x047Fu);
    rtl_mac_ocp_write(mmio, 0xE63Eu, 0x0001u);
    rtl_mac_ocp_write(mmio, 0xE63Eu, 0x0000u);
    rtl_mac_ocp_write(mmio, 0xC094u, 0x0000u);
    rtl_mac_ocp_write(mmio, 0xC09Eu, 0x0000u);
}

// Linux r8169_main.c:rtl_hw_init_8168g — exits OOB mode and initializes the link-list shared FIFO.
void rtl_hw_init_8168g(abi::IoRing& ring, uintptr_t mmio) {
    rtl_enable_rxdvgate(ring, mmio);
    w8(mmio, kRegCmd, static_cast<uint8_t>(r8(mmio, kRegCmd) & ~(kCmdTe | kCmdRe)));
    rtl_sleep_ms(ring, 1u);
    w8(mmio, kRegMcu, static_cast<uint8_t>(r8(mmio, kRegMcu) & ~(1u << 7))); // clear NOW_IS_OOB
    rtl_mac_ocp_modify(mmio, 0xE8DEu, static_cast<uint16_t>(1u << 14), 0u);
    rtl_wait_ll_share_fifo_ready(mmio);
    rtl_mac_ocp_modify(mmio, 0xE8DEu, 0u, static_cast<uint16_t>(1u << 15));
    rtl_wait_ll_share_fifo_ready(mmio);
}

inline uintptr_t rtl_rx_buf_va(const Rtl8111Dev* d, uint32_t idx) {
    return (idx < 128u) ? (d->pkt_va + static_cast<uintptr_t>(idx) * kRxBufStride)
                        : (d->pkt2_va + static_cast<uintptr_t>(idx - 128u) * kRxBufStride);
}

inline uint64_t rtl_rx_buf_pa(const Rtl8111Dev* d, uint32_t idx) {
    return (idx < 128u) ? (d->pkt_pa + static_cast<uint64_t>(idx) * kRxBufStride)
                        : (d->pkt2_pa + static_cast<uint64_t>(idx - 128u) * kRxBufStride);
}

bool rtl_wait_tx_slot(uintptr_t mmio, volatile RtlDesc* txd, uint32_t idx) {
    if ((abi::le32_to_cpu(txd[idx].opts1) & kDescOwn) == 0u) return true;
    w8(mmio, kRegTpPoll, kTpPollNpq); // ring full: the doorbell for the queued frames may have been dropped
    for (uint32_t spin = 0; spin < 100000u; ++spin) {
        if ((abi::le32_to_cpu(txd[idx].opts1) & kDescOwn) == 0u) {
            nic_mb();
            return true;
        }
    }
    nic_mb();
    return (abi::le32_to_cpu(txd[idx].opts1) & kDescOwn) == 0u;
}

// The RTL8168 drops TxPoll doorbells written while it is still sending a close burst; ring it again whenever a
// frame completes with more queued (as Linux r8169 does on TX completion).
void rtl8111_tx_poll(NicDev* self) {
    auto* d = reinterpret_cast<Rtl8111Dev*>(self);
    auto* txd = reinterpret_cast<volatile RtlDesc*>(d->txq_va);
    bool completed = false;
    while (d->tx_inflight != 0 && (abi::le32_to_cpu(txd[d->tx_dirty].opts1) & kDescOwn) == 0u) {
        d->tx_dirty = (d->tx_dirty + 1u) & (kTxRingSize - 1u);
        --d->tx_inflight;
        completed = true;
    }
    if (completed && d->tx_inflight != 0) w8(d->mmio, kRegTpPoll, kTpPollNpq);
}

bool rtl_submit_tx(Rtl8111Dev* d, uint64_t buf_pa, size_t frame_len, bool wait_done) {
    auto* txd = reinterpret_cast<volatile RtlDesc*>(d->txq_va);
    const uint32_t idx = d->tx_cur;
    const uint32_t eor = (idx + 1u == kTxRingSize) ? kDescEor : 0u;
    if (!rtl_wait_tx_slot(d->mmio, txd, idx)) return false;
    rtl8111_tx_poll(&d->base); // retire completed descriptors, including the one reused here
    txd[idx].addr  = abi::cpu_to_le64(buf_pa);
    txd[idx].opts2 = 0u;
    nic_mb();
    txd[idx].opts1 = abi::cpu_to_le32(kDescOwn | kDescFs | kDescLs | eor |
                                      (static_cast<uint32_t>(frame_len) & kDescLenMask));
    d->tx_cur = (idx + 1u) & (kTxRingSize - 1u);
    ++d->tx_inflight;
    nic_mb();
    w8(d->mmio, kRegTpPoll, kTpPollNpq);
    if (wait_done) {
        for (uint32_t spin = 0; spin < 200000u; ++spin) {
            if ((abi::le32_to_cpu(txd[idx].opts1) & kDescOwn) == 0u) break;
        }
        nic_mb();
    }
    return true;
}

void rtl8111_tx_frame(NicDev* self, abi::IoRing& /*ring*/, const uint8_t* frame, size_t frame_len) {
    auto* d = reinterpret_cast<Rtl8111Dev*>(self);
    if (frame_len == 0 || frame_len > 1514u) return;
    auto* txd = reinterpret_cast<volatile RtlDesc*>(d->txq_va);
    const uint32_t idx = d->tx_cur;
    if (!rtl_wait_tx_slot(d->mmio, txd, idx)) return;
    const uintptr_t off = static_cast<uintptr_t>(idx) * kTxBufStride;
    auto* buf = reinterpret_cast<uint8_t*>(d->tx_pkt_va + off);
    nic_fast_copy(buf, frame, frame_len);
    // Pad runt frames to minimum 60-byte Ethernet payload (NIC appends 4-byte FCS).
    size_t tx_len = frame_len;
    while (tx_len < 60u) buf[tx_len++] = 0u;
    (void)rtl_submit_tx(d, d->tx_pkt_pa + static_cast<uint64_t>(off), tx_len, false);
}

bool rtl8111_tx_frame_direct(NicDev* self, abi::IoRing& ring, uint32_t shm_id, uint32_t shm_off, size_t frame_len) {
    auto* d = reinterpret_cast<Rtl8111Dev*>(self);
    if (shm_id == 0 || frame_len < 60u || frame_len > 1514u) return false;
    uint64_t payload_pa = 0;
    abi::Sqe pin = usr::make_sqe(abi::OpCode::kDmaAlloc, shm_id, 0, static_cast<uint32_t>(frame_len), 1, 113);
    pin.offset = shm_off;
    pin.aux[0] = reinterpret_cast<uintptr_t>(&payload_pa);
    if (usr::ring_call(ring, pin) != 0 || payload_pa == 0) return false;
    return rtl_submit_tx(d, payload_pa, frame_len, true);
}

bool rtl8111_rx_has_pending(const NicDev* self) {
    const auto* d = reinterpret_cast<const Rtl8111Dev*>(self);
    const auto* rxd = reinterpret_cast<const volatile RtlDesc*>(d->rxq_va);
    return (abi::le32_to_cpu(rxd[d->rx_cur].opts1) & kDescOwn) == 0u;
}

void rtl8111_rx_repost(NicDev* self, uint32_t token);

bool rtl8111_rx_pop(NicDev* self, const volatile uint8_t** frame_out, uint32_t* len_out, uint32_t* token_out) {
    auto* d = reinterpret_cast<Rtl8111Dev*>(self);
    auto* rxd = reinterpret_cast<volatile RtlDesc*>(d->rxq_va);
    for (uint32_t tries = 0; tries < d->rx_ring_size; ++tries) {
        const uint32_t idx = d->rx_cur;
        const uint32_t o1 = abi::le32_to_cpu(rxd[idx].opts1);
        if ((o1 & kDescOwn) != 0u) return false;
        d->rx_cur = (idx + 1u) & (d->rx_ring_size - 1u);
        uint32_t plen = o1 & kDescLenMask;
        if ((o1 & (kDescRxRes | kDescRxCrc)) != 0u || plen < 18u || plen > kRxBufStride) {
            rtl8111_rx_repost(self, idx);
            continue;
        }
        plen -= 4u; // Strip 4-byte Ethernet FCS
        if (plen > kRxBufStride - 4u) plen = kRxBufStride - 4u;
        const uintptr_t buf_va = rtl_rx_buf_va(d, idx);
        *frame_out = reinterpret_cast<const volatile uint8_t*>(buf_va);
        *len_out   = plen;
        *token_out = idx;
        return true;
    }
    return false;
}

void rtl8111_rx_repost(NicDev* self, uint32_t token) {
    auto* d = reinterpret_cast<Rtl8111Dev*>(self);
    if (token >= d->rx_ring_size) return;
    auto* rxd = reinterpret_cast<volatile RtlDesc*>(d->rxq_va);
    const uint32_t eor = (token + 1u == d->rx_ring_size) ? kDescEor : 0u;
    rxd[token].opts2 = 0u;
    nic_mb();
    rxd[token].opts1 = abi::cpu_to_le32(kDescOwn | eor | 0x3FFFu);
    nic_mb();
    const uint16_t isr = r16(d->mmio, kRegIsr);
    if ((isr & (kIrqRdu | kIrqFovw)) != 0u) {
        ++d->base.rx_overflows;
        w16(d->mmio, kRegIsr, static_cast<uint16_t>(isr & (kIrqRdu | kIrqFovw)));
    }
    ++d->base.rx_reposted;
}

void rtl8111_ack_irq(NicDev* self) {
    auto* d = reinterpret_cast<Rtl8111Dev*>(self);
    const uint16_t isr = r16(d->mmio, kRegIsr);
    if ((isr & (kIrqRdu | kIrqFovw)) != 0u) ++d->base.rx_overflows;
    if (isr != 0u) w16(d->mmio, kRegIsr, isr); // Write-1-to-clear
}

// RTL8169/8110 and the RTL8168B, RTL8101E/8102E/8103E and RTL8401 families are run on INTx, as Linux r8169
// does: their MSI delivery is unreliable.
bool rtl_msi_unreliable(uint32_t tcr) {
    const uint32_t xid = (tcr >> 20) & 0xfcfu;
    switch (xid & 0xfc8u) {
    case 0x008u: case 0x040u: case 0x100u: case 0x180u: case 0x980u: return true;
    default: break;
    }
    switch (xid & 0x7c8u) {
    case 0x380u: case 0x348u: case 0x248u: case 0x340u: return true;
    default: break;
    }
    switch (xid & 0x7cfu) {
    case 0x349u: case 0x249u: case 0x240u: return true;
    default: return false;
    }
}

} // namespace

NicDev* probe_rtl8111_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    // BAR0 = I/O; registers are memory-mapped at BAR2 (RTL8111/8168) or BAR1 (RTL8169).
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 2) ? abi::pci_bar_va(pinfo, 2) : abi::pci_bar_va(pinfo, 1);
    if (mmio == 0) return nullptr;

    Rtl8111Dev& d = g_rtl8111;
    d = Rtl8111Dev{};
    d.mmio = mmio;

    const uint32_t xid = (r32(d.mmio, kRegTcr) >> 20) & 0x7CFu;
    const bool is_8168g_up = (xid & 0x7C0u) >= 0x4C0u;
    const uint32_t rcr_base = is_8168g_up
                            ? ((1u << 15) | (1u << 14) | (7u << 8) | (1u << 11)) // RX128_INT_EN|RX_MULTI_EN|RX_DMA_BURST|RX_EARLY_OFF
                            : ((7u << 13) | (7u << 8));

    // 1. Match Linux r8169_main.c:rtl_init_one + rtl_hw_initialize + rtl_hw_reset.
    w32(d.mmio, kRegRcr, rcr_base);
    w16(d.mmio, kRegImr, 0x0000u);
    w16(d.mmio, kRegIsr, 0xFFFFu);
    if (is_8168g_up) rtl_hw_init_8168g(ring, d.mmio);
    w8(d.mmio, kRegCmd, kCmdRst);
    for (uint32_t spin = 0; spin < 100000u; ++spin) {
        if ((r8(d.mmio, kRegCmd) & kCmdRst) == 0u) break;
        nic_mb();
    }

    // 2. Read factory 6-byte MAC address from MAC0..MAC5.
    const uint32_t mlo = r32(d.mmio, kRegMac0);
    const uint16_t mhi = r16(d.mmio, kRegMac4);
    d.base.mac[0] = static_cast<uint8_t>(mlo & 0xFFu);
    d.base.mac[1] = static_cast<uint8_t>((mlo >> 8) & 0xFFu);
    d.base.mac[2] = static_cast<uint8_t>((mlo >> 16) & 0xFFu);
    d.base.mac[3] = static_cast<uint8_t>((mlo >> 24) & 0xFFu);
    d.base.mac[4] = static_cast<uint8_t>(mhi & 0xFFu);
    d.base.mac[5] = static_cast<uint8_t>((mhi >> 8) & 0xFFu);

    // 3. Allocate 256-byte-aligned RX/TX rings and dynamically sized RX/TX packet pools.
    //    On 64-bit, place the 128 KiB (64 x 2 KiB) RX pool in a dedicated high VA window
    //    well clear of net-srv SHM and PCI MMIO; fall back to 16 x 2 KiB in the 64 KiB DMA window.
    const uintptr_t dma_base = nic_dma_va_base();
    d.rxq_va    = dma_base;
    d.txq_va    = dma_base + 0x1000u;
    d.tx_pkt_va = dma_base + 0x2000u; // 16 x 1536 = 24 KiB (0x2000..0x7FFF)
    if (!nic_alloc_dma(ring, d.rxq_va, 4096, &d.rxq_pa) ||
        !nic_alloc_dma(ring, d.txq_va, 4096, &d.txq_pa) ||
        !nic_alloc_dma(ring, d.tx_pkt_va, kTxRingSize * kTxBufStride, &d.tx_pkt_pa)) {
        return nullptr;
    }
    d.rx_ring_size = 0u;
    // Dynamically probe descending power-of-two RX ring sizes based on available DMA memory.
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    const uintptr_t hi_rx_va = 0x0000001001400000ULL;
    // Match Linux NUM_RX_DESC = 256 (two 256 KiB DMA pools = 256 x 2 KiB) when available.
    if (nic_alloc_dma(ring, hi_rx_va, 128u * kRxBufStride, &d.pkt_pa)) {
        d.pkt_va = hi_rx_va;
        if (nic_alloc_dma(ring, hi_rx_va + 128u * kRxBufStride, 128u * kRxBufStride, &d.pkt2_pa)) {
            d.pkt2_va = hi_rx_va + 128u * kRxBufStride;
            d.rx_ring_size = 256u;
        } else {
            d.rx_ring_size = 128u;
        }
    }
    constexpr uint32_t kRingCandidates[] = {64u, 32u};
#else
    const uintptr_t hi_rx_va = 0x10A00000U;
    constexpr uint32_t kRingCandidates[] = {32u};
#endif
    if (d.rx_ring_size == 0u) {
        for (uint32_t cand : kRingCandidates) {
            if (cand <= kMaxRxRingSize &&
                nic_alloc_dma(ring, hi_rx_va, cand * kRxBufStride, &d.pkt_pa)) {
                d.pkt_va = hi_rx_va;
                d.rx_ring_size = cand;
                break;
            }
        }
    }
    if (d.rx_ring_size == 0u) {
        d.pkt_va = dma_base + 0x8000u; // 16 x 2048 = 32 KiB fallback in base DMA window
        if (!nic_alloc_dma(ring, d.pkt_va, 16u * kRxBufStride, &d.pkt_pa)) {
            return nullptr;
        }
        d.rx_ring_size = 16u;
    }

    // 4. Initialize TX and RX C+ descriptor rings.
    auto* txd = reinterpret_cast<volatile RtlDesc*>(d.txq_va);
    auto* rxd = reinterpret_cast<volatile RtlDesc*>(d.rxq_va);
    for (uint32_t i = 0; i < kTxRingSize; ++i) {
        const uint32_t eor = (i + 1u == kTxRingSize) ? kDescEor : 0u;
        txd[i].opts1 = abi::cpu_to_le32(eor);
        txd[i].opts2 = 0u;
        txd[i].addr  = 0u;
    }
    for (uint32_t i = 0; i < d.rx_ring_size; ++i) {
        const uint32_t eor = (i + 1u == d.rx_ring_size) ? kDescEor : 0u;
        rxd[i].addr  = abi::cpu_to_le64(rtl_rx_buf_pa(&d, i));
        rxd[i].opts2 = 0u;
        rxd[i].opts1 = abi::cpu_to_le32(kDescOwn | eor | 0x3FFFu);
    }
    nic_mb();

    // 5. Match Linux r8169_main.c:rtl_hw_start() + rtl_hw_start_8168() + rtl_hw_start_8168h_1().
    w8(d.mmio, kRegCr9346, kCr9346Unlock);
    if (is_8168g_up) rtl_hw_aspm_clkreq_disable(d.mmio);
    w16(d.mmio, kRegCPlusCmd, static_cast<uint16_t>((r16(d.mmio, kRegCPlusCmd) & ((1u << 13) | 0x3u)) | (1u << 5)));
    if (is_8168g_up) {
        rtl_mac_ocp_write(d.mmio, 0xE048u, 1500u + 14u + 0x20u); // rtl_set_eee_txidle_timer
    }
    w8(d.mmio, kRegMtps, is_8168g_up ? 0x27u : 0x3Bu); // EarlySize (0x27) on 8168evl/g/h+, 0x3B older

    if (is_8168g_up) {
        rtl_hw_start_8168h_1(d.mmio, pinfo.func);
    }

    w16(d.mmio, kRegIntrMit, 0x0000u);
    if (is_8168g_up) {
        rtl_mac_ocp_modify(d.mmio, 0xC0ACu, 0u, 0x1F80u); // rtl_enable_exit_l1 (VER_40..LAST)
    }
    w16(d.mmio, kRegRms, is_8168g_up ? 0x4000u : static_cast<uint16_t>(kRxBufStride));

    w32(d.mmio, kRegTnpdsHi, static_cast<uint32_t>(d.txq_pa >> 32));
    w32(d.mmio, kRegTnpdsLo, static_cast<uint32_t>(d.txq_pa & 0xFFFFFFFFULL));
    w32(d.mmio, kRegThpdsHi, 0u);
    w32(d.mmio, kRegThpdsLo, 0u);
    w32(d.mmio, kRegRdsarHi, static_cast<uint32_t>(d.rxq_pa >> 32));
    w32(d.mmio, kRegRdsarLo, static_cast<uint32_t>(d.rxq_pa & 0xFFFFFFFFULL));

    w8(d.mmio, kRegCr9346, kCr9346Normal);
    (void)r8(d.mmio, kRegCmd); // rtl_pci_commit

    // Enable Transmitter & Receiver BEFORE TCR/RCR (required on RTL8168/8111 silicon).
    w8(d.mmio, kRegCmd, static_cast<uint8_t>(kCmdRe | kCmdTe));

    // Match Linux rtl_init_rxcfg + rtl_set_tx_config_registers + rtl_set_rx_mode ordering.
    w32(d.mmio, kRegRcr, rcr_base);
    w32(d.mmio, kRegTcr, (3u << 24) | (7u << 8) | (is_8168g_up ? (1u << 7) : 0u));
    w32(d.mmio, kRegMar4, 0xFFFFFFFFu);
    w32(d.mmio, kRegMar0, 0xFFFFFFFFu);
    w32(d.mmio, kRegRcr, (r32(d.mmio, kRegRcr) & ~0x3Fu) | 0x0Eu);

    // Wait up to 3s for gigabit PHY link-up (UEFI PXE shutdown can re-trigger autoneg).
    for (uint32_t i = 0; i < 300u; ++i) {
        if ((r8(d.mmio, kRegPhyStatus) & 0x02u) != 0u) break;
        int32_t sr = abi::kErrAgain;
        while (sr == abi::kErrAgain) {
            sr = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 10, 114));
        }
    }

    // 6. Enable RX/TX interrupts and claim PCI IRQ.
    w16(d.mmio, kRegIsr, 0xFFFFu);
    // TX completion wakes waiters so rtl8111_tx_poll can ring the doorbell for frames still queued.
    w16(d.mmio, kRegImr, static_cast<uint16_t>(kIrqRok | kIrqTok | kIrqRdu | kIrqFovw));

    uint32_t irq = pinfo.irq;
    if (rtl_msi_unreliable(r32(d.mmio, kRegTcr))) {
        abi::Sqe isq = usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, abi::kDevMapPciIntx, 103);
        isq.aux[0] = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
        const int32_t r = usr::ring_call(ring, isq);
        if (r > 0) irq = static_cast<uint32_t>(r);
    }
    if (irq != 0 && usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, irq, 0, 0, 0, 102)) == 0) {
        d.base.irq_id = irq;
    }

    d.base.name                = "rtl8111";
    d.base.rx_ring_size        = d.rx_ring_size;
    d.base.needs_rx_poll_sleep = true;
    d.base.tx_frame            = rtl8111_tx_frame;
    d.base.tx_frame_direct     = rtl8111_tx_frame_direct;
    d.base.rx_has_pending      = rtl8111_rx_has_pending;
    d.base.rx_pop              = rtl8111_rx_pop;
    d.base.rx_repost           = rtl8111_rx_repost;
    d.base.ack_irq             = rtl8111_ack_irq;
    d.base.tx_poll             = rtl8111_tx_poll;
    return &d.base;
}

} // namespace net
