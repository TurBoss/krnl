// Apple Silicon (M1/M2 family) PMGR, Watchdog Timer, and FDT platform discovery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "abi/platform.h"
#include "hal/fdt.h"
#include "hal/hal.h"
#include "../../common/apple_dart.h"
#include "../../common/fdt_platform.h"

namespace apple_silicon {

// Apple PMGR Power State (PS) register bit fields
inline constexpr uint32_t kPmgrPsTargetMask = 0x0Fu;    // Bits [3:0] target power state
inline constexpr uint32_t kPmgrPsActualMask = 0xF0u;    // Bits [7:4] actual power state
inline constexpr uint32_t kPmgrPsActualShf  = 4u;
inline constexpr uint32_t kPmgrPsAutoPm     = 1u << 28; // Hardware auto power management
inline constexpr uint32_t kPmgrPsReset      = 1u << 31; // Domain reset assertion
inline constexpr uint8_t  kPmgrStateOff     = 0x0u;
inline constexpr uint8_t  kPmgrStateActive  = 0xFu;

// Apple Watchdog Timer (apple,wdt) register offsets
inline constexpr uint32_t kWdtSysTmr        = 0x10u; // System timer counter
inline constexpr uint32_t kWdtSysRst        = 0x14u; // System reset threshold
inline constexpr uint32_t kWdtSysCtl        = 0x1Cu; // System control register
inline constexpr uint32_t kWdtSysCtlResetEn = 1u << 2;

inline uint32_t rd32(uintptr_t addr) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(addr));
}

inline void wr32(uintptr_t addr, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(val);
}

// PMGR power-domain control helpers
inline bool pmgr_set_state(uintptr_t ps_reg, uint8_t target_state, uint32_t max_polls = 100000u) {
    if (!ps_reg) return false;
    const uint32_t target = static_cast<uint32_t>(target_state) & kPmgrPsTargetMask;
    uint32_t val = rd32(ps_reg);
    val = (val & ~kPmgrPsTargetMask) | target;
    wr32(ps_reg, val);
    for (uint32_t i = 0; i < max_polls; ++i) {
        const uint32_t actual = (rd32(ps_reg) & kPmgrPsActualMask) >> kPmgrPsActualShf;
        if (actual == target) return true;
    }
    return false;
}

inline bool pmgr_power_on(uintptr_t ps_reg, uint32_t max_polls = 100000u) {
    if (!ps_reg) return false;
    // De-assert domain reset and disable auto-PM while bringing up the domain.
    const uint32_t cur = rd32(ps_reg) & ~(kPmgrPsReset | kPmgrPsAutoPm);
    wr32(ps_reg, cur);
    return pmgr_set_state(ps_reg, kPmgrStateActive, max_polls);
}

inline bool pmgr_power_off(uintptr_t ps_reg, uint32_t max_polls = 100000u) {
    return pmgr_set_state(ps_reg, kPmgrStateOff, max_polls);
}

inline void pmgr_reset_domain(uintptr_t ps_reg, uint32_t delay_loops = 1000u) {
    if (!ps_reg) return;
    const uint32_t cur = rd32(ps_reg);
    wr32(ps_reg, cur | kPmgrPsReset);
    for (uint32_t i = 0; i < delay_loops; ++i) (void)rd32(ps_reg);
    wr32(ps_reg, cur & ~kPmgrPsReset);
}

// Trigger an immediate hardware reset via Apple WDT (separated from spin loop for host testing).
inline void wdt_trigger_reset(uintptr_t wdt_base) {
    if (!wdt_base) return;
    wr32(wdt_base + kWdtSysCtl, 0u);
    wr32(wdt_base + kWdtSysTmr, 0u);
    wr32(wdt_base + kWdtSysRst, 1u);
    wr32(wdt_base + kWdtSysCtl, kWdtSysCtlResetEn);
}

[[noreturn]] inline void reboot(uintptr_t wdt_base) {
    wdt_trigger_reset(wdt_base);
    for (;;) {
#ifdef __aarch64__
        asm volatile("wfe");
#endif
    }
}

inline constexpr size_t kMaxDevices   = 64;
inline constexpr size_t kMaxDarts     = 16;
inline constexpr size_t kMaxPmgrs     = 8;
inline constexpr size_t kMaxPciePorts = 8;

struct MmioRange {
    uint64_t phys = 0;
    uint64_t size = 0;
};

struct DiscoveredDart {
    uint64_t            phys = 0;
    uint64_t            size = 0;
    hal::apple::DartType type = hal::apple::DartType::kT8020;
};

struct PlatformInfo {
    char                        soc_name[32]{};
    hal::fdt::DiscoveredIntc    intc{};
    hal::fdt::DiscoveredUart    uart{};
    hal::fdt::DiscoveredEcam    pcie{};
    MmioRange                   pcie_rc{};
    MmioRange                   pcie_ports[kMaxPciePorts]{};
    size_t                      pcie_port_count = 0;
    uint64_t                    wdt_phys = 0;
    uint64_t                    wdt_size = 0;
    MmioRange                   pmgrs[kMaxPmgrs]{};
    size_t                      pmgr_count = 0;
    DiscoveredDart              darts[kMaxDarts]{};
    size_t                      dart_count = 0;
    hal::PlatformDevice         devices[kMaxDevices]{};
    size_t                      device_count = 0;
};

inline void copy_soc_name(char dst[32], const char* src) {
    size_t i = 0;
    if (src) {
        while (i + 1u < 32u && src[i] != '\0') {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

inline bool is_apple_wdt(const hal::fdt::Node& n) {
    return n.has_compatible("apple,wdt") || n.has_compatible("apple,t8103-wdt") ||
           n.has_compatible("apple,t6000-wdt") || n.has_compatible("apple,t8112-wdt") ||
           n.has_compatible("apple,t6020-wdt");
}

inline bool classify_dart(const hal::fdt::Node& n, hal::apple::DartType& out_type) {
    if (n.has_compatible("apple,t8110-dart")) {
        out_type = hal::apple::DartType::kT8110;
        return true;
    }
    if (n.has_compatible("apple,t6000-dart")) {
        out_type = hal::apple::DartType::kT6000;
        return true;
    }
    if (n.has_compatible("apple,t8103-dart") || n.has_compatible("apple,t8020-dart")) {
        out_type = hal::apple::DartType::kT8020;
        return true;
    }
    return false;
}

inline void discover_platform(const hal::fdt::FdtView& fdt, PlatformInfo& out) {
    out = PlatformInfo{};

    (void)hal::fdt::discover_intc(fdt, out.intc);
    (void)hal::fdt::discover_stdout_uart(fdt, out.uart);
    (void)hal::fdt::discover_ecam(fdt, out.pcie);
    (void)hal::fdt::discover_platform_devices(fdt, out.devices, kMaxDevices, out.device_count);

    fdt.walk([&](const hal::fdt::Node& n) {
        if (!n.is_okay()) return;

        // Identify SoC from root node compatible list (e.g., "apple,t8103", "apple,t6000", "apple,t8112").
        if (n.depth == 0u && out.soc_name[0] == '\0') {
            n.for_each_compatible([&](const char* c) {
                if (out.soc_name[0] != '\0') return;
                if (hal::fdt::detail::str_starts_with(c, "apple,t")) {
                    copy_soc_name(out.soc_name, c);
                }
            });
            if (out.soc_name[0] == '\0') {
                const char* first = n.first_compatible();
                copy_soc_name(out.soc_name, first ? first : "apple-silicon");
            }
        }

        // Apple Watchdog Timer
        if (out.wdt_phys == 0u && is_apple_wdt(n)) {
            uint64_t addr = 0, size = 0;
            if (n.get_reg_phys(0, addr, size) && addr != 0u) {
                out.wdt_phys = addr;
                out.wdt_size = size ? size : 0x1000u;
            }
        }

        // Apple PMGR controllers
        if (n.has_compatible("apple,pmgr") && out.pmgr_count < kMaxPmgrs) {
            uint64_t addr = 0, size = 0;
            if (n.get_reg_phys(0, addr, size) && addr != 0u) {
                out.pmgrs[out.pmgr_count++] = {addr, size ? size : 0x4000u};
            }
        }

        // Apple DART IOMMUs
        hal::apple::DartType dtype = hal::apple::DartType::kT8020;
        if (classify_dart(n, dtype) && out.dart_count < kMaxDarts) {
            uint64_t addr = 0, size = 0;
            if (n.get_reg_phys(0, addr, size) && addr != 0u) {
                out.darts[out.dart_count++] = {addr, size ? size : 0x4000u, dtype};
            }
        }

        // Apple PCIe RC global & per-port register windows (reg[0]=ECAM, reg[1]=RC, reg[2..]=ports).
        if (n.has_compatible("apple,pcie") && out.pcie_rc.phys == 0u) {
            uint64_t addr = 0, size = 0;
            if (n.get_reg_phys(1, addr, size) && addr != 0u) {
                out.pcie_rc = {addr, size ? size : 0x4000u};
            }
            const size_t nregs = n.reg_count();
            for (size_t i = 2; i < nregs && out.pcie_port_count < kMaxPciePorts; ++i) {
                if (n.get_reg_phys(i, addr, size) && addr != 0u) {
                    out.pcie_ports[out.pcie_port_count++] = {addr, size ? size : 0x4000u};
                }
            }
        }
    });
}

} // namespace apple_silicon
