// AGP GART: AMD-751 (Irongate), AMD-761 and AMD-760MP system controllers of the Athlon
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers as Linux 7.3 drivers/char/agp/amd-k7-agp.c documents them: a two-level table, the directory indexed by the
// bus address >> 22 (:116-121, :156-160), the GART registers in memory BAR 1 (:15-22).

#include "../agp.h"
#include "abi/ring.h"

namespace kern::agp {

namespace {

constexpr uint16_t kApsize = 0xac, kModecntl = 0xb0, kModecntl2 = 0xb2;
constexpr uint32_t kGartEnable = 0x02, kAttbase = 0x04, kTlbFlush = 0x0c; // in BAR 1

struct K7Row {
    Sizes sizes;
};

// amd_irongate_sizes :347-356
constexpr SizeCode kSizes[] = {{2048, 0xc}, {1024, 0xa}, {512, 8}, {256, 6}, {128, 4}, {64, 2}, {32, 0}};
constexpr K7Row kK7{sizes(kSizes)};

int32_t k7_probe(Ctx& c) {
    const K7Row& p = c.param<K7Row>();
    c.size_index = p.sizes.find(c.rd(kApsize) & 0xeu); // amd_irongate_fetch_size :184-204
    if (c.size_index < 0 || !c.bar[0] || !c.bar[1]) return abi::kErrNoEnt;
    c.regs = c.hw->map(c.bar[1], kPage), c.regs_len = kPage;
    if (!c.regs) return abi::kErrNoMem;
    c.geo.aper_bus = c.bar[0];
    c.geo.aper_size = uint64_t{p.sizes.v[c.size_index].mib} << 20;
    c.geo.entries = c.geo.table_entries = static_cast<uint32_t>(c.geo.aper_size / kPage);
    c.geo.dir = Dir::kMemAbsolute;
    // 751 erratum 20 with nVidia cards (:411-436), 761 B0/B1 errata 44-46 (:438-451)
    if (c.row->device == 0x7006 && c.display_vendor == 0x10de) c.errata |= kErr1x;
    if (c.row->device == 0x700e && (c.rev == 0x10 || c.rev == 0x11)) c.errata |= kErrFastWrite | kErrSideBand | kErr1x;
    return 0;
}

// amd_irongate_configure :206-248
void k7_enable(const Ctx& c, const Tables& t) {
    c.mmio(kAttbase, 4, static_cast<uint32_t>(t.table));
    (void)c.mmio(kAttbase, 4);
    c.wr8(kModecntl, 0x80); // sync
    c.wr8(kModecntl2, 0x00); // indexing mode
    c.mmio(kGartEnable, 2, c.mmio(kGartEnable, 2) | 4u);
    (void)c.mmio(kGartEnable, 2);
    c.wr(kApsize, (c.rd(kApsize) & ~0xeu) | c.param<K7Row>().sizes.v[c.size_index].code | 1u);
    c.mmio(kTlbFlush, 4, 1);
    (void)c.mmio(kTlbFlush, 4);
}

// amd_irongate_tlbflush :278-282
void k7_flush(const Ctx& c) {
    c.mmio(kTlbFlush, 4, 1);
    (void)c.mmio(kTlbFlush, 4);
}

// amd_irongate_cleanup :250-268
void k7_disable(const Ctx& c) {
    c.mmio(kGartEnable, 2, c.mmio(kGartEnable, 2) & ~4u);
    (void)c.mmio(kGartEnable, 2);
    c.wr(kApsize, (c.rd(kApsize) & ~0xfu) | c.param<K7Row>().sizes.v[c.size_index].code);
}

// amd_irongate_masks :358-361; directory entries :157
uint32_t k7_pte(uint64_t pa) { return static_cast<uint32_t>(pa) | 1u; }

constexpr Ops kOps{.probe = k7_probe, .enable = k7_enable, .flush = k7_flush, .disable = k7_disable, .pte = k7_pte, .pde = k7_pte};

// agp_amdk7_pci_table :475-504
constexpr Chipset kRows[] = {
    {0x1022, 0x7006, "Irongate", &kOps, &kK7, kBehindPort | kUnverified},
    {0x1022, 0x700e, "761", &kOps, &kK7, kBehindPort | kUnverified},
    {0x1022, 0x700c, "760MP", &kOps, &kK7, kBehindPort | kUnverified},
};

} // namespace

extern const Family kAmdK7{"amd-k7", kRows, sizeof(kRows) / sizeof(kRows[0])};

} // namespace kern::agp
