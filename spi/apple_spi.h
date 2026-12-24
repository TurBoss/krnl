// Apple Silicon SPI master controller driver (apple,t8103-spi / apple,spi)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/platform.h"
#include "abi/ring.h"

namespace spi {

struct AppleSpi {
    // Register offsets
    static constexpr uint32_t kRegCtrl      = 0x000u; // Control
    static constexpr uint32_t kRegCfg       = 0x004u; // Configuration
    static constexpr uint32_t kRegStatus    = 0x008u; // Status
    static constexpr uint32_t kRegPin       = 0x00Cu; // Pin state (CS / MOSI)
    static constexpr uint32_t kRegTxData    = 0x010u; // TX FIFO write port
    static constexpr uint32_t kRegRxData    = 0x020u; // RX FIFO read port
    static constexpr uint32_t kRegClkDiv    = 0x030u; // Clock divider
    static constexpr uint32_t kRegRxCnt     = 0x034u; // RX word count
    static constexpr uint32_t kRegWordDelay = 0x038u; // Inter-word delay
    static constexpr uint32_t kRegTxCnt     = 0x04Cu; // TX word count
    static constexpr uint32_t kRegFifoStat  = 0x10Cu; // FIFO fill levels
    static constexpr uint32_t kRegIeXfer    = 0x130u; // Transfer IRQ enable
    static constexpr uint32_t kRegIfXfer    = 0x134u; // Transfer IRQ flags
    static constexpr uint32_t kRegIeFifo    = 0x138u; // FIFO IRQ enable
    static constexpr uint32_t kRegIfFifo    = 0x13Cu; // FIFO IRQ flags
    static constexpr uint32_t kRegShiftCfg  = 0x150u; // Shift engine config
    static constexpr uint32_t kRegPinCfg    = 0x154u; // Pin idle / keep config
    static constexpr uint32_t kRegDelayPre  = 0x160u; // Pre-transfer CS delay
    static constexpr uint32_t kRegDelayPost = 0x168u; // Post-transfer CS delay

    // CTRL bits
    static constexpr uint32_t kCtrlRun     = 1u << 0;
    static constexpr uint32_t kCtrlTxReset = 1u << 2;
    static constexpr uint32_t kCtrlRxReset = 1u << 3;

    // CFG bits
    static constexpr uint32_t kCfgCpha           = 1u << 1;
    static constexpr uint32_t kCfgCpol           = 1u << 2;
    static constexpr uint32_t kCfgModeShift      = 5u;
    static constexpr uint32_t kCfgModeMask       = 3u << 5;
    static constexpr uint32_t kCfgModePolled     = 0u << 5;
    static constexpr uint32_t kCfgModeIrq        = 1u << 5;
    static constexpr uint32_t kCfgLsbFirst       = 1u << 13;
    static constexpr uint32_t kCfgWordSizeShift  = 15u;
    static constexpr uint32_t kCfgWordSizeMask   = 3u << 15;
    static constexpr uint32_t kCfgWord8          = 0u << 15;
    static constexpr uint32_t kCfgWord16         = 1u << 15;
    static constexpr uint32_t kCfgWord32         = 2u << 15;
    static constexpr uint32_t kCfgFifoThresh8    = 2u << 17;

    // PIN bits
    static constexpr uint32_t kPinKeepMosi = 1u << 0;
    static constexpr uint32_t kPinCs       = 1u << 1;

    // CLKDIV limits
    static constexpr uint32_t kClkDivMax = 0x7FFu;

    // FIFOSTAT fields
    static constexpr uint32_t kFifoDepth          = 16u;
    static constexpr uint32_t kFifoTxLevelShift   = 8u;
    static constexpr uint32_t kFifoRxLevelShift   = 24u;
    static constexpr uint32_t kFifoLevelMask      = 0xFFu;

    // IF_XFER / IE_XFER bits
    static constexpr uint32_t kIfXferRxComplete = 1u << 0;
    static constexpr uint32_t kIfXferTxComplete = 1u << 1;

    // SHIFTCFG bits
    static constexpr uint32_t kShiftClkEn      = 1u << 0;
    static constexpr uint32_t kShiftCsEn       = 1u << 1;
    static constexpr uint32_t kShiftAndClkData = 1u << 8;
    static constexpr uint32_t kShiftCsAsCs     = 1u << 9;
    static constexpr uint32_t kShiftTxEn       = 1u << 10;
    static constexpr uint32_t kShiftRxEn       = 1u << 11;
    static constexpr uint32_t kShiftBitsShift  = 16u;

    // PINCFG bits
    static constexpr uint32_t kPinCfgKeepClk   = 1u << 0;
    static constexpr uint32_t kPinCfgKeepCs    = 1u << 1;
    static constexpr uint32_t kPinCfgKeepMosi  = 1u << 2;
    static constexpr uint32_t kPinCfgClkIdle   = 1u << 8;
    static constexpr uint32_t kPinCfgCsIdle    = 1u << 9;
    static constexpr uint32_t kPinCfgMosiIdle  = 1u << 10;

    // DELAY_PRE / DELAY_POST bits
    static constexpr uint32_t kDelayEnable      = 1u << 0;
    static constexpr uint32_t kDelayNoInterbyte = 1u << 1;
    static constexpr uint32_t kDelaySetSck      = 1u << 4;
    static constexpr uint32_t kDelaySetMosi     = 1u << 6;
    static constexpr uint32_t kDelayCyclesShift = 16u;

    static constexpr uint32_t kDefaultCoreClkHz = 125000000u;

    uintptr_t base = 0;
    uint32_t  core_clk_hz = kDefaultCoreClkHz;
    uint32_t  speed_hz = 8000000u;
    uint32_t  pre_delay = 0;
    uint32_t  post_delay = 0;
    uint32_t  word_delay = 0;
    uint8_t   mode = 0;
    uint8_t   bits_per_word = 8;
    bool      lsb_first = false;
    bool      cs_active = false;

    void init(uintptr_t mmio_va, uint32_t clk_hz = kDefaultCoreClkHz);
    void configure(uint32_t target_hz, uint8_t spi_mode = 0, uint8_t word_bits = 8, bool lsb = false);
    void set_cs(bool active);
    void set_delays(uint32_t pre_cycles, uint32_t post_cycles, uint32_t inter_word_cycles = 0);
    void reset_fifos() const;
    uint32_t tx_fifo_level() const;
    uint32_t rx_fifo_level() const;
    bool transfer(const uint8_t* tx, uint8_t* rx, size_t len, bool manage_cs = true);

private:
    uint32_t rd(uint32_t off) const;
    void     wr(uint32_t off, uint32_t v) const;
    uint32_t word_bytes() const;
};

bool probe_apple_spi(abi::IoRing& ring, const abi::PlatformDevInfo& dev, AppleSpi& out);

} // namespace spi
