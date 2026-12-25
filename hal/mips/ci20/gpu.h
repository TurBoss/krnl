// CI20 GPU: PowerVR SGX540, its clock and its device entry
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "cores.h"
#include "soc.h"

namespace ci20 {

constexpr uint32_t kGpuBase = 0x13040000u, kGpuSize = 0x4000u, kGpuIrq = 63u; // vendor DDK sgx_jz4780; upstream jz4780.dtsi has no node

// Divider and gate: drivers/clk/ingenic/jz4780-cgu.c:45,512-519
constexpr uint32_t kGpuCdr = 0x88u, kGpuCdrCe = 1u << 29, kGpuCdrBusy = 1u << 28, kGpuCdrStop = 1u << 27, kGpuCdrDivMask = 0xFu;
constexpr uint32_t kClkgr1Gpu = 1u << 4;
constexpr uint32_t kGpuMaxHz = 400'000'000u; // MPLL / 3, the rate the core runs at under Linux

// Gated and undivided (1.2 GHz) after reset, so the rate is set before the gate opens.
inline bool gpu_clock() {
    const uint32_t mux = pll_hz(kCguMpll) ? kMuxMpll : kMuxSclkA, parent = mux_hz(mux);
    const uint32_t div = (parent + kGpuMaxHz - 1u) / kGpuMaxHz;
    if (!div || div > kGpuCdrDivMask + 1u) return false;
    reg_w(kCguBase + kGpuCdr, mux << 30 | kGpuCdrCe | (div - 1u));
    for (uint32_t us = 0; reg_r(kCguBase + kGpuCdr) & kGpuCdrBusy; ++us) {
        if (us == 1000u) return false;
        delay_us(1);
    }
    reg_w(kCguBase + kCguClkgr1, reg_r(kCguBase + kCguClkgr1) & ~kClkgr1Gpu);
    return true;
}

inline void add_gpu() {
    if (!gpu_clock()) return;
    hal::PlatformDevice* dev = g_devices.add();
    if (!dev) return;
    dev->phys = kGpuBase;
    dev->size = kGpuSize;
    dev->irq = kGpuIrq;
    dev->kind = abi::kPlatformPvrSgx;
    constexpr char kCompat[] = "ingenic,jz4780-sgx540";
    static_assert(sizeof(kCompat) <= sizeof(dev->compat));
    for (uint32_t i = 0; i < sizeof(kCompat); ++i) dev->compat[i] = kCompat[i];
}

} // namespace ci20
