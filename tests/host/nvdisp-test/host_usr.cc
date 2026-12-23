// Host shim mapping the krnl user allocator onto libc and the I2C core time base onto a virtual clock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cstdlib>
#include <cstddef>
#include <cstdint>
namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
}
namespace i2c {
static uint64_t g_us = 0;
uint64_t now_us() { return g_us; }
void udelay(uint32_t us) { g_us += us; }
}
