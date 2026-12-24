// AGP GART: Transmeta Efficeon north bridge
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers as Linux 7.3 drivers/char/agp/efficeon-agp.c documents them: Intel-like aperture control, and a directory
// of up to 64 leaf pages the bridge keeps on chip, loaded one by one through ATTPAGE 0xb8 (efficeon_create_gatt_table
// :193-235). Disable writes every directory slot without its present bit (efficeon_free_gatt_table :159-177).

#include "../agp.h"
#include "abi/ring.h"

namespace kern::agp {

namespace {

constexpr uint16_t kNbxcfg = 0x50, kAgpctrl = 0xb0, kApsize = 0xb4, kAttpage = 0xb8; // intel-agp.h:9-12, :54
constexpr uint32_t kDirSlots = 64, kPresent = 1u << 8;                               // :55-58

// efficeon_generic_sizes :76-82
constexpr SizeCode kSizes[] = {{256, 0}, {128, 32}, {64, 48}, {32, 56}};

int32_t eff_probe(Ctx& c) {
    const int32_t i = sizes(kSizes).find(c.rd16(kApsize)); // efficeon_fetch_size :89-108
    if (i < 0 || !c.bar[0]) return abi::kErrNoEnt;
    c.size_index = i;
    c.geo.aper_bus = c.bar[0];
    c.geo.aper_size = uint64_t{kSizes[i].mib} << 20;
    c.geo.entries = c.geo.table_entries = static_cast<uint32_t>(c.geo.aper_size / kPage);
    c.geo.dir = Dir::kOnChip;
    return 0;
}

// efficeon_create_gatt_table :193-235, then efficeon_configure :130-157
void eff_enable(const Ctx& c, const Tables& t) {
    for (uint32_t k = 0; k < t.nleaves && k < kDirSlots; ++k) c.wr(kAttpage, static_cast<uint32_t>(t.leaves[k]) | kPresent | k);
    c.wr(kAgpctrl, 0x2280);
    c.wr16(kNbxcfg, static_cast<uint16_t>((c.rd16(kNbxcfg) & ~(1u << 10)) | 1u << 9 | 1u << 11));
    c.wr8(0x92, 7, 0x0000ff00u); // ERRSTS + 1 (intel-agp.h:13), the low half W1C as well
}

// efficeon_tlbflush :110-115
void eff_flush(const Ctx& c) {
    c.wr(kAgpctrl, 0x2200);
    c.wr(kAgpctrl, 0x2280);
}

// efficeon_cleanup :117-128, efficeon_free_gatt_table :159-177
void eff_disable(const Ctx& c) {
    c.wr16(kNbxcfg, static_cast<uint16_t>(c.rd16(kNbxcfg) & ~(1u << 9)));
    for (uint32_t k = 0; k < kDirSlots; ++k) c.wr(kAttpage, k);
}

uint32_t eff_pte(uint64_t pa) { return static_cast<uint32_t>(pa) | 1u; } // efficeon_mask_memory :70-74

constexpr Ops kOps{.probe = eff_probe, .enable = eff_enable, .flush = eff_flush, .disable = eff_disable, .pte = eff_pte};

// agp_efficeon_pci_table :422-432, PCI_DEVICE_ID_EFFICEON include/linux/pci_ids.h
constexpr Chipset kRows[] = {
    {0x1279, 0x0060, "Efficeon", &kOps, nullptr, kBehindPort | kUnverified},
};

} // namespace

extern const Family kEfficeon{"efficeon", kRows, sizeof(kRows) / sizeof(kRows[0])};

} // namespace kern::agp
