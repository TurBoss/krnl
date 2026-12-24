// AGP GART: ALi M1541 (Aladdin V) and the M16xx AGP chipsets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers as Linux 7.3 drivers/char/agp/ali-agp.c documents them. Linux leaves free M1541 entries at 0; here they
// point at the scratch page as on every chipset. The M1541 caches memory in the chipset: each table page and each
// bound page goes through its flush register (m1541_cache_flush :126-142, m1541_alloc_page :144-157,
// m1541_destroy_page :170-186), with the old address bits kept as Linux writes them (UNVERIFIED).

#include "../agp.h"
#include "abi/ring.h"

namespace kern::agp {

namespace {

constexpr uint16_t kTlbctrl = 0xc0, kAttbase = 0xbc, kTagctrl = 0xc4, kCacheFlush = 0xd0; // :13-19
constexpr uint32_t kFlushAddr = 0xfffff000u, kFlushEn = 0x100u;

struct AliRow {
    Sizes sizes;
};

// ali_generic_sizes :191-200
constexpr SizeCode kSizes[] = {{256, 10}, {128, 9}, {64, 8}, {32, 7}, {16, 6}, {8, 4}, {4, 3}};
constexpr AliRow kAli{sizes(kSizes)};

uint32_t code(const Ctx& c) { return c.param<AliRow>().sizes.v[c.size_index].code; }

int32_t ali_probe(Ctx& c) {
    const AliRow& p = c.param<AliRow>();
    c.size_index = p.sizes.find(c.rd(kAttbase) & 0xfu); // ali_fetch_size :21-41
    if (c.size_index < 0 || !c.bar[0]) return abi::kErrNoEnt;
    c.geo.aper_bus = c.bar[0];
    c.geo.aper_size = uint64_t{p.sizes.v[c.size_index].mib} << 20;
    c.geo.entries = c.geo.table_entries = static_cast<uint32_t>(c.geo.aper_size / kPage);
    return 0;
}

// ali_configure :70-123
void ali_enable(const Ctx& c, const Tables& t) {
    c.wr(kAttbase, (c.rd(kAttbase) & 0xff0u) | (static_cast<uint32_t>(t.table) & 0xfffff000u) | (code(c) & 0xfu));
    c.wr(kTlbctrl, (c.rd(kTlbctrl) & 0xffffff00u) | 0x10u);
    c.wr(kTlbctrl, c.rd(kTlbctrl) & 0xffffff7fu); // TLB on
}

// ali_tlbflush :43-51
void ali_flush(const Ctx& c) { c.wr(kTagctrl, (c.rd(kTlbctrl) & 0xfffffff0u) | 3u); }

// ali_cleanup :53-68: tags cleared, the table address gone
void ali_disable(const Ctx& c) {
    c.wr(kTagctrl, (c.rd(kTlbctrl) & 0xffffff00u) | 3u);
    c.wr(kAttbase, (c.rd(kAttbase) & 0xff0u) | code(c));
}

void m1541_page_sync(const Ctx& c, uint64_t pa) {
    c.wr(kCacheFlush, (c.rd(kCacheFlush) & kFlushAddr) | static_cast<uint32_t>(pa) | kFlushEn);
}

// masks NULL (:213, :237): the entry is the address
uint32_t ali_pte(uint64_t pa) { return static_cast<uint32_t>(pa); }
uint64_t ali_pa(uint32_t pte) { return pte & ~0xfffu; }

constexpr Ops kOps{.probe = ali_probe, .enable = ali_enable, .flush = ali_flush, .disable = ali_disable, .pte = ali_pte};
constexpr Ops kM1541{.probe = ali_probe, .enable = ali_enable, .flush = ali_flush, .disable = ali_disable, .pte = ali_pte, .page_sync = m1541_page_sync,
                     .pa = ali_pa};

// ali_agp_device_ids :252-300; the hidden id of the M1621 (:337-358) only changes the name Linux prints
constexpr Chipset kRows[] = {
    {0x10b9, 0x1541, "M1541", &kM1541, &kAli, kBehindPort | kUnverified},
    {0x10b9, 0x1621, "M1621", &kOps, &kAli, kBehindPort | kUnverified},
    {0x10b9, 0x1631, "M1631", &kOps, &kAli, kBehindPort | kUnverified},
    {0x10b9, 0x1632, "M1632", &kOps, &kAli, kBehindPort | kUnverified},
    {0x10b9, 0x1641, "M1641", &kOps, &kAli, kBehindPort | kUnverified},
    {0x10b9, 0x1644, "M1644", &kOps, &kAli, kBehindPort | kUnverified},
    {0x10b9, 0x1647, "M1647", &kOps, &kAli, kBehindPort | kUnverified},
    {0x10b9, 0x1651, "M1651", &kOps, &kAli, kBehindPort | kUnverified},
    {0x10b9, 0x1671, "M1671", &kOps, &kAli, kBehindPort | kUnverified},
    {0x10b9, 0x1681, "M1681", &kOps, &kAli, kBehindPort | kUnverified},
    {0x10b9, 0x1683, "M1683", &kOps, &kAli, kBehindPort | kUnverified},
};

} // namespace

extern const Family kAli{"ali", kRows, sizeof(kRows) / sizeof(kRows[0])};

} // namespace kern::agp
