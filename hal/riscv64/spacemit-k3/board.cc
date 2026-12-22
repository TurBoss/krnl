// SpacemiT K3 (DeepComputing FML13V05 / Pico-ITX): RISC-V AIA + PowerVR Rogue BXM-4-64
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "../common/platform.h"
#include "../../common/cmdline.h"

namespace {

constexpr uint64_t kK3TimerHz = 24'000'000ULL;
constexpr uintptr_t kK3ApmuBase = 0xD4282800ULL;
constexpr uint32_t kApmuGpuClkResCtrl = 0x0CCu;
constexpr uint32_t kApmuGpuResetBit = 1u << 1u;  // RESET_APMU_GPU (1 = deasserted)
constexpr uint32_t kApmuGpuClkGate = 1u << 4u;   // CLK_APMU_GPU gate enable
constexpr uint32_t kApmuGpuFreqChg = 1u << 15u;  // frequency change / enable trigger
constexpr uintptr_t kK3GpuBase = 0xCAC00000ULL;
constexpr uint32_t kK3GpuSize = 0x80000u;
constexpr uint32_t kK3GpuIrq = 75u;

constexpr uint32_t kK3MaxPlatformDevices = 24u;
hal::PlatformDevice g_k3_platform_devices[kK3MaxPlatformDevices]{};
uint32_t g_k3_platform_device_count = 0;

uint64_t k3_timer_now() {
    uint64_t t;
    asm volatile("rdtime %0" : "=r"(t));
    return t;
}

void k3_delay_us(uint32_t us) {
    const uint64_t deadline = k3_timer_now() + (kK3TimerHz * us) / 1'000'000ULL;
    while (static_cast<int64_t>(deadline - k3_timer_now()) > 0) {}
}

// Enable K3 GPU clock gate and release GPU reset in APMU_GPU_CLK_RES_CTRL,
// then confirm PBVNC MMIO is alive (non-zero, non-all-ones).
bool k3_gpu_probe() {
    volatile uint32_t* const apmu =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(kK3ApmuBase));
    const uint32_t prior = apmu[kApmuGpuClkResCtrl / 4u];
    const uint32_t want = prior | kApmuGpuClkGate | kApmuGpuFreqChg | kApmuGpuResetBit;
    apmu[kApmuGpuClkResCtrl / 4u] = want;
    asm volatile("fence iorw, iorw" ::: "memory");
    k3_delay_us(200u);

    volatile uint32_t* const gpu =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(kK3GpuBase));
    const uint32_t lo = gpu[0x20u / 4u];
    const uint32_t hi = gpu[0x24u / 4u];
    asm volatile("fence iorw, iorw" ::: "memory");
    if ((lo == 0u && hi == 0u) || (lo == 0xFFFFFFFFu && hi == 0xFFFFFFFFu)) {
        apmu[kApmuGpuClkResCtrl / 4u] = prior;
        asm volatile("fence iorw, iorw" ::: "memory");
        return false;
    }
    return true;
}

void k3_node(const hal::fdt::Node& n, riscv::Platform& hw) {
    if (!n.has_compatible("spacemit,k1-pcie")) return;
    // reg[3] is the PCIe ECAM/config space window; only expose if link is up.
    uint64_t cfg_addr = 0, cfg_size = 0;
    if (hw.ecam_base == 0 && n.get_reg(3, cfg_addr, cfg_size) && cfg_addr != 0 && cfg_size >= 0x10000u) {
        hw.ecam_base = static_cast<uintptr_t>(cfg_addr);
        hw.ecam_buses = 1u;
    }
}

void k3_devices(hal::BootInfo& boot) {
    g_k3_platform_device_count = 0;
    const uint32_t existing = boot.platform_device_count < 16u ? boot.platform_device_count : 16u;
    for (uint32_t i = 0; i < existing; ++i) {
        g_k3_platform_devices[g_k3_platform_device_count++] = boot.platform_devices[i];
    }
    auto add_dev = [&](uint64_t phys, uint32_t size, uint32_t irq, uint32_t kind,
                       uint32_t clock_khz, const char* compat) {
        if (g_k3_platform_device_count >= kK3MaxPlatformDevices) return;
        hal::PlatformDevice& d = g_k3_platform_devices[g_k3_platform_device_count++];
        d = {};
        d.phys = phys;
        d.size = size;
        d.irq = irq;
        d.kind = kind;
        d.clock_khz = clock_khz;
        if (compat) {
            for (size_t i = 0; i < sizeof(d.compat) - 1u && compat[i]; ++i) d.compat[i] = compat[i];
        }
    };

    // SDHCI controllers: SD card (mmc0) and eMMC (mmc2).
    add_dev(0xD4280000ULL, 0x200u, 99u, abi::kPlatformSdhci, 200000u, "spacemit,k3-sdhci");
    add_dev(0xD4281000ULL, 0x200u, 101u, abi::kPlatformSdhci, 200000u, "spacemit,k3-sdhci");

    // PowerVR Rogue GPU (imggpu@cac00000, enabled unless k3.gpu=0 is passed).
    const char* const cmdline = boot.cmdline;
    const bool disable_gpu = cmdline && hal::cmdline_has(cmdline, "k3.gpu=0");
    if (!disable_gpu && k3_gpu_probe()) {
        add_dev(kK3GpuBase, kK3GpuSize, kK3GpuIrq, abi::kPlatformPvrRogue, 0u, "img,rgx");
    }

    boot.platform_devices = g_k3_platform_devices;
    boot.platform_device_count = g_k3_platform_device_count;
}

void k3_cache_clean(hal::PhysAddr pa, size_t bytes) {
    (void)pa;
    (void)bytes;
    // SpacemiT K3 is DMA-coherent via ACE-Lite/IOMMU; issue a full I/O + memory fence.
    asm volatile("fence iorw, iorw" ::: "memory");
}

} // namespace

namespace riscv {

const Board kBoard = {
    .name = "spacemit-k3",
    .firmware_size = 0x02000000ULL, // 32 MiB reserved (OpenSBI + RCPU/DPU at 0x100000000..0x102000000)
    .defaults = {
        .ram_base = 0x100000000ULL,
        .ram_end = 0x200000000ULL, // overridden by DTB memory@102000000
        .timer_hz = kK3TimerHz,
        .uart = {.base = 0xD4017000ULL, .irq = 42u, .shift = 2u, .width = 4u},
        .plic_base = 0u,
        .plic_irqs = 0u,
        .plic_context = 0u,
        .aplic_base = 0xE0804000ULL,
        .aplic_irqs = 512u,
        .aplic_msi = true,
        .boot_hart_idx = 0u,
        .ecam_base = 0u,
        .ecam_buses = 0u,
    },
    .node = k3_node,
    .devices = k3_devices,
    .rtc_secs = nullptr,
    .framebuffer = nullptr,
    .cache_clean = k3_cache_clean,
};

} // namespace riscv
