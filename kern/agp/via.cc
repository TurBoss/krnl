// AGP GART: VIA Apollo/KT/KM/PM/PT/P4 north bridges, AGP 2.0 and the AGP 3.0 register set
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers as Linux 7.3 drivers/char/agp/via-agp.c documents them. AGP 3.0 bridges (and KT400s with KT266 IDs,
// subsystem 3189, :259-268) use the 0x90 set unless AGPSEL 0xfd bit 1 keeps them in 2.0 mode (check_via_agp3 :229-237).
// Linux never turns translation off (via_cleanup :67-77, "it screws things up during reinitialization"), so neither
// does disable: the kernel keeps the aperture closed after revoke (Ops::keeps_translation).

#include "../agp.h"
#include "abi/ring.h"

namespace kern::agp {

namespace {

constexpr uint16_t kGartctrl = 0x80, kApsize = 0x84, kAttbase = 0x88;                // :15-17
constexpr uint16_t kAgp3Gartctrl = 0x90, kAgp3Apsize = 0x94, kAgp3Attbase = 0x98, kAgpSel = 0xfd; // :19-22
constexpr uint16_t kKt266 = 0x3099, kKt400 = 0x3189;                                    // pci_ids.h VIA_8367_0, VIA_8377_0

// via_generic_sizes :92-103
constexpr SizeCode kSizes[] = {{256, 0}, {128, 128}, {64, 192}, {32, 224}, {16, 240}, {8, 248}, {4, 252}, {2, 254}, {1, 255}};
// agp3_generic_sizes, the first 10 (num_aperture_sizes :174)
Sizes via3_sizes() {
    Sizes s = agp3_sizes();
    s.n = 10;
    return s;
}

void geometry(Ctx& c, uint32_t mib) {
    c.geo.aper_bus = c.bar[0];
    c.geo.aper_size = uint64_t{mib} << 20;
    c.geo.entries = c.geo.table_entries = static_cast<uint32_t>(c.geo.aper_size / kPage);
}

// via_configure :45-64
void via_enable(const Ctx& c, const Tables& t) {
    c.wr8(kApsize, static_cast<uint8_t>(kSizes[c.size_index].code));
    c.wr(kGartctrl, 0x0000000f);
    c.wr(kAttbase, (static_cast<uint32_t>(t.table) & 0xfffff000u) | 3u);
}

// via_tlbflush :80-89
void via_flush(const Ctx& c) {
    const uint32_t v = c.rd(kGartctrl);
    c.wr(kGartctrl, v | 0x80u);
    c.wr(kGartctrl, v & ~0x80u);
}

// via_cleanup :67-77: the size again, translation stays on
void via_disable(const Ctx& c) { c.wr8(kApsize, static_cast<uint8_t>(kSizes[c.size_index].code)); }

// via_cleanup_agp3 :151-157 writes the AGP 2.0 size register with the low byte of the AGP 3.0 size; left out
void none(const Ctx&) {}

// via_configure_agp3 :128-148
void via3_enable(const Ctx& c, const Tables& t) {
    c.wr(kAgp3Attbase, static_cast<uint32_t>(t.table) & 0xfffff000u);
    c.wr(kAgp3Gartctrl, c.rd(kAgp3Gartctrl) | 3u << 7); // GTLB and the aperture of the AGP 3.0 port
}

// via_tlbflush_agp3 :160-167
void via3_flush(const Ctx& c) {
    const uint32_t v = c.rd(kAgp3Gartctrl);
    c.wr(kAgp3Gartctrl, v & ~0x80u);
    c.wr(kAgp3Gartctrl, v);
}

uint32_t via_pte(uint64_t pa) { return static_cast<uint32_t>(pa); } // masks NULL (:181, :208)

int32_t via3_probe(Ctx& c) {
    const Sizes s = via3_sizes();
    const int32_t i = s.find(c.rd16(kAgp3Apsize) & 0xfffu); // via_fetch_size_agp3 :106-125
    if (i < 0 || !c.bar[0]) return abi::kErrNoEnt;
    c.size_index = i;
    geometry(c, s.v[i].mib);
    return 0;
}

constexpr Ops kAgp3{.probe = via3_probe, .enable = via3_enable, .flush = via3_flush, .disable = none, .pte = via_pte,
                    .keeps_translation = true};

int32_t via_probe(Ctx& c) {
    read_version(c);
    const bool kt400 = c.row->device == kKt266 && c.subsys_device == kKt400;
    if ((kt400 || c.major >= 3) && !(c.rd8(kAgpSel) & 2u)) { // agp_via_probe :259-273
        c.ops = &kAgp3;
        return via3_probe(c);
    }
    const int32_t i = sizes(kSizes).find(c.rd8(kApsize)); // via_fetch_size :24-42
    if (i < 0 || !c.bar[0]) return abi::kErrNoEnt;
    c.size_index = i;
    geometry(c, kSizes[i].mib);
    return 0;
}

constexpr Ops kOps{.probe = via_probe, .enable = via_enable, .flush = via_flush, .disable = via_disable, .pte = via_pte,
                   .keeps_translation = true};

// agp_via_pci_table :303-384 (VT3336 left out as Linux does, :368-378), IDs include/linux/pci_ids.h
constexpr uint32_t kRow = kBehindPort | kUnverified;
constexpr Chipset kRows[] = {
    {0x1106, 0x0597, "Apollo VP3", &kOps, nullptr, kRow},
    {0x1106, 0x0598, "Apollo MVP3", &kOps, nullptr, kRow},
    {0x1106, 0x0501, "Apollo MVP4", &kOps, nullptr, kRow},
    {0x1106, 0x0601, "Apollo ProMedia/PLE133Ta", &kOps, nullptr, kRow},
    {0x1106, 0x0691, "Apollo Pro 133", &kOps, nullptr, kRow},
    {0x1106, 0x0391, "KX133", &kOps, nullptr, kRow},
    {0x1106, 0x3091, "Pro 266", &kOps, nullptr, kRow},
    {0x1106, 0x3156, "Apollo Pro266", &kOps, nullptr, kRow},
    {0x1106, 0x3112, "KLE133", &kOps, nullptr, kRow},
    {0x1106, 0x0305, "Twister-K/KT133x/KM133", &kOps, nullptr, kRow},
    {0x1106, 0x3128, "P4X266", &kOps, nullptr, kRow},
    {0x1106, kKt266, "KT266/KY266x/KT333", &kOps, nullptr, kRow},
    {0x1106, 0x3101, "Pro266T", &kOps, nullptr, kRow},
    {0x1106, 0x3116, "PM266/KM266", &kOps, nullptr, kRow},
    {0x1106, 0x3123, "CLE266", &kOps, nullptr, kRow},
    {0x1106, kKt400, "KT400/KT400A/KT600", &kOps, nullptr, kRow},
    {0x1106, 0x0605, "ProSavage PM133/PL133/PN133", &kOps, nullptr, kRow},
    {0x1106, 0x3148, "P4M266x/P4N266", &kOps, nullptr, kRow},
    {0x1106, 0x3168, "PT800", &kOps, nullptr, kRow},
    {0x1106, 0x0198, "P4X600", &kOps, nullptr, kRow},
    {0x1106, 0x3205, "KM400/KM400A", &kOps, nullptr, kRow},
    {0x1106, 0x0258, "PT880", &kOps, nullptr, kRow},
    {0x1106, 0x0308, "PT880 Ultra", &kOps, nullptr, kRow},
    {0x1106, 0x3208, "PT890", &kOps, nullptr, kRow},
    {0x1106, 0x0259, "PM800/PN800/PM880/PN880", &kOps, nullptr, kRow},
    {0x1106, 0x0269, "KT880", &kOps, nullptr, kRow},
    {0x1106, 0xb198, "VT83xx/VT87xx/KTxxx/Px8xx", &kOps, nullptr, kRow},
    {0x1106, 0x0296, "P4M800", &kOps, nullptr, kRow},
    {0x1106, 0x0314, "VT3314", &kOps, nullptr, kRow},
    {0x1106, 0x0324, "CX700", &kOps, nullptr, kRow},
    {0x1106, 0x0327, "P4M890", &kOps, nullptr, kRow},
    {0x1106, 0x0364, "P4M900", &kOps, nullptr, kRow},
};

} // namespace

extern const Family kVia{"via", kRows, sizeof(kRows) / sizeof(kRows[0])};

} // namespace kern::agp
