// AGP GART: chipset lookup over the families of this architecture, AGP 2.0/3.0 mode negotiation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Negotiation as Linux 7.3 drivers/char/agp/generic.c documents it (agp_collect_device_status :721-764,
// agp_v2_parse_one :479-575, agp_v3_parse_one :582-710, agp_generic_enable :804-847), with one difference: the
// caller's mode only restricts what both ends support, so 0 asks for the best and the request queue is not limited by
// it. Families build as Linux 7.3 drivers/char/agp/Kconfig gates them: X86_32 only, X86, PPC_PMAC.

#include "agp.h"
#include "abi/ring.h"

namespace kern::agp {

#if defined(__i386__) || defined(__x86_64__)
extern const Family kIntel, kSis, kVia, kAmd64;
#endif
#if defined(__powerpc__)
extern const Family kUniNorth;
#endif
#if defined(__i386__)
extern const Family kAli, kAmdK7, kAti, kEfficeon, kNvidia, kServerWorks;
#endif

namespace {

constexpr const Family* kFamilies[] = {
#if defined(__i386__) || defined(__x86_64__)
    &kIntel, &kSis, &kVia, &kAmd64,
#endif
#if defined(__powerpc__)
    &kUniNorth,
#endif
#if defined(__i386__)
    &kAli, &kAmdK7, &kAti, &kEfficeon, &kNvidia, &kServerWorks,
#endif
    nullptr,
};

// agp3_generic_sizes :1401-1414
constexpr SizeCode kAgp3Sizes[] = {{4096, 0x000}, {2048, 0x800}, {1024, 0xc00}, {512, 0xe00}, {256, 0xf00}, {128, 0xf20},
                                   {64, 0xf30},   {32, 0xf38},   {16, 0xf3c},   {8, 0xf3e},   {4, 0xf3f}};

} // namespace

const Family* const* families(uint32_t* n) {
    *n = sizeof(kFamilies) / sizeof(kFamilies[0]) - 1u;
    return kFamilies;
}

const Chipset* chipset(uint16_t vendor, uint16_t device) {
    for (const Family* const* f = kFamilies; *f; ++f)
        for (uint32_t i = 0; i < (*f)->n; ++i)
            if ((*f)->rows[i].vendor == vendor && (*f)->rows[i].device == device) return &(*f)->rows[i];
    return nullptr;
}

void read_version(Ctx& c) {
    if (!c.major) {
        const uint32_t hdr = c.hw->cfg_read(c.agp, c.cap);
        c.major = static_cast<uint8_t>(hdr >> 20 & 0xfu), c.minor = static_cast<uint8_t>(hdr >> 16 & 0xfu);
    }
    c.mode3 = (c.hw->cfg_read(c.agp, static_cast<uint16_t>(c.cap + kCapStatus)) & kMode3) != 0;
}

uint8_t find_cap(const Hw& hw, Bdf d, uint8_t id) {
    if (!(hw.cfg_read(d, 4) >> 16 & 0x10u)) return 0; // capability list in the status register
    uint8_t cp = static_cast<uint8_t>(hw.cfg_read(d, 0x34) & 0xfcu);
    for (int hops = 0; hops < 48 && cp >= 0x40u; ++hops) {
        const uint32_t w = hw.cfg_read(d, cp);
        if ((w & 0xffu) == id) return cp;
        cp = static_cast<uint8_t>(w >> 8 & 0xfcu);
    }
    return 0;
}

Sizes agp3_sizes() { return sizes(kAgp3Sizes); }

int32_t agp3_probe(Ctx& c) {
    const int32_t i = sizes(kAgp3Sizes).find(cfg16(*c.hw, c.agp, static_cast<uint16_t>(c.cap + kCapApSize)));
    if (i < 0 || !c.bar[0]) return abi::kErrNoEnt;
    c.size_index = i;
    c.geo.aper_bus = c.bar[0];
    c.geo.aper_size = uint64_t{kAgp3Sizes[i].mib} << 20;
    c.geo.entries = c.geo.table_entries = static_cast<uint32_t>(c.geo.aper_size / kPage);
    return 0;
}

void agp3_enable(const Ctx& c, const Tables& t) {
    c.hw->cfg_write16(c.agp, static_cast<uint16_t>(c.cap + kCapApSize), static_cast<uint16_t>(kAgp3Sizes[c.size_index].code), 0);
    c.hw->cfg_write(c.agp, static_cast<uint16_t>(c.cap + kCapGartLo), static_cast<uint32_t>(t.table));
    const uint16_t ctrl = static_cast<uint16_t>(c.cap + kCapCtrl);
    c.hw->cfg_write(c.agp, ctrl, c.hw->cfg_read(c.agp, ctrl) | kCtrlAperture | kCtrlGtlb);
}

void agp3_flush(const Ctx& c) {
    const uint16_t ctrl = static_cast<uint16_t>(c.cap + kCapCtrl);
    const uint32_t v = c.hw->cfg_read(c.agp, ctrl);
    c.hw->cfg_write(c.agp, ctrl, v & ~kCtrlGtlb);
    c.hw->cfg_write(c.agp, ctrl, v);
}

void agp3_disable(const Ctx& c) {
    const uint16_t ctrl = static_cast<uint16_t>(c.cap + kCapCtrl);
    c.hw->cfg_write(c.agp, ctrl, c.hw->cfg_read(c.agp, ctrl) & ~kCtrlAperture);
}

uint32_t negotiate(uint32_t bridge_status, uint32_t dev_status, uint32_t allowed, bool mode3, uint32_t errata) {
    const uint32_t opt = allowed ? allowed : ~0u;
    uint32_t bridge_rates = bridge_status & kRates;
    if (!mode3 && bridge_rates == 4u) bridge_rates = 7u; // bridges that report only their highest rate
    else if (!mode3 && bridge_rates == 2u) bridge_rates = 3u;
    const uint32_t rates = bridge_rates & dev_status & opt & (mode3 ? 3u : kRates); // AGP 3.0: 4x bit 0, 8x bit 1
    if (!rates) return 0;
    uint32_t rate = mode3 ? (rates & 2u ? 2u : 1u) : (rates & 4u ? 4u : rates & 2u ? 2u : 1u);
    if (errata & kErr1x) rate = 1u;
    uint32_t c = rate | (mode3 ? kSideBand : bridge_status & dev_status & opt & kSideBand); // AGP 3.0 always uses side band
    if (errata & kErrSideBand) c &= ~kSideBand;
    if ((mode3 || rate != 1u) && !(errata & kErrFastWrite)) c |= bridge_status & dev_status & opt & kFastWrite;
    if (mode3) {
        const uint32_t ab = bridge_status & kArqsz, ad = dev_status & kArqsz, cb = bridge_status & kCal, cd = dev_status & kCal;
        c |= (ab > ad ? ab : ad) | (cb < cd ? cb : cd);
    }
    const uint32_t rq_bridge = bridge_status >> kRqShift, rq_dev = dev_status >> kRqShift;
    return c | (rq_bridge < rq_dev ? rq_bridge : rq_dev) << kRqShift;
}

uint32_t command(const Ctx& c, uint32_t bridge_status, uint32_t dev_status, uint32_t allowed) {
    return c.ops->command ? c.ops->command(c, bridge_status, dev_status, allowed)
                          : negotiate(bridge_status, dev_status, allowed, c.mode3, c.errata);
}

void write_command(const Ctx& c, Bdf dev, uint8_t dev_cap, uint32_t cmd) {
    if (c.major >= 3 && !c.mode3) {
        const uint16_t ctrl = static_cast<uint16_t>(c.cap + kCapCtrl);
        c.hw->cfg_write(c.agp, ctrl, c.hw->cfg_read(c.agp, ctrl) | kCtrlNoCal);
        cmd &= ~kCal;
    }
    if (c.ops->set_command) c.ops->set_command(c, cmd);
    else c.hw->cfg_write(c.agp, static_cast<uint16_t>(c.cap + kCapCommand), cmd);
    c.hw->cfg_write(dev, static_cast<uint16_t>(dev_cap + kCapCommand), cmd);
    if (c.ops->commanded) c.ops->commanded(c);
}

} // namespace kern::agp
