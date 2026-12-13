// VirtIO-Net PCI network interface driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nic.h"

namespace net {
namespace {

constexpr uintptr_t kVirtioMagic         = 0x000;
constexpr uintptr_t kVirtioVersion       = 0x004;
constexpr uintptr_t kVirtioDeviceId      = 0x008;
constexpr uintptr_t kVirtioDevFeatSel    = 0x014;
constexpr uintptr_t kVirtioDrvFeat       = 0x020;
constexpr uintptr_t kVirtioDrvFeatSel    = 0x024;
constexpr uintptr_t kVirtioQueueSel      = 0x030;
constexpr uintptr_t kVirtioQueueNumMax   = 0x034;
constexpr uintptr_t kVirtioQueueNum      = 0x038;
constexpr uintptr_t kVirtioQueueReady    = 0x044;
constexpr uintptr_t kVirtioQueueNotify   = 0x050;
constexpr uintptr_t kVirtioStatus        = 0x070;
constexpr uintptr_t kVirtioQueueDescLow  = 0x080;
constexpr uintptr_t kVirtioQueueDescHigh = 0x084;
constexpr uintptr_t kVirtioQueueDrvLow   = 0x090;
constexpr uintptr_t kVirtioQueueDrvHigh  = 0x094;
constexpr uintptr_t kVirtioQueueDevLow   = 0x0A0;
constexpr uintptr_t kVirtioQueueDevHigh  = 0x0A4;
constexpr uintptr_t kVirtioConfig        = 0x100;

constexpr uint16_t kVringDescFWrite = 2;

struct VirtqDesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct VirtqUsedElem {
    uint32_t id;
    uint32_t len;
};

struct NetQueue {
    uintptr_t va = 0;
    uint64_t pa = 0;
    uint16_t qsz = 8;
    uint32_t avail_off = 0x100;
    uint32_t used_off = 0x200;
    uint16_t avail_idx = 0;
    uint16_t last_used_idx = 0;
};

inline uint32_t mmio_r32(uintptr_t addr) { return *reinterpret_cast<volatile uint32_t*>(addr); }
inline void mmio_w32(uintptr_t addr, uint32_t val) { *reinterpret_cast<volatile uint32_t*>(addr) = val; }
inline uint8_t mmio_r8(uintptr_t addr) { return *reinterpret_cast<volatile uint8_t*>(addr); }
inline void pci_mmio_w8(uintptr_t addr, uint8_t val) { *reinterpret_cast<volatile uint8_t*>(addr) = val; }
inline uint16_t pci_mmio_r16(uintptr_t addr) { return abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(addr)); }
inline void pci_mmio_w16(uintptr_t addr, uint16_t val) { *reinterpret_cast<volatile uint16_t*>(addr) = abi::cpu_to_le16(val); }
inline uint32_t pci_mmio_r32(uintptr_t addr) { return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(addr)); }
inline void pci_mmio_w32(uintptr_t addr, uint32_t val) { *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(val); }

#if defined(__i386__) || defined(__x86_64__)
inline void io_w8(uint16_t port, uint8_t val) { asm volatile("outb %0, %1" : : "a"(val), "Nd"(port)); }
inline void io_w16(uint16_t port, uint16_t val) { asm volatile("outw %0, %1" : : "a"(val), "Nd"(port)); }
inline void io_w32(uint16_t port, uint32_t val) { asm volatile("outl %0, %1" : : "a"(val), "Nd"(port)); }
inline uint8_t io_r8(uint16_t port) { uint8_t v = 0; asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
inline uint16_t io_r16(uint16_t port) { uint16_t v = 0; asm volatile("inw %1, %0" : "=a"(v) : "Nd"(port)); return v; }
inline uint32_t io_r32(uint16_t port) { uint32_t v = 0; asm volatile("inl %1, %0" : "=a"(v) : "Nd"(port)); return v; }
#endif

struct VirtioNetDev {
    NicDev base;
    bool is_pci = false;
    bool is_pci_mmio = false;
    uintptr_t mmio = 0;
    uint16_t io_port = 0;
    size_t hdr_len = 12;
    NetQueue rxq;
    NetQueue txq;
    uintptr_t pkt_va = 0;
    uint64_t pkt_pa = 0;

    void notify_queue(uint16_t qidx) {
        if (is_pci_mmio) {
            pci_mmio_w16(mmio + 0x10, qidx);
        } else if (is_pci) {
#if defined(__i386__) || defined(__x86_64__)
            io_w16(static_cast<uint16_t>(io_port + 0x10), qidx);
#endif
        } else {
            mmio_w32(mmio + kVirtioQueueNotify, qidx);
        }
    }

    void post_rx_buffers() {
        auto* desc = reinterpret_cast<volatile VirtqDesc*>(rxq.va);
        auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(rxq.va + rxq.avail_off + 2);
        auto* avail_ring = reinterpret_cast<volatile uint16_t*>(rxq.va + rxq.avail_off + 4);
        for (uint16_t i = 0; i < 4; ++i) {
            desc[i].addr  = pkt_pa + static_cast<uint64_t>(i) * 1536u;
            desc[i].len   = 1536;
            desc[i].flags = kVringDescFWrite;
            desc[i].next  = 0;
            avail_ring[rxq.avail_idx % rxq.qsz] = i;
            ++rxq.avail_idx;
        }
        nic_mb();
        *avail_idx_ptr = rxq.avail_idx;
        nic_mb();
        notify_queue(0);
    }
};

VirtioNetDev g_vnet{};

void vnet_ack_irq(NicDev* self) {
    auto* d = reinterpret_cast<VirtioNetDev*>(self);
    if (d->is_pci_mmio) {
        (void)mmio_r8(d->mmio + 0x13);
    } else if (d->is_pci) {
#if defined(__i386__) || defined(__x86_64__)
        (void)io_r8(static_cast<uint16_t>(d->io_port + 0x13));
#endif
    } else if (d->mmio != 0) {
        const uint32_t isr = mmio_r32(d->mmio + 0x060);
        if (isr != 0) mmio_w32(d->mmio + 0x064, isr);
    }
}

bool vnet_wait_tx_done(VirtioNetDev* d, NicDev* self, abi::IoRing& ring,
                       const volatile uint16_t* used_idx_ptr) {
    if (d->base.irq_id != 0) {
        for (uint32_t tries = 0; tries < 50u && *used_idx_ptr == d->txq.last_used_idx; ++tries) {
            nic_wait_rx_irq(self, ring);
        }
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqPoll, d->base.irq_id, 0, 0, 0, 109)) > 0) {
            ++d->base.irq_wakeups;
            vnet_ack_irq(self);
        }
    } else {
        for (uint32_t spin = 0; spin < 200000u && *used_idx_ptr == d->txq.last_used_idx; ++spin) {
            nic_mb();
        }
    }
    nic_mb();
    const uint16_t cur_used = *used_idx_ptr;
    const bool completed = (cur_used != d->txq.last_used_idx);
    d->txq.last_used_idx = cur_used;
    return completed;
}

void vnet_tx_frame(NicDev* self, abi::IoRing& ring, const uint8_t* frame, size_t frame_len) {
    auto* d = reinterpret_cast<VirtioNetDev*>(self);
    constexpr uint32_t kTxBufOff = 0x1800;
    auto* buf = reinterpret_cast<volatile uint8_t*>(d->pkt_va + kTxBufOff);
    for (size_t i = 0; i < d->hdr_len; ++i) buf[i] = 0;
    for (size_t i = 0; i < frame_len; ++i) buf[d->hdr_len + i] = frame[i];

    auto* desc = reinterpret_cast<volatile VirtqDesc*>(d->txq.va);
    auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(d->txq.va + d->txq.avail_off + 2);
    auto* avail_ring = reinterpret_cast<volatile uint16_t*>(d->txq.va + d->txq.avail_off + 4);
    auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(d->txq.va + d->txq.used_off + 2);

    desc[0].addr  = d->pkt_pa + kTxBufOff;
    desc[0].len   = static_cast<uint32_t>(d->hdr_len + frame_len);
    desc[0].flags = 0;
    desc[0].next  = 0;

    avail_ring[d->txq.avail_idx % d->txq.qsz] = 0;
    nic_mb();
    *avail_idx_ptr = ++d->txq.avail_idx;
    nic_mb();
    d->notify_queue(1);
    (void)vnet_wait_tx_done(d, self, ring, used_idx_ptr);
}

bool vnet_tx_frame_direct(NicDev* self, abi::IoRing& ring, uint32_t shm_id, uint32_t shm_off, size_t frame_len) {
    auto* d = reinterpret_cast<VirtioNetDev*>(self);
    if (shm_id == 0 || frame_len == 0 || frame_len > 1514) return false;
    uint64_t payload_pa = 0;
    abi::Sqe pin = usr::make_sqe(abi::OpCode::kDmaAlloc, shm_id, 0, static_cast<uint32_t>(frame_len), 1, 113);
    pin.offset = shm_off;
    pin.aux[0] = reinterpret_cast<uintptr_t>(&payload_pa);
    if (usr::ring_call(ring, pin) != 0 || payload_pa == 0) return false;

    constexpr uint32_t kTxBufOff = 0x1800;
    auto* buf = reinterpret_cast<volatile uint8_t*>(d->pkt_va + kTxBufOff);
    for (size_t i = 0; i < d->hdr_len; ++i) buf[i] = 0;

    auto* desc = reinterpret_cast<volatile VirtqDesc*>(d->txq.va);
    auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(d->txq.va + d->txq.avail_off + 2);
    auto* avail_ring = reinterpret_cast<volatile uint16_t*>(d->txq.va + d->txq.avail_off + 4);
    auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(d->txq.va + d->txq.used_off + 2);

    desc[0].addr  = d->pkt_pa + kTxBufOff;
    desc[0].len   = static_cast<uint32_t>(d->hdr_len);
    desc[0].flags = 1u; // NEXT
    desc[0].next  = 1;
    desc[1].addr  = payload_pa;
    desc[1].len   = static_cast<uint32_t>(frame_len);
    desc[1].flags = 0;
    desc[1].next  = 0;

    avail_ring[d->txq.avail_idx % d->txq.qsz] = 0;
    nic_mb();
    *avail_idx_ptr = ++d->txq.avail_idx;
    nic_mb();
    d->notify_queue(1);
    return vnet_wait_tx_done(d, self, ring, used_idx_ptr);
}

bool vnet_rx_has_pending(const NicDev* self) {
    const auto* d = reinterpret_cast<const VirtioNetDev*>(self);
    const auto* used_idx_ptr = reinterpret_cast<const volatile uint16_t*>(d->rxq.va + d->rxq.used_off + 2);
    return *used_idx_ptr != d->rxq.last_used_idx;
}

bool vnet_rx_pop(NicDev* self, const volatile uint8_t** frame_out, uint32_t* len_out, uint32_t* token_out) {
    auto* d = reinterpret_cast<VirtioNetDev*>(self);
    auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(d->rxq.va + d->rxq.used_off + 2);
    auto* used_ring = reinterpret_cast<volatile VirtqUsedElem*>(d->rxq.va + d->rxq.used_off + 4);
    if (*used_idx_ptr == d->rxq.last_used_idx) return false;
    const uint32_t slot = d->rxq.last_used_idx % d->rxq.qsz;
    const uint32_t desc_id = used_ring[slot].id;
    const uint32_t rlen = used_ring[slot].len;
    ++d->rxq.last_used_idx;
    *token_out = desc_id;
    if (desc_id >= 4 || rlen <= d->hdr_len) {
        *frame_out = nullptr;
        *len_out = 0;
        return true;
    }
    *frame_out = reinterpret_cast<const volatile uint8_t*>(
        d->pkt_va + static_cast<uintptr_t>(desc_id) * 1536u + d->hdr_len);
    *len_out = rlen - static_cast<uint32_t>(d->hdr_len);
    return true;
}

void vnet_rx_repost(NicDev* self, uint32_t token) {
    auto* d = reinterpret_cast<VirtioNetDev*>(self);
    if (token >= 4) return;
    auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(d->rxq.va + d->rxq.avail_off + 2);
    auto* avail_ring = reinterpret_cast<volatile uint16_t*>(d->rxq.va + d->rxq.avail_off + 4);
    avail_ring[d->rxq.avail_idx % d->rxq.qsz] = static_cast<uint16_t>(token);
    nic_mb();
    *avail_idx_ptr = ++d->rxq.avail_idx;
    nic_mb();
    d->notify_queue(0);
    ++d->base.rx_reposted;
}

void bind_ops(VirtioNetDev& d, abi::IoRing& ring, uint32_t irq) {
    d.base.name = "virtio-net";
    d.base.needs_rx_poll_sleep = false;
    d.base.tx_frame = vnet_tx_frame;
    d.base.tx_frame_direct = vnet_tx_frame_direct;
    d.base.rx_has_pending = vnet_rx_has_pending;
    d.base.rx_pop = vnet_rx_pop;
    d.base.rx_repost = vnet_rx_repost;
    d.base.ack_irq = vnet_ack_irq;
    if (irq != 0 &&
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, irq, 0, 0, 0, 107)) == 0) {
        d.base.irq_id = irq;
    }
}

bool init_mmio_dev(VirtioNetDev& d, abi::IoRing& ring, uintptr_t mmio_va) {
    d.is_pci = false;
    d.is_pci_mmio = false;
    d.mmio = mmio_va;
    d.hdr_len = 12;

    if (mmio_r32(d.mmio + kVirtioMagic) != 0x74726976u ||
        mmio_r32(d.mmio + kVirtioVersion) != 2u ||
        mmio_r32(d.mmio + kVirtioDeviceId) != 1u) {
        return false;
    }

    mmio_w32(d.mmio + kVirtioStatus, 0);
    nic_mb();
    mmio_w32(d.mmio + kVirtioStatus, 1u | 2u);
    mmio_w32(d.mmio + kVirtioDevFeatSel, 0);
    mmio_w32(d.mmio + kVirtioDrvFeatSel, 0);
    mmio_w32(d.mmio + kVirtioDrvFeat, (1u << 5)); // VIRTIO_NET_F_MAC
    mmio_w32(d.mmio + kVirtioDrvFeatSel, 1);
    mmio_w32(d.mmio + kVirtioDrvFeat, 1u);        // VIRTIO_F_VERSION_1
    mmio_w32(d.mmio + kVirtioStatus, 1u | 2u | 8u);
    if ((mmio_r32(d.mmio + kVirtioStatus) & 8u) == 0) return false;

    for (size_t i = 0; i < 6; ++i) d.base.mac[i] = mmio_r8(d.mmio + kVirtioConfig + i);

    uintptr_t cur_va = nic_dma_va_base();
    for (uint16_t q = 0; q < 2; ++q) {
        NetQueue& nq = (q == 0) ? d.rxq : d.txq;
        nq.va = cur_va;
        nq.qsz = 8;
        nq.avail_off = 0x100;
        nq.used_off = 0x200;
        if (!nic_alloc_dma(ring, cur_va, 4096, &nq.pa)) return false;
        cur_va += 4096;

        mmio_w32(d.mmio + kVirtioQueueSel, q);
        if (mmio_r32(d.mmio + kVirtioQueueNumMax) < 8) return false;
        mmio_w32(d.mmio + kVirtioQueueNum, 8);

        const uint64_t desc_pa  = nq.pa;
        const uint64_t avail_pa = nq.pa + nq.avail_off;
        const uint64_t used_pa  = nq.pa + nq.used_off;
        mmio_w32(d.mmio + kVirtioQueueDescLow,  static_cast<uint32_t>(desc_pa));
        mmio_w32(d.mmio + kVirtioQueueDescHigh, static_cast<uint32_t>(desc_pa >> 32));
        mmio_w32(d.mmio + kVirtioQueueDrvLow,   static_cast<uint32_t>(avail_pa));
        mmio_w32(d.mmio + kVirtioQueueDrvHigh,  static_cast<uint32_t>(avail_pa >> 32));
        mmio_w32(d.mmio + kVirtioQueueDevLow,   static_cast<uint32_t>(used_pa));
        mmio_w32(d.mmio + kVirtioQueueDevHigh,  static_cast<uint32_t>(used_pa >> 32));
        mmio_w32(d.mmio + kVirtioQueueReady, 1);
    }

    d.pkt_va = cur_va;
    if (!nic_alloc_dma(ring, d.pkt_va, 8192, &d.pkt_pa)) return false;

    mmio_w32(d.mmio + kVirtioStatus, 1u | 2u | 8u | 4u); // DRIVER_OK
    d.post_rx_buffers();
    return true;
}

bool init_pci_io_dev(VirtioNetDev& d, abi::IoRing& ring, uint16_t port) {
#if defined(__i386__) || defined(__x86_64__)
    d.is_pci = true;
    d.is_pci_mmio = false;
    d.io_port = port;
    d.hdr_len = 10;

    io_w8(static_cast<uint16_t>(d.io_port + 0x12), 0);
    nic_mb();
    io_w8(static_cast<uint16_t>(d.io_port + 0x12), 1u | 2u);
    const uint32_t dev_feats = io_r32(static_cast<uint16_t>(d.io_port + 0x00));
    io_w32(static_cast<uint16_t>(d.io_port + 0x04), dev_feats & (1u << 5));

    for (size_t i = 0; i < 6; ++i) d.base.mac[i] = io_r8(static_cast<uint16_t>(d.io_port + 0x14 + i));

    uintptr_t cur_va = nic_dma_va_base();
    for (uint16_t q = 0; q < 2; ++q) {
        NetQueue& nq = (q == 0) ? d.rxq : d.txq;
        io_w16(static_cast<uint16_t>(d.io_port + 0x0E), q);
        nq.qsz = io_r16(static_cast<uint16_t>(d.io_port + 0x0C));
        if (nq.qsz < 4) return false;

        nq.avail_off = 16u * nq.qsz;
        nq.used_off = (nq.avail_off + 6u + 2u * nq.qsz + 4095u) & ~4095u;
        const uint32_t q_bytes = (nq.used_off + 6u + 8u * nq.qsz + 4095u) & ~4095u;

        nq.va = cur_va;
        if (!nic_alloc_dma(ring, cur_va, q_bytes, &nq.pa)) return false;
        cur_va += q_bytes;
        io_w32(static_cast<uint16_t>(d.io_port + 0x08), static_cast<uint32_t>(nq.pa >> 12));
    }

    d.pkt_va = cur_va;
    if (!nic_alloc_dma(ring, d.pkt_va, 8192, &d.pkt_pa)) return false;

    io_w8(static_cast<uint16_t>(d.io_port + 0x12), 1u | 2u | 4u); // DRIVER_OK
    d.post_rx_buffers();
    return true;
#else
    (void)d; (void)ring; (void)port;
    return false;
#endif
}

bool init_pci_mmio_dev(VirtioNetDev& d, abi::IoRing& ring, uintptr_t mmio_va) {
    d.is_pci = false;
    d.is_pci_mmio = true;
    d.mmio = mmio_va;
    d.hdr_len = 10;

    pci_mmio_w8(d.mmio + 0x12, 0);
    nic_mb();
    pci_mmio_w8(d.mmio + 0x12, 1u | 2u);
    const uint32_t dev_feats = pci_mmio_r32(d.mmio + 0x00);
    pci_mmio_w32(d.mmio + 0x04, dev_feats & (1u << 5));

    for (size_t i = 0; i < 6; ++i) d.base.mac[i] = mmio_r8(d.mmio + 0x14 + i);

    uintptr_t cur_va = nic_dma_va_base();
    for (uint16_t q = 0; q < 2; ++q) {
        NetQueue& nq = (q == 0) ? d.rxq : d.txq;
        pci_mmio_w16(d.mmio + 0x0E, q);
        nq.qsz = pci_mmio_r16(d.mmio + 0x0C);
        if (nq.qsz < 4) return false;

        nq.avail_off = 16u * nq.qsz;
        nq.used_off = (nq.avail_off + 6u + 2u * nq.qsz + 4095u) & ~4095u;
        const uint32_t q_bytes = (nq.used_off + 6u + 8u * nq.qsz + 4095u) & ~4095u;

        nq.va = cur_va;
        if (!nic_alloc_dma(ring, cur_va, q_bytes, &nq.pa)) return false;
        cur_va += q_bytes;
        pci_mmio_w32(d.mmio + 0x08, static_cast<uint32_t>(nq.pa >> 12));
    }

    d.pkt_va = cur_va;
    if (!nic_alloc_dma(ring, d.pkt_va, 8192, &d.pkt_pa)) return false;

    pci_mmio_w8(d.mmio + 0x12, 1u | 2u | 4u); // DRIVER_OK
    d.post_rx_buffers();
    return true;
}

} // namespace

NicDev* probe_virtio_net_mmio(abi::IoRing& ring, uintptr_t mmio_va, uint32_t irq) {
    if (mmio_va == 0) return nullptr;
    g_vnet = VirtioNetDev{};
    const bool ok = (mmio_r32(mmio_va + kVirtioMagic) == 0x74726976u)
                        ? init_mmio_dev(g_vnet, ring, mmio_va)
                        : init_pci_mmio_dev(g_vnet, ring, mmio_va);
    if (!ok) return nullptr;
    bind_ops(g_vnet, ring, irq);
    return &g_vnet.base;
}

NicDev* probe_virtio_net_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    g_vnet = VirtioNetDev{};
    bool ok = false;
    if (pinfo.bar0_is_io && pinfo.bar0_addr != 0) {
        ok = init_pci_io_dev(g_vnet, ring, static_cast<uint16_t>(pinfo.bar0_addr));
    } else if (!pinfo.bar0_is_io && pinfo.mmio_va != 0) {
        ok = init_pci_mmio_dev(g_vnet, ring, static_cast<uintptr_t>(pinfo.mmio_va));
    }
    if (!ok) return nullptr;
    bind_ops(g_vnet, ring, pinfo.irq);
    return &g_vnet.base;
}

} // namespace net
