// vrtl: the host's time
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace vrtl {

constexpr uint64_t kNever = ~0ull;

uint64_t now_ns(); // CLOCK_MONOTONIC
uint64_t rdtsc();           // x86 (tsc.cc)
uint32_t measure_tsc_khz();

} // namespace vrtl
