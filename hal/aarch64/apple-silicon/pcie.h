// Apple Silicon PCIe Root Complex (apple,pcie): ECAM, port bring-up, RID->SID, MSI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace apple_silicon {

// Per-port Apple PCIe Root Complex register offsets
inline constexpr uint32_t kPortLtssmCtl = 0x0080u;
inline constexpr uint32_t kPortIntStat  = 0x0100u;
inline constexpr uint32_t kPortIntMsk   = 0x0104u;
inline constexpr uint32_t kPortLinkSts  = 0x0208u;
inline constexpr uint32_t kPortAppClk   = 0x0800u;
inline constexpr uint32_t kPortStatus   = 0x0804u;
inline constexpr uint32_t kPortRid2Sid  = 0x0828u; // + 4 * slot_idx

// Port register bits
inline constexpr uint32_t kPortLtssmEnable = 1u << 0;
inline constexpr uint32_t kPortLinkUp      = 1u << 0;
inline constexpr uint32_t kPortAppClkEn    = 1u << 0;
inline constexpr uint32_t kPortAppClkCgDis = 1u << 8;
inline constexpr uint32_t kPortStatusReady = 1u << 0;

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
        uintptr_t base        = 0;
        bool      link_up     = false;
        uint32_t  rid2sid_cap = 16u;
        uint64_t  rid2sid_used = 0; // Allocation bitmap for up to 64 slots
        uint16_t  rid_table[kMaxRid2Sid]{};
    };

    uintptr_t ecam_base         = 0;
    uint8_t   bus_start         = 0;
    uint32_t  bus_count         = 0;
    uintptr_t rc_base           = 0;
    Port      ports[kMaxPorts]{};
    size_t    port_count        = 0;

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

    void init(uintptr_t ecam_va, uint32_t buses, uintptr_t rc_va = 0, uint8_t start_bus = 0) {
        ecam_base = ecam_va;
        bus_start = start_bus;
        bus_count = buses > 256u ? 256u : buses;
        rc_base = rc_va;
        port_count = 0;
        msi_used_bitmap = 0;
    }

    bool add_port(uintptr_t port_va, uint32_t rid2sid_entries = 16u) {
        if (!port_va || port_count >= kMaxPorts) return false;
        Port& p = ports[port_count++];
        p = Port{};
        p.base = port_va;
        p.rid2sid_cap = (rid2sid_entries > 0u && rid2sid_entries <= kMaxRid2Sid) ? rid2sid_entries : 16u;
        return true;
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

    bool bring_up_port(size_t port_idx, uint32_t max_polls = 100000u) {
        if (port_idx >= port_count || !ports[port_idx].base) return false;
        Port& p = ports[port_idx];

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
