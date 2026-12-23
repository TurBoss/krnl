// PCI configuration mechanism #1 of the PC, for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

inline constexpr uint16_t kPciConfigAddr = 0xCF8, kPciConfigData = 0xCFC, kPciConfigEnd = 0xCFF;
inline constexpr uint32_t kPciConfigEnable = 1u << 31;

inline constexpr uint32_t pci_config_addr(uint8_t bus, uint8_t slot, uint8_t func, uint16_t offset) {
    return kPciConfigEnable | (static_cast<uint32_t>(bus) << 16) | (static_cast<uint32_t>(slot) << 11) | (static_cast<uint32_t>(func) << 8) | (offset & 0xFCu);
}

} // namespace hw
