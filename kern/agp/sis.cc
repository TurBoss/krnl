// AGP GART: SiS 5591/530/540/550/6xx/7xx north bridges
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers as Linux 7.3 drivers/char/agp/sis-agp.c documents them. Bridges that report AGP 3.5 or later use the
// registers of the AGP 3.0 capability (sis_get_driver :156-179, agp3 ops in kern/agp.cc). The 648 and 746 need 10 ms
// after the bridge's command changes before the card is programmed (sis_delayed_enable :75-109).

#include "../agp.h"
#include "abi/ring.h"

namespace kern::agp {

namespace {

constexpr uint16_t kAttbase = 0x90, kApsize = 0x94, kTlbCtrl = 0x97, kTlbFlush = 0x98; // :12-15

// sis_generic_sizes :111-120: bits 1:0 enable the aperture, bit 2 is ignored when matching (sis_fetch_size :23-44)
constexpr SizeCode kSizes[] = {{256, 99}, {128, 83}, {64, 67}, {32, 51}, {16, 35}, {8, 19}, {4, 3}};

void delayed_command(const Ctx& c, uint32_t cmd) {
    c.hw->cfg_write(c.agp, static_cast<uint16_t>(c.cap + kCapCommand), cmd);
    c.hw->delay_us(10000);
}

uint32_t sis_pte(uint64_t pa) { return static_cast<uint32_t>(pa); } // masks NULL (:133)

constexpr Ops kAgp3{.probe = agp3_probe, .enable = agp3_enable, .flush = agp3_flush, .disable = agp3_disable, .pte = sis_pte};
constexpr Ops kAgp3Delayed{.probe = agp3_probe, .enable = agp3_enable, .flush = agp3_flush, .disable = agp3_disable, .pte = sis_pte,
                           .set_command = delayed_command};

int32_t sis_probe(Ctx& c) {
    read_version(c);
    if (c.major == 3 && c.minor >= 5) {
        c.ops = c.ops->set_command ? &kAgp3Delayed : &kAgp3;
        return agp3_probe(c);
    }
    const uint32_t v = c.rd8(kApsize);
    for (uint32_t i = 0; i < sizeof(kSizes) / sizeof(kSizes[0]); ++i)
        if ((v & ~7u) == (kSizes[i].code & ~7u) && c.bar[0]) {
            c.size_index = static_cast<int32_t>(i);
            c.geo.aper_bus = c.bar[0];
            c.geo.aper_size = uint64_t{kSizes[i].mib} << 20;
            c.geo.entries = c.geo.table_entries = static_cast<uint32_t>(c.geo.aper_size / kPage);
            return 0;
        }
    return abi::kErrNoEnt;
}

// sis_configure :51-64
void sis_enable(const Ctx& c, const Tables& t) {
    c.wr8(kTlbCtrl, 0x05);
    c.wr(kAttbase, static_cast<uint32_t>(t.table));
    c.wr8(kApsize, static_cast<uint8_t>(kSizes[c.size_index].code));
}

void sis_flush(const Ctx& c) { c.wr8(kTlbFlush, 0x02); } // sis_tlbflush :46-49

// sis_cleanup :66-73: the size without its enable bits
void sis_disable(const Ctx& c) { c.wr8(kApsize, static_cast<uint8_t>(kSizes[c.size_index].code & ~3u)); }

constexpr Ops kOps{.probe = sis_probe, .enable = sis_enable, .flush = sis_flush, .disable = sis_disable, .pte = sis_pte};
constexpr Ops kDelayed{.probe = sis_probe, .enable = sis_enable, .flush = sis_flush, .disable = sis_disable, .pte = sis_pte,
                       .set_command = delayed_command};

// agp_sis_pci_table :225-403, sis_broken_chipsets :150-154, IDs include/linux/pci_ids.h and :17-18
constexpr uint32_t kRow = kBehindPort | kUnverified;
constexpr Chipset kRows[] = {
    {0x1039, 0x5591, "5591", &kOps, nullptr, kRow}, {0x1039, 0x0530, "530", &kOps, nullptr, kRow},
    {0x1039, 0x0540, "540", &kOps, nullptr, kRow},  {0x1039, 0x0550, "550", &kOps, nullptr, kRow},
    {0x1039, 0x0620, "620", &kOps, nullptr, kRow},  {0x1039, 0x0630, "630", &kOps, nullptr, kRow},
    {0x1039, 0x0635, "635", &kOps, nullptr, kRow},  {0x1039, 0x0645, "645", &kOps, nullptr, kRow},
    {0x1039, 0x0646, "646", &kOps, nullptr, kRow},  {0x1039, 0x0648, "648", &kDelayed, nullptr, kRow},
    {0x1039, 0x0650, "650", &kOps, nullptr, kRow},  {0x1039, 0x0651, "651", &kOps, nullptr, kRow},
    {0x1039, 0x0655, "655", &kOps, nullptr, kRow},  {0x1039, 0x0661, "661", &kOps, nullptr, kRow},
    {0x1039, 0x0662, "662", &kOps, nullptr, kRow},  {0x1039, 0x0671, "671", &kOps, nullptr, kRow},
    {0x1039, 0x0730, "730", &kOps, nullptr, kRow},  {0x1039, 0x0735, "735", &kOps, nullptr, kRow},
    {0x1039, 0x0740, "740", &kOps, nullptr, kRow},  {0x1039, 0x0741, "741", &kOps, nullptr, kRow},
    {0x1039, 0x0745, "745", &kOps, nullptr, kRow},  {0x1039, 0x0746, "746", &kDelayed, nullptr, kRow},
};

} // namespace

extern const Family kSis{"sis", kRows, sizeof(kRows) / sizeof(kRows[0])};

} // namespace kern::agp
