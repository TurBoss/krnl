// AGP GART: Apple UniNorth, Pangea, Intrepid2 and U3 host bridges of the PowerMac G4 and G5
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers as Linux 7.3 documents them: drivers/char/agp/uninorth-agp.c with arch/powerpc/include/asm/uninorth.h:
// 27-42. One table at bus address 0 that the CPU does not see (cant_use_aperture), 256 MiB as Linux's default
// (:34, :62-65); UniNorth entries little-endian, U3 entries a page number in CPU byte order. The revision is the
// "device-rev" of the uni-n or u3 node (agp_uninorth_probe :628-643), 0 without a device tree as in Linux: ppc32
// mac99 has none yet and runs with revision 0 (2x reset as in Linux) and, unlike Linux, without 4x as on 0x21. U3 or
// not comes from the device ID. The DART (IOMMU) of the U3 is not touched.

#include "../agp.h"
#include "abi/ring.h"

namespace kern::agp {

namespace {

constexpr uint16_t kGartBase = 0x8c, kAgpBase = 0x90, kGartCtrl = 0x94, kDummyPage = 0xa4; // uninorth.h:27-31
constexpr uint32_t kInval = 1, kGartOn = 0x100, k2xReset = 0x10000, kPerfRd = 0x80000;     // uninorth.h:34-40
constexpr uint32_t kDefaultMib = 256;

struct UniRow {
    bool u3;
};
constexpr UniRow kUni{false}, kU3{true};

struct UniState {
    uint32_t rev;
    bool known; // device-rev found in the device tree
};

// uninorth_sizes :482-491, u3_sizes :497-507: the size code is MiB / 4
constexpr SizeCode kSizes[] = {{256, 64}, {128, 32}, {64, 16}, {32, 8}, {16, 4}, {8, 2}, {4, 1}};
constexpr SizeCode kU3Sizes[] = {{512, 128}, {256, 64}, {128, 32}, {64, 16}, {32, 8}, {16, 4}, {8, 2}, {4, 1}};

bool u3(const Ctx& c) { return c.param<UniRow>().u3; }
Sizes uni_sizes(const Ctx& c) { return u3(c) ? sizes(kU3Sizes) : sizes(kSizes); }
uint32_t ctrl(const Ctx& c) { return kGartOn | (u3(c) ? kPerfRd : 0u); }

// uninorth_tlbflush :74-90; with reset as Linux's flush without memory, on revisions up to 3.0
void flush_reset(const Ctx& c, bool reset) {
    c.wr(kGartCtrl, ctrl(c) | kInval);
    c.wr(kGartCtrl, ctrl(c));
    if (reset && c.state<UniState>().rev <= 0x30) {
        c.wr(kGartCtrl, ctrl(c) | k2xReset);
        c.wr(kGartCtrl, ctrl(c));
    }
}

void uni_flush(const Ctx& c) { flush_reset(c, false); }

int32_t uni_probe(Ctx& c) {
    const uint32_t rev = c.hw->platform_rev ? c.hw->platform_rev(u3(c) ? "u3" : "uni-n") : ~0u;
    c.state<UniState>().rev = rev == ~0u ? 0 : rev & 0x3fu;
    c.state<UniState>().known = rev != ~0u;
    c.size_index = uni_sizes(c).find(kDefaultMib / 4u);
    c.geo.aper_bus = 0, c.geo.cpu_view = false;
    c.geo.aper_size = uint64_t{kDefaultMib} << 20;
    c.geo.entries = c.geo.table_entries = static_cast<uint32_t>(c.geo.aper_size / kPage);
    // UniNorth: table and pages by 32-bit address; U3: four more table address bits in AGP_BASE, a 31-bit page number
    c.geo.table_reach = u3(c) ? 1ull << 36 : 1ull << 32;
    c.geo.page_reach = u3(c) ? 1ull << 43 : 1ull << 32;
    c.errata |= kErrFastWrite; // AGP_ERRATA_FASTWRITES :662
    read_version(c);
    if (c.state<UniState>().rev < 0x30) c.mode3 = false; // uninorth_agp_enable :273-279: AGP 3.0 only from U3 on
    return 0;
}

// uninorth_configure :111-148
void uni_enable(const Ctx& c, const Tables& t) {
    c.wr(kGartBase, (static_cast<uint32_t>(t.table) & 0xfffff000u) | uni_sizes(c).v[c.size_index].code);
    c.wr(kAgpBase, u3(c) ? static_cast<uint32_t>(t.table >> 32) & 0xfu : 0u);
    if (u3(c)) c.wr(kDummyPage, static_cast<uint32_t>(t.scratch >> 12));
    flush_reset(c, true);
}

// uninorth_cleanup :92-109
void uni_disable(const Ctx& c) {
    if (!(c.rd(kGartCtrl) & kGartOn)) return;
    c.wr(kGartCtrl, c.rd(kGartCtrl) | kInval);
    c.wr(kGartCtrl, 0);
    if (c.state<UniState>().rev <= 0x30) {
        c.wr(kGartCtrl, k2xReset);
        c.wr(kGartCtrl, 0);
    }
}

// uninorth_agp_enable :240-256: no 4x on revision 0x21 (Darwin) nor with the revision unknown, request depth at most 7
// on U3 1.0-2.3
uint32_t uni_command(const Ctx& c, uint32_t bridge_status, uint32_t dev_status, uint32_t allowed) {
    const uint32_t rev = c.state<UniState>().rev;
    if ((rev == 0x21 || !c.state<UniState>().known) && !c.mode3) bridge_status &= ~4u;
    uint32_t cmd = negotiate(bridge_status, dev_status, allowed, c.mode3, c.errata);
    if (rev >= 0x30 && rev <= 0x33 && (cmd >> kRqShift) > 7u) cmd = (cmd & ~kRq) | 7u << kRqShift;
    return cmd;
}

// uninorth_agp_enable :258-271: flushed with reset first, then the bridge's command until it reads back enabled
void uni_set_command(const Ctx& c, uint32_t cmd) {
    flush_reset(c, true);
    const uint16_t reg = static_cast<uint16_t>(c.cap + kCapCommand);
    for (uint32_t i = 0; i < 1000; ++i) {
        c.hw->cfg_write(c.agp, reg, cmd);
        if (!(cmd & kEnable) || (c.hw->cfg_read(c.agp, reg) & kEnable)) break;
    }
}

// uninorth_agp_enable :281: flushed with reset again after the device's command
void uni_commanded(const Ctx& c) { flush_reset(c, true); }

// uninorth_insert_memory :186-191
uint32_t uni_pte(uint64_t pa) { return (static_cast<uint32_t>(pa) & 0xfffff000u) | 1u; }
uint32_t u3_pte(uint64_t pa) { return static_cast<uint32_t>(pa >> 12) | 0x80000000u; }

constexpr Ops kUniOps{.probe = uni_probe, .enable = uni_enable, .flush = uni_flush, .disable = uni_disable, .pte = uni_pte,
                      .command = uni_command, .set_command = uni_set_command, .commanded = uni_commanded, .order = Order::kLittle};
constexpr Ops kU3Ops{.probe = uni_probe, .enable = uni_enable, .flush = uni_flush, .disable = uni_disable, .pte = u3_pte,
                     .command = uni_command, .set_command = uni_set_command, .commanded = uni_commanded, .order = Order::kBig};

// uninorth_agp_device_ids :565-598, IDs include/linux/pci_ids.h
constexpr Chipset kRows[] = {
    {0x106b, 0x0020, "UniNorth", &kUniOps, &kUni, kSameBus | kUnverified},
    {0x106b, 0x0027, "UniNorth/Pangea", &kUniOps, &kUni, kSameBus | kUnverified},
    {0x106b, 0x002d, "UniNorth 1.5", &kUniOps, &kUni, kSameBus | kUnverified},
    {0x106b, 0x0034, "UniNorth 2", &kUniOps, &kUni, kSameBus | kUnverified},
    {0x106b, 0x004b, "U3", &kU3Ops, &kU3, kSameBus | kUnverified},
    {0x106b, 0x0058, "U3L", &kU3Ops, &kU3, kSameBus | kUnverified},
    {0x106b, 0x0059, "U3H", &kU3Ops, &kU3, kSameBus | kUnverified},
    {0x106b, 0x0066, "UniNorth/Intrepid2", &kUniOps, &kUni, kSameBus | kUnverified},
};

} // namespace

extern const Family kUniNorth{"uninorth", kRows, sizeof(kRows) / sizeof(kRows[0])};

} // namespace kern::agp
