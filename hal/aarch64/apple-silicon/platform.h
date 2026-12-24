// Apple Silicon (M1-M5 family) PMGR, Watchdog Timer, and FDT platform discovery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "abi/platform.h"
#include "hal/fdt.h"
#include "hal/hal.h"
#include "../../common/apple_aic.h"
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

enum class SocGen : uint8_t {
    kUnknown = 0,
    kM1      = 1, // t8103, t6000, t6001, t6002
    kM2      = 2, // t8112, t6020, t6021, t6022
    kM3      = 3, // t8122, t6030, t6031, t6034
    kM4      = 4, // t8132, t6040, t6041
    kM5      = 5, // t8142, t6050, t6051
};

inline bool str_contains(const char* haystack, const char* needle) {
    if (!haystack || !needle || !*needle) return false;
    for (const char* p = haystack; *p != '\0'; ++p) {
        const char* h = p;
        const char* n = needle;
        while (*h && *n && *h == *n) {
            ++h;
            ++n;
        }
        if (*n == '\0') return true;
    }
    return false;
}

inline bool str_ends_with(const char* s, const char* suffix) {
    if (!s || !suffix) return false;
    size_t slen = 0, suflen = 0;
    while (s[slen] != '\0') ++slen;
    while (suffix[suflen] != '\0') ++suflen;
    if (suflen > slen) return false;
    for (size_t i = 0; i < suflen; ++i) {
        if (s[slen - suflen + i] != suffix[i]) return false;
    }
    return true;
}

inline SocGen classify_soc_gen(const char* compat) {
    if (!compat || !*compat) return SocGen::kUnknown;
    if (str_contains(compat, "t8103") || str_contains(compat, "t6000") ||
        str_contains(compat, "t6001") || str_contains(compat, "t6002")) {
        return SocGen::kM1;
    }
    if (str_contains(compat, "t8112") || str_contains(compat, "t6020") ||
        str_contains(compat, "t6021") || str_contains(compat, "t6022")) {
        return SocGen::kM2;
    }
    if (str_contains(compat, "t8122") || str_contains(compat, "t6030") ||
        str_contains(compat, "t6031") || str_contains(compat, "t6034")) {
        return SocGen::kM3;
    }
    if (str_contains(compat, "t8132") || str_contains(compat, "t6040") ||
        str_contains(compat, "t6041")) {
        return SocGen::kM4;
    }
    if (str_contains(compat, "t8142") || str_contains(compat, "t6050") ||
        str_contains(compat, "t6051")) {
        return SocGen::kM5;
    }
    return SocGen::kUnknown;
}

inline bool is_apple_aic(hal::fdt::IntcKind kind) {
    return kind == hal::fdt::IntcKind::kAppleAic ||
           kind == hal::fdt::IntcKind::kAppleAic2 ||
           kind == hal::fdt::IntcKind::kAppleAic3;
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
    uint64_t             phys = 0;
    uint64_t             size = 0;
    hal::apple::DartType type = hal::apple::DartType::kT8020;
};

struct PlatformInfo {
    char                        soc_name[32]{};
    SocGen                      soc_gen = SocGen::kUnknown;
    hal::fdt::DiscoveredIntc    intc{};
    hal::fdt::DiscoveredUart    uart{};
    hal::fdt::DiscoveredEcam    pcie{};
    char                        pcie_compat[32]{};
    MmioRange                   pcie_rc{};
    MmioRange                   pcie_ports[kMaxPciePorts]{};
    MmioRange                   pcie_phys[kMaxPciePorts]{};
    size_t                      pcie_port_count = 0;
    size_t                      pcie_phy_count = 0;
    uint64_t                    wdt_phys = 0;
    uint64_t                    wdt_size = 0;
    MmioRange                   pmgrs[kMaxPmgrs]{};
    size_t                      pmgr_count = 0;
    DiscoveredDart              darts[kMaxDarts]{};
    size_t                      dart_count = 0;
    hal::PlatformDevice         devices[kMaxDevices]{};
    size_t                      device_count = 0;
};

// AIC interrupt specifier `index` of a node: <type num flags>, or <type die num flags> with 4 cells; IRQs (type 0)
// of the AIC's dies and lines only, flattened as die * max_irq + num (irq-apple-aic.c:683-712)
inline bool aic_irq(const hal::fdt::Node& n, uint32_t index, uint32_t cells, const hal::apple::AppleAic& aic,
                    hal::IrqId& out) {
    if ((cells != 3u && cells != 4u) || !n.interrupts_data) return false;
    const uint32_t bytes = cells * 4u;
    if (n.interrupts_len / bytes <= index) return false;
    const uint8_t* spec = n.interrupts_data + index * bytes;
    const uint32_t die = cells == 4u ? abi::rd_be32(spec + 4u) : 0u;
    const uint32_t num = abi::rd_be32(spec + (cells == 4u ? 8u : 4u));
    if (abi::rd_be32(spec) != 0u || die >= aic.nr_dies || num >= aic.nr_irq) return false;
    out = die * aic.max_irq + num;
    return true;
}

// Index of `name` in a node's string list property, -1 without it
inline int32_t string_index(const hal::fdt::Node& n, const char* prop, const char* name) {
    uint32_t len = 0;
    const char* s = reinterpret_cast<const char*>(n.prop(prop, &len));
    for (int32_t i = 0; s && len; ++i) {
        size_t k = 0;
        while (k < len && s[k]) ++k;
        if (k == len) return -1;
        if (hal::fdt::detail::str_eq(s, name)) return i;
        s += k + 1u, len -= static_cast<uint32_t>(k + 1u);
    }
    return -1;
}

// After the AIC is up: device lines of AIC children decoded with its cells and die stride (the generic decoder reads
// them as GIC SPIs); the GPU has no line of its own and takes its ASC mailbox's "recv-not-empty" (t8103.dtsi agx_mbox)
inline void resolve_aic_irqs(const hal::fdt::FdtView& fdt, PlatformInfo& p, const hal::apple::AppleAic& ic) {
    uint32_t aic = 0, cells = 0;
    fdt.walk([&](const hal::fdt::Node& n) {
        if (aic || !n.phandle || !(n.has_compatible("apple,aic") || n.has_compatible("apple,aic2") || n.has_compatible("apple,aic3")))
            return;
        aic = n.phandle, cells = n.prop_u32("#interrupt-cells", 0u);
    });
    if (!aic) return;
    fdt.walk([&](const hal::fdt::Node& n) {
        for (size_t i = 0; i < p.device_count; ++i) {
            hal::PlatformDevice& d = p.devices[i];
            if (d.fdt_node != n.offset + 1u) continue;
            hal::IrqId irq = 0;
            d.irq = n.interrupt_parent == aic && aic_irq(n, 0, cells, ic, irq) ? irq : 0u;
            if (d.kind != abi::kPlatformAppleAgx) continue;
            uint32_t len = 0;
            const uint8_t* mbox = n.prop("mboxes", &len);
            d.irq = 0;
            if (!mbox || len < 4u) continue;
            const uint32_t phandle = abi::rd_be32(mbox);
            fdt.walk([&](const hal::fdt::Node& m) {
                const int32_t idx = m.phandle == phandle ? string_index(m, "interrupt-names", "recv-not-empty") : -1;
                if (idx >= 0 && m.interrupt_parent == aic && aic_irq(m, static_cast<uint32_t>(idx), cells, ic, irq))
                    d.irq = irq;
            });
        }
    });
}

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
    bool matched = false;
    n.for_each_compatible([&](const char* c) {
        if (matched) return;
        if (hal::fdt::detail::str_eq(c, "apple,wdt") ||
            (hal::fdt::detail::str_starts_with(c, "apple,t") && str_ends_with(c, "-wdt"))) {
            matched = true;
        }
    });
    return matched;
}

inline bool is_apple_pmgr(const hal::fdt::Node& n) {
    bool matched = false;
    n.for_each_compatible([&](const char* c) {
        if (matched) return;
        if (hal::fdt::detail::str_eq(c, "apple,pmgr") ||
            (hal::fdt::detail::str_starts_with(c, "apple,t") && str_ends_with(c, "-pmgr"))) {
            matched = true;
        }
    });
    return matched;
}

inline const char* match_apple_pcie_compat(const hal::fdt::Node& n) {
    const char* hit = nullptr;
    n.for_each_compatible([&](const char* c) {
        if (hit) return;
        if (hal::fdt::detail::str_eq(c, "apple,pcie") ||
            (hal::fdt::detail::str_starts_with(c, "apple,t") && str_ends_with(c, "-pcie"))) {
            hit = c;
        }
    });
    return hit;
}

inline bool parse_indexed_reg_name(const char* name, const char* prefix, size_t& out_idx) {
    if (!hal::fdt::detail::str_starts_with(name, prefix)) return false;
    size_t plen = 0;
    while (prefix[plen] != '\0') ++plen;
    const char* num = name + plen;
    if (num[0] < '0' || num[0] > '9' || num[1] != '\0') return false;
    out_idx = static_cast<size_t>(num[0] - '0');
    return true;
}

inline bool classify_dart(const hal::fdt::Node& n, hal::apple::DartType& out_type) {
    bool matched = false;
    n.for_each_compatible([&](const char* c) {
        if (!matched && hal::apple::dart_type_from_compat(c, out_type)) {
            matched = true;
        }
    });
    return matched;
}

inline void discover_platform(const hal::fdt::FdtView& fdt, PlatformInfo& out) {
    out = PlatformInfo{};

    (void)hal::fdt::discover_intc(fdt, out.intc);
    (void)hal::fdt::discover_stdout_uart(fdt, out.uart);
    (void)hal::fdt::discover_ecam(fdt, out.pcie);
    (void)hal::fdt::discover_platform_devices(fdt, out.devices, kMaxDevices, out.device_count);

    fdt.walk([&](const hal::fdt::Node& n) {
        if (!n.is_okay()) return;

        // Identify SoC and generation from root node compatible list (e.g., "apple,t8122", "apple,t8132", "apple,t8142").
        if (n.depth == 0u && out.soc_name[0] == '\0') {
            n.for_each_compatible([&](const char* c) {
                if (out.soc_gen == SocGen::kUnknown) {
                    const SocGen g = classify_soc_gen(c);
                    if (g != SocGen::kUnknown) {
                        out.soc_gen = g;
                        if (out.soc_name[0] == '\0') copy_soc_name(out.soc_name, c);
                    }
                }
                if (out.soc_name[0] == '\0' && hal::fdt::detail::str_starts_with(c, "apple,t")) {
                    copy_soc_name(out.soc_name, c);
                }
            });
            if (out.soc_name[0] == '\0') {
                const char* first = n.first_compatible();
                copy_soc_name(out.soc_name, first ? first : "apple-silicon");
            }
            if (out.soc_gen == SocGen::kUnknown) {
                out.soc_gen = classify_soc_gen(out.soc_name);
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
        if (is_apple_pmgr(n) && out.pmgr_count < kMaxPmgrs) {
            uint64_t addr = 0, size = 0;
            if (n.get_reg_phys(0, addr, size) && addr != 0u) {
                out.pmgrs[out.pmgr_count++] = {addr, size ? size : 0x4000u};
            }
        }

        // Apple DART IOMMUs (t8020/t8103, t6000, t8110, t8122, t8132, t8142)
        hal::apple::DartType dtype = hal::apple::DartType::kT8020;
        if (classify_dart(n, dtype) && out.dart_count < kMaxDarts) {
            uint64_t addr = 0, size = 0;
            if (n.get_reg_phys(0, addr, size) && addr != 0u) {
                out.darts[out.dart_count++] = {addr, size ? size : 0x4000u, dtype};
            }
        }

        // Apple PCIe RC global, per-port, and decoupled per-port `phy%d` register windows.
        const char* pcie_compat = match_apple_pcie_compat(n);
        if (pcie_compat && out.pcie_rc.phys == 0u) {
            copy_soc_name(out.pcie_compat, pcie_compat);
            uint32_t names_len = 0;
            const uint8_t* names_raw = n.prop("reg-names", &names_len);
            bool used_reg_names = false;
            if (names_raw && names_len > 0u) {
                const char* names = reinterpret_cast<const char*>(names_raw);
                uint32_t pos = 0;
                size_t reg_idx = 0;
                while (pos < names_len) {
                    const char* s = names + pos;
                    uint32_t slen = 0;
                    while (pos + slen < names_len && s[slen] != '\0') ++slen;
                    if (slen > 0u && pos + slen < names_len) {
                        uint64_t addr = 0, size = 0;
                        if (n.get_reg_phys(reg_idx, addr, size) && addr != 0u) {
                            size_t pidx = 0;
                            if (hal::fdt::detail::str_eq(s, "rc")) {
                                out.pcie_rc = {addr, size ? size : 0x4000u};
                                used_reg_names = true;
                            } else if (parse_indexed_reg_name(s, "port", pidx) && pidx < kMaxPciePorts) {
                                out.pcie_ports[pidx] = {addr, size ? size : 0x4000u};
                                if (pidx + 1u > out.pcie_port_count) out.pcie_port_count = pidx + 1u;
                                used_reg_names = true;
                            } else if (parse_indexed_reg_name(s, "phy", pidx) && pidx < kMaxPciePorts) {
                                out.pcie_phys[pidx] = {addr, size ? size : 0x4000u};
                                ++out.pcie_phy_count;
                                used_reg_names = true;
                            }
                        }
                        ++reg_idx;
                    }
                    pos += slen + 1u;
                }
            }
            if (!used_reg_names) {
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
        }
    });
}

} // namespace apple_silicon
