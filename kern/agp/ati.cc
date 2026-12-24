// AGP GART: ATI IGP north bridges (RS100 to RS350)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers as Linux 7.3 drivers/char/agp/ati-agp.c documents them: a two-level table with the directory indexed by
// the bus address >> 22 (ati_create_gatt_table :332-397), the GART registers in memory BAR 1 (:16-25). Linux maps the
// table pages uncached (:56-79); the kernel writes them back from the caches instead (UNVERIFIED that the bridge does not
// snoop older lines). PCI_COMMAND bit 14 is set with a dword write as Linux does (ati_configure :229-230).

#include "../agp.h"
#include "abi/ring.h"

namespace kern::agp {

namespace {

constexpr uint32_t kFeature = 0x00, kBase = 0x04, kCacheCtrl = 0x0c; // in BAR 1

struct AtiRow {
    uint16_t apsize, agpmode; // :17-20, is_r200 :139-147
};
constexpr AtiRow kRs100{0xac, 0xb0}, kRs300{0xf8, 0xfc};

// ati_generic_sizes :28-37
constexpr SizeCode kSizes[] = {{2048, 0xc}, {1024, 0xa}, {512, 8}, {256, 6}, {128, 4}, {64, 2}, {32, 0}};

int32_t ati_probe(Ctx& c) {
    const AtiRow& p = c.param<AtiRow>();
    const int32_t i = sizes(kSizes).find(c.rd(p.apsize) & 0xeu); // ati_fetch_size :149-173
    if (i < 0 || !c.bar[0] || !c.bar[1]) return abi::kErrNoEnt;
    c.size_index = i;
    c.regs = c.hw->map(c.bar[1], kPage), c.regs_len = kPage;
    if (!c.regs) return abi::kErrNoMem;
    c.geo.aper_bus = c.bar[0];
    c.geo.aper_size = uint64_t{kSizes[i].mib} << 20;
    c.geo.entries = c.geo.table_entries = static_cast<uint32_t>(c.geo.aper_size / kPage);
    c.geo.dir = Dir::kMemAbsolute;
    return 0;
}

// ati_create_gatt_table :360-372 (size with translation on), then ati_configure :202-237
void ati_enable(const Ctx& c, const Tables& t) {
    const AtiRow& p = c.param<AtiRow>();
    c.wr(p.apsize, (c.rd(p.apsize) & ~0xeu) | kSizes[c.size_index].code | 1u);
    c.wr(p.agpmode, 0x20000);
    c.mmio(kFeature, 4, 0x60000);
    (void)c.mmio(kFeature, 4);
    c.wr(0x04, c.rd(0x04) | 1u << 14);
    c.mmio(kBase, 4, static_cast<uint32_t>(t.table));
    (void)c.mmio(kBase, 4);
}

// ati_tlbflush :175-179
void ati_flush(const Ctx& c) {
    c.mmio(kCacheCtrl, 4, 1);
    (void)c.mmio(kCacheCtrl, 4);
}

// ati_cleanup :181-199
void ati_disable(const Ctx& c) {
    const AtiRow& p = c.param<AtiRow>();
    c.wr(p.apsize, (c.rd(p.apsize) & ~0xfu) | kSizes[c.size_index].code);
}

uint32_t ati_pte(uint64_t pa) { return static_cast<uint32_t>(pa) | 1u; } // ati_generic_masks :39-42, directory :385

constexpr Ops kOps{.probe = ati_probe, .enable = ati_enable, .flush = ati_flush, .disable = ati_disable, .pte = ati_pte, .pde = ati_pte};

// ati_agp_device_ids :439-482, IDs include/linux/pci_ids.h
constexpr uint32_t kRow = kBehindPort | kUnverified;
constexpr Chipset kRows[] = {
    {0x1002, 0xcab0, "IGP320/M", &kOps, &kRs100, kRow},  {0x1002, 0xcab2, "IGP330/340/345/350/M", &kOps, &kRs100, kRow},
    {0x1002, 0xcbb2, "IGP345M", &kOps, &kRs100, kRow},   {0x1002, 0xcab3, "IGP7000/M", &kOps, &kRs100, kRow},
    {0x1002, 0x5830, "IGP9100/M", &kOps, &kRs300, kRow}, {0x1002, 0x5831, "IGP9100/M", &kOps, &kRs300, kRow},
    {0x1002, 0x5832, "IGP9100/M", &kOps, &kRs300, kRow}, {0x1002, 0x5833, "IGP9100/M", &kOps, &kRs300, kRow},
    {0x1002, 0x7831, "IGP9000/M", &kOps, &kRs300, kRow}, {0x1002, 0x7833, "IGP9100/M", &kOps, &kRs300, kRow},
};

} // namespace

extern const Family kAti{"ati", kRows, sizeof(kRows) / sizeof(kRows[0])};

} // namespace kern::agp
