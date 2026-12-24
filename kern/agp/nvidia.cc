// AGP GART: nVidia nForce and nForce2 (Athlon)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers as Linux 7.3 drivers/char/agp/nvidia-agp.c documents them, over four functions: 00:00.0 (APSIZE, GART
// enable), 00:00.1 (write-back cache), 00:00.2 (aperture window, eight directory slots of 64 KiB), 00:1e.0 (the AGP
// bridge's window). Apertures under 64 MiB still take a 64 KiB directory and use only the part their alignment selects
// (:135-140). The aperture's IORR on every Athlon is set as Linux does (nvidia_init_iorr :66-104), each CPU's previous
// IORR and SYSCFG saved before and put back on disable (UNVERIFIED). The bridge forgets entries when 33 aperture pages are read twice (:262-291),
// through a kernel-only mapping.

#include "../agp.h"
#include "abi/ring.h"

namespace kern::agp {

namespace {

constexpr uint16_t kApsize = 0x80, kWbc = 0xf0, kGartCtrl = 0xd0, kApBase2 = 0xd8, kApLimit2 = 0xdc, kAttbase = 0xe0; // :18-23
constexpr uint16_t kApBase3 = 0x50, kApLimit3 = 0x54;                                                                    // :24-25
constexpr uint32_t kSyscfg = 0xc0010010u, kIorrBase0 = 0xc0010016u, kIorrMask0 = 0xc0010017u, kIorrs = 2;               // :61-64
constexpr uint32_t kFlushPages = 33, kDirBytes = 64u << 10;

struct NvRow {
    uint32_t wbc_mask; // agp_nvidia_probe :366-379
};
constexpr NvRow kNforce{0x00010000u}, kNforce2{0x80000000u};

// nvidia_generic_sizes :294-302
constexpr SizeCode kSizes[] = {{512, 0}, {256, 8}, {128, 12}, {64, 14}, {32, 15}};

struct NvState {
    Bdf dev1, dev2, dev3;
    uint32_t iorr;   // IORR the aperture takes
    uint32_t ncpus;  // CPUs with saved values in c.saved: IORR base, IORR mask, SYSCFG each
};

uint32_t apbase(const Ctx& c) { return static_cast<uint32_t>(c.geo.aper_bus); }

// nvidia_init_iorr :66-104: the IORR with the aperture's base, else the last free one, as the first CPU has them
bool pick_iorr(Ctx& c) {
    NvState& s = c.state<NvState>();
    const uint32_t base = apbase(c);
    uint32_t pick = kIorrs, free = kIorrs;
    for (uint32_t i = 0; i < kIorrs && pick == kIorrs; ++i) {
        uint64_t b = 0, m = 0;
        if (!c.hw->msr(0, kIorrBase0 + 2u * i, &b, false) || !c.hw->msr(0, kIorrMask0 + 2u * i, &m, false)) return false;
        if ((b & 0xfffff000u) == (base & 0xfffff000u)) pick = i;
        else if (!(m & 0x800u)) free = i;
    }
    s.iorr = pick == kIorrs ? free : pick;
    return s.iorr < kIorrs;
}

// The saved values back on the first n CPUs
void restore_iorr(const Ctx& c, uint32_t n) {
    const NvState& s = c.state<NvState>();
    for (uint32_t k = 0; k < n; ++k) {
        uint64_t v[3] = {c.saved[3 * k], c.saved[3 * k + 1], c.saved[3 * k + 2]};
        (void)c.hw->msr(k, kIorrBase0 + 2u * s.iorr, &v[0], true);
        (void)c.hw->msr(k, kIorrMask0 + 2u * s.iorr, &v[1], true);
        (void)c.hw->msr(k, kSyscfg, &v[2], true);
    }
}

// Each CPU's IORR and SYSCFG saved, then the same aperture IORR on every CPU (UNVERIFIED); a CPU that refuses puts all
// back and refuses the enable
int32_t nv_claim(Ctx& c) {
    NvState& s = c.state<NvState>();
    const uint32_t n = c.hw->cpu_count();
    c.saved_bytes = size_t{n} * 3u * sizeof(uint64_t);
    c.saved = n && c.hw->alloc ? static_cast<uint64_t*>(c.hw->alloc(c.saved_bytes)) : nullptr;
    if (!c.saved) return abi::kErrNoMem;
    for (uint32_t k = 0; k < n; ++k)
        if (!c.hw->msr(k, kIorrBase0 + 2u * s.iorr, &c.saved[3 * k], false) || !c.hw->msr(k, kIorrMask0 + 2u * s.iorr, &c.saved[3 * k + 1], false) ||
            !c.hw->msr(k, kSyscfg, &c.saved[3 * k + 2], false))
            return abi::kErrNotImpl;
    const uint32_t base = apbase(c), size = static_cast<uint32_t>(c.geo.aper_size);
    for (uint32_t k = 0; k < n; ++k) {
        uint64_t b = (base & ~0xfffu) | 0x18u, m = uint64_t{0xf} << 32 | ((~(size - 1u)) & 0xfffff000u) | 0x800u;
        uint64_t sys = c.saved[3 * k + 2] | 0x00100000u;
        if (!c.hw->msr(k, kIorrBase0 + 2u * s.iorr, &b, true) || !c.hw->msr(k, kIorrMask0 + 2u * s.iorr, &m, true) ||
            !c.hw->msr(k, kSyscfg, &sys, true)) {
            restore_iorr(c, n);
            return abi::kErrIo;
        }
    }
    s.ncpus = n;
    return 0;
}

void nv_unclaim(const Ctx& c) { restore_iorr(c, c.state<NvState>().ncpus); }

int32_t nv_probe(Ctx& c) {
    NvState& s = c.state<NvState>();
    s.dev1 = {c.dev.bus, 0, 1}, s.dev2 = {c.dev.bus, 0, 2}, s.dev3 = {c.dev.bus, 30, 0}; // :343-354
    uint16_t v = 0, d = 0;
    if (!c.hw->present(s.dev1, &v, &d) || !c.hw->present(s.dev2, &v, &d) || !c.hw->present(s.dev3, &v, &d)) return abi::kErrNoEnt;
    if (!c.hw->msr || !c.hw->cpu_count) return abi::kErrNotImpl; // the IORR needs the Athlon's MSRs
    const int32_t i = sizes(kSizes).find(c.rd8(kApsize) & 0x0fu); // nvidia_fetch_size :39-59
    if (i < 0 || !c.bar[0] || c.bar[0] >> 32) return abi::kErrNoEnt;
    c.size_index = i;
    const uint32_t mib = kSizes[i].mib;
    c.geo.aper_bus = c.bar[0];
    c.geo.aper_size = uint64_t{mib} << 20;
    c.geo.entries = static_cast<uint32_t>(c.geo.aper_size / kPage);
    c.geo.table_entries = mib < 64 ? kDirBytes / 4u : c.geo.entries;
    c.geo.first = mib < 64 ? static_cast<uint32_t>((c.bar[0] & ((64u << 20) - 1u) & ~((uint64_t{mib} << 20) - 1u)) / kPage) : 0;
    s.iorr = kIorrs, s.ncpus = 0;
    if (!pick_iorr(c)) return abi::kErrBusy;
    c.aper_map = c.hw->map(c.bar[0], kFlushPages * kPage), c.aper_map_len = kFlushPages * kPage;
    return c.aper_map ? 0 : abi::kErrNoMem;
}

// nvidia_configure :106-165
void nv_enable(const Ctx& c, const Tables& t) {
    const NvState& s = c.state<NvState>();
    const uint32_t base = apbase(c), limit = base + static_cast<uint32_t>(c.geo.aper_size) - 1u;
    c.hw->cfg_write(s.dev2, kApBase2, base);
    c.hw->cfg_write(s.dev2, kApLimit2, limit);
    c.hw->cfg_write(s.dev3, kApBase3, base);
    c.hw->cfg_write(s.dev3, kApLimit3, limit);
    const uint32_t dirs = kSizes[c.size_index].mib < 64 ? 1u : kSizes[c.size_index].mib / 64u;
    for (uint32_t i = 0; i < 8; ++i)
        c.hw->cfg_write(s.dev2, static_cast<uint16_t>(kAttbase + 4u * i), (static_cast<uint32_t>(t.table) + (i % dirs) * kDirBytes) | 1u);
    c.hw->cfg_write(s.dev2, kGartCtrl, c.hw->cfg_read(s.dev2, kGartCtrl) | 0x11u);
    c.wr(kApsize, c.rd(kApsize) | 0x100u);
}

// nvidia_tlbflush :262-291: the write-back cache with a 3 s limit, then the aperture reads
void nv_flush(const Ctx& c) {
    const NvState& s = c.state<NvState>();
    const uint32_t mask = c.param<NvRow>().wbc_mask;
    c.hw->cfg_write(s.dev1, kWbc, c.hw->cfg_read(s.dev1, kWbc) | mask);
    for (uint32_t us = 0; us < 3000000u && (c.hw->cfg_read(s.dev1, kWbc) & mask); us += 10) c.hw->delay_us(10);
    for (uint32_t pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < kFlushPages; ++i) (void)c.hw->mmio_read(c.aper_map + i * kPage, 4);
}

// nvidia_cleanup :167-191; nv_unclaim then puts the IORR and SYSCFG back
void nv_disable(const Ctx& c) {
    const NvState& s = c.state<NvState>();
    c.wr(kApsize, c.rd(kApsize) & ~0x100u);
    c.hw->cfg_write(s.dev2, kGartCtrl, c.hw->cfg_read(s.dev2, kGartCtrl) & ~0x11u);
}

uint32_t nv_pte(uint64_t pa) { return static_cast<uint32_t>(pa) | 1u; } // nvidia_generic_masks :305-308

constexpr Ops kOps{.probe = nv_probe, .enable = nv_enable, .flush = nv_flush, .disable = nv_disable, .pte = nv_pte, .claim = nv_claim,
                   .unclaim = nv_unclaim};

// agp_nvidia_pci_table :416-434, IDs include/linux/pci_ids.h
constexpr Chipset kRows[] = {
    {0x10de, 0x01a4, "nForce", &kOps, &kNforce, kBehindPort | kUnverified},
    {0x10de, 0x01e0, "nForce2", &kOps, &kNforce2, kBehindPort | kUnverified},
};

} // namespace

extern const Family kNvidia{"nvidia", kRows, sizeof(kRows) / sizeof(kRows[0])};

} // namespace kern::agp
