// Intel e1000 / 8254x PCI Gigabit Ethernet driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nic.h"

namespace net {
namespace {

struct E1000RxDesc {
    uint64_t addr;
    uint16_t length;
    uint16_t checksum;
    uint8_t  status;
    uint8_t  errors;
    uint16_t special;
};

struct E1000TxDesc {
    uint64_t addr;
    uint16_t length;
    uint8_t  cso;
    uint8_t  cmd;
    uint8_t  status;
    uint8_t  css;
    uint16_t special;
};

struct E1000Dev {
    NicDev base;
    uintptr_t mmio = 0;
    uintptr_t rxq_va = 0;
    uint64_t  rxq_pa = 0;
    uintptr_t txq_va = 0;
    uint64_t  txq_pa = 0;
    uintptr_t pkt_va = 0;
    uint64_t  pkt_pa = 0;
    uint32_t  tx_tail = 0;
    uint32_t  rx_cur = 0;
};

E1000Dev g_e1000{};

inline uint32_t e_r32(uintptr_t mmio, uintptr_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(mmio + off));
}

inline void e_w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(mmio + off) = abi::cpu_to_le32(v);
    nic_mb();
}

void e1000_tx_frame(NicDev* self, abi::IoRing& /*ring*/, const uint8_t* frame, size_t frame_len) {
    auto* d = reinterpret_cast<E1000Dev*>(self);
    constexpr uint32_t kTxBufOff = 0x3000;
    auto* buf = reinterpret_cast<volatile uint8_t*>(d->pkt_va + kTxBufOff);
    for (size_t i = 0; i < frame_len; ++i) buf[i] = frame[i];
    auto* txd = reinterpret_cast<volatile E1000TxDesc*>(d->txq_va);
    const uint32_t idx = d->tx_tail;
    txd[idx].addr = abi::cpu_to_le64(d->pkt_pa + kTxBufOff);
    txd[idx].length = abi::cpu_to_le16(static_cast<uint16_t>(frame_len));
    txd[idx].cso = 0;
    txd[idx].cmd = (1u << 0) | (1u << 1) | (1u << 3); // EOP | IFCS | RS
    txd[idx].status = 0;
    txd[idx].css = 0;
    txd[idx].special = 0;
    d->tx_tail = (idx + 1u) & 7u;
    nic_mb();
    *reinterpret_cast<volatile uint32_t*>(d->mmio + 0x3818) = abi::cpu_to_le32(d->tx_tail);
    for (uint32_t spin = 0; spin < 200000u && (txd[idx].status & 1u) == 0u; ++spin) {
        nic_mb();
    }
}

bool e1000_tx_frame_direct(NicDev* self, abi::IoRing& ring, uint32_t shm_id, uint32_t shm_off, size_t frame_len) {
    auto* d = reinterpret_cast<E1000Dev*>(self);
    if (shm_id == 0 || frame_len == 0 || frame_len > 1514) return false;
    uint64_t payload_pa = 0;
    abi::Sqe pin = usr::make_sqe(abi::OpCode::kDmaAlloc, shm_id, 0, static_cast<uint32_t>(frame_len), 1, 113);
    pin.offset = shm_off;
    pin.aux[0] = reinterpret_cast<uintptr_t>(&payload_pa);
    if (usr::ring_call(ring, pin) != 0 || payload_pa == 0) return false;

    auto* txd = reinterpret_cast<volatile E1000TxDesc*>(d->txq_va);
    const uint32_t idx = d->tx_tail;
    txd[idx].addr = abi::cpu_to_le64(payload_pa);
    txd[idx].length = abi::cpu_to_le16(static_cast<uint16_t>(frame_len));
    txd[idx].cso = 0;
    txd[idx].cmd = (1u << 0) | (1u << 1) | (1u << 3);
    txd[idx].status = 0;
    txd[idx].css = 0;
    txd[idx].special = 0;
    d->tx_tail = (idx + 1u) & 7u;
    nic_mb();
    *reinterpret_cast<volatile uint32_t*>(d->mmio + 0x3818) = abi::cpu_to_le32(d->tx_tail);
    for (uint32_t spin = 0; spin < 200000u && (txd[idx].status & 1u) == 0u; ++spin) {
        nic_mb();
    }
    return (txd[idx].status & 1u) != 0u;
}

bool e1000_rx_has_pending(const NicDev* self) {
    const auto* d = reinterpret_cast<const E1000Dev*>(self);
    const auto* rxd = reinterpret_cast<const volatile E1000RxDesc*>(d->rxq_va);
    return (rxd[d->rx_cur].status & 1u) != 0;
}

bool e1000_rx_pop(NicDev* self, const volatile uint8_t** frame_out, uint32_t* len_out, uint32_t* token_out) {
    auto* d = reinterpret_cast<E1000Dev*>(self);
    auto* rxd = reinterpret_cast<volatile E1000RxDesc*>(d->rxq_va);
    if ((rxd[d->rx_cur].status & 1u) == 0) return false;
    const uint32_t idx = d->rx_cur;
    d->rx_cur = (idx + 1u) & 7u;
    *frame_out = reinterpret_cast<const volatile uint8_t*>(d->pkt_va + static_cast<uintptr_t>(idx) * 1536u);
    *len_out = abi::le16_to_cpu(rxd[idx].length);
    *token_out = idx;
    return true;
}

void e1000_rx_repost(NicDev* self, uint32_t token) {
    auto* d = reinterpret_cast<E1000Dev*>(self);
    if (token >= 8) return;
    auto* rxd = reinterpret_cast<volatile E1000RxDesc*>(d->rxq_va);
    rxd[token].status = 0;
    nic_mb();
    *reinterpret_cast<volatile uint32_t*>(d->mmio + 0x2818) = abi::cpu_to_le32(token); // RDT
    ++d->base.rx_reposted;
}

void e1000_ack_irq(NicDev* self) {
    auto* d = reinterpret_cast<E1000Dev*>(self);
    (void)e_r32(d->mmio, 0x00C0); // ICR read-to-clear
}

} // namespace

NicDev* probe_e1000_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (pinfo.mmio_va == 0) return nullptr;
    E1000Dev& d = g_e1000;
    d = E1000Dev{};
    d.mmio = static_cast<uintptr_t>(pinfo.mmio_va);

    // Disable interrupts, reset MAC cleanly, and set link-up (SLU | ASDE).
    e_w32(d.mmio, 0x00D8, 0xFFFFFFFFu); // IMC
    e_w32(d.mmio, 0x0100, 0);           // RCTL = 0
    e_w32(d.mmio, 0x0400, 0);           // TCTL = 0
    e_w32(d.mmio, 0x0000, e_r32(d.mmio, 0x0000) | (1u << 26)); // CTRL.RST
    for (int i = 0; i < 200; ++i) nic_mb();
    e_w32(d.mmio, 0x00D8, 0xFFFFFFFFu); // IMC
    e_w32(d.mmio, 0x0000, (1u << 6) | (1u << 5)); // CTRL: SLU | ASDE

    // Read MAC from RAL0/RAH0 (with EEPROM fallback).
    const uint32_t ral = e_r32(d.mmio, 0x5400);
    const uint32_t rah = e_r32(d.mmio, 0x5404);
    d.base.mac[0] = static_cast<uint8_t>(ral & 0xFFu);
    d.base.mac[1] = static_cast<uint8_t>((ral >> 8) & 0xFFu);
    d.base.mac[2] = static_cast<uint8_t>((ral >> 16) & 0xFFu);
    d.base.mac[3] = static_cast<uint8_t>((ral >> 24) & 0xFFu);
    d.base.mac[4] = static_cast<uint8_t>(rah & 0xFFu);
    d.base.mac[5] = static_cast<uint8_t>((rah >> 8) & 0xFFu);
    if ((ral | (rah & 0xFFFFu)) == 0) {
        for (uint32_t w = 0; w < 3; ++w) {
            e_w32(d.mmio, 0x0014, 1u | (w << 8));
            uint32_t v = 0;
            for (int t = 0; t < 10000; ++t) {
                v = e_r32(d.mmio, 0x0014);
                if ((v & (1u << 4)) != 0) break;
            }
            d.base.mac[w * 2]     = static_cast<uint8_t>((v >> 16) & 0xFFu);
            d.base.mac[w * 2 + 1] = static_cast<uint8_t>((v >> 24) & 0xFFu);
        }
    }

    const uintptr_t base = nic_dma_va_base();
    d.rxq_va = base;
    d.txq_va = base + 0x1000;
    d.pkt_va = base + 0x2000;
    if (!nic_alloc_dma(ring, d.rxq_va, 4096, &d.rxq_pa) ||
        !nic_alloc_dma(ring, d.txq_va, 4096, &d.txq_pa) ||
        !nic_alloc_dma(ring, d.pkt_va, 16384, &d.pkt_pa)) {
        return nullptr;
    }

    auto* rxd = reinterpret_cast<volatile E1000RxDesc*>(d.rxq_va);
    for (uint32_t i = 0; i < 8; ++i) {
        rxd[i].addr = abi::cpu_to_le64(d.pkt_pa + static_cast<uint64_t>(i) * 1536u);
        rxd[i].length = 0;
        rxd[i].checksum = 0;
        rxd[i].status = 0;
        rxd[i].errors = 0;
        rxd[i].special = 0;
    }
    e_w32(d.mmio, 0x2800, static_cast<uint32_t>(d.rxq_pa & 0xFFFFFFFFu));
    e_w32(d.mmio, 0x2804, static_cast<uint32_t>(d.rxq_pa >> 32));
    e_w32(d.mmio, 0x2808, 8u * sizeof(E1000RxDesc));
    e_w32(d.mmio, 0x2810, 0);
    e_w32(d.mmio, 0x0100, (1u << 1) | (1u << 3) | (1u << 4) | (1u << 15) | (1u << 26));
    e_w32(d.mmio, 0x2818, 7);

    auto* txd = reinterpret_cast<volatile E1000TxDesc*>(d.txq_va);
    for (uint32_t i = 0; i < 8; ++i) {
        txd[i].addr = 0;
        txd[i].length = 0;
        txd[i].cso = 0;
        txd[i].cmd = 0;
        txd[i].status = 1;
        txd[i].css = 0;
        txd[i].special = 0;
    }
    e_w32(d.mmio, 0x3800, static_cast<uint32_t>(d.txq_pa & 0xFFFFFFFFu));
    e_w32(d.mmio, 0x3804, static_cast<uint32_t>(d.txq_pa >> 32));
    e_w32(d.mmio, 0x3808, 8u * sizeof(E1000TxDesc));
    e_w32(d.mmio, 0x3810, 0);
    e_w32(d.mmio, 0x3818, 0);
    e_w32(d.mmio, 0x0400, (1u << 1) | (1u << 3) | (0x10u << 4) | (0x40u << 12));
    e_w32(d.mmio, 0x0410, 10u | (8u << 10) | (6u << 20));

    e_w32(d.mmio, 0x00C4, 0);
    e_w32(d.mmio, 0x2820, 0);
    e_w32(d.mmio, 0x282C, 0);
    (void)e_r32(d.mmio, 0x00C0);
    e_w32(d.mmio, 0x00D0, (1u << 7) | (1u << 6) | (1u << 2));

    d.base.name = "e1000";
    d.base.needs_rx_poll_sleep = true;
    d.base.tx_frame = e1000_tx_frame;
    d.base.tx_frame_direct = e1000_tx_frame_direct;
    d.base.rx_has_pending = e1000_rx_has_pending;
    d.base.rx_pop = e1000_rx_pop;
    d.base.rx_repost = e1000_rx_repost;
    d.base.ack_irq = e1000_ack_irq;
    if (pinfo.irq != 0 &&
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, pinfo.irq, 0, 0, 0, 107)) == 0) {
        d.base.irq_id = pinfo.irq;
    }
    return &d.base;
}

} // namespace net
