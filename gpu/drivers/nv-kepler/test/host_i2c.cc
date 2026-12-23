// Host test: virtual time base of the I2C core used by the display code
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdint>

namespace i2c {
static uint64_t g_us = 0;
uint64_t now_us() { return g_us; }
void udelay(uint32_t us) { g_us += us; }
} // namespace i2c
