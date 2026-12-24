// Intel 8237A DMA controllers of the PC, for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

// Channels 0-3 move bytes, 5-7 of the second controller 16-bit words; 4 connects the first one.
inline constexpr uint32_t kDmaChannels = 8, kDmaPerController = 4;

// The registers of a controller from its first port on, which are two ports apart in the second one
inline constexpr uint16_t kDma1 = 0x00, kDma2 = 0xC0;
enum DmaReg : uint8_t { // the first 8: address and count - 1 of each channel, low byte first
    kDmaStatus = 8, // read: 0-3 the end was reached, 4-7 requests
    kDmaCommand = 8,
    kDmaRequest = 9,
    kDmaMask = 10,
    kDmaMode = 11,
    kDmaClearFlipFlop = 12,
    kDmaReset = 13,
    kDmaClearMask = 14,
    kDmaMaskAll = 15,
    kDmaRegs = 16,
};
constexpr uint16_t dma_port(uint32_t channel, uint32_t reg) { return static_cast<uint16_t>(channel < kDmaPerController ? kDma1 + reg : kDma2 + reg * 2u); }
constexpr uint32_t dma_address_reg(uint32_t channel) { return channel % kDmaPerController * 2u; }
constexpr uint32_t dma_count_reg(uint32_t channel) { return channel % kDmaPerController * 2u + 1u; }

inline constexpr uint8_t kDmaMaskSet = 0x04;                                                     // with the channel in bits 0-1
inline constexpr uint8_t kDmaModeWrite = 0x04, kDmaModeRead = 0x08, kDmaModeAuto = 0x10, kDmaModeDown = 0x20, kDmaModeSingle = 0x40; // write: to memory

// Address bits 16-23 of each channel
inline constexpr uint16_t kDmaPages = 0x80, kDmaPagePorts = 16;
inline constexpr uint16_t kDmaPage[kDmaChannels] = {0x87, 0x83, 0x81, 0x82, 0x8F, 0x8B, 0x89, 0x8A};

} // namespace hw
