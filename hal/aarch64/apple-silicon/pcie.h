// Apple Silicon PCIe Root Complex (M1-M5): ECAM, decoupled PHY, REFCLK, port bring-up, RID->SID, MSI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace apple_silicon {

enum class PcieSocGen : uint8_t {
    kM1 = 1, // t8103 / t6000 / t6001 / t6002
    kM2 = 2, // t8112 / t6020 / t6021 / t6022
    kM3 = 3, // t8122 / t6030 / t6031 / t6034
    kM4 = 4, // t8132 / t6040 / t6041
    kM5 = 5, // t8142 / t6050 / t6051
};

// REFCLK status polling policy across Apple Silicon generations.
enum class PcieRefclkMode : uint8_t {
    kPollRcAndPhy    = 0, // M1 & base M2 (t8112): poll CORE_RC_PHYIF_STAT REFCLK + per-port PHY ACK
    kPollPhyOnly     = 1, // M2 Pro/Max/Ultra (t602x) & M3: skip RC REFCLK poll, handshake per-port PHY
    kFirmwareManaged = 2, // M4 & M5: skip RC REFCLK poll; enable port/PHY REFCLK without hard-failing on ACK
};

namespace detail {

inline bool pcie_str_contains(const char* haystack, const char* needle) {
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

} // namespace detail

inline PcieSocGen soc_gen_from_compat(const char* compat) {
    if (!compat || !*compat) return PcieSocGen::kM1;
    if (detail::pcie_str_contains(compat, "t8142") || detail::pcie_str_contains(compat, "t6050") ||
        detail::pcie_str_contains(compat, "t6051")) {
        return PcieSocGen::kM5;
    }
    if (detail::pcie_str_contains(compat, "t8132") || detail::pcie_str_contains(compat, "t6040") ||
        detail::pcie_str_contains(compat, "t6041")) {
        return PcieSocGen::kM4;
    }
    if (detail::pcie_str_contains(compat, "t8122") || detail::pcie_str_contains(compat, "t6030") ||
        detail::pcie_str_contains(compat, "t6031") || detail::pcie_str_contains(compat, "t6034")) {
        return PcieSocGen::kM3;
    }
    if (detail::pcie_str_contains(compat, "t8112") || detail::pcie_str_contains(compat, "t6020") ||
        detail::pcie_str_contains(compat, "t6021") || detail::pcie_str_contains(compat, "t6022")) {
        return PcieSocGen::kM2;
    }
    return PcieSocGen::kM1;
}

inline PcieRefclkMode refclk_mode_for_gen(PcieSocGen gen, bool is_m2_pro_max_ultra = false) {
    if (gen == PcieSocGen::kM4 || gen == PcieSocGen::kM5) return PcieRefclkMode::kFirmwareManaged;
    if (gen == PcieSocGen::kM3 || (gen == PcieSocGen::kM2 && is_m2_pro_max_ultra)) {
        return PcieRefclkMode::kPollPhyOnly;
    }
    return PcieRefclkMode::kPollRcAndPhy;
}

inline PcieRefclkMode refclk_mode_from_compat(const char* compat) {
    const PcieSocGen gen = soc_gen_from_compat(compat);
    const bool m2_high = compat && (detail::pcie_str_contains(compat, "t6020") ||
                                    detail::pcie_str_contains(compat, "t6021") ||
                                    detail::pcie_str_contains(compat, "t6022"));
    return refclk_mode_for_gen(gen, m2_high);
}

// Root Complex core register offsets (relative to rc_base)
inline constexpr uint32_t kCoreRcPhyifCtl        = 0x0024u;
inline constexpr uint32_t kCoreRcPhyifStat       = 0x0028u;
inline constexpr uint32_t kCoreRcPhyifCtlRun     = 1u << 0;
inline constexpr uint32_t kCoreRcPhyifStatRefclk = 1u << 4;

// Legacy monolithic PHY lane window offsets inside rc_base (M1/M2 DTs without separate `phy%d`)
inline constexpr uint32_t kLegacyPhyLaneBase     = 0x84000u;
inline constexpr uint32_t kLegacyPhyLaneStride   = 0x04000u;

// Per-port PHY register offsets (relative to port.phy_base or legacy lane window)
inline constexpr uint32_t kPhyLaneCfg            = 0x0000u;
inline constexpr uint32_t kPhyLaneCtl            = 0x0004u;
inline constexpr uint32_t kPhyLaneCfgRefclk0Req  = 1u << 0;
inline constexpr uint32_t kPhyLaneCfgRefclk1Req  = 1u << 1;
inline constexpr uint32_t kPhyLaneCfgRefclk0Ack  = 1u << 2;
inline constexpr uint32_t kPhyLaneCfgRefclk1Ack  = 1u << 3;
inline constexpr uint32_t kPhyLaneCfgRefclk0En   = 1u << 9;
inline constexpr uint32_t kPhyLaneCfgRefclk1En   = 1u << 10;
inline constexpr uint32_t kPhyLaneCtlCfgAcc      = 1u << 15;

// Per-port Apple PCIe Root Complex register offsets
inline constexpr uint32_t kPortLtssmCtl    = 0x0080u;
inline constexpr uint32_t kPortIntStat     = 0x0100u;
inline constexpr uint32_t kPortIntMsk      = 0x0104u;
inline constexpr uint32_t kPortLinkSts     = 0x0208u;
inline constexpr uint32_t kPortAppClk      = 0x0800u;
inline constexpr uint32_t kPortStatus      = 0x0804u;
inline constexpr uint32_t kPortRefclk      = 0x0810u;
inline constexpr uint32_t kPortPerst       = 0x0814u;
inline constexpr uint32_t kPortRid2Sid     = 0x0828u; // + 4 * slot_idx

// Port register bits
inline constexpr uint32_t kPortLtssmEnable = 1u << 0;
inline constexpr uint32_t kPortLinkUp      = 1u << 0;
inline constexpr uint32_t kPortAppClkEn    = 1u << 0;
inline constexpr uint32_t kPortAppClkCgDis = 1u << 8;
inline constexpr uint32_t kPortStatusReady = 1u << 0;
inline constexpr uint32_t kPortRefclkEn    = 1u << 0;
inline constexpr uint32_t kPortRefclkCgDis = 1u << 8;
inline constexpr uint32_t kPortPerstOff    = 1u << 0;

// PORT_RID2SID entry encoding: [15:0] = Requester ID, [23:16] = DART SID, [31] = Valid
inline constexpr uint32_t kRid2SidValid    = 1u << 31;
inline constexpr uint32_t kRid2SidSidShift = 16u;
inline constexpr uint32_t kRid2SidRidMask  = 0xFFFFu;

inline constexpr uint64_t kDefaultMsiDoorbell = 0xFFFFF000ULL;

struct PcieRc {
    static constexpr size_t   kMaxPorts    = 8;
    static constexpr uint32_t kMaxRid2Sid  = 64;
    static constexpr uint32_t kMaxMsiVecs  = 64;

    struct Port {
        uintptr_t base         = 0;
        uintptr_t phy_base     = 0; // Decoupled DT `phy%d` MMIO base (0 => legacy monolithic RC offset)
        bool      link_up      = false;
        bool      refclk_ready = false;
        uint32_t  rid2sid_cap  = 16u;
        uint64_t  rid2sid_used = 0; // Allocation bitmap for up to 64 slots
        uint16_t  rid_table[kMaxRid2Sid]{};
    };

    uintptr_t      ecam_base         = 0;
    uint8_t        bus_start         = 0;
    uint32_t       bus_count         = 0;
    uintptr_t      rc_base           = 0;
    size_t         rc_size           = 0;
    PcieSocGen     soc_gen           = PcieSocGen::kM1;
    PcieRefclkMode refclk_mode       = PcieRefclkMode::kPollRcAndPhy;
    Port           ports[kMaxPorts]{};
    size_t         port_count        = 0;

    // MSI doorbell and vector allocator state
    uint64_t  msi_doorbell_addr = kDefaultMsiDoorbell;
    uint32_t  msi_base_irq      = 0;
    uint32_t  msi_count         = 32u;
    uint64_t  msi_used_bitmap   = 0;

    static uint32_t rd32(uintptr_t addr) {
        return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(addr));
    }

    static void wr32(uintptr_t addr, uint32_t val) {
        *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(val);
    }

    bool ready() const { return ecam_base != 0 && bus_count > 0u; }

    void init(uintptr_t ecam_va, uint32_t buses, uintptr_t rc_va = 0, uint8_t start_bus = 0,
              PcieSocGen gen = PcieSocGen::kM1, size_t rc_bytes = 0) {
        ecam_base = ecam_va;
        bus_start = start_bus;
        bus_count = buses > 256u ? 256u : buses;
        rc_base = rc_va;
        rc_size = rc_bytes;
        soc_gen = gen;
        refclk_mode = refclk_mode_for_gen(gen);
        port_count = 0;
        msi_used_bitmap = 0;
    }

    void configure_soc_from_compat(const char* compat) {
        soc_gen = soc_gen_from_compat(compat);
        refclk_mode = refclk_mode_from_compat(compat);
    }

    bool add_port(uintptr_t port_va, uint32_t rid2sid_entries = 16u, uintptr_t phy_va = 0) {
        if (!port_va || port_count >= kMaxPorts) return false;
        Port& p = ports[port_count++];
        p = Port{};
        p.base = port_va;
        p.phy_base = phy_va;
        p.rid2sid_cap = (rid2sid_entries > 0u && rid2sid_entries <= kMaxRid2Sid) ? rid2sid_entries : 16u;
        return true;
    }

    bool set_port_phy(size_t port_idx, uintptr_t phy_va) {
        if (port_idx >= port_count) return false;
        ports[port_idx].phy_base = phy_va;
        return true;
    }

    // Resolve per-port PHY MMIO base: explicit decoupled `phy%d` region when present,
    // otherwise legacy monolithic RC lane offset for M1/M2 DTs without separate `phy%d`.
    uintptr_t resolve_port_phy_base(size_t port_idx) const {
        if (port_idx >= port_count) return 0u;
        if (ports[port_idx].phy_base != 0u) return ports[port_idx].phy_base;
        if (rc_base != 0u && (soc_gen == PcieSocGen::kM1 || soc_gen == PcieSocGen::kM2)) {
            return rc_base + kLegacyPhyLaneBase + port_idx * kLegacyPhyLaneStride;
        }
        return 0u;
    }

    bool valid_bdf_reg(uint8_t bus, uint8_t slot, uint8_t func, uint16_t reg) const {
        if (!ready()) return false;
        if (bus < bus_start || static_cast<uint32_t>(bus - bus_start) >= bus_count) return false;
        if (slot >= 32u || func >= 8u || reg >= 0x1000u) return false;
        return true;
    }

    uintptr_t ecam_addr(uint8_t bus, uint8_t slot, uint8_t func, uint16_t reg) const {
        const uintptr_t rel_bus = static_cast<uintptr_t>(bus - bus_start);
        return ecam_base + (rel_bus << 20) + (static_cast<uintptr_t>(slot) << 15) +
               (static_cast<uintptr_t>(func) << 12) + static_cast<uintptr_t>(reg & 0xFFCu);
    }

    uint32_t cfg_read32(uint8_t bus, uint8_t slot, uint8_t func, uint16_t reg) const {
        if (!valid_bdf_reg(bus, slot, func, reg)) return 0xFFFFFFFFu;
        return rd32(ecam_addr(bus, slot, func, reg));
    }

    void cfg_write32(uint8_t bus, uint8_t slot, uint8_t func, uint16_t reg, uint32_t val) const {
        if (!valid_bdf_reg(bus, slot, func, reg)) return;
        wr32(ecam_addr(bus, slot, func, reg), val);
    }

    bool enable_port_refclk(size_t port_idx, uint32_t max_polls = 100000u) {
        if (port_idx >= port_count || !ports[port_idx].base) return false;
        Port& p = ports[port_idx];

        // Enable port reference clock in the port wrapper.
        wr32(p.base + kPortRefclk, rd32(p.base + kPortRefclk) | kPortRefclkEn);

        // On M1 / base M2, verify the global RC PHYIF REFCLK status bit when RC MMIO is mapped.
        if (refclk_mode == PcieRefclkMode::kPollRcAndPhy && rc_base != 0u &&
            rc_size >= kCoreRcPhyifStat + 4u) {
            wr32(rc_base + kCoreRcPhyifCtl, rd32(rc_base + kCoreRcPhyifCtl) | kCoreRcPhyifCtlRun);
            bool rc_ok = false;
            for (uint32_t i = 0; i < max_polls; ++i) {
                if ((rd32(rc_base + kCoreRcPhyifStat) & kCoreRcPhyifStatRefclk) != 0u) {
                    rc_ok = true;
                    break;
                }
            }
            if (!rc_ok) {
                p.refclk_ready = false;
                return false;
            }
        }

        // Access decoupled per-port `phy%d` MMIO directly, or legacy RC lane offset when sized for it.
        uintptr_t phy_va = p.phy_base;
        if (phy_va == 0u && rc_base != 0u && (soc_gen == PcieSocGen::kM1 || soc_gen == PcieSocGen::kM2)) {
            const size_t legacy_end = kLegacyPhyLaneBase + (port_idx + 1u) * kLegacyPhyLaneStride;
            if (rc_size >= legacy_end) phy_va = rc_base + kLegacyPhyLaneBase + port_idx * kLegacyPhyLaneStride;
        }

        if (phy_va != 0u) {
            constexpr uint32_t kReqBits = kPhyLaneCfgRefclk0Req | kPhyLaneCfgRefclk1Req;
            constexpr uint32_t kAckBits = kPhyLaneCfgRefclk0Ack | kPhyLaneCfgRefclk1Ack;
            constexpr uint32_t kEnBits  = kPhyLaneCfgRefclk0En | kPhyLaneCfgRefclk1En;

            wr32(phy_va + kPhyLaneCfg, rd32(phy_va + kPhyLaneCfg) | kReqBits);
            bool acked = false;
            for (uint32_t i = 0; i < max_polls; ++i) {
                if ((rd32(phy_va + kPhyLaneCfg) & kAckBits) == kAckBits) {
                    acked = true;
                    break;
                }
            }
            if (!acked && refclk_mode != PcieRefclkMode::kFirmwareManaged) {
                p.refclk_ready = false;
                return false;
            }
            wr32(phy_va + kPhyLaneCfg, rd32(phy_va + kPhyLaneCfg) | kEnBits);
        }

        p.refclk_ready = true;
        return true;
    }

    bool bring_up_port(size_t port_idx, uint32_t max_polls = 100000u) {
        if (port_idx >= port_count || !ports[port_idx].base) return false;
        Port& p = ports[port_idx];

        if (!enable_port_refclk(port_idx, max_polls)) {
            p.link_up = false;
            return false;
        }

        // Enable port application clock and wait for port status ready.
        wr32(p.base + kPortAppClk, rd32(p.base + kPortAppClk) | kPortAppClkEn);
        bool status_ok = false;
        for (uint32_t i = 0; i < max_polls; ++i) {
            if ((rd32(p.base + kPortStatus) & kPortStatusReady) != 0u) {
                status_ok = true;
                break;
            }
        }
        if (!status_ok) {
            p.link_up = false;
            return false;
        }

        // Mask and clear legacy port interrupts before starting link training.
        wr32(p.base + kPortIntMsk, 0xFFFFFFFFu);
        wr32(p.base + kPortIntStat, 0xFFFFFFFFu);

        // Start Link Training and Status State Machine (LTSSM).
        wr32(p.base + kPortLtssmCtl, rd32(p.base + kPortLtssmCtl) | kPortLtssmEnable);

        p.link_up = false;
        for (uint32_t i = 0; i < max_polls; ++i) {
            if ((rd32(p.base + kPortLinkSts) & kPortLinkUp) != 0u) {
                p.link_up = true;
                break;
            }
        }
        return p.link_up;
    }

    static constexpr uint16_t make_rid(uint8_t bus, uint8_t slot, uint8_t func) {
        return static_cast<uint16_t>((static_cast<uint16_t>(bus) << 8) |
                                     (static_cast<uint16_t>(slot & 0x1Fu) << 3) |
                                     static_cast<uint16_t>(func & 0x7u));
    }

    bool map_rid_to_sid(size_t port_idx, uint16_t rid, uint8_t sid, uint32_t* out_slot = nullptr) {
        if (port_idx >= port_count || !ports[port_idx].base) return false;
        Port& p = ports[port_idx];

        // Update existing entry if this RID is already mapped.
        for (uint32_t i = 0; i < p.rid2sid_cap; ++i) {
            if ((p.rid2sid_used & (1ULL << i)) != 0u && p.rid_table[i] == rid) {
                const uint32_t entry = kRid2SidValid | (static_cast<uint32_t>(sid) << kRid2SidSidShift) |
                                       (static_cast<uint32_t>(rid) & kRid2SidRidMask);
                wr32(p.base + kPortRid2Sid + i * 4u, entry);
                if (out_slot) *out_slot = i;
                return true;
            }
        }

        // Allocate first free RID2SID slot.
        for (uint32_t i = 0; i < p.rid2sid_cap; ++i) {
            if ((p.rid2sid_used & (1ULL << i)) == 0u) {
                p.rid2sid_used |= (1ULL << i);
                p.rid_table[i] = rid;
                const uint32_t entry = kRid2SidValid | (static_cast<uint32_t>(sid) << kRid2SidSidShift) |
                                       (static_cast<uint32_t>(rid) & kRid2SidRidMask);
                wr32(p.base + kPortRid2Sid + i * 4u, entry);
                if (out_slot) *out_slot = i;
                return true;
            }
        }
        return false;
    }

    bool unmap_rid(size_t port_idx, uint16_t rid) {
        if (port_idx >= port_count || !ports[port_idx].base) return false;
        Port& p = ports[port_idx];
        for (uint32_t i = 0; i < p.rid2sid_cap; ++i) {
            if ((p.rid2sid_used & (1ULL << i)) != 0u && p.rid_table[i] == rid) {
                wr32(p.base + kPortRid2Sid + i * 4u, 0u);
                p.rid2sid_used &= ~(1ULL << i);
                p.rid_table[i] = 0u;
                return true;
            }
        }
        return false;
    }

    void configure_msi(uint64_t doorbell_addr, uint32_t base_irq, uint32_t vector_count) {
        msi_doorbell_addr = doorbell_addr ? doorbell_addr : kDefaultMsiDoorbell;
        msi_base_irq = base_irq;
        msi_count = vector_count > kMaxMsiVecs ? kMaxMsiVecs : vector_count;
        msi_used_bitmap = 0;
    }

    bool alloc_msi(uint32_t* out_vector, uint32_t* out_irq = nullptr, uint64_t* out_doorbell = nullptr) {
        for (uint32_t v = 0; v < msi_count; ++v) {
            if ((msi_used_bitmap & (1ULL << v)) == 0u) {
                msi_used_bitmap |= (1ULL << v);
                if (out_vector) *out_vector = v;
                if (out_irq) *out_irq = msi_base_irq + v;
                if (out_doorbell) *out_doorbell = msi_doorbell_addr;
                return true;
            }
        }
        return false;
    }

    bool free_msi(uint32_t vector) {
        if (vector >= msi_count || (msi_used_bitmap & (1ULL << vector)) == 0u) return false;
        msi_used_bitmap &= ~(1ULL << vector);
        return true;
    }
};

} // namespace apple_silicon
