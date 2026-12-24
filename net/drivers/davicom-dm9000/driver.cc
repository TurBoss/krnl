// Davicom DM9000/DM9000A/DM9000B Ethernet driver: index and data port on a local bus
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "drivers/nic.h"

namespace net {
namespace {

// Registers and bits: Linux drivers/net/ethernet/davicom/dm9000.h
constexpr uint8_t kNcr = 0x00, kNsr = 0x01, kTcr = 0x02, kRcr = 0x05, kBptr = 0x08, kFcr = 0x0A;
constexpr uint8_t kEpcr = 0x0B, kEpar = 0x0C, kEpdrl = 0x0D, kEpdrh = 0x0E, kPar = 0x10, kMar = 0x16;
constexpr uint8_t kGpcr = 0x1E, kGpr = 0x1F, kVidl = 0x28, kChipr = 0x2C, kSmcr = 0x2F;
constexpr uint8_t kMrcmdx = 0xF0, kMrcmd = 0xF2, kMwcmd = 0xF8, kTxpll = 0xFC, kTxplh = 0xFD, kIsr = 0xFE, kImr = 0xFF;

constexpr uint32_t kChipId = 0x90000A46u;
constexpr uint8_t kChiprB = 0x1A;
constexpr uint8_t kNcrRst = 1u << 0, kNcrMacLbk = 1u << 1;
constexpr uint8_t kNsrLink = 1u << 6, kNsrWake = 1u << 5, kNsrTx2End = 1u << 3, kNsrTx1End = 1u << 2;
constexpr uint8_t kTcrTxReq = 1u << 0;
constexpr uint8_t kRcrDisLong = 1u << 5, kRcrDisCrc = 1u << 4, kRcrAll = 1u << 3, kRcrPromisc = 1u << 1, kRcrEn = 1u << 0;
constexpr uint8_t kRsrErrors = 0xBFu; // all but the multicast flag
constexpr uint8_t kImrPar = 1u << 7, kIntLink = 1u << 5, kIntRxOverflow = (1u << 3) | (1u << 2), kIntRx = 1u << 0;
constexpr uint8_t kIsrAll = 0x3Fu;
constexpr uint8_t kEpcrPhy = 1u << 3, kEpcrWrite = 1u << 1;
constexpr uint8_t kPhy = 0x40;        // EPAR: the internal PHY (dm9000.c:41)
constexpr uint8_t kMiiBmcr = 0x00, kMiiDspcr = 0x1B;
constexpr uint16_t kBmcrReset = 0x8000, kDspcrInit = 0xE100;
constexpr uint8_t kPktReady = 0x01, kPktError = 0x02;
constexpr uint32_t kPktMax = 1536u, kFrameMin = 64u, kTxMax = 1518u;
constexpr uint32_t kTxWaitUs = 20000u;

struct Dm9000 {
    NicDev base;
    abi::IoRing* ring = nullptr;
    volatile uint8_t* index = nullptr;
    volatile uint8_t* data = nullptr;
    uint32_t width = 1; // bytes of a data port access
    uint8_t chip = 0;
    bool promisc = false;
    bool running = false;
    uint8_t rx_copy[kPktMax + 4u]{};

    uint8_t rd(uint8_t reg) const {
        *index = reg;
        return *data;
    }
    void wr(uint8_t reg, uint8_t v) const {
        *index = reg;
        *data = v;
    }

    // The data port moves bytes in the order of the frame, whatever its width.
    void in(uint8_t* buf, uint32_t len) const {
        if (width == 1u) {
            for (uint32_t i = 0; i < len; ++i) buf[i] = *data;
        } else if (width == 2u) {
            for (uint32_t i = 0; i < len; i += 2u) {
                const uint16_t v = *reinterpret_cast<volatile uint16_t*>(data);
                __builtin_memcpy(buf + i, &v, 2);
            }
        } else {
            for (uint32_t i = 0; i < len; i += 4u) {
                const uint32_t v = *reinterpret_cast<volatile uint32_t*>(data);
                __builtin_memcpy(buf + i, &v, 4);
            }
        }
    }
    void out(const uint8_t* buf, uint32_t len) const {
        uint32_t i = 0;
        if (width == 1u) {
            for (; i < len; ++i) *data = buf[i];
            return;
        }
        for (; i + width <= len; i += width) {
            if (width == 2u) {
                uint16_t v;
                __builtin_memcpy(&v, buf + i, 2);
                *reinterpret_cast<volatile uint16_t*>(data) = v;
            } else {
                uint32_t v;
                __builtin_memcpy(&v, buf + i, 4);
                *reinterpret_cast<volatile uint32_t*>(data) = v;
            }
        }
        if (i < len) {
            uint32_t v = 0;
            __builtin_memcpy(&v, buf + i, len - i);
            if (width == 2u) {
                uint16_t half;
                __builtin_memcpy(&half, &v, 2);
                *reinterpret_cast<volatile uint16_t*>(data) = half;
            } else {
                *reinterpret_cast<volatile uint32_t*>(data) = v;
            }
        }
    }
    void skip(uint32_t len) const {
        for (uint32_t i = 0; i < len; i += width) {
            if (width == 1u) (void)*data;
            else if (width == 2u) (void)*reinterpret_cast<volatile uint16_t*>(data);
            else (void)*reinterpret_cast<volatile uint32_t*>(data);
        }
    }

    void phy_write(uint8_t reg, uint16_t v) const {
        wr(kEpar, kPhy | reg);
        wr(kEpdrl, static_cast<uint8_t>(v));
        wr(kEpdrh, static_cast<uint8_t>(v >> 8));
        wr(kEpcr, kEpcrPhy | kEpcrWrite);
        usr::sleep_ms(*ring, 1);
        wr(kEpcr, 0);
    }

    void set_filter() const {
        for (uint8_t i = 0; i < 6u; ++i) wr(kPar + i, base.mac[i]);
        // all multicast passes by kRcrAll, the last bit of the table stands for broadcast
        for (uint8_t i = 0; i < 8u; ++i) wr(kMar + i, i == 7u ? 0x80u : 0u);
        wr(kRcr, kRcrDisLong | kRcrDisCrc | kRcrAll | kRcrEn | (promisc ? kRcrPromisc : 0u));
    }

    // Two resets in MAC loopback as the application note asks (dm9000.c:180), then the setup of dm9000.c:898
    void hw_init() {
        for (unsigned pass = 0; pass < 2u; ++pass) {
            wr(kNcr, kNcrRst | kNcrMacLbk);
            usr::sleep_ms(*ring, 1);
            wr(kNcr, 0);
        }
        wr(kImr, kImrPar);
        width = (rd(kIsr) >> 6) == 0u ? 2u : (rd(kIsr) >> 6) == 1u ? 4u : 1u;
        wr(kGpcr, 1u);
        wr(kGpr, 0u); // PHY on
        usr::sleep_ms(*ring, 1);
        if (chip == kChiprB) {
            phy_write(kMiiBmcr, kBmcrReset);
            phy_write(kMiiDspcr, kDspcrInit);
        }
        wr(kNcr, 0);
        wr(kTcr, 0);
        wr(kBptr, 0x3Fu);
        wr(kFcr, 0xFFu);
        wr(kSmcr, 0);
        wr(kNsr, kNsrWake | kNsrTx2End | kNsrTx1End);
        wr(kIsr, kIsrAll);
        set_filter();
        wr(kImr, kImrPar | kIntLink | kIntRxOverflow | kIntRx);
    }
};

void dm_ack_irq(NicDev* self) {
    auto* d = reinterpret_cast<Dm9000*>(self);
    const uint8_t isr = d->rd(kIsr) & kIsrAll;
    if (isr & kIntRxOverflow) ++self->rx_overflows;
    if (isr) d->wr(kIsr, isr);
}

bool dm_rx_has_pending(const NicDev* self) {
    const auto* d = reinterpret_cast<const Dm9000*>(self);
    (void)d->rd(kMrcmdx); // the first read returns the latch of the previous one
    return (*d->data & (kPktReady | kPktError)) != 0u;
}

bool dm_rx_pop(NicDev* self, const volatile uint8_t** frame_out, uint32_t* len_out, uint32_t* token_out) {
    auto* d = reinterpret_cast<Dm9000*>(self);
    for (;;) {
        (void)d->rd(kMrcmdx);
        const uint8_t ready = *d->data;
        if (!(ready & (kPktReady | kPktError))) return false;

        uint8_t hdr[4]{};
        if (!(ready & kPktError)) {
            *d->index = kMrcmd;
            d->in(hdr, sizeof(hdr));
        }
        const uint32_t len = hdr[2] | uint32_t{hdr[3]} << 8;
        // the receive memory lost its packet boundaries: only a reset recovers
        if ((ready & kPktError) || len > kPktMax) {
            ++self->rx_overflows;
            d->hw_init();
            return false;
        }
        if (len < kFrameMin || (hdr[1] & kRsrErrors)) {
            d->skip(len);
            continue;
        }
        d->in(d->rx_copy, len);
        *frame_out = d->rx_copy;
        *len_out = len - 4u; // without the checksum
        *token_out = 0u;
        return true;
    }
}

void dm_rx_repost(NicDev* self, uint32_t) { ++self->rx_reposted; }

// One frame at a time: the previous one has left before the next is written, the chip pads short ones.
void dm_tx_frame(NicDev* self, abi::IoRing& ring, const uint8_t* frame, size_t len) {
    auto* d = reinterpret_cast<Dm9000*>(self);
    if (!frame || !len || len > kTxMax) return;
    if (d->rd(kTcr) & kTcrTxReq) {
        const uint64_t start = usr::clock_us(ring);
        while (d->rd(kTcr) & kTcrTxReq) {
            if (usr::clock_us(ring) - start > kTxWaitUs) {
                d->hw_init();
                break;
            }
        }
    }
    *d->index = kMwcmd;
    d->out(frame, static_cast<uint32_t>(len));
    d->wr(kTxpll, static_cast<uint8_t>(len));
    d->wr(kTxplh, static_cast<uint8_t>(len >> 8));
    d->wr(kTcr, kTcrTxReq);
}

bool dm_link_up(NicDev* self) {
    const auto* d = reinterpret_cast<const Dm9000*>(self);
    return d->running && (d->rd(kNsr) & kNsrLink);
}

int32_t dm_set_promisc(NicDev* self, abi::IoRing&, bool on) {
    auto* d = reinterpret_cast<Dm9000*>(self);
    d->promisc = on;
    d->set_filter();
    return abi::kErrOk;
}

void dm_stop(NicDev* self, abi::IoRing&) {
    auto* d = reinterpret_cast<Dm9000*>(self);
    d->running = false;
    d->wr(kImr, kImrPar);
    d->wr(kRcr, 0);
    d->wr(kGpr, 1u); // PHY off
}

} // namespace

// The index port is at the start of the range, the data port in the middle of it.
NicDev* probe_davicom_dm9000(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (!dev.mmio_va || dev.mmio_size < 2u) return nullptr;
    NicProbe<Dm9000> probe(ring);
    Dm9000* d = probe.dev;
    if (!d) return nullptr;
    d->ring = &ring;
    d->index = reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(dev.mmio_va));
    d->data = d->index + dev.mmio_size / 2u;

    uint32_t id = 0;
    for (unsigned attempt = 0; attempt < 8u && id != kChipId; ++attempt) {
        id = 0;
        for (uint8_t i = 0; i < 4u; ++i) id |= uint32_t{d->rd(kVidl + i)} << (i * 8u);
    }
    if (id != kChipId) return nullptr;
    d->chip = d->rd(kChipr);

    uint8_t par[6];
    for (uint8_t i = 0; i < 6u; ++i) par[i] = d->rd(kPar + i);
    if (nic_mac_valid(dev.mac)) __builtin_memcpy(d->base.mac, dev.mac, 6);
    else if (nic_mac_valid(par)) __builtin_memcpy(d->base.mac, par, 6);
    else nic_set_fallback_mac(d->base.mac, 0x90u);

    d->hw_init();
    d->running = true;

    d->base.name           = "davicom-dm9000";
    d->base.mtu            = 1500;
    d->base.rx_ring_size   = 8;
    d->base.set_promisc    = dm_set_promisc;
    d->base.tx_frame       = dm_tx_frame;
    d->base.rx_has_pending = dm_rx_has_pending;
    d->base.rx_pop         = dm_rx_pop;
    d->base.rx_repost      = dm_rx_repost;
    d->base.ack_irq        = dm_ack_irq;
    d->base.link_up        = dm_link_up;
    d->base.stop           = dm_stop;

    if (dev.irq != 0u) (void)nic_claim_irq(&d->base, ring, dev.irq);
    return probe.done();
}

} // namespace net
