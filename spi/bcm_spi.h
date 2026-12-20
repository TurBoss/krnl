// Broadcom BCM2835/BCM2711 SPI0 master driver (polled + DMA-ready)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/platform.h"
#include "abi/ring.h"

namespace spi {

struct BcmSpi {
    static constexpr uint32_t kRegCs   = 0x00u; // Control and Status
    static constexpr uint32_t kRegFifo = 0x04u; // TX and RX FIFOs
    static constexpr uint32_t kRegClk  = 0x08u; // Clock Divider
    static constexpr uint32_t kRegDlen = 0x0Cu; // Data Length (DMA)
    static constexpr uint32_t kRegLtoh = 0x10u; // LoSSI output hold delay
    static constexpr uint32_t kRegDc   = 0x14u; // DMA DREQ Controls

    static constexpr uint32_t kCsChipMask = 3u << 0;
    static constexpr uint32_t kCsCpha     = 1u << 2;
    static constexpr uint32_t kCsCpol     = 1u << 3;
    static constexpr uint32_t kCsClearTx  = 1u << 4;
    static constexpr uint32_t kCsClearRx  = 1u << 5;
    static constexpr uint32_t kCsTa       = 1u << 7;
    static constexpr uint32_t kCsDmaEn    = 1u << 8;
    static constexpr uint32_t kCsAdcs     = 1u << 11;
    static constexpr uint32_t kCsDone     = 1u << 16;
    static constexpr uint32_t kCsRxd      = 1u << 17;
    static constexpr uint32_t kCsTxd      = 1u << 18;

    static constexpr uint32_t kDefaultCoreClkHz = 150000000u;

    uintptr_t base = 0;
    uint32_t  core_clk_hz = kDefaultCoreClkHz;
    uint32_t  speed_hz = 1000000u;
    uint8_t   mode = 0;
    uint8_t   cs = 0;

    void init(uintptr_t mmio_va, uint32_t clk_hz = kDefaultCoreClkHz);
    void configure(uint32_t target_hz, uint8_t spi_mode = 0, uint8_t chip_select = 0);
    bool transfer(const uint8_t* tx, uint8_t* rx, size_t len, uint8_t chip_select = 0xFFu);

    // DMA-ready setup: programs DLEN, DREQ thresholds, and arms TA | DMAEN | ADCS.
    bool dma_prepare(uint32_t len, uint8_t chip_select = 0xFFu);
    void dma_finish();

private:
    uint32_t rd(uint32_t off) const;
    void     wr(uint32_t off, uint32_t v) const;
    uint32_t base_cs(uint8_t chip_select) const;
};

bool probe_bcm_spi(abi::IoRing& ring, const abi::PlatformDevInfo& dev, BcmSpi& out);

} // namespace spi
