// NeXT Fujitsu MB8795 / Turbo AT&T Ethernet controller driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "common/klog.h"
#include "drivers/nic.h"

// NeXT built-in Ethernet: Fujitsu MB8795 (68030 / 68040 non-Turbo) or AT&T
// compatible (Turbo), driven through the NeXT integrated channel DMA controller.
// Receive alternates through 16-byte aligned DMA-chained buffers; transmit uses
// a dedicated 16-byte aligned DMA buffer.

namespace net {
namespace {

// MB8795 register offsets
constexpr uintptr_t kEnTxStat       = 0x00u;
constexpr uintptr_t kEnTxMask       = 0x01u;
constexpr uintptr_t kEnRxStat       = 0x02u;
constexpr uintptr_t kEnRxMask       = 0x03u;
constexpr uintptr_t kEnTxMode       = 0x04u;
constexpr uintptr_t kEnRxMode       = 0x05u;
constexpr uintptr_t kEnReset        = 0x06u; // Write
constexpr uintptr_t kEnControl      = 0x06u; // Read (Turbo)
constexpr uintptr_t kEnNodeId       = 0x08u; // 6-byte station MAC (0x08..0x0D)

constexpr uint8_t kTxStatClear      = 0xFFu;
constexpr uint8_t kRxStatClear      = 0xFFu;

constexpr uint8_t kTxModeDisLoop    = 0x02u;
constexpr uint8_t kTxModeTurboEn    = 0x80u;
constexpr uint8_t kTxModeTurboTpe   = 0x04u;

constexpr uint8_t kRxModeNormal     = 0x02u;
constexpr uint8_t kRxModePromisc    = 0x03u;
constexpr uint8_t kRxModeTurboEn    = 0x80u;
constexpr uint8_t kRxModeTurboOwn   = 0x02u;
constexpr uint8_t kRxModeTurboAny   = 0x01u;

constexpr uint8_t kResetOn          = 0x80u;
constexpr uint8_t kControlBadTpe    = 0x40u;

// NeXT integrated I/O offsets (relative to 0x02000000 when full I/O space mapped)
constexpr uintptr_t kNextEnet030Off = 0x00006000u;
constexpr uintptr_t kNextEnet040Off = 0x00106000u;
constexpr uintptr_t kNextBmapDrwOff = 0x000C0034u;
constexpr uint32_t  kBmapTpeRxSel   = 0x80000000u;
constexpr uint32_t  kBmapTpeIlbc    = 0x10000000u;

// NeXT integrated channel DMA offsets (relative to DMA I/O base)
constexpr uintptr_t kDmaEnetTx      = 0x0110u;
constexpr uintptr_t kDmaEnetRx      = 0x0150u;
constexpr uintptr_t kDmaRegsBase    = 0x4000u;
constexpr uintptr_t kTurboRxSaved   = 0x4050u;

// DMA CSR status bits
constexpr uint32_t kDmaEnable       = 0x01000000u;
constexpr uint32_t kDmaComplete     = 0x08000000u;

// DMA CSR command bits
constexpr uint32_t kDmaSetEnable    = 0x00010000u;
constexpr uint32_t kDmaSetSupdate   = 0x00020000u;
constexpr uint32_t kDmaM2Dev        = 0x00000000u;
constexpr uint32_t kDmaDev2M        = 0x00040000u;
constexpr uint32_t kDmaClrComplete  = 0x00080000u;
constexpr uint32_t kDmaReset        = 0x00100000u;
constexpr uint32_t kDmaInitBuf      = 0x00200000u;
constexpr uint32_t kDmaInitBufTurbo = 0x00800000u;

// Offsets from channel address base (kDmaRegsBase + chan)
constexpr int32_t  kDmaRegSavedLim  = -0x0C;
constexpr int32_t  kDmaRegNext      =  0x00;
constexpr int32_t  kDmaRegLimit     =  0x04;
constexpr int32_t  kDmaRegStart     =  0x08;
constexpr int32_t  kDmaRegStop      =  0x0C;
constexpr int32_t  kDmaRegInitBuf   =  0x200;

// DMA end-of-packet flag, address mask, and non-Turbo TX slop
constexpr uint32_t kDmaEop          = 0x80000000u;
constexpr uint32_t kDmaAddrMask     = 0x3FFFFFFFu;
constexpr uint32_t kTxLimitSlop     = 15u;

// 16-byte burst aligned DMA descriptor ring buffers
constexpr uint32_t kDmaAlign        = 16u;
constexpr uint32_t kBufSize         = ((1518u + 32u) + (kDmaAlign - 1u)) & ~(kDmaAlign - 1u); // 1552 bytes
constexpr uint32_t kRxBufCount      = 8u;
constexpr uint32_t kTotalDmaBytes   = (kRxBufCount + 1u) * kBufSize;

struct NextDmaSlot {
    uint8_t* va;
    uint32_t pa;
};

struct NicNextMb8795 {
    NicDev base{};
    uintptr_t regs = 0;
    uintptr_t dma_base = 0;
    uintptr_t bmap_drw = 0;

    bool has_dma = false;
    bool is_turbo = false;
    bool twisted_pair = false;
    bool promisc = false;
    bool tx_busy = false;

    NextDmaSlot rx_slots[kRxBufCount]{};
    NextDmaSlot tx_slot{};
    uint32_t rx_cur = 0;

    inline uint8_t r8(uintptr_t off) const {
        return *reinterpret_cast<const volatile uint8_t*>(regs + off);
    }
    inline void w8(uintptr_t off, uint8_t v) const {
        *reinterpret_cast<volatile uint8_t*>(regs + off) = v;
        nic_mb();
    }
    // Out-of-line style read prevents the compiler from narrowing a 32-bit CSR bit-test to a byte access.
    __attribute__((noinline)) uint32_t dma_csr_read(uintptr_t chan) const {
        return abi::be32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(dma_base + chan));
    }
    inline void dma_csr_write(uintptr_t chan, uint32_t val) const {
        *reinterpret_cast<volatile uint32_t*>(dma_base + chan) = abi::cpu_to_be32(val);
        nic_mb();
    }
    inline uint32_t dma_reg_read(uintptr_t chan, int32_t reg) const {
        const uintptr_t addr = static_cast<uintptr_t>(static_cast<intptr_t>(dma_base + kDmaRegsBase + chan) + reg);
        return abi::be32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(addr));
    }
    inline void dma_reg_write(uintptr_t chan, int32_t reg, uint32_t val) const {
        const uintptr_t addr = static_cast<uintptr_t>(static_cast<intptr_t>(dma_base + kDmaRegsBase + chan) + reg);
        *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_be32(val);
        nic_mb();
    }
    inline uint32_t dma_be32_read(uintptr_t off) const {
        return abi::be32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(dma_base + off));
    }
    inline uint32_t dma_initbuf_bit() const {
        return is_turbo ? kDmaInitBufTurbo : kDmaInitBuf;
    }
    inline void dma_reset(uintptr_t chan) const {
        dma_csr_write(chan, kDmaReset | kDmaClrComplete | dma_initbuf_bit());
        dma_csr_write(chan, 0u);
    }
};

bool compat_has_turbo(const char compat[32]) {
    for (size_t i = 0; i + 5u <= 32u && compat[i] != '\0'; ++i) {
        if (compat[i] == 't' && compat[i + 1] == 'u' && compat[i + 2] == 'r' &&
            compat[i + 3] == 'b' && compat[i + 4] == 'o') {
            return true;
        }
    }
    return false;
}

void mb8795_select_media(NicNextMb8795& d) {
    if (d.is_turbo) {
        d.w8(kEnTxMode, kTxModeTurboEn | kTxModeTurboTpe);
        d.twisted_pair = (d.r8(kEnControl) & kControlBadTpe) == 0u;
        if (!d.twisted_pair) {
            d.w8(kEnTxMode, kTxModeTurboEn);
        }
    } else if (d.bmap_drw != 0u) {
        auto* drw = reinterpret_cast<volatile uint32_t*>(d.bmap_drw);
        uint32_t val = abi::be32_to_cpu(*drw);
        d.twisted_pair = (val & kBmapTpeIlbc) != 0u;
        if (d.twisted_pair) {
            val |= kBmapTpeRxSel | kBmapTpeIlbc;
        } else {
            val &= ~(kBmapTpeRxSel | kBmapTpeIlbc);
        }
        *drw = abi::cpu_to_be32(val);
        nic_mb();
    }
}

void mb8795_apply_rx_mode(const NicNextMb8795& d) {
    uint8_t mode = 0;
    if (d.is_turbo) {
        // Turbo has no multicast hash filter; retain RXMODE_TURBO_ANY so multicast works.
        mode = static_cast<uint8_t>(kRxModeTurboEn | kRxModeTurboOwn | kRxModeTurboAny);
    } else {
        mode = d.promisc ? kRxModePromisc : kRxModeNormal;
    }
    d.w8(kEnRxMode, mode);
}

void mb8795_rx_start(NicNextMb8795& d) {
    if (!d.has_dma) return;
    const uint32_t cur = d.rx_cur;
    const uint32_t next = (cur + 1u) % kRxBufCount;
    const uint32_t cur_pa = d.rx_slots[cur].pa;
    const uint32_t next_pa = d.rx_slots[next].pa;

    d.dma_reset(kDmaEnetRx);
    d.dma_reg_write(kDmaEnetRx, kDmaRegNext, cur_pa);
    d.dma_reg_write(kDmaEnetRx, kDmaRegLimit, cur_pa + kBufSize);
    d.dma_reg_write(kDmaEnetRx, kDmaRegStart, next_pa);
    d.dma_reg_write(kDmaEnetRx, kDmaRegStop, next_pa + kBufSize);
    d.dma_csr_write(kDmaEnetRx, kDmaSetEnable | kDmaSetSupdate | kDmaDev2M);
}

void mb8795_hw_init(NicNextMb8795& d) {
    d.w8(kEnReset, kResetOn);
    for (uint32_t i = 0; i < 1000u; ++i) nic_mb();

    d.w8(kEnTxMask, 0u);
    d.w8(kEnRxMask, 0u);
    d.w8(kEnTxStat, kTxStatClear);
    d.w8(kEnRxStat, kRxStatClear);
    if (!d.is_turbo) {
        d.w8(kEnTxMode, kTxModeDisLoop);
    }
    mb8795_select_media(d);
    mb8795_apply_rx_mode(d);

    for (uint32_t i = 0; i < 6u; ++i) {
        d.w8(kEnNodeId + i, d.base.mac[i]);
    }
    d.w8(kEnReset, 0u);
}

void mb8795_tx_poll(NicDev* self) {
    auto* d = reinterpret_cast<NicNextMb8795*>(self);
    if (!d->has_dma || !d->tx_busy) return;
    const uint32_t csr = d->dma_csr_read(kDmaEnetTx);
    if ((csr & kDmaComplete) != 0u || (csr & kDmaEnable) == 0u) {
        d->dma_reset(kDmaEnetTx);
        (void)d->r8(kEnTxStat);
        d->w8(kEnTxStat, kTxStatClear);
        d->tx_busy = false;
    }
}

void mb8795_tx_frame(NicDev* self, abi::IoRing& /*ring*/, const uint8_t* frame, size_t len) {
    auto* d = reinterpret_cast<NicNextMb8795*>(self);
    if (!d->has_dma || !frame || len == 0u || len > 1514u) return;

    if (d->tx_busy) {
        for (uint32_t spin = 0; spin < 200000u; ++spin) {
            mb8795_tx_poll(self);
            if (!d->tx_busy) break;
            nic_mb();
        }
        if (d->tx_busy) {
            d->dma_reset(kDmaEnetTx);
            d->w8(kEnTxStat, kTxStatClear);
            d->tx_busy = false;
        }
    }

    const uint32_t send_len = nic_copy_pad_tx(d->tx_slot.va, frame, len);
    const uint32_t dma_pa = d->tx_slot.pa;
    const uint32_t limit = dma_pa + send_len + (d->is_turbo ? 0u : kTxLimitSlop);

    nic_dma_wmb();
    d->dma_reset(kDmaEnetTx);
    d->dma_reg_write(kDmaEnetTx, d->is_turbo ? kDmaRegNext : kDmaRegInitBuf, dma_pa);
    d->dma_reg_write(kDmaEnetTx, kDmaRegLimit, limit | kDmaEop);
    d->tx_busy = true;
    d->dma_csr_write(kDmaEnetTx, kDmaSetEnable | kDmaM2Dev);
}

bool mb8795_rx_has_pending(const NicDev* self) {
    const auto* d = reinterpret_cast<const NicNextMb8795*>(self);
    if (!d->has_dma) return false;
    nic_dma_rmb();
    return (d->dma_csr_read(kDmaEnetRx) & kDmaComplete) != 0u;
}

bool mb8795_rx_pop(NicDev* self, const volatile uint8_t** frame_out, uint32_t* len_out, uint32_t* token_out) {
    auto* d = reinterpret_cast<NicNextMb8795*>(self);
    if (!d->has_dma) return false;
    nic_dma_rmb();

    for (uint32_t tries = 0; tries < kRxBufCount; ++tries) {
        const uint32_t csr = d->dma_csr_read(kDmaEnetRx);
        if ((csr & kDmaComplete) == 0u) return false;

        uint32_t end = d->is_turbo ? d->dma_be32_read(kTurboRxSaved)
                                   : d->dma_reg_read(kDmaEnetRx, kDmaRegSavedLim);
        end &= kDmaAddrMask;
        d->w8(kEnRxStat, kRxStatClear);

        const uint32_t cur = d->rx_cur;
        const uint32_t next = (cur + 1u) % kRxBufCount;
        const uint32_t chain = (cur + 2u) % kRxBufCount;
        const uint32_t cur_pa = d->rx_slots[cur].pa;
        const uint32_t raw_len = (end > cur_pa) ? (end - cur_pa) : 0u;

        d->rx_cur = next;
        if ((csr & kDmaEnable) != 0u) {
            const uint32_t chain_pa = d->rx_slots[chain].pa;
            d->dma_reg_write(kDmaEnetRx, kDmaRegStart, chain_pa);
            d->dma_reg_write(kDmaEnetRx, kDmaRegStop, chain_pa + kBufSize);
            d->dma_csr_write(kDmaEnetRx, kDmaClrComplete | kDmaSetSupdate | kDmaDev2M);
        } else {
            mb8795_rx_start(*d);
        }

        if (raw_len >= 18u && raw_len <= kBufSize) {
            *frame_out = d->rx_slots[cur].va;
            *len_out = raw_len - 4u; // Strip 4-byte Ethernet FCS
            *token_out = cur;
            return true;
        }
    }
    return false;
}

void mb8795_rx_repost(NicDev* /*self*/, uint32_t /*token*/) {
    nic_dma_wmb();
}

void mb8795_ack_irq(NicDev* self) {
    auto* d = reinterpret_cast<NicNextMb8795*>(self);
    d->w8(kEnRxStat, kRxStatClear);
    mb8795_tx_poll(self);
}

bool mb8795_link_up(NicDev* /*self*/) {
    return true;
}

int32_t mb8795_set_promisc(NicDev* self, abi::IoRing& /*ring*/, bool on) {
    auto* d = reinterpret_cast<NicNextMb8795*>(self);
    d->promisc = on;
    mb8795_apply_rx_mode(*d);
    return abi::kErrOk;
}

void mb8795_stop(NicDev* self, abi::IoRing& /*ring*/) {
    auto* d = reinterpret_cast<NicNextMb8795*>(self);
    d->w8(kEnReset, kResetOn);
    if (d->has_dma) {
        d->dma_reset(kDmaEnetTx);
        d->dma_reset(kDmaEnetRx);
    }
    d->tx_busy = false;
}

} // namespace

NicDev* probe_next_mb8795(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va || dev.mmio_size < 0x10u) return nullptr;

    NicProbe<NicNextMb8795> probe(ring);
    if (!probe.dev) return nullptr;
    NicNextMb8795& d = *probe.dev;

    d.is_turbo = compat_has_turbo(dev.compat) || (dev.clock_hz == 25000000u);

    // Support both full NeXT I/O window mappings (DMA + MB8795) and direct MB8795 page mappings.
    const uintptr_t base_va = static_cast<uintptr_t>(dev.mmio_va);
    if (dev.mmio_size >= kNextEnet040Off + 0x1000u) {
        d.dma_base = base_va;
        d.regs = base_va + kNextEnet040Off;
        d.bmap_drw = base_va + kNextBmapDrwOff;
        d.has_dma = true;
    } else if (dev.mmio_size >= kNextEnet030Off + 0x1000u) {
        d.dma_base = base_va;
        d.regs = base_va + kNextEnet030Off;
        d.has_dma = true;
    } else {
        d.regs = base_va;
        d.has_dma = false;
    }

    // Determine MAC address: platform dev.mac -> MB8795 EN_NODEID -> fallback.
    if (nic_mac_valid(dev.mac)) {
        for (uint32_t i = 0; i < 6u; ++i) d.base.mac[i] = dev.mac[i];
    } else {
        uint8_t hw_mac[6]{};
        for (uint32_t i = 0; i < 6u; ++i) hw_mac[i] = d.r8(kEnNodeId + i);
        if (nic_mac_valid(hw_mac)) {
            for (uint32_t i = 0; i < 6u; ++i) d.base.mac[i] = hw_mac[i];
        } else {
            nic_set_fallback_mac(d.base.mac, 0x30u);
        }
    }

    // Allocate 16-byte aligned contiguous <4 GiB DMA memory for RX chain and TX buffer.
    uint64_t dma_pa = 0;
    const uintptr_t dma_va = nic_dma_alloc(&d.base, ring, kTotalDmaBytes, &dma_pa, kDma32);
    if (!dma_va) return nullptr;

    auto* raw_va = reinterpret_cast<uint8_t*>(dma_va);
    const uint32_t base_pa = static_cast<uint32_t>(dma_pa);
    for (uint32_t i = 0; i < kRxBufCount; ++i) {
        d.rx_slots[i].va = raw_va + i * kBufSize;
        d.rx_slots[i].pa = base_pa + i * kBufSize;
    }
    d.tx_slot.va = raw_va + kRxBufCount * kBufSize;
    d.tx_slot.pa = base_pa + kRxBufCount * kBufSize;

    if (d.has_dma) {
        d.dma_reset(kDmaEnetTx);
        d.dma_reset(kDmaEnetRx);
        d.rx_cur = 0u;
        mb8795_rx_start(d);
    }

    mb8795_hw_init(d);
    if (dev.irq != 0u) {
        (void)nic_claim_irq(&d.base, ring, dev.irq);
    }

    d.base.name = d.is_turbo ? "next-mb8795-turbo" : "next-mb8795";
    d.base.rx_ring_size = kRxBufCount;
    d.base.tx_frame = mb8795_tx_frame;
    d.base.tx_poll = mb8795_tx_poll;
    d.base.rx_has_pending = mb8795_rx_has_pending;
    d.base.rx_pop = mb8795_rx_pop;
    d.base.rx_repost = mb8795_rx_repost;
    d.base.ack_irq = mb8795_ack_irq;
    d.base.link_up = mb8795_link_up;
    d.base.set_promisc = mb8795_set_promisc;
    d.base.stop = mb8795_stop;

    usr::KlogLine(ring).s("next-mb8795: initialized (").s(d.twisted_pair ? "twisted pair" : "thin wire").s(")");
    return probe.done();
}

} // namespace net
