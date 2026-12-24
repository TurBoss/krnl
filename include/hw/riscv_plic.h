// RISC-V platform-level interrupt controller (PLIC specification 1.0.0): its memory map
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw::plic {

constexpr uint32_t kPriority = 0, kPending = 0x1000;
constexpr uint32_t kEnable = 0x2000, kEnablePerContext = 0x80;
constexpr uint32_t kContext = 0x200000, kPerContext = 0x1000, kThreshold = 0, kClaim = 4;
constexpr uint32_t kMaxPriority = 7;

} // namespace hw::plic
