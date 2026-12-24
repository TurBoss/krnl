// AGP GART: ServerWorks HE, LE and 0007 (the CNB20HE 0006 refused as Linux does)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers as Linux 7.3 drivers/char/agp/sworks-agp.c documents them: the aperture BAR and a register BAR on 00:00.0,
// the AGP capability and enable on function 1 (:472-481); a two-level table with the directory relative to the start
// of the aperture and a scratch directory behind the unused entries (serverworks_create_gatt_table :137-185). The size
// comes from the aperture BAR's size as enumerated, the value Linux reads back after writing the size mask
// (serverworks_fetch_size :200-233). Linux never turns translation off (serverworks_cleanup :311-314), so the kernel
// keeps the aperture closed after revoke. The AGP port is its own root bus, not behind a PCI-PCI bridge (UNVERIFIED).

#include "../agp.h"
#include "abi/ring.h"

namespace kern::agp {

namespace {

constexpr uint16_t kCaching = 0x4b, kAgpEnable = 0x60, kFeature = 0x68;                 // :15-20
constexpr uint32_t kGartCache = 0x02, kGattBase = 0x04, kCommand = 0x04, kDirFlush = 0x0c, kPostFlush = 0x14; // :25-29
constexpr uint32_t kSizeMask = 0xfe000000u;

// serverworks_sizes :386-395: the BAR size mask of each size
constexpr SizeCode kSizes[] = {{2048, 0x80000000u}, {1024, 0xc0000000u}, {512, 0xe0000000u}, {256, 0xf0000000u},
                               {128, 0xf8000000u},  {64, 0xfc000000u},   {32, 0xfe000000u}};

int32_t sw_probe(Ctx& c) {
    // the register BAR follows a 64-bit aperture BAR; neither above 4 GiB (agp_serverworks_probe :488-509)
    const uint32_t mm = (c.rd(0x10) & 4u) ? 2u : 1u;
    if (!c.bar[0] || !c.bar[mm] || (c.bar[0] | c.bar[mm]) >> 32 || !c.bar_size[0]) return abi::kErrNoEnt;
    const int32_t i = sizes(kSizes).find(static_cast<uint32_t>(~(c.bar_size[0] - 1u)) & kSizeMask);
    if (i < 0) return abi::kErrNoEnt;
    c.size_index = i;
    c.agp = {c.dev.bus, 0, 1};
    c.cap = find_cap(*c.hw, c.agp, kCapIdAgp);
    if (!c.cap) return abi::kErrNoEnt;
    read_version(c);
    c.regs = c.hw->map(c.bar[mm], kPage), c.regs_len = kPage;
    if (!c.regs) return abi::kErrNoMem;
    c.geo.aper_bus = c.bar[0];
    c.geo.aper_size = uint64_t{kSizes[i].mib} << 20;
    c.geo.entries = c.geo.table_entries = static_cast<uint32_t>(c.geo.aper_size / kPage);
    c.geo.dir = Dir::kMemRelative;
    return 0;
}

// serverworks_tlbflush :235-260, each wait limited to 3 s
void sw_flush(const Ctx& c) {
    c.mmio(kPostFlush, 1, 1);
    for (uint32_t us = 0; us < 3000000u && c.mmio(kPostFlush, 1) == 1; us += 10) c.hw->delay_us(10);
    c.mmio(kDirFlush, 4, 1);
    for (uint32_t us = 0; us < 3000000u && c.mmio(kDirFlush, 4) == 1; us += 10) c.hw->delay_us(10);
}

// serverworks_configure :262-309
void sw_enable(const Ctx& c, const Tables& t) {
    c.mmio(kGartCache, 1, 0xa);
    (void)c.mmio(kGartCache, 1);
    c.mmio(kGattBase, 4, static_cast<uint32_t>(t.table));
    (void)c.mmio(kGattBase, 4);
    c.mmio(kCommand, 2, (c.mmio(kCommand, 2) & ~7u) | 4u);
    (void)c.mmio(kCommand, 2);
    c.hw->cfg_write8(c.agp, kAgpEnable, static_cast<uint8_t>(cfg8(*c.hw, c.agp, kAgpEnable) | 1u), 0);
    sw_flush(c);
    c.wr8(kCaching, static_cast<uint8_t>(c.rd8(kCaching) & ~3u));
    c.wr8(kFeature, static_cast<uint8_t>(c.rd8(kFeature) | 1u << 6));
}

void sw_disable(const Ctx&) {}

// serverworks_agp_enable :397-417: no fast writes, bit 3 clear
uint32_t sw_command(const Ctx& c, uint32_t bridge_status, uint32_t dev_status, uint32_t allowed) {
    return negotiate(bridge_status, dev_status, allowed, c.mode3, c.errata) & ~(kFastWrite | kMode3);
}

uint32_t sw_pte(uint64_t pa) { return static_cast<uint32_t>(pa) | 1u; } // serverworks_masks :381-384, directory :158, :182

constexpr Ops kOps{.probe = sw_probe, .enable = sw_enable, .flush = sw_flush, .disable = sw_disable, .pte = sw_pte, .pde = sw_pte,
                   .command = sw_command, .keeps_translation = true};

// agp_serverworks_probe :456-462, IDs include/linux/pci_ids.h
constexpr uint32_t kRow = kPeerRoot | kUnverified;
constexpr Chipset kRows[] = {
    {0x1166, 0x0007, "0007", &kOps, nullptr, kRow},
    {0x1166, 0x0008, "HE", &kOps, nullptr, kRow},
    {0x1166, 0x0009, "LE", &kOps, nullptr, kRow},
};

} // namespace

extern const Family kServerWorks{"serverworks", kRows, sizeof(kRows) / sizeof(kRows[0])};

} // namespace kern::agp
