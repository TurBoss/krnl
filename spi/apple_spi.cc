// Apple Silicon SPI master controller driver implementation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "apple_spi.h"

#include "abi/endian.h"
#include "common/hwio.h"
#include "common/klog.h"

namespace spi {

uint32_t AppleSpi::rd(uint32_t off) const {
    return usr::mmio_le_r32(base + off);
}

void AppleSpi::wr(uint32_t off, uint32_t v) const {
    usr::mmio_le_w32(base + off, v);
}

uint32_t AppleSpi::word_bytes() const {
    if (bits_per_word <= 8u) return 1u;
    if (bits_per_word <= 16u) return 2u;
    return 4u;
}

uint32_t AppleSpi::tx_fifo_level() const {
    return (rd(kRegFifoStat) >> kFifoTxLevelShift) & kFifoLevelMask;
}

uint32_t AppleSpi::rx_fifo_level() const {
    return (rd(kRegFifoStat) >> kFifoRxLevelShift) & kFifoLevelMask;
}

void AppleSpi::reset_fifos() const {
    if (!base) return;
    wr(kRegCtrl, kCtrlTxReset | kCtrlRxReset);
    wr(kRegCtrl, 0u);
}

void AppleSpi::init(uintptr_t mmio_va, uint32_t clk_hz) {
    base = mmio_va;
    core_clk_hz = clk_hz ? clk_hz : kDefaultCoreClkHz;
    pre_delay = 0;
    post_delay = 0;
    word_delay = 0;
    cs_active = false;
    if (!base) return;

    wr(kRegCtrl, 0u);
    wr(kRegIeXfer, 0u);
    wr(kRegIeFifo, 0u);
    wr(kRegIfXfer, 0xFFFFFFFFu);
    wr(kRegIfFifo, 0xFFFFFFFFu);
    wr(kRegPinCfg, kPinCfgKeepClk | kPinCfgKeepCs | kPinCfgKeepMosi | kPinCfgCsIdle);
    reset_fifos();
    set_cs(false);
    configure(8000000u, 0u, 8u, false);
}

void AppleSpi::configure(uint32_t target_hz, uint8_t spi_mode, uint8_t word_bits, bool lsb) {
    if (!base) return;
    mode = spi_mode & 3u;
    lsb_first = lsb;
    if (word_bits == 16u || word_bits == 32u) bits_per_word = word_bits;
    else bits_per_word = 8u;
    speed_hz = target_hz ? target_hz : 1000000u;

    uint32_t div = (core_clk_hz + speed_hz - 1u) / speed_hz;
    if (div < 1u) div = 1u;
    if (div > kClkDivMax) div = kClkDivMax;
    wr(kRegClkDiv, div);

    uint32_t cfg = kCfgModePolled | kCfgFifoThresh8;
    if (mode & 1u) cfg |= kCfgCpha;
    if (mode & 2u) cfg |= kCfgCpol;
    if (lsb_first) cfg |= kCfgLsbFirst;
    if (bits_per_word == 32u) cfg |= kCfgWord32;
    else if (bits_per_word == 16u) cfg |= kCfgWord16;
    else cfg |= kCfgWord8;
    wr(kRegCfg, cfg);

    uint32_t pincfg = kPinCfgKeepClk | kPinCfgKeepCs | kPinCfgKeepMosi | kPinCfgCsIdle;
    if (mode & 2u) pincfg |= kPinCfgClkIdle;
    wr(kRegPinCfg, pincfg);
}

void AppleSpi::set_cs(bool active) {
    if (!base) return;
    cs_active = active;
    // CS is active-low in the PIN register.
    const uint32_t pin = rd(kRegPin);
    wr(kRegPin, active ? (pin & ~kPinCs) : (pin | kPinCs));
    usr::io_mb();
}

void AppleSpi::set_delays(uint32_t pre_cycles, uint32_t post_cycles, uint32_t inter_word_cycles) {
    pre_delay = pre_cycles;
    post_delay = post_cycles;
    word_delay = inter_word_cycles;
    if (!base) return;

    wr(kRegWordDelay, word_delay);
    if (pre_delay) {
        const uint32_t cyc = pre_delay > 0xFFFFu ? 0xFFFFu : pre_delay;
        wr(kRegDelayPre, kDelayEnable | kDelaySetSck | kDelaySetMosi | (cyc << kDelayCyclesShift));
    } else {
        wr(kRegDelayPre, 0u);
    }
    if (post_delay) {
        const uint32_t cyc = post_delay > 0xFFFFu ? 0xFFFFu : post_delay;
        wr(kRegDelayPost, kDelayEnable | kDelayNoInterbyte | (cyc << kDelayCyclesShift));
    } else {
        wr(kRegDelayPost, 0u);
    }
}

bool AppleSpi::transfer(const uint8_t* tx, uint8_t* rx, size_t len, bool manage_cs) {
    if (!base) return false;
    if (len == 0u) return true;

    const uint32_t wbytes = word_bytes();
    if ((len % wbytes) != 0u) return false;
    const size_t nwords = len / wbytes;
    const bool do_tx = (tx != nullptr);
    const bool do_rx = (rx != nullptr);
    if (!do_tx && !do_rx) return true;

    if (manage_cs) set_cs(true);

    wr(kRegCtrl, 0u);
    wr(kRegIeXfer, 0u);
    wr(kRegIeFifo, 0u);
    wr(kRegIfXfer, 0xFFFFFFFFu);
    wr(kRegIfFifo, 0xFFFFFFFFu);
    reset_fifos();

    uint32_t shift = kShiftClkEn | kShiftAndClkData |
                     (static_cast<uint32_t>(bits_per_word & 0x3Fu) << kShiftBitsShift);
    if (do_tx) shift |= kShiftTxEn;
    if (do_rx) shift |= kShiftRxEn;
    wr(kRegShiftCfg, shift);

    wr(kRegTxCnt, do_tx ? static_cast<uint32_t>(nwords) : 0u);
    wr(kRegRxCnt, do_rx ? static_cast<uint32_t>(nwords) : 0u);

    auto push_word = [&](size_t idx) {
        const uint8_t* src = tx + idx * wbytes;
        uint32_t w = 0;
        if (wbytes == 1u) w = src[0];
        else if (wbytes == 2u) w = abi::rd_le16(src);
        else w = abi::rd_le32(src);
        wr(kRegTxData, w);
    };

    auto pop_word = [&](size_t idx) {
        const uint32_t w = rd(kRegRxData);
        uint8_t* dst = rx + idx * wbytes;
        if (wbytes == 1u) dst[0] = static_cast<uint8_t>(w & 0xFFu);
        else if (wbytes == 2u) abi::wr_le16(dst, static_cast<uint16_t>(w & 0xFFFFu));
        else abi::wr_le32(dst, w);
    };

    size_t tx_pos = 0, rx_pos = 0;
    if (do_tx) {
        while (tx_pos < nwords && tx_pos < kFifoDepth) {
            push_word(tx_pos++);
        }
    }

    usr::io_mb();
    wr(kRegCtrl, kCtrlRun);

    constexpr uint32_t kMaxStall = 2000000u;
    uint32_t stall = 0;
    bool ok = true;

    while ((do_tx && tx_pos < nwords) || (do_rx && rx_pos < nwords)) {
        bool progress = false;
        if (do_tx) {
            while (tx_pos < nwords && tx_fifo_level() < kFifoDepth) {
                push_word(tx_pos++);
                progress = true;
            }
        }
        if (do_rx) {
            while (rx_pos < nwords && rx_fifo_level() > 0u) {
                pop_word(rx_pos++);
                progress = true;
            }
        }
        if (progress) {
            stall = 0;
        } else if (++stall >= kMaxStall) {
            ok = false;
            break;
        }
    }

    if (ok) {
        const uint32_t want = (do_tx ? kIfXferTxComplete : 0u) | (do_rx ? kIfXferRxComplete : 0u);
        uint32_t wait = 0;
        while (wait < kMaxStall) {
            const uint32_t flags = rd(kRegIfXfer);
            if ((flags & want) == want) break;
            if (!do_rx && tx_fifo_level() == 0u && (flags & kIfXferTxComplete)) break;
            ++wait;
        }
        if (wait >= kMaxStall) ok = false;
    }

    wr(kRegCtrl, 0u);
    wr(kRegIfXfer, 0xFFFFFFFFu);
    wr(kRegIfFifo, 0xFFFFFFFFu);
    if (!ok) reset_fifos();
    if (manage_cs) set_cs(false);
    return ok;
}

#ifndef KRNL_HOST_TEST
bool probe_apple_spi(abi::IoRing& ring, const abi::PlatformDevInfo& dev, AppleSpi& out) {
    if (dev.kind != abi::kPlatformAppleSpi || !dev.mmio_va || dev.mmio_size < 0x170u) return false;
    out.init(static_cast<uintptr_t>(dev.mmio_va), dev.clock_hz);
    usr::KlogLine(ring).s("apple-spi: ready clk=").u(out.core_clk_hz / 1000000u).s("MHz");
    return true;
}
#endif

} // namespace spi
