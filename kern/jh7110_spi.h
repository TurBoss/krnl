// StarFive JH7110 SPI0 (PL022) device for the VisionFive 2 40-pin header
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

// Initializes clocks, pinmux and the PL022 controller once. Returns 0 on
// success, or a negative error stage.
int32_t jh7110_spi0_init();

// Full-duplex transaction with CS held low for the whole buffer.
// Returns the number of bytes transferred, or a negative error.
int32_t jh7110_spi0_transfer(const uint8_t* tx, uint8_t* rx, size_t len);
