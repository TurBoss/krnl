// Shared PCI-to-PCI INTx bridge swizzling and ACPI _PRT IRQ routing for x86/x86_64
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hal/hal.h"
#include "acpi.h"

namespace hal::x86 {

template <typename PciRead32, typename IrqOfLine>
inline uint32_t pci_route_irq_acpi(const hal::AcpiInfo& acpi, PciRead32 pci_r32, IrqOfLine irq_of_line,
                                   uint8_t bus, uint8_t slot, uint8_t pin, uint8_t legacy_irq) {
    uint8_t cur_bus = bus;
    uint8_t cur_slot = slot;
    uint8_t cur_pin = pin;
    // Swizzle INTx across PCI-to-PCI / PCIe bridges up to bus 0 before consulting ACPI _PRT.
    for (int hops = 0; cur_bus > 0u && cur_pin >= 1u && cur_pin <= 4u && hops < 4; ++hops) {
        bool found = false;
        for (uint8_t pb = 0; pb < cur_bus && !found; ++pb) {
            for (uint8_t ps = 0; ps < 32u && !found; ++ps) {
                const uint32_t id0 = pci_r32(pb, ps, 0, 0x00);
                if ((id0 & 0xFFFFu) == 0xFFFFu || (id0 & 0xFFFFu) == 0x0000u) continue;
                const uint8_t hdr0 = static_cast<uint8_t>((pci_r32(pb, ps, 0, 0x0C) >> 16) & 0xFFu);
                const uint8_t mf = ((hdr0 & 0x80u) != 0) ? 8u : 1u;
                for (uint8_t pf = 0; pf < mf; ++pf) {
                    const uint32_t id = (pf == 0) ? id0 : pci_r32(pb, ps, pf, 0x00);
                    if ((id & 0xFFFFu) == 0xFFFFu || (id & 0xFFFFu) == 0x0000u) continue;
                    const uint8_t ht = static_cast<uint8_t>((pci_r32(pb, ps, pf, 0x0C) >> 16) & 0x7Fu);
                    if (ht != 1u) continue;
                    const uint32_t bus_reg = pci_r32(pb, ps, pf, 0x18);
                    const uint8_t sec_bus = static_cast<uint8_t>((bus_reg >> 8) & 0xFFu);
                    if (sec_bus == cur_bus) {
                        cur_pin = static_cast<uint8_t>(((cur_pin - 1u + cur_slot) & 3u) + 1u);
                        cur_bus = pb;
                        cur_slot = ps;
                        found = true;
                        break;
                    }
                }
            }
        }
        if (!found) break;
    }
    if (cur_bus == 0u) {
        uint32_t gsi = 0;
        if (hal::acpi_lookup_pci_gsi(acpi, cur_slot, cur_pin, &gsi)) {
            if (const hal::IrqId irq = irq_of_line(gsi)) return irq;
        }
    }
    return legacy_irq;
}

} // namespace hal::x86
