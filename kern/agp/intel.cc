// AGP GART: Intel 440LX/BX/GX and the AGP bridges of the i8xx/E7x05 memory controller hubs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers as Linux 7.3 drivers/char/agp/intel-agp.c and intel-agp.h document them. The integrated graphics GTT of
// intel-gtt.c (i810 to Ironlake) is no AGP bridge: the GPU drivers own it, and kBehindPort refuses a device on bus 0.
// The firmware's aperture size stays (Linux writes the size it read back, intel_configure :124). As Linux, the E7205/
// E7505 use the 0xb0/0xb4/0xb8 registers, not the INTEL_I7505_* ones intel-agp.h:110-116 defines (UNVERIFIED).
// The 440BX follows its datasheet, 82443BX Host Bridge Datasheet 290633-001 (April 1998), and spec update 290639-006.

#include "../agp.h"
#include "abi/ring.h"

namespace kern::agp {

namespace {

constexpr uint16_t kNbxcfg = 0x50, kAgpctrl = 0xb0, kApsize = 0xb4, kAttbase = 0xb8; // intel-agp.h:9-13
constexpr uint32_t kAccessBit = 1u << 9, kGtlb = 1u << 7;
constexpr uint16_t kPgpol = 0x78; // 82443BX §3.3.25

enum class Flush : uint8_t { k440, k8xx, kNone };

struct IntelRow {
    Sizes sizes;
    uint8_t apsize_bytes, apsize_mask;
    uint16_t enable_reg; // the aperture access bit: word 0x50 bit 9 or byte 0x51 bit 1, the same bit
    uint8_t enable_bytes;
    bool clear_bit10;
    uint32_t agpctrl; // at enable
    uint16_t err_reg; // 0: none
    uint8_t err_bytes;
    uint16_t err_val;
    uint32_t err_w1c; // W1C bits of the dword around err_reg outside it
    Flush flush;
    uint32_t attbase_keep;  // reserved ATTBASE bits that stay; those above bit 11 keep the tables below them
    bool gtlb_only = false; // enable changes AGPCTRL bit 7 only, the other bits stay as the firmware set them
    bool bx_errata = false; // 82443BX stepping errata
};

// intel_generic_sizes :431-440, intel_8xx_sizes :420-429, intel_815_sizes :414-418, intel_830mp_sizes :442-448
constexpr SizeCode kGenericSizes[] = {{256, 0}, {128, 32}, {64, 48}, {32, 56}, {16, 60}, {8, 62}, {4, 63}};
constexpr SizeCode k815Sizes[] = {{64, 0}, {32, 8}};
constexpr SizeCode k830Sizes[] = {{256, 0}, {128, 32}, {64, 48}, {32, 56}};

// 440LX/GX: intel_configure :116-143 (ERRSTS + 1: byte 0x92; byte 0x91, the low half of ERRSTS, clears on 1)
constexpr IntelRow k440{sizes(kGenericSizes), 2, 0xff, kNbxcfg, 2, true, 0x2280, 0x92, 1, 7, 0x0000ff00u, Flush::k440, 0};
// 82443BX: byte APSIZE bits 5:0 (§3.3.35); AGPCTRL bit 7 only, 0x2280 sets bit 13 without 15: illegal (§3.3.33-34);
// ATTBASE bits 11:0 reserved (§3.3.36); NBXCFG bits 9/10 (§3.3.14); byte 0x92: ERRSTS 15:8, AGP bits 8-10 (§3.3.30)
constexpr IntelRow k440bx{sizes(kGenericSizes), 1, 0x3f, kNbxcfg, 2, true, 0, 0x92, 1, 7, 0x0000ff00u, Flush::k8xx, 0xfffu,
                          true, true};
// intel_815_configure :145-184: APCONT byte 0x51, no ERRSTS, ATTBASE bits 31:29 reserved (intel-agp.h:74)
constexpr IntelRow k815{sizes(k815Sizes), 1, 0x08, 0x51, 1, false, 0, 0, 0, 0, 0, Flush::k8xx, 0xe0000000u};
// intel_820_configure :205-233, intel_820_tlbflush :186-189
constexpr IntelRow k820{sizes(kGenericSizes), 1, 0xff, 0x51, 1, false, 0, 0xc8, 2, 0x001c, 0, Flush::kNone, 0};
// intel_840_configure :235-261
constexpr IntelRow k840{sizes(kGenericSizes), 1, 0xff, kNbxcfg, 2, false, 0, 0xc8, 2, 0xc000, 0, Flush::k8xx, 0};
// intel_845_configure :263-295
constexpr IntelRow k845{sizes(kGenericSizes), 1, 0xff, 0x51, 1, false, 0, 0xc8, 2, 0x001c, 0, Flush::k8xx, 0};
// intel_850_configure :297-323
constexpr IntelRow k850{sizes(kGenericSizes), 1, 0xff, kNbxcfg, 2, false, 0, 0xc8, 2, 0x001c, 0, Flush::k8xx, 0};
// intel_860_configure :325-351
constexpr IntelRow k860{sizes(kGenericSizes), 1, 0xff, kNbxcfg, 2, false, 0, 0xc8, 2, 0xf700, 0, Flush::k8xx, 0};
// intel_830mp_configure :353-379, ERRSTS at 0x92 (intel-agp.h:22)
constexpr IntelRow k830{sizes(k830Sizes), 1, 0xff, kNbxcfg, 2, false, 0, 0x92, 2, 0x001c, 0, Flush::k8xx, 0};
// intel_7505_configure :381-406
constexpr IntelRow k7505{sizes(kGenericSizes), 1, 0xff, kNbxcfg, 2, false, 0, 0, 0, 0, 0, Flush::k8xx, 0};

void set(const Ctx& c, uint16_t reg, uint8_t bytes, uint32_t v, uint32_t w1c) {
    if (bytes == 1) c.wr8(reg, static_cast<uint8_t>(v), w1c);
    else if (bytes == 2) c.wr16(reg, static_cast<uint16_t>(v), w1c);
    else c.wr(reg, v);
}

uint32_t get(const Ctx& c, uint16_t reg, uint8_t bytes) { return bytes == 1 ? c.rd8(reg) : bytes == 2 ? c.rd16(reg) : c.rd(reg); }

int32_t intel_probe(Ctx& c) {
    const IntelRow& p = c.param<IntelRow>();
    c.size_index = p.sizes.find(get(c, kApsize, p.apsize_bytes) & p.apsize_mask); // intel_fetch_size :17-35, :55-73
    if (c.size_index < 0 || !c.bar[0]) return abi::kErrNoEnt;
    // A-0 erratum 3 (spec update p.38): AGP cycles corrupt data with selective auto precharge on (PGPOL bit 4); the
    // firmware has to clear it, DRAM registers may not change while DRAM runs (clarification 6, p.43)
    if (p.bx_errata && c.rev == 0 && (c.rd8(kPgpol) & 0x10u)) return abi::kErrNotImpl;
    c.geo.aper_bus = c.bar[0];
    c.geo.aper_size = uint64_t{p.sizes.v[c.size_index].mib} << 20;
    c.geo.entries = c.geo.table_entries = static_cast<uint32_t>(c.geo.aper_size / kPage);
    if (p.attbase_keep >> 12) c.geo.table_reach = uint64_t{~p.attbase_keep | 0xfffu} + 1u;
    return 0;
}

void intel_enable(const Ctx& c, const Tables& t) {
    const IntelRow& p = c.param<IntelRow>();
    // GTLB off flushes entries an earlier table left (§3.3.34)
    if (p.gtlb_only) c.wr(kAgpctrl, c.rd(kAgpctrl) & ~kGtlb);
    c.wr(kAttbase, (c.rd(kAttbase) & p.attbase_keep) | static_cast<uint32_t>(t.table));
    c.wr(kAgpctrl, p.gtlb_only ? c.rd(kAgpctrl) | kGtlb : p.agpctrl);
    const uint32_t bit = p.enable_bytes == 1 ? kAccessBit >> 8 : kAccessBit;
    uint32_t en = get(c, p.enable_reg, p.enable_bytes) | bit;
    if (p.clear_bit10) en &= ~(1u << 10);
    set(c, p.enable_reg, p.enable_bytes, en, 0);
    if (p.err_reg) set(c, p.err_reg, p.err_bytes, p.err_val, p.err_w1c);
}

void intel_flush(const Ctx& c) {
    const IntelRow& p = c.param<IntelRow>();
    if (p.flush == Flush::k440) { // intel_tlbflush :75-79
        c.wr(kAgpctrl, 0x2200);
        c.wr(kAgpctrl, 0x2280);
    } else if (p.flush == Flush::k8xx) { // intel_8xx_tlbflush :82-89
        c.wr(kAgpctrl, c.rd(kAgpctrl) & ~kGtlb);
        c.wr(kAgpctrl, c.rd(kAgpctrl) | kGtlb);
    }
}

// intel_cleanup :92-101, intel_8xx_cleanup :104-113: the access bit off; then GTLB off and the table address gone
void intel_disable(const Ctx& c) {
    const IntelRow& p = c.param<IntelRow>();
    c.wr16(kNbxcfg, static_cast<uint16_t>(c.rd16(kNbxcfg) & ~kAccessBit));
    c.wr(kAgpctrl, c.rd(kAgpctrl) & ~kGtlb);
    c.wr(kAttbase, c.rd(kAttbase) & p.attbase_keep);
}

// intel_generic_masks :409-412
uint32_t intel_pte(uint64_t pa) { return static_cast<uint32_t>(pa) | 0x17u; }

constexpr Ops kOps{.probe = intel_probe, .enable = intel_enable, .flush = intel_flush, .disable = intel_disable, .pte = intel_pte};

// intel_agp_chipsets :701-722, IDs include/linux/pci_ids.h
constexpr Chipset kRows[] = {
    {0x8086, 0x7180, "440LX", &kOps, &k440, kBehindPort | kUnverified},
    {0x8086, 0x7190, "440BX", &kOps, &k440bx, kBehindPort},
    {0x8086, 0x71a0, "440GX", &kOps, &k440, kBehindPort | kUnverified},
    {0x8086, 0x1130, "i815", &kOps, &k815, kBehindPort | kUnverified},
    {0x8086, 0x2500, "i820", &kOps, &k820, kBehindPort | kUnverified},
    {0x8086, 0x2501, "i820", &kOps, &k820, kBehindPort | kUnverified},
    {0x8086, 0x3575, "830M", &kOps, &k830, kBehindPort | kUnverified},
    {0x8086, 0x1a21, "i840", &kOps, &k840, kBehindPort | kUnverified},
    {0x8086, 0x1a30, "i845", &kOps, &k845, kBehindPort | kUnverified},
    {0x8086, 0x2560, "845G", &kOps, &k845, kBehindPort | kUnverified},
    {0x8086, 0x2530, "i850", &kOps, &k850, kBehindPort | kUnverified},
    {0x8086, 0x358c, "854", &kOps, &k845, kBehindPort | kUnverified},
    {0x8086, 0x3340, "855PM", &kOps, &k845, kBehindPort | kUnverified},
    {0x8086, 0x3580, "855GM", &kOps, &k845, kBehindPort | kUnverified},
    {0x8086, 0x2531, "i860", &kOps, &k860, kBehindPort | kUnverified},
    {0x8086, 0x2570, "865", &kOps, &k845, kBehindPort | kUnverified},
    {0x8086, 0x2578, "i875", &kOps, &k845, kBehindPort | kUnverified},
    {0x8086, 0x2550, "E7505", &kOps, &k7505, kBehindPort | kUnverified},
    {0x8086, 0x255d, "E7205", &kOps, &k7505, kBehindPort | kUnverified},
};

} // namespace

extern const Family kIntel{"intel", kRows, sizeof(kRows) / sizeof(kRows[0])};

} // namespace kern::agp
