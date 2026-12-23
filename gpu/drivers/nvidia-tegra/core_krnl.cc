// NVIDIA Tegra20/30 driver bring-up on krnl: blocks, clocks, address space, channels, video memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/core_krnl.h"
#include "common/klog.h"
#include "drivers/nvidia-tegra/mem_krnl.h"

namespace fb::tegra {

Driver g_drv;

namespace {

uintptr_t va(const abi::PlatformDevInfo& d) { return static_cast<uintptr_t>(d.mmio_va); }

void log_fail(abi::IoRing& ring, const char* what) { usr::KlogLine(ring).s("[nvidia-tegra] ").s(what); }

} // namespace

bool core_map(abi::IoRing& ring, bool t30, Driver& drv) {
    abi::PlatformDevInfo host{}, car{}, pmc{}, mc{};
    if (!find_block(ring, "host1x", t30, host) || !find_block(ring, "car", t30, car) ||
        !find_block(ring, "pmc", t30, pmc) || !find_block(ring, t30 ? "mc" : "mc-gart", t30, mc))
        return log_fail(ring, "host1x, car, pmc or mc missing"), false;
    krnl_io_install(ring);
    drv.ring = &ring;
    Device& d = drv.dev;
    d.soc.chip = t30 ? Chip::kTegra30 : Chip::kTegra20;
    d.soc.car = va(car), d.soc.pmc = va(pmc), d.soc.mc = va(mc);
    d.host.base = va(host);
    d.pages = krnl_pages(ring);
    // host1x and gr2d outside any power partition: clock on, reset off (the bootloader may have left them in reset)
    const uint32_t clks[] = {kClkHost1x, kClkGr2d};
    for (uint32_t clk : clks) {
        clk_enable(d.soc, clk, true);
        delay_us(2);
        rst_assert(d.soc, clk, false);
    }
    return true;
}

bool core_start(Driver& drv, uint32_t vram_bytes) {
    abi::IoRing& ring = *drv.ring;
    Device& d = drv.dev;
    const bool t30 = d.soc.t30();
    if (!d.mmu.init(d.soc, krnl_tables(ring))) return log_fail(ring, "SMMU/GART setup failed"), false;
    if (!device_init(d)) return log_fail(ring, "host1x channels failed"), false;
    if (!bo_alloc(d, vram_bytes, drv.vram, 1u << 20)) return log_fail(ring, "video memory allocation failed"), false;
    usr::KlogLine(ring).s("[nvidia-tegra] ").s(t30 ? "Tegra30" : "Tegra20").s(" host1x syncpt ")
        .u(syncpt_read(d.host, kSyncpt2d)).s("/").u(syncpt_read(d.host, kSyncpt3d)).s(" vram ").u(vram_bytes >> 20)
        .s(" MiB at iova 0x").x(drv.vram.iova, 8);
    return true;
}

} // namespace fb::tegra
