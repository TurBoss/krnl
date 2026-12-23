// Sharp X68030 Neptune-X (DP8390 / NE2000) Ethernet NIC driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "drivers/nic.h"

// Native Sharp X68000/X68030 Neptune-X Ethernet driver:
// National Semiconductor DP8390 in 16-bit NE2000 layout on the X68000 expansion bus
// (typically 0x00ece200, vector 0xF9). DP8390 byte registers sit at stride-2 even
// offsets (reg * 2), the 16-bit Remote DMA data port at +0x20 (0x10 * 2) presenting
// packet bytes in memory order (big-endian 16-bit words, unswapped), and the NE2000
// reset port at +0x3E (0x1F * 2).

namespace net {

namespace {

// DP8390 Page 0 registers (even-byte stride-2 offsets from Neptune-X MMIO base)
constexpr uint16_t kRegCr     = 0x00u * 2u; // Command Register (R/W, all pages)
constexpr uint16_t kRegPstart = 0x01u * 2u; // Page Start Register (W)
constexpr uint16_t kRegPstop  = 0x02u * 2u; // Page Stop Register (W)
constexpr uint16_t kRegBnry   = 0x03u * 2u; // Boundary Pointer (R/W)
constexpr uint16_t kRegTpsr   = 0x04u * 2u; // Transmit Page Start Address (W)
constexpr uint16_t kRegTbcr0  = 0x05u * 2u; // Transmit Byte Count 0 (W)
constexpr uint16_t kRegTbcr1  = 0x06u * 2u; // Transmit Byte Count 1 (W)
constexpr uint16_t kRegIsr    = 0x07u * 2u; // Interrupt Status Register (R/W1C)
constexpr uint16_t kRegRsar0  = 0x08u * 2u; // Remote Start Address 0 (W)
constexpr uint16_t kRegRsar1  = 0x09u * 2u; // Remote Start Address 1 (W)
constexpr uint16_t kRegRbcr0  = 0x0Au * 2u; // Remote Byte Count 0 (W)
constexpr uint16_t kRegRbcr1  = 0x0Bu * 2u; // Remote Byte Count 1 (W)
constexpr uint16_t kRegRcr    = 0x0Cu * 2u; // Receive Configuration Register (W)
constexpr uint16_t kRegTcr    = 0x0Du * 2u; // Transmit Configuration Register (W)
constexpr uint16_t kRegDcr    = 0x0Eu * 2u; // Data Configuration Register (W)
constexpr uint16_t kRegImr    = 0x0Fu * 2u; // Interrupt Mask Register (W)

// DP8390 Page 1 registers (stride 2 per register)
constexpr uint16_t kRegPar0   = 0x01u * 2u; // Physical Address Registers 0..5 (R/W)
constexpr uint16_t kRegCurr   = 0x07u * 2u; // Current Page Register (R/W)
constexpr uint16_t kRegMar0   = 0x08u * 2u; // Multicast Address Registers 0..7 (R/W)

// Neptune-X NE2000 ASIC registers
constexpr uint16_t kRegData   = 0x10u * 2u; // 16-bit Remote DMA Data Port (+0x20)
constexpr uint16_t kRegReset  = 0x1Fu * 2u; // Reset Port (+0x3E, read then write)

// Command Register bits
constexpr uint8_t kCrStop     = 0x01u;
constexpr uint8_t kCrStart    = 0x02u;
constexpr uint8_t kCrTxp      = 0x04u; // Transmit Packet
constexpr uint8_t kCrRdRead   = 0x08u; // Remote DMA Read
constexpr uint8_t kCrRdWrite  = 0x10u; // Remote DMA Write
constexpr uint8_t kCrRdAbort  = 0x20u; // Abort/Complete Remote DMA
constexpr uint8_t kCrPage0    = 0x00u;
constexpr uint8_t kCrPage1    = 0x40u;

// ISR / IMR bits
constexpr uint8_t kIsrPrx     = 0x01u; // Packet Received
constexpr uint8_t kIsrPtx     = 0x02u; // Packet Transmitted
constexpr uint8_t kIsrRxe     = 0x04u; // Receive Error
constexpr uint8_t kIsrTxe     = 0x08u; // Transmit Error
constexpr uint8_t kIsrOvw     = 0x10u; // Overwrite Warning
constexpr uint8_t kIsrRdc     = 0x40u; // Remote DMA Complete
constexpr uint8_t kIsrRst     = 0x80u; // Reset Status

// DCR bits: WTS (word-wide 16-bit), LS (normal), FT1 (8-byte FIFO threshold)
constexpr uint8_t kDcrWord    = 0x49u;
constexpr uint8_t kDcrByte    = 0x48u;

// RCR bits: AB (broadcast) | AM (multicast), PRO (promiscuous), MON (monitor)
constexpr uint8_t kRcrNormal  = 0x0Cu;
constexpr uint8_t kRcrPromisc = 0x10u;
constexpr uint8_t kRcrMonitor = 0x20u;

// TCR bits
constexpr uint8_t kTcrNormal  = 0x00u;
constexpr uint8_t kTcrLoop    = 0x02u;

// Onboard 16 KiB SRAM page layout (256 bytes per page, 0x40..0x80)
constexpr uint8_t kTxStartPage = 0x40u; // 6 pages = 1536 bytes
constexpr uint8_t kRxStartPage = 0x46u; // 58 pages = 14848 bytes
constexpr uint8_t kRxStopPage  = 0x80u;

struct NeptuneNic {
    NicDev            base{};
    volatile uint8_t* mmio = nullptr;
    uint8_t           next_pkt = kRxStartPage;
    bool              promisc = false;
    bool              running = false;
    uint8_t           rx_copy[1600]{};
};

inline uint8_t reg_r(volatile uint8_t* mmio, uint16_t off) {
    return mmio[off];
}

inline void reg_w(volatile uint8_t* mmio, uint16_t off, uint8_t v) {
    mmio[off] = v;
}

// Neptune-X 16-bit data port delivers bytes in memory order (big-endian word, unswapped).
inline uint16_t data_r16(volatile uint8_t* mmio) {
    const auto* p = reinterpret_cast<const volatile uint16_t*>(mmio + kRegData);
    return abi::be16_to_cpu(*p);
}

inline void data_w16(volatile uint8_t* mmio, uint16_t v) {
    auto* p = reinterpret_cast<volatile uint16_t*>(mmio + kRegData);
    *p = abi::cpu_to_be16(v);
}

void neptune_hw_init(NeptuneNic* d) {
    volatile uint8_t* mmio = d->mmio;
    d->next_pkt = kRxStartPage;

    reg_w(mmio, kRegCr, kCrPage0 | kCrStop | kCrRdAbort);
    reg_w(mmio, kRegDcr, kDcrWord);
    reg_w(mmio, kRegRbcr0, 0u);
    reg_w(mmio, kRegRbcr1, 0u);
    reg_w(mmio, kRegRcr, kRcrMonitor);
    reg_w(mmio, kRegTcr, kTcrLoop);
    reg_w(mmio, kRegTpsr, kTxStartPage);
    reg_w(mmio, kRegPstart, kRxStartPage);
    reg_w(mmio, kRegPstop, kRxStopPage);
    reg_w(mmio, kRegBnry, static_cast<uint8_t>(kRxStopPage - 1u));
    reg_w(mmio, kRegIsr, 0xFFu);

    // Page 1: MAC address, multicast filter, CURR pointer
    reg_w(mmio, kRegCr, kCrPage1 | kCrStop | kCrRdAbort);
    for (uint16_t i = 0; i < 6u; ++i) {
        reg_w(mmio, static_cast<uint16_t>(kRegPar0 + i * 2u), d->base.mac[i]);
    }
    reg_w(mmio, kRegCurr, kRxStartPage);
    for (uint16_t i = 0; i < 8u; ++i) {
        reg_w(mmio, static_cast<uint16_t>(kRegMar0 + i * 2u), 0xFFu);
    }

    // Page 0: start NIC, enable normal RX/TX and interrupts
    reg_w(mmio, kRegCr, kCrPage0 | kCrStart | kCrRdAbort);
    reg_w(mmio, kRegRcr, d->promisc ? static_cast<uint8_t>(kRcrNormal | kRcrPromisc) : kRcrNormal);
    reg_w(mmio, kRegTcr, kTcrNormal);
    reg_w(mmio, kRegImr, static_cast<uint8_t>(kIsrPrx | kIsrPtx | kIsrOvw));
    nic_mb();
}

void neptune_rdma_read(volatile uint8_t* mmio, uint16_t card_addr, uint8_t* dst, uint16_t len) {
    if (len == 0u) return;
    reg_w(mmio, kRegCr, kCrPage0 | kCrStart | kCrRdAbort);
    reg_w(mmio, kRegIsr, kIsrRdc);
    reg_w(mmio, kRegRbcr0, static_cast<uint8_t>(len & 0xFFu));
    reg_w(mmio, kRegRbcr1, static_cast<uint8_t>(len >> 8));
    reg_w(mmio, kRegRsar0, static_cast<uint8_t>(card_addr & 0xFFu));
    reg_w(mmio, kRegRsar1, static_cast<uint8_t>(card_addr >> 8));
    reg_w(mmio, kRegCr, kCrPage0 | kCrStart | kCrRdRead);

    uint16_t i = 0;
    while (i + 1u < len) {
        const uint16_t w = data_r16(mmio);
        dst[i]      = static_cast<uint8_t>(w >> 8);
        dst[i + 1u] = static_cast<uint8_t>(w & 0xFFu);
        i = static_cast<uint16_t>(i + 2u);
    }
    if (i < len) {
        dst[i] = reg_r(mmio, kRegData);
    }

    for (uint32_t spin = 0; spin < 50000u; ++spin) {
        if ((reg_r(mmio, kRegIsr) & kIsrRdc) != 0u) break;
    }
    reg_w(mmio, kRegIsr, kIsrRdc);
}

bool neptune_rdma_write(volatile uint8_t* mmio, uint16_t card_addr, const uint8_t* src, uint16_t len) {
    if (len == 0u) return true;
    // Round up to an even byte count for 16-bit word Remote DMA writes.
    const uint16_t xfer = static_cast<uint16_t>((len + 1u) & ~1u);
    reg_w(mmio, kRegCr, kCrPage0 | kCrStart | kCrRdAbort);
    reg_w(mmio, kRegIsr, kIsrRdc);
    reg_w(mmio, kRegRbcr0, static_cast<uint8_t>(xfer & 0xFFu));
    reg_w(mmio, kRegRbcr1, static_cast<uint8_t>(xfer >> 8));
    reg_w(mmio, kRegRsar0, static_cast<uint8_t>(card_addr & 0xFFu));
    reg_w(mmio, kRegRsar1, static_cast<uint8_t>(card_addr >> 8));
    reg_w(mmio, kRegCr, kCrPage0 | kCrStart | kCrRdWrite);

    uint16_t i = 0;
    while (i + 1u < len) {
        const uint16_t w = static_cast<uint16_t>((static_cast<uint16_t>(src[i]) << 8) | src[i + 1u]);
        data_w16(mmio, w);
        i = static_cast<uint16_t>(i + 2u);
    }
    if (i < len) {
        data_w16(mmio, static_cast<uint16_t>(static_cast<uint16_t>(src[i]) << 8));
    }

    bool done = false;
    for (uint32_t spin = 0; spin < 50000u; ++spin) {
        if ((reg_r(mmio, kRegIsr) & kIsrRdc) != 0u) {
            done = true;
            break;
        }
    }
    reg_w(mmio, kRegIsr, kIsrRdc);
    return done;
}

uint8_t neptune_read_curr(volatile uint8_t* mmio) {
    reg_w(mmio, kRegCr, kCrPage1 | kCrStart | kCrRdAbort);
    const uint8_t curr = reg_r(mmio, kRegCurr);
    reg_w(mmio, kRegCr, kCrPage0 | kCrStart | kCrRdAbort);
    return curr;
}

void neptune_recover_overflow(NeptuneNic* d) {
    volatile uint8_t* mmio = d->mmio;
    ++d->base.rx_overflows;
    reg_w(mmio, kRegCr, kCrPage0 | kCrStop | kCrRdAbort);
    for (uint32_t spin = 0; spin < 20000u; ++spin) {
        if ((reg_r(mmio, kRegIsr) & kIsrRst) != 0u) break;
    }
    reg_w(mmio, kRegRbcr0, 0u);
    reg_w(mmio, kRegRbcr1, 0u);
    reg_w(mmio, kRegTcr, kTcrLoop);
    reg_w(mmio, kRegCr, kCrPage0 | kCrStart | kCrRdAbort);

    d->next_pkt = kRxStartPage;
    reg_w(mmio, kRegBnry, static_cast<uint8_t>(kRxStopPage - 1u));
    reg_w(mmio, kRegCr, kCrPage1 | kCrStart | kCrRdAbort);
    reg_w(mmio, kRegCurr, kRxStartPage);
    reg_w(mmio, kRegCr, kCrPage0 | kCrStart | kCrRdAbort);
    reg_w(mmio, kRegIsr, kIsrOvw);
    reg_w(mmio, kRegTcr, kTcrNormal);
}

void neptune_ack_irq(NicDev* self) {
    auto* d = reinterpret_cast<NeptuneNic*>(self);
    const uint8_t isr = reg_r(d->mmio, kRegIsr);
    if ((isr & kIsrOvw) != 0u) neptune_recover_overflow(d);
    const uint8_t clear = isr & static_cast<uint8_t>(kIsrPrx | kIsrPtx | kIsrRxe | kIsrTxe);
    if (clear != 0u) reg_w(d->mmio, kRegIsr, clear);
}

int32_t neptune_set_promisc(NicDev* self, abi::IoRing&, bool on) {
    auto* d = reinterpret_cast<NeptuneNic*>(self);
    d->promisc = on;
    reg_w(d->mmio, kRegRcr, on ? static_cast<uint8_t>(kRcrNormal | kRcrPromisc) : kRcrNormal);
    return abi::kErrOk;
}

bool neptune_link_up(NicDev* self) {
    return reinterpret_cast<const NeptuneNic*>(self)->running;
}

bool neptune_rx_has_pending(const NicDev* self) {
    const auto* d = reinterpret_cast<const NeptuneNic*>(self);
    return neptune_read_curr(d->mmio) != d->next_pkt;
}

bool neptune_rx_pop(NicDev* self, const volatile uint8_t** frame_out, uint32_t* len_out, uint32_t* token_out) {
    auto* d = reinterpret_cast<NeptuneNic*>(self);
    volatile uint8_t* mmio = d->mmio;
    if ((reg_r(mmio, kRegIsr) & kIsrOvw) != 0u) {
        neptune_recover_overflow(d);
        return false;
    }
    if (neptune_read_curr(mmio) == d->next_pkt) return false;

    uint8_t hdr[4]{};
    const uint16_t hdr_addr = static_cast<uint16_t>(d->next_pkt) << 8;
    neptune_rdma_read(mmio, hdr_addr, hdr, 4u);

    const uint8_t status = hdr[0];
    const uint8_t next_page = hdr[1];
    // DP8390 stores the receive byte count little-endian in bytes 2..3 of the 4-byte header.
    const uint16_t total_len = static_cast<uint16_t>(hdr[2]) | (static_cast<uint16_t>(hdr[3]) << 8);

    if (next_page < kRxStartPage || next_page >= kRxStopPage) {
        neptune_recover_overflow(d);
        return false;
    }

    const bool ok = ((status & 0x01u) != 0u) && total_len >= 18u && total_len <= 1522u;
    uint16_t frame_len = 0;
    if (ok) {
        frame_len = static_cast<uint16_t>(total_len - 4u);
        if (frame_len > sizeof(d->rx_copy)) frame_len = sizeof(d->rx_copy);

        const uint16_t data_addr = static_cast<uint16_t>(hdr_addr + 4u);
        const uint16_t ring_end  = static_cast<uint16_t>(kRxStopPage) << 8;
        if (static_cast<uint32_t>(data_addr) + frame_len <= ring_end) {
            neptune_rdma_read(mmio, data_addr, d->rx_copy, frame_len);
        } else {
            const uint16_t first = static_cast<uint16_t>(ring_end - data_addr);
            neptune_rdma_read(mmio, data_addr, d->rx_copy, first);
            neptune_rdma_read(mmio, static_cast<uint16_t>(kRxStartPage) << 8,
                              d->rx_copy + first, static_cast<uint16_t>(frame_len - first));
        }
    }

    d->next_pkt = next_page;
    const uint8_t bnry = (next_page == kRxStartPage) ? static_cast<uint8_t>(kRxStopPage - 1u)
                                                     : static_cast<uint8_t>(next_page - 1u);
    reg_w(mmio, kRegBnry, bnry);
    reg_w(mmio, kRegIsr, kIsrPrx);

    if (!ok || frame_len == 0u) return false;
    *frame_out = d->rx_copy;
    *len_out   = frame_len;
    *token_out = 0u;
    return true;
}

void neptune_rx_repost(NicDev* self, uint32_t /*token*/) {
    ++self->rx_reposted;
}

void neptune_tx_frame(NicDev* self, abi::IoRing& /*ring*/, const uint8_t* frame, size_t len) {
    auto* d = reinterpret_cast<NeptuneNic*>(self);
    if (!frame || len == 0u || len > 1518u) return;
    volatile uint8_t* mmio = d->mmio;

    // Mask DP8390 interrupts during Remote DMA write (Neptune-X has no external IRQ mask).
    reg_w(mmio, kRegImr, 0u);

    for (uint32_t spin = 0; spin < 100000u; ++spin) {
        if ((reg_r(mmio, kRegCr) & kCrTxp) == 0u) break;
    }

    uint8_t pad_buf[64]{};
    const uint8_t* src = frame;
    uint16_t tx_len = static_cast<uint16_t>(len);
    if (tx_len < 60u) {
        __builtin_memcpy(pad_buf, frame, tx_len);
        src = pad_buf;
        tx_len = 60u;
    }

    if (!neptune_rdma_write(mmio, static_cast<uint16_t>(kTxStartPage) << 8, src, tx_len)) {
        const uint8_t rst = reg_r(mmio, kRegReset);
        reg_w(mmio, kRegReset, rst);
        for (uint32_t spin = 0; spin < 50000u; ++spin) {
            if ((reg_r(mmio, kRegIsr) & kIsrRst) != 0u) break;
        }
        neptune_hw_init(d);
        return;
    }

    reg_w(mmio, kRegTpsr, kTxStartPage);
    reg_w(mmio, kRegTbcr0, static_cast<uint8_t>(tx_len & 0xFFu));
    reg_w(mmio, kRegTbcr1, static_cast<uint8_t>(tx_len >> 8));
    reg_w(mmio, kRegCr, kCrPage0 | kCrStart | kCrTxp | kCrRdAbort);
    reg_w(mmio, kRegImr, static_cast<uint8_t>(kIsrPrx | kIsrPtx | kIsrOvw));
}

void neptune_stop(NicDev* self, abi::IoRing& /*ring*/) {
    auto* d = reinterpret_cast<NeptuneNic*>(self);
    d->running = false;
    reg_w(d->mmio, kRegImr, 0u);
    reg_w(d->mmio, kRegCr, kCrPage0 | kCrStop | kCrRdAbort);
    reg_w(d->mmio, kRegIsr, 0xFFu);
}

bool neptune_reset_and_read_prom(volatile uint8_t* mmio, uint8_t sa[16]) {
    if (reg_r(mmio, kRegCr) == 0xFFu) return false;

    const uint8_t rst = reg_r(mmio, kRegReset);
    reg_w(mmio, kRegReset, rst);
    bool reset_ok = false;
    for (uint32_t spin = 0; spin < 50000u; ++spin) {
        if ((reg_r(mmio, kRegIsr) & kIsrRst) != 0u) {
            reset_ok = true;
            break;
        }
    }
    if (!reset_ok) return false;
    reg_w(mmio, kRegIsr, 0xFFu);

    // Initialize DP8390 in byte mode to read the 16-byte station address PROM
    // (each byte is doubled in 16-bit NE2000 PROM layout).
    reg_w(mmio, kRegCr, kCrPage0 | kCrStop | kCrRdAbort);
    reg_w(mmio, kRegDcr, kDcrByte);
    reg_w(mmio, kRegRbcr0, 0u);
    reg_w(mmio, kRegRbcr1, 0u);
    reg_w(mmio, kRegImr, 0u);
    reg_w(mmio, kRegIsr, 0xFFu);
    reg_w(mmio, kRegRcr, kRcrMonitor);
    reg_w(mmio, kRegTcr, kTcrLoop);

    reg_w(mmio, kRegRbcr0, 32u);
    reg_w(mmio, kRegRbcr1, 0u);
    reg_w(mmio, kRegRsar0, 0u);
    reg_w(mmio, kRegRsar1, 0u);
    reg_w(mmio, kRegCr, kCrPage0 | kCrStart | kCrRdRead);

    for (int i = 0; i < 16; ++i) {
        sa[i] = reg_r(mmio, kRegData);
        (void)reg_r(mmio, kRegData);
    }
    reg_w(mmio, kRegIsr, kIsrRdc);
    reg_w(mmio, kRegDcr, kDcrWord);
    return true;
}

} // namespace

NicDev* probe_x68k_neptune(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va) return nullptr;
    auto* mmio = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(dev.mmio_va));

    uint8_t sa[16]{};
    if (!neptune_reset_and_read_prom(mmio, sa)) return nullptr;

    NicProbe<NeptuneNic> probe(ring);
    NeptuneNic* d = probe.dev;
    if (!d) return nullptr;
    d->mmio = mmio;

    if (nic_mac_valid(sa)) {
        for (int i = 0; i < 6; ++i) d->base.mac[i] = sa[i];
    } else if (nic_mac_valid(dev.mac)) {
        for (int i = 0; i < 6; ++i) d->base.mac[i] = dev.mac[i];
    } else {
        nic_set_fallback_mac(d->base.mac, 0x68u);
    }

    neptune_hw_init(d);
    d->running = true;

    d->base.name           = "x68k-neptune";
    d->base.mtu            = 1500;
    d->base.rx_ring_size   = static_cast<uint32_t>(kRxStopPage - kRxStartPage);
    d->base.set_promisc    = neptune_set_promisc;
    d->base.tx_frame       = neptune_tx_frame;
    d->base.rx_has_pending = neptune_rx_has_pending;
    d->base.rx_pop         = neptune_rx_pop;
    d->base.rx_repost      = neptune_rx_repost;
    d->base.ack_irq        = neptune_ack_irq;
    d->base.link_up        = neptune_link_up;
    d->base.stop           = neptune_stop;

    if (dev.irq != 0u) (void)nic_claim_irq(&d->base, ring, dev.irq);
    return probe.done();
}

} // namespace net
