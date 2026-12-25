// Broadcom BCM2835/BCM2711 BSC (Broadcom Serial Controller) I2C master driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "busses/busses.h"
#include "common/hwio.h"
#include "common/mem.h"

namespace i2c {
namespace {

constexpr uint32_t kRegC    = 0x00u; // Control
constexpr uint32_t kRegS    = 0x04u; // Status
constexpr uint32_t kRegDlen = 0x08u; // Data Length
constexpr uint32_t kRegA    = 0x0Cu; // Slave Address
constexpr uint32_t kRegFifo = 0x10u; // Data FIFO
constexpr uint32_t kRegDiv  = 0x14u; // Clock Divider
constexpr uint32_t kRegClkt = 0x1Cu; // Clock Stretch Timeout

constexpr uint32_t kCtrlI2cEn = 1u << 15;
constexpr uint32_t kCtrlSt    = 1u << 7;
constexpr uint32_t kCtrlClear = 3u << 4;
constexpr uint32_t kCtrlRead  = 1u << 0;

constexpr uint32_t kStsClkt   = 1u << 9;
constexpr uint32_t kStsErr    = 1u << 8;
constexpr uint32_t kStsRxd    = 1u << 5;
constexpr uint32_t kStsTxd    = 1u << 4;
constexpr uint32_t kStsDone   = 1u << 1;
constexpr uint32_t kStsTa     = 1u << 0;
constexpr uint32_t kStsClear  = kStsClkt | kStsErr | kStsDone;

constexpr uint32_t kFifoDepth = 16u;
constexpr uint32_t kDefaultClkHz = 500000000u; // the fastest core clock of a BCM2711
constexpr uint32_t kBusClkHz     = 100000u;

struct BcmBsc {
    SmbusHost host{};
    uintptr_t base = 0;
    uint32_t  clock_hz = kDefaultClkHz;
    uint32_t  div = 1500u;

    uint32_t rd(uint32_t off) const { return usr::mmio_le_r32(base + off); }
    void     wr(uint32_t off, uint32_t v) const { usr::mmio_le_w32(base + off, v); }

    void reset_hw() const {
        wr(kRegC, kCtrlI2cEn | kCtrlClear);
        wr(kRegS, kStsClear);
        wr(kRegDiv, div);
        wr(kRegClkt, 0x400u);
    }

    int32_t finish_status(uint32_t s) const {
        wr(kRegS, kStsClear);
        wr(kRegC, kCtrlI2cEn | kCtrlClear);
        if (s & kStsErr) return abi::kI2cErrNak;
        if (s & kStsClkt) return abi::kErrTimedOut;
        return 0;
    }

    int32_t xfer_single(const Msg& m, uint32_t timeout_us) const {
        const bool is_read = (m.flags & abi::kI2cMsgRead) != 0u;
        wr(kRegC, kCtrlI2cEn | kCtrlClear);
        wr(kRegS, kStsClear);
        wr(kRegA, static_cast<uint32_t>(m.addr & 0x7Fu));
        wr(kRegDlen, m.len);

        uint32_t pos = 0;
        if (!is_read) {
            while (pos < m.len && pos < kFifoDepth && (rd(kRegS) & kStsTxd)) {
                wr(kRegFifo, m.buf[pos++]);
            }
        }
        wr(kRegC, kCtrlI2cEn | kCtrlSt | (is_read ? kCtrlRead : 0u));

        const uint64_t deadline = now_us() + timeout_us;
        for (;;) {
            const uint32_t s = rd(kRegS);
            if (is_read) {
                while (pos < m.len && (rd(kRegS) & kStsRxd)) {
                    m.buf[pos++] = static_cast<uint8_t>(rd(kRegFifo) & 0xFFu);
                }
            } else {
                while (pos < m.len && (rd(kRegS) & kStsTxd)) {
                    wr(kRegFifo, m.buf[pos++]);
                }
            }
            if (s & (kStsErr | kStsClkt)) return finish_status(s);
            if (s & kStsDone) {
                if (is_read) {
                    while (pos < m.len && (rd(kRegS) & kStsRxd)) {
                        m.buf[pos++] = static_cast<uint8_t>(rd(kRegFifo) & 0xFFu);
                    }
                }
                const int32_t rc = finish_status(rd(kRegS));
                if (rc < 0) return rc;
                return (pos == m.len) ? 0 : abi::kI2cErrProto;
            }
            if (now_us() >= deadline) {
                reset_hw();
                return abi::kErrTimedOut;
            }
        }
    }

    // Combined write + read with hardware repeated START (write payload fits in 16B FIFO).
    int32_t xfer_combined(const Msg& wr_msg, const Msg& rd_msg, uint32_t timeout_us) const {
        wr(kRegC, kCtrlI2cEn | kCtrlClear);
        wr(kRegS, kStsClear);
        wr(kRegA, static_cast<uint32_t>(wr_msg.addr & 0x7Fu));
        wr(kRegDlen, wr_msg.len);

        for (uint32_t i = 0; i < wr_msg.len; ++i) {
            wr(kRegFifo, wr_msg.buf[i]);
        }
        wr(kRegC, kCtrlI2cEn | kCtrlSt);

        const uint64_t deadline = now_us() + timeout_us;
        // Wait for transfer to become active so the repeated START latches cleanly.
        for (;;) {
            const uint32_t s = rd(kRegS);
            if (s & (kStsErr | kStsClkt)) return finish_status(s);
            if (s & (kStsTa | kStsDone)) break;
            if (now_us() >= deadline) {
                reset_hw();
                return abi::kErrTimedOut;
            }
        }

        // Queue the read phase immediately to generate a repeated START after the write bytes.
        wr(kRegDlen, rd_msg.len);
        wr(kRegC, kCtrlI2cEn | kCtrlSt | kCtrlRead);

        uint32_t pos = 0;
        for (;;) {
            const uint32_t s = rd(kRegS);
            while (pos < rd_msg.len && (rd(kRegS) & kStsRxd)) {
                rd_msg.buf[pos++] = static_cast<uint8_t>(rd(kRegFifo) & 0xFFu);
            }
            if (s & (kStsErr | kStsClkt)) return finish_status(s);
            if ((s & kStsDone) && !(s & kStsTa)) {
                while (pos < rd_msg.len && (rd(kRegS) & kStsRxd)) {
                    rd_msg.buf[pos++] = static_cast<uint8_t>(rd(kRegFifo) & 0xFFu);
                }
                const int32_t rc = finish_status(rd(kRegS));
                if (rc < 0) return rc;
                return (pos == rd_msg.len) ? 0 : abi::kI2cErrProto;
            }
            if (now_us() >= deadline) {
                reset_hw();
                return abi::kErrTimedOut;
            }
        }
    }
};

int32_t bcm_bsc_xfer(Adapter& ad, Msg* msgs, size_t n) {
    const auto& b = *static_cast<const BcmBsc*>(ad.priv);
    size_t i = 0;
    while (i < n) {
        if (msgs[i].flags & abi::kI2cMsgTen) return abi::kErrNotImpl;
        if (i + 1 < n &&
            !(msgs[i].flags & abi::kI2cMsgRead) &&
            (msgs[i + 1].flags & abi::kI2cMsgRead) &&
            !(msgs[i + 1].flags & abi::kI2cMsgTen) &&
            msgs[i].addr == msgs[i + 1].addr &&
            msgs[i].len > 0u && msgs[i].len <= kFifoDepth &&
            msgs[i + 1].len > 0u) {
            const int32_t rc = b.xfer_combined(msgs[i], msgs[i + 1], ad.timeout_us);
            if (rc < 0) return rc;
            i += 2;
        } else {
            const int32_t rc = b.xfer_single(msgs[i], ad.timeout_us);
            if (rc < 0) return rc;
            ++i;
        }
    }
    return static_cast<int32_t>(n);
}

constexpr AdapterOps kBcmBscOps = {
    .master_xfer = bcm_bsc_xfer,
    .smbus_xfer  = nullptr,
};

bool already_registered(const Vec<SmbusHost*>& out, uintptr_t mmio_va) {
    for (const SmbusHost* h : out) {
        if (reinterpret_cast<uintptr_t>(h->mmio) == mmio_va) return true;
    }
    return false;
}

} // namespace

size_t probe_bcm_bsc(abi::IoRing& /*ring*/, const abi::PlatformDevInfo& dev, Vec<SmbusHost*>& out) {
    if (dev.kind != abi::kPlatformBcmI2c || !dev.mmio_va || dev.mmio_size < 0x20u) return 0;
    const uintptr_t va = static_cast<uintptr_t>(dev.mmio_va);
    if (already_registered(out, va)) return 0;

    void* const mem = usr::malloc(sizeof(BcmBsc));
    if (!mem) return 0;
    auto* const b = new (mem) BcmBsc{};
    b->base = va;
    b->clock_hz = dev.clock_hz ? dev.clock_hz : kDefaultClkHz;
    uint32_t div = (b->clock_hz / kBusClkHz + (b->clock_hz % kBusClkHz != 0u) + 1u) & ~1u; // the chip drops bit 0
    if (div < 2u) div = 2u;
    if (div > 0xFFFEu) div = 0xFFFEu;
    b->div = div;

    b->host.mmio = reinterpret_cast<volatile uint8_t*>(va);
    b->host.ad.ops = &kBcmBscOps;
    b->host.ad.priv = b;
    b->host.ad.driver = "bcm-bsc";
    b->host.ad.hw_func = abi::kI2cFuncI2c | abi::kI2cFuncSmbusEmul;
    b->host.ad.timeout_us = 100000u;
    set_name(b->host.ad, "BCM2835 BSC I2C", nullptr, static_cast<uint32_t>(out.size()));

    b->reset_hw();
    if (!out.push(&b->host)) {
        usr::free(b);
        return 0;
    }
    Line().s("[i2c] ").s(b->host.ad.name).s(" div=").u(b->div).log();
    return 1;
}

} // namespace i2c
