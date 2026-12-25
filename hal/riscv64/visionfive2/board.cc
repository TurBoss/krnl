// StarFive VisionFive 2 (JH7110): the device tree describes all that is in use so far
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "../common/platform.h"
#include "../../common/cmdline.h"
#include "../../common/percpu.h"

extern "C" {
extern const uint8_t g_boot_logo_start[];
extern const uint8_t g_boot_logo_end[];
}

#ifndef KRNL_VF2_I2C
#define KRNL_VF2_I2C 0
#endif

namespace {

constexpr uint64_t kJh7110TimerHz = 4'000'000;
constexpr uintptr_t kSysconPcie0 = 0x10240000ULL;
#if KRNL_VF2_I2C
constexpr uintptr_t kVf2SysCrg = 0x13020000ULL;
constexpr uintptr_t kVf2SysIomux = 0x13040000ULL;
#endif

constexpr uint32_t kVf2MaxPlatformDevices = 24u;
hal::PlatformDevice g_vf2_platform_devices[kVf2MaxPlatformDevices]{};
uint32_t g_vf2_platform_device_count = 0;

uint64_t vf2_timer_now() {
    uint64_t t;
    asm volatile("rdtime %0" : "=r"(t));
    return t;
}

void vf2_delay_ms(uint32_t ms) {
    const uint64_t deadline = vf2_timer_now() + kJh7110TimerHz * ms / 1000u;
    while (static_cast<int64_t>(deadline - vf2_timer_now()) > 0) {}
}

// Write back the SiFive JH7110 L2 cache lines covering [start, start+bytes) so the
// DC8200 scanout engine sees what the CPU wrote to the framebuffer.
void vf2_flush_l2(uintptr_t start, size_t bytes) {
    volatile uint64_t* flush64 = reinterpret_cast<volatile uint64_t*>(riscv::phys_ptr(0x2010000ULL + 0x200u));
    const uintptr_t end = start + bytes;
    if (bytes == 0) return;
    asm volatile("fence iorw, iorw" ::: "memory");
    for (uintptr_t line = start & ~uintptr_t{63}; line < end; line += 64) {
        *flush64 = line;
        // Each FLUSH64 command must complete before the next is written.
        asm volatile("fence iorw, iorw" ::: "memory");
    }
}

void vf2_cache_clean(hal::PhysAddr pa, size_t bytes) {
    // U74's L1 D-cache is write-back and the ccache FLUSH64 command only
    // writes back the shared L2. Sweep a scratch buffer larger than L1 so
    // dirty framebuffer lines are evicted into L2 first, then clean L2.
    static volatile uint8_t l1_evict[64u * 1024u];
    for (size_t i = 0; i < sizeof(l1_evict); i += 64) {
        l1_evict[i] = static_cast<uint8_t>(l1_evict[i] + 1u);
    }
    vf2_flush_l2(static_cast<uintptr_t>(pa), bytes);
}

void vf2_draw_boot_logo(hal::PhysAddr fb_phys, uint32_t width, uint32_t height, uint32_t pitch) {
    if (fb_phys == 0 || width < 2 || height < 2 || pitch < width * 4u) return;
    const uint8_t* p = g_boot_logo_start;
    const size_t len = static_cast<size_t>(g_boot_logo_end - g_boot_logo_start);
    if (len < 12) return;
    auto rd32 = [](const uint8_t* q) -> uint32_t {
        return uint32_t(q[0]) | (uint32_t(q[1]) << 8) | (uint32_t(q[2]) << 16) | (uint32_t(q[3]) << 24);
    };
    if (rd32(p) != 0x4F474F4Cu) return;
    const uint32_t lw = rd32(p + 4), lh = rd32(p + 8);
    if (lw == 0 || lh == 0 || lw > width || lh > height) return;

    uint32_t* fb = reinterpret_cast<uint32_t*>(riscv::phys_ptr(static_cast<uintptr_t>(fb_phys)));
    const uint32_t pitch_px = pitch / 4u;
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t* row = fb + static_cast<size_t>(y) * pitch_px;
        for (uint32_t x = 0; x < width; ++x) row[x] = 0x00FFFFFFu;
    }

    const uint32_t ox = (width - lw) / 2u, oy = (height - lh) / 2u;
    size_t off = 12;
    uint32_t cx = 0, cy = 0;
    uint64_t left = static_cast<uint64_t>(lw) * lh;
    while (left != 0 && off + 8 <= len) {
        const uint32_t px = rd32(p + off), runs = rd32(p + off + 4);
        off += 8;
        uint32_t rem = runs > left ? static_cast<uint32_t>(left) : runs;
        if (rem == 0) break;
        left -= rem;
        while (rem != 0) {
            uint32_t take = lw - cx;
            if (take > rem) take = rem;
            uint32_t* dst = fb + static_cast<size_t>(oy + cy) * pitch_px + ox + cx;
            for (uint32_t i = 0; i < take; ++i) dst[i] = px;
            cx += take;
            if (cx == lw) {
                cx = 0;
                ++cy;
            }
            rem -= take;
        }
    }
    vf2_cache_clean(fb_phys, static_cast<size_t>(pitch) * height);
}

void vf2_node(const hal::fdt::Node& n, riscv::Platform& hw) {
    if (!n.has_compatible("starfive,jh7110-pcie")) return;
    uint64_t addr = 0, size = 0;
    // pcie0 (VL805 USB 3.0 xHCI) has its ECAM at 0x9_40000000; pcie1 is not used.
    // U-Boot `pci enum` initializes the host, PHY, clocks and ATRs before `go`.
    // Only touch the ECAM when the data link is already up: a read through an
    // uninitialized PLDA ATR can stall the AXI bus forever.
    const uint32_t link = *reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(kSysconPcie0 + 0x1b8u));
    if (n.get_reg(0, addr, size) && addr == 0x940000000ULL && size >= (2ULL << 20) && (link & (1u << 5)) != 0) {
        hw.ecam_base = static_cast<uintptr_t>(addr);
        const uint64_t buses = size >> 20;
        hw.ecam_buses = buses < 256u ? static_cast<uint32_t>(buses) : 256u;
    }
}

bool vf2_gpu_probe() {
    constexpr uintptr_t kSyscrg = 0x13020000ULL;
    constexpr uintptr_t kPmu = 0x17030000ULL;
    volatile uint32_t* syscrg = reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(kSyscrg));
    volatile uint32_t* pmu = reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(kPmu));
    // Clock gates in enable order: NOC_BUS_GPU_AXI, GPU_APB, GPU_RTC_TOGGLE,
    // GPU_CORE_CLK, GPU_SYS_CLK. Only bit 31 is touched; muxes and dividers stay.
    constexpr uint32_t kClockOffsets[5] = {0xC8u, 0xC0u, 0xC4u, 0xB8u, 0xBCu};
    constexpr uint32_t kResetAssert = 0x2F8u;
    constexpr uint32_t kResetStatus = 0x308u;
    constexpr uint32_t kResetBits = (1u << 21) | (1u << 22);
    constexpr uint32_t kGpuAPower = 1u << 2;

    // Snapshot everything before any write so a failed probe can roll back.
    uint32_t clocks[5];
    for (uint32_t i = 0; i < 5; ++i) clocks[i] = syscrg[kClockOffsets[i] / 4u];
    const uint32_t reset_prior = syscrg[kResetAssert / 4u];
    const bool pmu_was_on = (pmu[0x80u / 4u] & kGpuAPower) != 0;

    bool ok = true;
    if (!pmu_was_on) {
        pmu[0x0Cu / 4u] = kGpuAPower;
        pmu[0x44u / 4u] = 0xFFu;
        pmu[0x44u / 4u] = 0x05u;
        pmu[0x44u / 4u] = 0x50u;
        asm volatile("fence iorw, iorw" ::: "memory");
        const uint64_t deadline = vf2_timer_now() + kJh7110TimerHz / 10u;
        while ((pmu[0x80u / 4u] & kGpuAPower) == 0 &&
               static_cast<int64_t>(deadline - vf2_timer_now()) > 0) {}
        if ((pmu[0x80u / 4u] & kGpuAPower) == 0) ok = false;
    }

    if (ok) {
        for (uint32_t i = 0; i < 5; ++i) {
            const uint32_t index = kClockOffsets[i] / 4u;
            syscrg[index] = syscrg[index] | 0x80000000u;
        }
        asm volatile("fence iorw, iorw" ::: "memory");

        // Deassert APB/DOMA together in one read-modify-write.  As in the
        // JH7110 reset driver, the status bits are set once the resets are
        // released (opposite polarity to the assert register).
        syscrg[kResetAssert / 4u] = syscrg[kResetAssert / 4u] & ~kResetBits;
        const uint64_t deadline = vf2_timer_now() + kJh7110TimerHz / 10u;
        while ((syscrg[kResetStatus / 4u] & kResetBits) != kResetBits &&
               static_cast<int64_t>(deadline - vf2_timer_now()) > 0) {}
        if ((syscrg[kResetStatus / 4u] & kResetBits) != kResetBits) ok = false;
    }

    if (!ok) {
        syscrg[kResetAssert / 4u] = reset_prior;
        for (uint32_t i = 0; i < 5; ++i) syscrg[kClockOffsets[i] / 4u] = clocks[i];
        if (!pmu_was_on) {
            pmu[0x10u / 4u] = kGpuAPower;
            pmu[0x44u / 4u] = 0xFFu;
            pmu[0x44u / 4u] = 0x0Au;
            pmu[0x44u / 4u] = 0xA0u;
            asm volatile("fence iorw, iorw" ::: "memory");
            const uint64_t deadline = vf2_timer_now() + kJh7110TimerHz / 10u;
            while ((pmu[0x80u / 4u] & kGpuAPower) != 0 &&
                   static_cast<int64_t>(deadline - vf2_timer_now()) > 0) {}
        }
    }
    asm volatile("fence iorw, iorw" ::: "memory");
    return ok;
}

// Shared VOUT power, clock gates and MIPI D-PHY reference for the DC8200/DSI/HDMI
// display complex. Idempotent, so it is safe when U-Boot already left HDMI running.
void vf2_display_clocks() {
    constexpr uintptr_t kSyscrg = 0x13020000ULL;
    constexpr uintptr_t kPmu = 0x17030000ULL;
    constexpr uintptr_t kAon = 0x17010000ULL;
    volatile uint32_t* const syscrg =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(kSyscrg));
    volatile uint32_t* const pmu =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(kPmu));
    volatile uint32_t* const aon =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(kAon));

    // VOUT power domain (PMU bit 4), same software-encourage sequence as the GPU domain.
    constexpr uint32_t kVoutPower = 1u << 4;
    if ((pmu[0x80u / 4u] & kVoutPower) == 0) {
        pmu[0x0Cu / 4u] = kVoutPower;
        pmu[0x44u / 4u] = 0xFFu;
        pmu[0x44u / 4u] = 0x05u;
        pmu[0x44u / 4u] = 0x50u;
        asm volatile("fence iorw, iorw" ::: "memory");
        const uint64_t deadline = vf2_timer_now() + kJh7110TimerHz / 10u;
        while ((pmu[0x80u / 4u] & kVoutPower) == 0 &&
               static_cast<int64_t>(deadline - vf2_timer_now()) > 0) {}
    }

    // SYSCRG VOUT aliases: VOUT_SRC, NOC_BUS_DISP_AXI, VOUT_TOP_AHB/AXI, HDMITX0_MCLK.
    constexpr uint32_t kGateOffsets[] = {0xE8u, 0xF0u, 0xF4u, 0xF8u, 0xFCu};
    for (uint32_t off : kGateOffsets) syscrg[off / 4u] |= 0x80000000u;
    // MIPIPHY_REF divider from OSC: 24 MHz / 2 = 12 MHz, matching the D-PHY table.
    syscrg[0x100u / 4u] = (syscrg[0x100u / 4u] & ~0xFFFFFFu) | 2u;

    // NOC_BUS_DISP_AXI reset (group 0 bit 26) and VOUT_TOP_SRC reset (group 1 bit 11).
    constexpr uint32_t kNocDispBit = 1u << 26;
    constexpr uint32_t kVoutTopBit = 1u << 11;
    if ((syscrg[0x308u / 4u] & kNocDispBit) == 0) {
        syscrg[0x2F8u / 4u] &= ~kNocDispBit;
        const uint64_t deadline = vf2_timer_now() + kJh7110TimerHz / 10u;
        while ((syscrg[0x308u / 4u] & kNocDispBit) == 0 &&
               static_cast<int64_t>(deadline - vf2_timer_now()) > 0) {}
    }
    if ((syscrg[0x30Cu / 4u] & kVoutTopBit) == 0) {
        syscrg[0x2FCu / 4u] &= ~kVoutTopBit;
        const uint64_t deadline = vf2_timer_now() + kJh7110TimerHz / 10u;
        while ((syscrg[0x30Cu / 4u] & kVoutTopBit) == 0 &&
               static_cast<int64_t>(deadline - vf2_timer_now()) > 0) {}
    }

    // MIPI TX D-PHY power switch (ECO bit 30 of AON GP register 0).
    aon[0] |= 1u << 30;

    // HDMI DDC (GPIO0/1) and HPD (GPIO15) pinmux. Enable the APB0/IOMUX_APB
    // bus clocks first so the SYSCRG IOMUX writes are not dropped.
    syscrg[12u] |= 1u << 31;
    syscrg[112u] |= 1u << 31;
    constexpr uintptr_t kSysIomux = 0x13040000ULL;
    volatile uint32_t* const iomux =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(kSysIomux));
    auto rmw_iomux = [&](uintptr_t off, uint32_t mask, uint32_t val) {
        iomux[off / 4u] = (iomux[off / 4u] & ~mask) | (val & mask);
    };
    auto set_pinmux = [&](uint32_t pin, uint32_t dout, uint32_t doen, uint32_t din) {
        const uintptr_t off = 4u * (pin / 4u);
        const uint32_t shift = 8u * (pin % 4u);
        rmw_iomux(0x040u + off, 0x7Fu << shift, dout << shift);
        rmw_iomux(0x000u + off, 0x3Fu << shift, doen << shift);
        if (din != 0xFFu) {
            const uintptr_t ioff = 4u * (din / 4u);
            const uint32_t ishift = 8u * (din % 4u);
            rmw_iomux(0x080u + ioff, 0x7Fu << ishift, ((pin + 2u) & 0x7Fu) << ishift);
        }
    };
    // GPIO0 = HDMI DDC SCL (dout 11, doen 3, din 6), GPIO1 = HDMI DDC SDA
    // (dout 12, doen 4, din 7). DTS: bias-pull-up + input-enable (IE|PU).
    set_pinmux(0u, 11u, 3u, 6u);
    set_pinmux(1u, 12u, 4u, 7u);
    rmw_iomux(0x120u + 0u * 4u, 0xFFu, 0x09u);
    rmw_iomux(0x120u + 1u * 4u, 0xFFu, 0x09u);
    // GPIO15 = HDMI HPD input (gpi 8, function 0), input-enable only.
    set_pinmux(15u, 0u, 1u, 8u);
    rmw_iomux(0x29Cu, 0x3u << 17u, 0u);
    rmw_iomux(0x120u + 15u * 4u, 0xFFu, 0x01u);

    asm volatile("fence iorw, iorw" ::: "memory");
}

// U-Boot leaves the DC8200/HDMI scanout at 1920x1080. Reconfigure the DC
// pixel clock divider (PLL2 1188 MHz / 11 = 108 MHz), the Inno HDMI TX PLL and
// the timing registers for 1280x1024@60 (VESA DMT), matching the userspace
// display driver so boot-fb and direct framebuffer clients see 1280x1024.
bool vf2_set_display_1280x1024(uint32_t base) {
    constexpr uint32_t kWidth = 1280u, kHeight = 1024u;
    constexpr uint32_t kClockHz = 108000000u;
    constexpr uint32_t kPixDiv = 1188000000u / kClockHz; // PLL2 / 11
    constexpr uint32_t kHtotal = 1688u, kHsyncStart = 1328u, kHsyncEnd = 1440u;
    constexpr uint32_t kVtotal = 1066u, kVsyncStart = 1025u, kVsyncEnd = 1028u;
    if (base < 0x40000000u || (base & 0xFFFu) != 0) return false;
    volatile uint32_t* const dc =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(0x29400000ULL));
    volatile uint32_t* const hdmi =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(0x29590000ULL));
    volatile uint32_t* const vout =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(0x295c0000ULL));
    if ((dc[0x1430 / 4] & 0xFFFFu) == kWidth &&
        (dc[0x1440 / 4] & 0xFFFFu) == kHeight &&
        dc[0x1408 / 4] == kWidth * 4u) {
        return false;
    }

    dc[0x1ccc / 4] = 0; // stop scanout while reclocking

    // DC8200 pixel clock divider from PLL2 1188 MHz and clock gates/mux.
    vout[0x04 / 4] = (vout[0x04 / 4] & ~0x3Fu) | kPixDiv;
    static constexpr uint32_t kHdmiGates[] = {0x10u, 0x14u, 0x18u, 0x1cu, 0x3cu, 0x40u, 0x44u};
    for (uint32_t off : kHdmiGates) vout[off / 4] |= 0x80000000u;
    vout[0x1c / 4] &= ~0x0F000000u;

    // Inno HDMI TX PLL entry for 108000000 Hz (StarFive pre/post table).
    hdmi[0x1b0] = hdmi[0x1b0] | 0x04u; // bandgap enable
    hdmi[0x1cc] = 0x0fu;
    hdmi[0x1a0] = 0x01u;
    hdmi[0x1aa] = 0x0fu;
    hdmi[0x1a1] = 0x01u;
    hdmi[0x1a2] = 0xf0u;
    hdmi[0x1a3] = 0x5au;
    hdmi[0x1a4] = 0x30u;
    hdmi[0x1a5] = 0x05u;
    hdmi[0x1a6] = 0x42u;
    hdmi[0x1ab] = 0x01u;
    hdmi[0x1ac] = 0x14u;
    hdmi[0x1ad] = 0x01u;
    hdmi[0x1aa] = 0x0eu;
    hdmi[0x1a0] = 0x00u;

    const uint64_t lock_deadline = vf2_timer_now() + kJh7110TimerHz / 5u;
    while (!(hdmi[0x1a9] & 1u) && static_cast<int64_t>(lock_deadline - vf2_timer_now()) > 0) {}
    while (!(hdmi[0x1af] & 1u) && static_cast<int64_t>(lock_deadline - vf2_timer_now()) > 0) {}

    hdmi[0x1b4] = 0x07u; // LDO on
    hdmi[0x1be] = 0x71u; // serializer on
    hdmi[0x00] = 0x63u;  // PHY power down

    // External DE, RGB888 input.
    hdmi[0x01] = 0x01u;
    hdmi[0x02] = 0x30u;
    hdmi[0x03] = 0x01u;
    hdmi[0x04] = 0x18u;

    // HDMI external timing: 1280x1024@60, +H/+V sync.
    hdmi[0x08] = 0x0du; // external video, positive H/V sync
    hdmi[0x09] = 0x98u; hdmi[0x0a] = 0x06u; // htotal 1688
    hdmi[0x0b] = 0x98u; hdmi[0x0c] = 0x01u; // hblank 408
    hdmi[0x0d] = 0x68u; hdmi[0x0e] = 0x01u; // hdelay 360
    hdmi[0x0f] = 0x70u; hdmi[0x10] = 0x00u; // hduration 112
    hdmi[0x11] = 0x2au; hdmi[0x12] = 0x04u; // vtotal 1066
    hdmi[0x13] = 0x2au; // vblank 42
    hdmi[0x14] = 0x29u; // vdelay 41
    hdmi[0x15] = 0x03u; // vduration 3

    // AVI InfoFrame: RGB, underscan, 4:3 picture, no CEA VIC.
    static constexpr uint8_t kAvi[17] = {
        0x82, 0x02, 0x0d, 0x55, 0x12, 0x08, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    hdmi[0x9f] = 0x06u;
    for (uint32_t i = 0; i < sizeof(kAvi); ++i) hdmi[0xa0u + i] = kAvi[i];
    hdmi[0xc9] = 0x10u;

    hdmi[0x00] = 0x61u;  // PHY power on
    hdmi[0x1b2] = 0x8fu; // TMDS driver on
    vf2_delay_ms(50u);
    hdmi[0xce] = 0x00u;
    hdmi[0xce] = 0x01u;

    // DC8200 timing: 1280x1024@60, +H/+V sync, 32 bpp stride 5120.
    dc[0x1430 / 4] = kWidth | (kHtotal << 16);
    dc[0x1438 / 4] = kHsyncStart | (kHsyncEnd << 15) | 0x40000000u;
    dc[0x1440 / 4] = kHeight | (kVtotal << 16);
    dc[0x1448 / 4] = kVsyncStart | (kVsyncEnd << 15) | 0x40000000u;
    dc[0x1400 / 4] = base;
    dc[0x1408 / 4] = kWidth * 4u;
    dc[0x1810 / 4] = kWidth | (kHeight << 15);
    dc[0x24d8 / 4] = 0u;
    dc[0x24e0 / 4] = kWidth | (kHeight << 15);

    // Clear the resized framebuffer so stale pixels from the old 1920x1080
    // layout do not appear until a client paints it.
    volatile uint32_t* const pixels =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(static_cast<uintptr_t>(base)));
    const uint32_t pitch_px = kWidth;
    for (uint32_t y = 0; y < kHeight; ++y) {
        volatile uint32_t* row = pixels + static_cast<size_t>(y) * pitch_px;
        for (uint32_t x = 0; x < kWidth; ++x) row[x] = 0u;
    }
    vf2_cache_clean(base, static_cast<size_t>(pitch_px) * kHeight * 4u);

    dc[0x1ccc / 4] = 1; // start scanout
    vf2_delay_ms(100u);
    return true;
}

#if KRNL_VF2_I2C
uint32_t vf2_i2c_apb_hz() {
    // PLL2 is configured to 1188 MHz by the SPL; bus_root mux bit 24 selects
    // PLL2 over OSC (24 MHz), followed by the AXI, AHB and APB dividers.
    volatile uint32_t* const crg =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(kVf2SysCrg));
    const uint64_t root = (crg[5] & (1u << 24)) ? 1'188'000'000ULL : 24'000'000ULL;
    auto div = [&](uint32_t id) {
        const uint32_t d = crg[id] & 0xFFFFFFu;
        return d ? d : 1u;
    };
    const uint64_t total = static_cast<uint64_t>(div(7)) * div(8) * div(11);
    const uint64_t apb = total ? root / total : 0;
    if (apb < 1'000'000ULL || apb > 200'000'000ULL) return 49'500'000u;
    return static_cast<uint32_t>(apb);
}

void vf2_i2c_rmw32(uintptr_t pa, uint32_t mask, uint32_t value) {
    auto* const p = reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(pa));
    *p = (*p & ~mask) | (value & mask);
}

void vf2_i2c_pin_function0(uint32_t pin) {
    uint32_t offset = 0;
    uint32_t shift = 0;
    switch (pin) {
    case 16: offset = 0x29Cu; shift = 20u; break;
    case 17: offset = 0x29Cu; shift = 23u; break;
    case 19: offset = 0x29Cu; shift = 29u; break;
    case 20: offset = 0x2A0u; shift = 0u; break;
    case 57: offset = 0x2ACu; shift = 12u; break;
    case 58: offset = 0x2ACu; shift = 15u; break;
    default: return; // GPIO2/3 have no function select register
    }
    vf2_i2c_rmw32(kVf2SysIomux + offset, 0x3u << shift, 0u);
}

void vf2_i2c_pin(uint32_t pin, uint32_t din, uint32_t doen) {
    const uintptr_t off = 4u * (pin / 4u);
    const uint32_t shift = 8u * (pin % 4u);
    // DTS: GPOUT_LOW, GPOEN_SYS_I2Cx_{CLK,DATA}, GPI_SYS_I2Cx_{CLK,DATA}.
    vf2_i2c_rmw32(kVf2SysIomux + 0x040u + off, 0x7Fu << shift, 0u);
    vf2_i2c_rmw32(kVf2SysIomux + 0x000u + off, 0x3Fu << shift, (doen & 0x3Fu) << shift);
    const uintptr_t ioff = 4u * (din / 4u);
    const uint32_t ishift = 8u * (din % 4u);
    vf2_i2c_rmw32(kVf2SysIomux + 0x080u + ioff, 0x7Fu << ishift,
                  ((pin + 2u) & 0x7Fu) << ishift);
    // bias-disable, input-enable, input-schmitt-enable (external pull-ups).
    vf2_i2c_rmw32(kVf2SysIomux + 0x120u + 4u * pin,
                  (1u << 0) | (1u << 3) | (1u << 4) | (1u << 6),
                  (1u << 0) | (1u << 6));
    vf2_i2c_pin_function0(pin);
}

void vf2_i2c_init_bus(uint32_t bus) {
    volatile uint32_t* const crg =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(kVf2SysCrg));
    // APB0, sys_iomux and the bus APB clock gate (I2C0..6 are ids 138..144).
    crg[12] |= 1u << 31; // APB0
    crg[112] |= 1u << 31; // IOMUX_APB
    crg[138u + bus] |= 1u << 31;
    asm volatile("fence iorw, iorw" ::: "memory");

    switch (bus) {
    case 0:
        vf2_i2c_pin(57u, 9u, 5u);   // SCL
        vf2_i2c_pin(58u, 10u, 6u);  // SDA
        break;
    case 2:
        vf2_i2c_pin(3u, 59u, 30u);  // SCL
        vf2_i2c_pin(2u, 60u, 31u);  // SDA
        break;
    case 5:
        vf2_i2c_pin(19u, 79u, 42u); // SCL
        vf2_i2c_pin(20u, 80u, 43u); // SDA
        break;
    case 6:
        vf2_i2c_pin(16u, 86u, 46u); // SCL
        vf2_i2c_pin(17u, 87u, 47u); // SDA
        break;
    default:
        break;
    }

    // Reset group 2: I2C0..6 are ids 76..82, i.e. bits 12..18.
    // Only release the reset; the GMAC driver reads the board EEPROM through
    // i2c5 before i2c-srv runs and relies on the controller configuration left
    // by the firmware.
    const uint32_t bit = 1u << (12u + bus);
    crg[0x300u / 4u] &= ~bit;
    for (uint32_t i = 0; i < 100000u && (crg[0x310u / 4u] & bit) == 0; ++i) {}
    asm volatile("fence iorw, iorw" ::: "memory");
}
#endif

void vf2_devices(hal::BootInfo& boot) {
    g_vf2_platform_device_count = 0;
    const uint32_t existing = boot.platform_device_count < 16u ? boot.platform_device_count : 16u;
    for (uint32_t i = 0; i < existing; ++i) {
        g_vf2_platform_devices[g_vf2_platform_device_count++] = boot.platform_devices[i];
    }
    auto add_dev = [&](uint64_t phys, uint32_t size, uint32_t irq, uint32_t kind, uint32_t clock_khz, const char* compat) {
        if (g_vf2_platform_device_count >= kVf2MaxPlatformDevices) return;
        hal::PlatformDevice& d = g_vf2_platform_devices[g_vf2_platform_device_count++];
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
    // SDIO1 (microSD) via generic DW-MMC in PIO-only mode (non-coherent JH7110)
    add_dev(0x16020000ULL, 0x10000u, 75u, abi::kPlatformDwMmc, 50000u, "starfive,jh7110-mmc");
    // GMAC0 / GMAC1 via StarFive DWMAC
    add_dev(0x16030000ULL, 0x10000u, 7u, abi::kPlatformStarFiveGmac, 0u, "starfive,jh7110-dwmac");
    add_dev(0x16040000ULL, 0x10000u, 78u, abi::kPlatformStarFiveGmac, 0u, "starfive,jh7110-dwmac");

#if KRNL_VF2_I2C
    // DesignWare I2C buses enabled on the VisionFive 2 (i2c0, i2c2, i2c5, i2c6).
    const uint32_t i2c_clk_khz = (vf2_i2c_apb_hz() + 500u) / 1000u;
    auto add_i2c = [&](uint64_t phys, uint32_t irq, uint32_t bus) {
        vf2_i2c_init_bus(bus);
        add_dev(phys, 0x10000u, irq, abi::kPlatformJh7110I2c, i2c_clk_khz, "snps,designware-i2c");
    };
    add_i2c(0x10030000ULL, 35u, 0u); // i2c0 (GPIO57/58)
    add_i2c(0x10050000ULL, 37u, 2u); // i2c2 (GPIO3/2)
    add_i2c(0x12050000ULL, 50u, 5u); // i2c5 (GPIO19/20, AXP15060/EEPROM)
    add_i2c(0x12060000ULL, 51u, 6u); // i2c6 (GPIO16/17)
#endif

    const char* const cmdline = boot.cmdline;
    if (cmdline && (hal::cmdline_has(cmdline, "vf2.gpu=1") || hal::cmdline_has(cmdline, "vf2.gpu"))) {
        if (vf2_gpu_probe()) {
            add_dev(0x18000000ULL, 0x100000u, 82u, abi::kPlatformPvrRogue, 0u, "img,img-axe");
        }
    }
    boot.platform_devices = g_vf2_platform_devices;
    boot.platform_device_count = g_vf2_platform_device_count;
}

// The JH7110 BootROM does not power-cycle the microSD card on a warm reset and
// fails to re-read the SPL (dwmci_s: Response Timeout) if the kernel leaves the
// card in 4-bit transfer mode.  Put the card back into its idle 1-bit state at
// the 400 kHz identification clock and reset the SDIO1 controller before
// triggering the watchdog.
void vf2_sdio_idle() {
    volatile uint32_t* const sdio =
        reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(0x16020000ULL));
    constexpr uint32_t kCtrl = 0x000u, kPwren = 0x004u, kClkdiv = 0x008u,
                       kClksrc = 0x00cu, kClkena = 0x010u, kCtype = 0x018u,
                       kCmdarg = 0x028u, kCmd = 0x02cu, kRintsts = 0x044u,
                       kStatus = 0x048u, kUhsReg = 0x074u;
    constexpr uint32_t kCtrlResetAll = 1u | 2u | 4u; // controller, FIFO, DMA
    constexpr uint32_t kCmdStart = 1u << 31u, kCmdUseHold = 1u << 29u,
                       kCmdUpdClk = 1u << 21u, kCmdSendInit = 1u << 15u,
                       kCmdPrvDatWait = 1u << 13u;
    constexpr uint32_t kRintCdone = 1u << 2u;
    constexpr uint32_t kCmdErr = (1u << 8u) | (1u << 6u) | (1u << 1u); // RTO, RCRC, RE
    constexpr uint32_t kStatusBusy = 1u << 9u;
    constexpr uint32_t kClkenEnable = 1u, kClkenLowPwr = 1u << 16u;

    auto wait_clear = [&](uint32_t off, uint32_t mask, uint32_t ms) {
        const uint64_t end = vf2_timer_now() + kJh7110TimerHz * ms / 1000u;
        while ((sdio[off / 4u] & mask) != 0u &&
               static_cast<int64_t>(end - vf2_timer_now()) > 0) {}
    };
    auto update_clock = [&] {
        sdio[kCmd / 4u] = kCmdPrvDatWait | kCmdUpdClk | kCmdStart;
        wait_clear(kCmd, kCmdStart, 5u);
    };

    wait_clear(kStatus, kStatusBusy, 5u); // let a previous transfer finish
    sdio[kClkena / 4u] = 0u;
    sdio[kCtrl / 4u] = kCtrlResetAll;
    wait_clear(kCtrl, kCtrlResetAll, 10u);

    sdio[kPwren / 4u] = 1u;
    sdio[kClksrc / 4u] = 0u;
    sdio[kClkdiv / 4u] = 63u; // 50 MHz / (2 * 64) = 390 kHz identification clock
    update_clock();
    sdio[kClkena / 4u] = kClkenEnable | kClkenLowPwr;
    update_clock();

    sdio[kCtype / 4u] = 0u; // 1-bit bus
    sdio[kUhsReg / 4u] = 0u;
    vf2_delay_ms(2u); // like the block driver, let the card see a stable clock
    sdio[kCmdarg / 4u] = 0u;
    sdio[kRintsts / 4u] = 0xffffffffu;
    // CMD0 (GO_IDLE_STATE) with SEND_INIT supplies the 80 initialization clocks
    // and resets the card from 4-bit transfer to its idle 1-bit state.
    sdio[kCmd / 4u] = kCmdStart | kCmdUseHold | kCmdPrvDatWait | kCmdSendInit;
    const uint64_t end = vf2_timer_now() + kJh7110TimerHz / 20u; // 50 ms
    while ((sdio[kRintsts / 4u] & (kRintCdone | kCmdErr)) == 0u &&
           static_cast<int64_t>(end - vf2_timer_now()) > 0) {}
    sdio[kRintsts / 4u] = 0xffffffffu;

    sdio[kClkena / 4u] = 0u;
    sdio[kCtrl / 4u] = kCtrlResetAll;
    wait_clear(kCtrl, kCtrlResetAll, 10u);
    asm volatile("fence iorw, iorw" ::: "memory");
}

void vf2_reboot() {
    // OpenSBI's JH7110 cold reboot writes both the AXP15060 power-off and reset
    // bits, which powers the board off instead. Use the JH7110 watchdog reset.
    vf2_sdio_idle();
    volatile uint32_t* syscrg = reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(0x13020000ULL));
    volatile uint32_t* wdt = reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(0x13070000ULL));
    syscrg[122] = syscrg[122] | 0x80000000u; // WDT APB clock gate
    syscrg[123] = syscrg[123] | 0x80000000u; // WDT core clock gate
    constexpr uint32_t kRstMask = (1u << 13) | (1u << 14); // WDT APB/CORE resets (group 3)
    syscrg[0x304 / 4] &= ~kRstMask;
    for (uint32_t i = 0; i < 100000u && (syscrg[0x314 / 4] & kRstMask) != kRstMask; ++i) {}
    wdt[0xc00 / 4] = 0x1acce551u; // unlock
    wdt[0x008 / 4] = 0x2u;        // reset enable
    wdt[0x000 / 4] = 0x10000u;    // load count
    wdt[0x00c / 4] = 1u;          // clear interrupt / reload
    wdt[0x008 / 4] = 0x3u;        // enable counter + reset
    for (;;) asm volatile("" ::: "memory");
}

bool vf2_pci_addr_valid(uint8_t bus, uint8_t slot) {
    // pcie0's ECAM maps the root complex bus (0, root port at dev 0) and the link
    // partner's bus (1, dev 0 only). PLDA config reads to absent slots never complete.
    return (bus == 0 || bus == 1) ? slot == 0 : true;
}

bool vf2_framebuffer(hal::MemMap& mem, riscv::BootFb& fb) {
    vf2_display_clocks();
    volatile uint32_t* dc = reinterpret_cast<volatile uint32_t*>(riscv::phys_ptr(0x29400000ULL));
    const uint32_t base = dc[0x1400 / 4];
    const bool reconfigured = vf2_set_display_1280x1024(base);
    const uint32_t stride = dc[0x1408 / 4];
    const uint32_t hactive = dc[0x1430 / 4] & 0xFFFFu;
    const uint32_t vactive = dc[0x1440 / 4] & 0xFFFFu;
    if (base >= 0x40000000u && (base & 0xFFFu) == 0 && stride >= 640u * 4u &&
        hactive >= 640u && hactive <= 3840u && vactive >= 480u && vactive <= 2160u &&
        stride >= hactive * 4u) {
        fb.phys = base;
        // JH7110 maps RAM uncached at physical + 0x4_00000000; use it for
        // CPU framebuffer mappings so scanout sees writes without flush races.
        fb.uncached_phys = fb.phys + 0x400000000ULL;
        fb.width = hactive;
        fb.height = vactive;
        fb.pitch = stride;
        fb.bpp = 32;
        fb.reconfigured = reconfigured;
        uint64_t reserve_bytes = static_cast<uint64_t>(stride) * vactive;
        if (reserve_bytes < 1920ULL * 1080u * 4u) reserve_bytes = 1920ULL * 1080u * 4u;
        mem.reserve(fb.phys, reserve_bytes);
        vf2_draw_boot_logo(fb.phys, fb.width, fb.height, fb.pitch);
    }
    if (reconfigured) fb.note = "[kern] vf2: HDMI 1280x1024@60 (108 MHz)\n";
    return fb.phys != 0;
}
} // namespace

// U-Boot may leave the device tree anywhere in RAM, so all of it is mapped.
constinit const riscv::Board riscv::kBoard{
    .name = "visionfive2",
    .firmware_size = 0,
    .defaults = {.ram_base = 0x40000000, .ram_end = 0, .timer_hz = 4'000'000,
                 .uart = {.base = 0x10000000, .irq = 32, .shift = 2, .width = 4},
                 .plic_base = 0x0c000000, .plic_irqs = 136, .plic_context = 2, .ecam_base = 0, .ecam_buses = 0},
    .node = vf2_node,
    .devices = vf2_devices,
    .rtc_secs = nullptr,
    .framebuffer = vf2_framebuffer,
    .cache_clean = vf2_cache_clean,
    .pci_addr_valid = vf2_pci_addr_valid,
    .reboot = vf2_reboot,
    .hide_pci_rc_bars = true,
    .uncached_dram_offset = 0x400000000ULL,
};
