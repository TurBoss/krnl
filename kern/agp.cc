// AGP GART chipsets and AGP 2.0 mode negotiation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Register use as Linux 7.3 drivers/char/agp documents it: intel-agp.c intel_configure/intel_tlbflush/intel_cleanup for
// the 440LX/BX/GX, generic.c agp_collect_device_status/agp_v2_parse_one for the command.

#include "agp.h"

namespace kern::agp {

namespace {

// Intel 82443LX/BX/GX: NBXCFG, ERRCMD/ERRSTS, AGPCTRL, APSIZE (kept as the firmware set it), ATTBASE
constexpr uint16_t kNbxcfg = 0x50, kErrors = 0x90, kAgpctrl = 0xb0, kAttbase = 0xb8;
constexpr uint32_t kNbxAperAccess = 1u << 9, kNbxBit10 = 1u << 10, kAgpctrlOn = 0x2280, kGtlb = 1u << 7;

void intel_enable(const hal::HalOps& hal, const Bridge& b, hal::PhysAddr table) {
    hal.pci_write32(b.bus, b.slot, b.func, kAttbase, static_cast<uint32_t>(table));
    hal.pci_write32(b.bus, b.slot, b.func, kAgpctrl, kAgpctrlOn);
    const uint32_t nbx = hal.pci_read32(b.bus, b.slot, b.func, kNbxcfg);
    hal.pci_write32(b.bus, b.slot, b.func, kNbxcfg, (nbx & ~kNbxBit10) | kNbxAperAccess);
    // 7 into ERRSTS bits 15:8 clears them; the low byte, written back, clears what it has set
    const uint32_t err = hal.pci_read32(b.bus, b.slot, b.func, kErrors);
    hal.pci_write32(b.bus, b.slot, b.func, kErrors, (err & ~0x00ff0000u) | 7u << 16);
}

void intel_flush(const hal::HalOps& hal, const Bridge& b) {
    hal.pci_write32(b.bus, b.slot, b.func, kAgpctrl, kAgpctrlOn & ~kGtlb);
    hal.pci_write32(b.bus, b.slot, b.func, kAgpctrl, kAgpctrlOn);
}

void intel_disable(const hal::HalOps& hal, const Bridge& b) {
    const uint32_t ctrl = hal.pci_read32(b.bus, b.slot, b.func, kAgpctrl);
    hal.pci_write32(b.bus, b.slot, b.func, kAgpctrl, ctrl & ~kGtlb);
    const uint32_t nbx = hal.pci_read32(b.bus, b.slot, b.func, kNbxcfg);
    hal.pci_write32(b.bus, b.slot, b.func, kNbxcfg, nbx & ~kNbxAperAccess);
    hal.pci_write32(b.bus, b.slot, b.func, kAttbase, 0);
}

// intel_generic_masks (intel-agp.c:409-412)
uint32_t intel_pte(hal::PhysAddr page) { return static_cast<uint32_t>(page) | 0x17u; }

constexpr Ops kIntel440{intel_enable, intel_flush, intel_disable, intel_pte, 1ull << 32};

constexpr Chipset kChipsets[] = {
    {0x8086, 0x7180, "440LX", &kIntel440},
    {0x8086, 0x7190, "440BX", &kIntel440},
    {0x8086, 0x71a0, "440GX", &kIntel440},
};

} // namespace

const Chipset* chipset(uint16_t vendor, uint16_t device) {
    for (const Chipset& c : kChipsets)
        if (c.vendor == vendor && c.device == device) return &c;
    return nullptr;
}

uint32_t command(uint32_t bridge_status, uint32_t dev_status, uint32_t allowed) {
    uint32_t bridge_rates = bridge_status & kRates;
    // bridges that report only their highest rate (agp_v2_parse_one)
    if (bridge_rates == 4u) bridge_rates = 7u;
    else if (bridge_rates == 2u) bridge_rates = 3u;
    const uint32_t opt = allowed ? allowed : ~0u, rates = bridge_rates & dev_status & opt & kRates;
    if (!rates) return 0;
    uint32_t c = (rates & 4u ? 4u : rates & 2u ? 2u : 1u) | kEnable;
    c |= bridge_status & dev_status & opt & (kSideBand | kFastWrite);
    const uint32_t rq_bridge = bridge_status >> kRqShift, rq_dev = dev_status >> kRqShift;
    return c | (rq_bridge < rq_dev ? rq_bridge : rq_dev) << kRqShift;
}

} // namespace kern::agp
