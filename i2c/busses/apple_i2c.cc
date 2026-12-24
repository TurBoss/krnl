// Apple Silicon PASemi-derived I2C master driver (apple,t8103-i2c / apple,i2c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "busses/busses.h"
#include "common/hwio.h"
#include "common/mem.h"

namespace i2c {
namespace {

constexpr uint32_t kRegMtxFifo = 0x00u; // Master TX FIFO
constexpr uint32_t kRegMrxFifo = 0x04u; // Master RX FIFO
constexpr uint32_t kRegSmsta   = 0x14u; // Status (write-1-to-clear)
constexpr uint32_t kRegImask   = 0x18u; // Interrupt mask
constexpr uint32_t kRegCtl     = 0x1Cu; // Control & clock divider
constexpr uint32_t kRegRev     = 0x28u; // Hardware revision

constexpr uint32_t kMtxRead    = 0x400u; // Read byte count in DATA_M
constexpr uint32_t kMtxStop    = 0x200u; // Generate STOP after byte/read
constexpr uint32_t kMtxStart   = 0x100u; // Generate START / repeated START
constexpr uint32_t kMtxDataM   = 0x0FFu;

constexpr uint32_t kMrxEmpty   = 0x100u; // RX FIFO empty flag
constexpr uint32_t kMrxDataM   = 0x0FFu;

constexpr uint32_t kSmstaXip   = 1u << 28; // Transaction in progress
constexpr uint32_t kSmstaXen   = 1u << 27; // Transaction ended
constexpr uint32_t kSmstaMtn   = 1u << 21; // Master TX NAK
constexpr uint32_t kSmstaMta   = 1u << 20; // Master TX arbitration lost

constexpr uint32_t kCtlMrm     = 1u << 11; // Master RX FIFO reset
constexpr uint32_t kCtlMtm     = 1u << 10; // Master TX FIFO reset
constexpr uint32_t kCtlUjm     = 1u << 8;  // Bus unjam / recovery
constexpr uint32_t kCtlClkM    = 0x0FFu;

constexpr uint32_t kDefaultClkHz = 24000000u; // 24 MHz reference clock
constexpr uint32_t kBusClkHz     = 100000u;   // 100 kHz standard mode
constexpr uint32_t kFifoPaceChunk = 12u;      // Pace long writes below 16-entry FIFO depth

struct AppleI2c {
    SmbusHost host{};
    uintptr_t base = 0;
    uint32_t  clock_hz = kDefaultClkHz;
    uint32_t  clk_div = 15u;
    uint32_t  hw_rev = 0;

    uint32_t rd(uint32_t off) const { return usr::mmio_le_r32(base + off); }
    void     wr(uint32_t off, uint32_t v) const { usr::mmio_le_w32(base + off, v); }

    void reset_fifos() const {
        wr(kRegImask, 0u);
        wr(kRegCtl, kCtlMrm | kCtlMtm | (clk_div & kCtlClkM));
        wr(kRegCtl, clk_div & kCtlClkM);
        wr(kRegSmsta, 0xFFFFFFFFu);
    }

    void unjam_bus() const {
        wr(kRegCtl, kCtlMrm | kCtlMtm | kCtlUjm | (clk_div & kCtlClkM));
        udelay(200u);
        reset_fifos();
    }

    int32_t status_error(uint32_t s) const {
        if (s & kSmstaMtn) return abi::kI2cErrNak;
        if (s & kSmstaMta) return abi::kI2cErrArbLost;
        return 0;
    }

    int32_t read_fifo_byte(uint8_t* out, uint64_t deadline) const {
        for (;;) {
            const uint32_t r = rd(kRegMrxFifo);
            if (!(r & kMrxEmpty)) {
                *out = static_cast<uint8_t>(r & kMrxDataM);
                return 0;
            }
            const uint32_t s = rd(kRegSmsta);
            if (const int32_t err = status_error(s); err < 0) return err;
            if (now_us() >= deadline) return abi::kErrTimedOut;
        }
    }

    int32_t wait_complete(uint64_t deadline) const {
        for (;;) {
            const uint32_t s = rd(kRegSmsta);
            if (const int32_t err = status_error(s); err < 0) {
                reset_fifos();
                return err;
            }
            if ((s & kSmstaXen) && !(s & kSmstaXip)) {
                wr(kRegSmsta, s);
                return 0;
            }
            if (now_us() >= deadline) {
                unjam_bus();
                return abi::kErrTimedOut;
            }
        }
    }

    int32_t xfer_messages(Msg* msgs, size_t n, uint32_t timeout_us) const {
        if (n == 0u) return 0;
        for (size_t i = 0; i < n; ++i) {
            if (msgs[i].flags & abi::kI2cMsgTen) return abi::kErrNotImpl;
            if (msgs[i].len > 0u && !msgs[i].buf) return abi::kErrInval;
        }

        reset_fifos();
        const uint64_t deadline = now_us() + timeout_us;
        uint32_t tx_queued = 0;

        for (size_t i = 0; i < n; ++i) {
            Msg& m = msgs[i];
            const bool is_read = (m.flags & abi::kI2cMsgRead) != 0u;
            const bool is_last = (i + 1u == n);
            const uint32_t addr_byte = (static_cast<uint32_t>(m.addr & 0x7Fu) << 1) | (is_read ? 1u : 0u);

            if (m.len == 0u) {
                wr(kRegMtxFifo, kMtxStart | (is_last ? kMtxStop : 0u) | (addr_byte & kMtxDataM));
                ++tx_queued;
                continue;
            }

            if (!is_read) {
                if (!(m.flags & abi::kI2cMsgNoStart)) {
                    wr(kRegMtxFifo, kMtxStart | (addr_byte & kMtxDataM));
                    ++tx_queued;
                }
                for (uint16_t j = 0; j < m.len; ++j) {
                    if (tx_queued >= kFifoPaceChunk) {
                        const uint32_t s = rd(kRegSmsta);
                        if (const int32_t err = status_error(s); err < 0) {
                            reset_fifos();
                            return err;
                        }
                        if (now_us() >= deadline) {
                            unjam_bus();
                            return abi::kErrTimedOut;
                        }
                        udelay(100u);
                        --tx_queued;
                    }
                    uint32_t word = static_cast<uint32_t>(m.buf[j]) & kMtxDataM;
                    if (is_last && j + 1u == m.len) word |= kMtxStop;
                    wr(kRegMtxFifo, word);
                    ++tx_queued;
                }
                continue;
            }

            // Read phase (standalone or repeated-START after a preceding write).
            wr(kRegMtxFifo, kMtxStart | (addr_byte & kMtxDataM));
            tx_queued = 0;

            if (m.flags & abi::kI2cMsgRecvLen) {
                wr(kRegMtxFifo, kMtxRead | 1u);
                uint8_t count = 0;
                const int32_t rc = read_fifo_byte(&count, deadline);
                if (rc < 0) {
                    if (rc == abi::kErrTimedOut) unjam_bus();
                    else reset_fifos();
                    return rc;
                }
                if (count == 0u || count > abi::kI2cSmbusBlockMax) {
                    reset_fifos();
                    return abi::kI2cErrProto;
                }
                m.buf[0] = count;
                const uint16_t extra = m.len > 1u ? static_cast<uint16_t>(m.len - 1u) : 0u;
                const uint16_t rem = static_cast<uint16_t>(count + extra);
                m.len = static_cast<uint16_t>(1u + rem);
                wr(kRegMtxFifo, kMtxRead | (is_last ? kMtxStop : 0u) | (static_cast<uint32_t>(rem) & kMtxDataM));
                for (uint16_t j = 0; j < rem; ++j) {
                    const int32_t brc = read_fifo_byte(&m.buf[1u + j], deadline);
                    if (brc < 0) {
                        if (brc == abi::kErrTimedOut) unjam_bus();
                        else reset_fifos();
                        return brc;
                    }
                }
                continue;
            }

            uint16_t pos = 0;
            while (pos < m.len) {
                const uint16_t rem = static_cast<uint16_t>(m.len - pos);
                const uint16_t chunk = rem > 255u ? 255u : rem;
                const bool last_chunk = (chunk == rem);
                wr(kRegMtxFifo, kMtxRead | ((is_last && last_chunk) ? kMtxStop : 0u) |
                                    (static_cast<uint32_t>(chunk) & kMtxDataM));
                for (uint16_t j = 0; j < chunk; ++j) {
                    const int32_t rc = read_fifo_byte(&m.buf[pos++], deadline);
                    if (rc < 0) {
                        if (rc == abi::kErrTimedOut) unjam_bus();
                        else reset_fifos();
                        return rc;
                    }
                }
            }
        }

        const int32_t rc = wait_complete(deadline);
        if (rc < 0) return rc;
        return static_cast<int32_t>(n);
    }
};

int32_t apple_i2c_xfer(Adapter& ad, Msg* msgs, size_t n) {
    const auto& dev = *static_cast<const AppleI2c*>(ad.priv);
    return dev.xfer_messages(msgs, n, ad.timeout_us);
}

constexpr AdapterOps kAppleI2cOps = {
    .master_xfer = apple_i2c_xfer,
    .smbus_xfer  = nullptr,
};

bool already_registered(const Vec<SmbusHost*>& out, uintptr_t mmio_va) {
    for (const SmbusHost* h : out) {
        if (reinterpret_cast<uintptr_t>(h->mmio) == mmio_va) return true;
    }
    return false;
}

} // namespace

size_t probe_apple_i2c(abi::IoRing& /*ring*/, const abi::PlatformDevInfo& dev, Vec<SmbusHost*>& out) {
    if (dev.kind != abi::kPlatformAppleI2c || !dev.mmio_va || dev.mmio_size < 0x30u) return 0;
    const uintptr_t va = static_cast<uintptr_t>(dev.mmio_va);
    if (already_registered(out, va)) return 0;

    void* const mem = usr::malloc(sizeof(AppleI2c));
    if (!mem) return 0;
    auto* const ctrl = new (mem) AppleI2c{};
    ctrl->base = va;
    ctrl->clock_hz = dev.clock_hz ? dev.clock_hz : kDefaultClkHz;
    uint32_t div = (ctrl->clock_hz + (16u * kBusClkHz) - 1u) / (16u * kBusClkHz);
    if (div < 1u) div = 1u;
    if (div > kCtlClkM) div = kCtlClkM;
    ctrl->clk_div = div;
    ctrl->hw_rev = ctrl->rd(kRegRev);

    ctrl->host.mmio = reinterpret_cast<volatile uint8_t*>(va);
    ctrl->host.ad.ops = &kAppleI2cOps;
    ctrl->host.ad.priv = ctrl;
    ctrl->host.ad.driver = "apple-i2c";
    ctrl->host.ad.hw_func = abi::kI2cFuncI2c | abi::kI2cFuncSmbusEmul | abi::kI2cFuncReadBlockData;
    ctrl->host.ad.timeout_us = 100000u;
    set_name(ctrl->host.ad, "Apple PASemi I2C", nullptr, static_cast<uint32_t>(out.size()));

    ctrl->reset_fifos();
    if (!out.push(&ctrl->host)) {
        usr::free(ctrl);
        return 0;
    }
    Line().s("[i2c] ").s(ctrl->host.ad.name).s(" rev=").u(ctrl->hw_rev).s(" div=").u(ctrl->clk_div).log();
    return 1;
}

} // namespace i2c
