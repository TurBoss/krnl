// SGI Octane (IP30) HEART, Crossbow (XBow) XIO bus, and Bridge/XBridge PCI host bridges
// Incorporates Linux IP30/XTalk fixes: dynamic DevIO console lookup, GIO-mode Bridge skip,
// 1:1 DevIO window programming, and coherent/barriered 32-bit direct DMA on all Bridges.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "../common/mips64_hal.h"

namespace ip30 {

using mips64_hal::kXkphysUncached;

// ---------------------------------------------------------------------------
// HEART ASIC (widget 0x8, phys 0x0FF00000)
// ---------------------------------------------------------------------------
constexpr uint64_t kHeartPhys       = 0x0FF00000ULL;
constexpr uintptr_t kHeartBase      = static_cast<uintptr_t>(kXkphysUncached | kHeartPhys);
constexpr uint8_t  kHeartWidgetId   = 0x8u;
constexpr uint64_t kHeartIsrXtalk   = 0x00000080ULL; // XTalk target address for Bridge interrupts

constexpr uint32_t kHeartMode       = 0x00000u;
constexpr uint32_t kHeartMemCfg0    = 0x00020u; // 4 x 64-bit DIMM config regs (0x20..0x38)
constexpr uint32_t kHeartIsr        = 0x00080u;
constexpr uint32_t kHeartImr0       = 0x10000u;
constexpr uint32_t kHeartSetIsr     = 0x10020u;
constexpr uint32_t kHeartClrIsr     = 0x10028u;
constexpr uint32_t kHeartIms        = 0x10030u;
constexpr uint32_t kHeartWidId      = 0x20000u;
constexpr uint32_t kHeartCount      = 0x50000u; // 52-bit 12.5 MHz counter

inline uint64_t heart_r64(uint32_t off) {
    return *reinterpret_cast<const volatile uint64_t*>(kHeartBase + off);
}
inline void heart_w64(uint32_t off, uint64_t val) {
    *reinterpret_cast<volatile uint64_t*>(kHeartBase + off) = val;
}

// ---------------------------------------------------------------------------
// Crossbow (XBow) XIO Bus (widget 0x0, phys 0x10000000)
// ---------------------------------------------------------------------------
constexpr uint64_t kXbowPhys        = 0x10000000ULL;
constexpr uintptr_t kXbowBase       = static_cast<uintptr_t>(kXkphysUncached | kXbowPhys);
constexpr uint8_t  kXbowMinWidget   = 0x8u;
constexpr uint8_t  kXbowMaxWidget   = 0xFu;
constexpr uint8_t  kBaseIoWidget    = 0xFu;
constexpr uint8_t  kBaseIoIoc3Slot  = 2u;

// Small window (16 MiB) physical/virtual base for XTalk widget w (0x8..0xF).
inline constexpr uint64_t swin_phys(uint8_t wid) {
    return 0x10000000ULL | (static_cast<uint64_t>(wid) << 24);
}
inline constexpr uintptr_t swin_virt(uint8_t wid) {
    return static_cast<uintptr_t>(kXkphysUncached | swin_phys(wid));
}

// Standard XTalk widget register offsets.
constexpr uint32_t kWidgetId        = 0x00004u;
constexpr uint32_t kWidgetStatus    = 0x00008u;

inline uint16_t widget_part(uint32_t id) { return static_cast<uint16_t>((id >> 12) & 0xFFFFu); }
inline uint16_t widget_mfg(uint32_t id)  { return static_cast<uint16_t>((id >> 1) & 0x7FFu); }
inline uint8_t  widget_rev(uint32_t id)  { return static_cast<uint8_t>((id >> 28) & 0xFu); }

// Known SGI XTalk widget part numbers.
constexpr uint16_t kPartXbow        = 0x0000u;
constexpr uint16_t kPartHeart       = 0xC001u;
constexpr uint16_t kPartBridge      = 0xC002u;
constexpr uint16_t kPartXBridge     = 0xD002u;
constexpr uint16_t kPartImpact      = 0xC003u; // MGRAS / Impact graphics
constexpr uint16_t kPartOdyssey     = 0xC013u; // VPro / Odyssey graphics
constexpr uint16_t kPartKona        = 0xC102u; // InfiniteReality graphics

// XBow link register block: widget w (0x8..0xF) -> offset 0x100 + (w - 8) * 0x40.
constexpr uint32_t kXbowLinkStatus    = 0x14u;
constexpr uint32_t kXbowLinkAuxStatus = 0x1Cu;
constexpr uint32_t kXbowStatLinkAlive = 1u << 31;
constexpr uint32_t kXbowAuxPresent    = 1u << 31;

inline uint32_t xtalk_r32(uintptr_t addr) {
    return *reinterpret_cast<const volatile uint32_t*>(addr);
}
inline void xtalk_w32(uintptr_t addr, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(addr) = val;
}
inline uint8_t xtalk_r8(uintptr_t addr) {
    return *reinterpret_cast<const volatile uint8_t*>(addr);
}
inline void xtalk_w8(uintptr_t addr, uint8_t val) {
    *reinterpret_cast<volatile uint8_t*>(addr) = val;
}

inline bool xbow_widget_active(uint8_t wid) {
    if (wid < kXbowMinWidget || wid > kXbowMaxWidget) return false;
    const uintptr_t link = kXbowBase + 0x100u + static_cast<uintptr_t>(wid - kXbowMinWidget) * 0x40u;
    const uint32_t st  = xtalk_r32(link + kXbowLinkStatus);
    const uint32_t aux = xtalk_r32(link + kXbowLinkAuxStatus);
    return (st & kXbowStatLinkAlive) != 0u && (aux & kXbowAuxPresent) != 0u;
}

inline const char* widget_name(uint16_t part, bool gio_mode) {
    switch (part) {
        case kPartXbow:    return "xbow";
        case kPartHeart:   return "heart";
        case kPartBridge:  return gio_mode ? "bridge-gio" : "bridge";
        case kPartXBridge: return "xbridge";
        case kPartImpact:  return "impact";
        case kPartOdyssey: return "odyssey";
        case kPartKona:    return "kona";
        default:           return "xtalk-widget";
    }
}

// ---------------------------------------------------------------------------
// SGI Bridge / XBridge PCI Host Bridge registers
// ---------------------------------------------------------------------------
constexpr uint32_t kBridgeStatPciGioN   = 1u << 29; // 1 = PCI mode, 0 = GIO mode (e.g. EVO video)
constexpr uint32_t kBridgeWidCtrl       = 0x00024u;
constexpr uint32_t kBridgeWidIntUpper   = 0x00038u;
constexpr uint32_t kBridgeWidIntLower   = 0x0003Cu;
constexpr uint32_t kBridgeDirMap        = 0x00084u;
constexpr uint32_t kBridgePciCfg        = 0x000B4u; // Type 1 config bus/dev selector
constexpr uint32_t kBridgeIntStatus     = 0x00104u;
constexpr uint32_t kBridgeIntEnable     = 0x0010Cu;
constexpr uint32_t kBridgeIntRstStat    = 0x00114u;
constexpr uint32_t kBridgeIntAddrBase   = 0x00134u; // 8 x 8-byte stride (pin 0..7)
constexpr uint32_t kBridgeDeviceBase    = 0x00204u; // 8 x 8-byte stride (b_device[0..7])
constexpr uint32_t kBridgeType0CfgBase  = 0x020000u; // slot * 0x1000 + func * 0x100 + reg
constexpr uint32_t kBridgeType1CfgBase  = 0x028000u; // reg (with b_pci_cfg selecting bus/slot/func)

constexpr uint32_t kBridgeDevCnt        = 8u;
constexpr uint32_t kBridgeDevIo0        = 0x200000u;
constexpr uint32_t kBridgeDevIo2        = 0x600000u;
constexpr uint32_t kBridgeDevIo2MB      = 0x200000u;
constexpr uint32_t kBridgeDevIo1MB      = 0x100000u;

constexpr uint32_t kBridgeDevIoMem      = 1u << 29; // 1 = MEM, 0 = IO
constexpr uint32_t kBridgeDevCoh        = 1u << 26; // Coherent DMA
constexpr uint32_t kBridgeDevBarrier    = 1u << 25; // DMA write barrier
constexpr uint32_t kBridgeDevSwapDir    = 1u << 22; // Direct DMA byte-swap
constexpr uint32_t kBridgeDevOffMask    = 0x000FFFFFu;
constexpr uint32_t kBridgeDevOffShift   = 20u;

constexpr uint64_t kPci32DirectBase     = 0x80000000ULL;
constexpr uint64_t kBridgeDmaDirectSize = 0x80000000ULL; // 2 GiB direct DMA window

inline uint32_t bridge_devio_off(uint32_t x) {
    return (x <= 1u) ? (kBridgeDevIo0 + x * kBridgeDevIo2MB)
                     : (kBridgeDevIo2 + (x - 2u) * kBridgeDevIo1MB);
}
inline uint32_t bridge_devio_size(uint32_t x) {
    return (x <= 1u) ? kBridgeDevIo2MB : kBridgeDevIo1MB;
}
inline int bridge_devio_window(uint32_t addr) {
    if (addr < kBridgeDevIo0) return -1;
    if (addr < kBridgeDevIo2) return static_cast<int>((addr - kBridgeDevIo0) / kBridgeDevIo2MB);
    const uint32_t w = 2u + (addr - kBridgeDevIo2) / kBridgeDevIo1MB;
    return w < kBridgeDevCnt ? static_cast<int>(w) : -1;
}

// ---------------------------------------------------------------------------
// XIO / XBow Bus & Multi-Bridge PCI Registry
// ---------------------------------------------------------------------------
struct XtalkWidget {
    uint8_t  wid = 0;
    uint16_t part = 0;
    uint16_t mfg = 0;
    uint8_t  rev = 0;
    bool     gio_mode = false;
    bool     is_pci_bridge = false;
    uint8_t  pci_bus_base = 0;
    uint64_t swin_pa = 0;
};

struct BridgeHost {
    uint8_t   wid = 0;
    uint8_t   pci_bus = 0;      // Primary PCI bus number assigned to this Bridge
    uint8_t   max_sub_bus = 0;  // Highest subordinate bus behind PCI-to-PCI bridges
    bool      is_xbridge = false;
    uintptr_t base = 0;         // XKPHYS uncached SWIN base
    uint64_t  phys_base = 0;    // Physical SWIN base
    uint8_t   irq_base = 0;     // Base HEART ISR bit for Bridge pins 0..7
};

constexpr size_t kMaxWidgets = 8;
constexpr size_t kMaxBridges = 7;

struct XbowBus {
    XtalkWidget widgets[kMaxWidgets]{};
    size_t      widget_count = 0;
    BridgeHost  bridges[kMaxBridges]{};
    size_t      bridge_count = 0;
    uint32_t    ioc3_pci_base = 0;
    uint64_t    heart_imr0 = 0;
    uint8_t     next_heart_irq = 0;
};

inline XbowBus g_xbow;

// Bridge Type 0 / Type 1 PCI configuration space accessors.
inline uint32_t bridge_cfg_read32(const BridgeHost& b, uint8_t bus, uint8_t slot, uint8_t func, uint16_t off) {
    if (func >= 8u || off >= 256u) return 0xFFFFFFFFu;
    const uint32_t aligned = off & 0xFCu;
    if (bus == b.pci_bus) {
        if (slot >= 8u) return 0xFFFFFFFFu;
        const uintptr_t addr = b.base + kBridgeType0CfgBase +
                               static_cast<uintptr_t>(slot) * 0x1000u +
                               static_cast<uintptr_t>(func) * 0x100u + aligned;
        return xtalk_r32(addr);
    }
    if (slot >= 32u) return 0xFFFFFFFFu;
    // Type 1 config cycle for secondary/subordinate buses behind a PCI-to-PCI bridge.
    const uint32_t sel = (static_cast<uint32_t>(bus) << 16) | (static_cast<uint32_t>(slot) << 11) |
                         (static_cast<uint32_t>(func) << 8);
    xtalk_w32(b.base + kBridgePciCfg, sel);
    (void)xtalk_r32(b.base + kBridgePciCfg); // Flush write
    return xtalk_r32(b.base + kBridgeType1CfgBase + aligned);
}

inline void bridge_cfg_write32(const BridgeHost& b, uint8_t bus, uint8_t slot, uint8_t func, uint16_t off, uint32_t val) {
    if (func >= 8u || off >= 256u) return;
    const uint32_t aligned = off & 0xFCu;
    if (bus == b.pci_bus) {
        if (slot >= 8u) return;
        const uintptr_t addr = b.base + kBridgeType0CfgBase +
                               static_cast<uintptr_t>(slot) * 0x1000u +
                               static_cast<uintptr_t>(func) * 0x100u + aligned;
        xtalk_w32(addr, val);
        return;
    }
    if (slot >= 32u) return;
    const uint32_t sel = (static_cast<uint32_t>(bus) << 16) | (static_cast<uint32_t>(slot) << 11) |
                         (static_cast<uint32_t>(func) << 8);
    xtalk_w32(b.base + kBridgePciCfg, sel);
    (void)xtalk_r32(b.base + kBridgePciCfg);
    xtalk_w32(b.base + kBridgeType1CfgBase + aligned, val);
}

inline const BridgeHost* find_bridge_for_bus(uint8_t bus) {
    for (size_t i = 0; i < g_xbow.bridge_count; ++i) {
        const BridgeHost& b = g_xbow.bridges[i];
        if (bus >= b.pci_bus && bus <= b.max_sub_bus) return &b;
    }
    return nullptr;
}

// Program Bridge DevIO windows 1:1 with PCI BARs and configure coherent/barriered 32-bit direct DMA
// (implements Linux hotfix-mips64-xtalk-bridge-devio.patch and hotfix-mips64-xtalk-bridge2-dma32.patch).
inline void bridge_init_host(BridgeHost& b) {
    // Route Bridge interrupts to HEART ISR (0x00000080) on master widget 0x8.
    xtalk_w32(b.base + kBridgeWidIntUpper,
              (static_cast<uint32_t>(kHeartWidgetId) << 16) | static_cast<uint32_t>((kHeartIsrXtalk >> 32) & 0xFFFFu));
    xtalk_w32(b.base + kBridgeWidIntLower, static_cast<uint32_t>(kHeartIsrXtalk & 0xFFFFFFFFu));
    xtalk_w32(b.base + kBridgeIntEnable, 0u);
    xtalk_w32(b.base + kBridgeIntRstStat, 0xFFFFFFFFu);

    // Program 32-bit direct DMA window: PCI 0x80000000 + pa -> XTalk widget 0x8 (HEART) offset 0 + pa.
    xtalk_w32(b.base + kBridgeDirMap, static_cast<uint32_t>(kHeartWidgetId) << 20);

    // Assign HEART ISR bits to Bridge interrupt pins 0..7.
    b.irq_base = g_xbow.next_heart_irq;
    for (uint32_t pin = 0; pin < 8u; ++pin) {
        const uint32_t isr_bit = (g_xbow.next_heart_irq < 48u) ? g_xbow.next_heart_irq++ : 47u;
        const uint32_t int_addr = (static_cast<uint32_t>(kHeartWidgetId) << 16) |
                                  (isr_bit << 8) | static_cast<uint32_t>(kHeartIsrXtalk & 0xFFu);
        xtalk_w32(b.base + kBridgeIntAddrBase + pin * 8u, int_addr);
    }

    // Scan slot BARs to build DevIO MEM/IO usage masks (preferring MEM where BARs share addresses).
    // Also detect SGI IOC3 (10a9:0003) and RAD1 (10a9:0005), whose DMA uses 32-bit word values
    // rather than byte streams and therefore must have Bridge direct-DMA byte-swapping disabled.
    uint8_t mem_mask = 0;
    uint8_t io_mask = 0;
    uint8_t no_swap_mask = 0;
    for (uint8_t slot = 0; slot < 8u; ++slot) {
        const uint32_t vid = bridge_cfg_read32(b, b.pci_bus, slot, 0, 0x00);
        if ((vid & 0xFFFFu) == 0xFFFFu || vid == 0u) continue;
        const uint16_t vend = static_cast<uint16_t>(vid & 0xFFFFu);
        const uint16_t dev  = static_cast<uint16_t>(vid >> 16);
        if (vend == 0x10A9u && (dev == 0x0003u || dev == 0x0005u)) {
            no_swap_mask |= static_cast<uint8_t>(1u << slot);
        }
        const uint32_t hdr = (bridge_cfg_read32(b, b.pci_bus, slot, 0, 0x0C) >> 16) & 0xFFu;
        const uint8_t max_func = (hdr & 0x80u) ? 8u : 1u;
        for (uint8_t func = 0; func < max_func; ++func) {
            const uint32_t fvid = bridge_cfg_read32(b, b.pci_bus, slot, func, 0x00);
            if ((fvid & 0xFFFFu) == 0xFFFFu || fvid == 0u) continue;
            const uint8_t ftype = (bridge_cfg_read32(b, b.pci_bus, slot, func, 0x0C) >> 16) & 0x7Fu;
            const uint8_t nbars = (ftype == 0u) ? 6u : 2u;
            for (uint8_t bar = 0; bar < nbars; ++bar) {
                const uint16_t off = static_cast<uint16_t>(0x10u + bar * 4u);
                const uint32_t raw = bridge_cfg_read32(b, b.pci_bus, slot, func, off);
                if (raw == 0u || raw == 0xFFFFFFFFu) continue;
                const bool is_io = (raw & 1u) != 0u;
                const uint32_t base_addr = raw & (is_io ? ~0x3u : ~0xFu);
                const int w = bridge_devio_window(base_addr);
                if (w >= 0) {
                    if (is_io) io_mask |= static_cast<uint8_t>(1u << w);
                    else       mem_mask |= static_cast<uint8_t>(1u << w);
                }
                if (!is_io && ((raw & 0x6u) == 0x4u)) ++bar; // 64-bit BAR
            }
        }
    }

    // Program all 8 b_device[x] registers:
    // - Coherent + barriered direct DMA on every slot; swapped except on IOC3/RAD1
    // - 1:1 DevIO address decode for all active windows (MEM preferred over IO on conflict)
    for (uint32_t x = 0; x < kBridgeDevCnt; ++x) {
        uint32_t reg = xtalk_r32(b.base + kBridgeDeviceBase + x * 8u);
        reg |= kBridgeDevCoh | kBridgeDevBarrier;
        if ((no_swap_mask & (1u << x)) != 0u) reg &= ~kBridgeDevSwapDir;
        else                                   reg |= kBridgeDevSwapDir;
        const bool want_mem = (mem_mask & (1u << x)) != 0u;
        const bool want_io  = (io_mask & (1u << x)) != 0u;
        if (want_mem || want_io) {
            const uint32_t win_off = bridge_devio_off(x);
            reg &= ~(kBridgeDevIoMem | kBridgeDevOffMask);
            if (want_mem) reg |= kBridgeDevIoMem;
            reg |= (win_off >> kBridgeDevOffShift) & kBridgeDevOffMask;
        }
        xtalk_w32(b.base + kBridgeDeviceBase + x * 8u, reg);
    }
}

// Probe Crossbow (XBow) widgets 0x8..0xF and initialize all PCI-mode Bridge/XBridge hosts.
// BaseIO widget 0xF is probed first so it owns PCI bus 0 (IOC3, QLogic SCSI, RAD1).
inline void xbow_probe() {
    g_xbow = XbowBus{};
    uint8_t next_bus = 0;

    auto probe_wid = [&](uint8_t wid) {
        if (wid == kHeartWidgetId) {
            const uint32_t id = static_cast<uint32_t>(heart_r64(kHeartWidId));
            XtalkWidget& w = g_xbow.widgets[g_xbow.widget_count++];
            w = XtalkWidget{wid, widget_part(id), widget_mfg(id), widget_rev(id), false, false, 0, kHeartPhys};
            return;
        }
        if (!xbow_widget_active(wid)) return;
        const uintptr_t sw = swin_virt(wid);
        const uint32_t id = xtalk_r32(sw + kWidgetId);
        const uint16_t part = widget_part(id);
        const uint16_t mfg  = widget_mfg(id);
        const uint8_t  rev  = widget_rev(id);

        bool gio_mode = false;
        bool is_pci = false;
        if (part == kPartBridge || part == kPartXBridge) {
            const uint32_t st = xtalk_r32(sw + kWidgetStatus);
            // Skip Bridge strapped for GIO mode (e.g. Octane EVO personal video board).
            if (part == kPartBridge && (st & kBridgeStatPciGioN) == 0u) {
                gio_mode = true;
            } else {
                is_pci = true;
            }
        }

        if (g_xbow.widget_count < kMaxWidgets) {
            XtalkWidget& w = g_xbow.widgets[g_xbow.widget_count++];
            w = XtalkWidget{wid, part, mfg, rev, gio_mode, is_pci, next_bus, swin_phys(wid)};
        }

        if (is_pci && g_xbow.bridge_count < kMaxBridges) {
            BridgeHost& b = g_xbow.bridges[g_xbow.bridge_count++];
            b = BridgeHost{
                .wid         = wid,
                .pci_bus     = next_bus,
                .max_sub_bus = next_bus,
                .is_xbridge  = (part == kPartXBridge),
                .base        = sw,
                .phys_base   = swin_phys(wid),
                .irq_base    = 0,
            };
            bridge_init_host(b);
            ++next_bus;
        }
    };

    // BaseIO widget 0xF first -> PCI bus 0, then HEART 0x8, then XIO slots 0x9..0xE.
    probe_wid(kBaseIoWidget);
    probe_wid(kHeartWidgetId);
    for (uint8_t wid = 0x9u; wid <= 0xEu; ++wid) probe_wid(wid);
}

// Locate a register offset inside the BaseIO IOC3 BAR0 via whichever Bridge DevIO window decodes it
// (implements Linux hotfix-mips64-ip30-console-devio.patch).
constexpr uint32_t kIoc3UartAOff   = 0x20178u; // offsetof(struct ioc3, sregs.uarta)
constexpr uint32_t kIoc3M48t35Off  = 0x80000u; // BaseIO IOC3 ByteBus M48T35 Timekeeper NVRAM/RTC

inline uintptr_t ioc3_virt(uint32_t ioc3_off) {
    const uintptr_t bridge = swin_virt(kBaseIoWidget);
    if (g_xbow.ioc3_pci_base == 0u) {
        const uintptr_t cfg = bridge + kBridgeType0CfgBase +
                              static_cast<uintptr_t>(kBaseIoIoc3Slot) * 0x1000u + 0x10u;
        const uint32_t bar0 = xtalk_r32(cfg) & ~0xFu;
        if (bar0 != 0u && bar0 != 0xFFFFFFF0u) g_xbow.ioc3_pci_base = bar0;
    }
    if (g_xbow.ioc3_pci_base == 0u) return 0u;

    const uint32_t pci = g_xbow.ioc3_pci_base + ioc3_off;
    for (uint32_t x = 0; x < kBridgeDevCnt; ++x) {
        const uint32_t reg = xtalk_r32(bridge + kBridgeDeviceBase + x * 8u);
        if ((reg & kBridgeDevIoMem) == 0u) continue;
        const uint32_t off  = (reg & kBridgeDevOffMask) << kBridgeDevOffShift;
        const uint32_t size = bridge_devio_size(x);
        if (pci >= off && (pci - off) < size) {
            return bridge + bridge_devio_off(x) + (pci - off);
        }
    }
    return 0u;
}

inline uintptr_t ioc3_uarta_virt() { return ioc3_virt(kIoc3UartAOff); }

inline uint64_t ioc3_uarta_phys() {
    const uintptr_t v = ioc3_uarta_virt();
    return v ? (static_cast<uint64_t>(v) & ~kXkphysUncached) : 0ULL;
}

} // namespace ip30
