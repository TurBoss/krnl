// AGP GART: the on-CPU GART of AMD K8 (Athlon 64, Opteron) and families 10h/15h with the AGP bridges of their chipsets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers as Linux 7.3 documents them: the GART sits in function 3 of every node's northbridge (arch/x86/include/asm/
// gart.h:13-31, arch/x86/kernel/amd_nb.c:22-39); the AGP bridge only carries the capability and, on nForce3 and ULi,
// copies of the aperture (drivers/char/agp/amd64-agp.c). Every node gets the same aperture, the same table and the same
// flush. The kernel uses this GART for AGP only: one that already translates at probe (firmware, an IOMMU use of it)
// is refused, and nothing else programs it. claim saves each node's aperture, table and flush word; unclaim puts them
// back after disable.

#include "../agp.h"
#include "abi/ring.h"

namespace kern::agp {

namespace {

constexpr uint16_t kApCtl = 0x90, kApBase = 0x94, kTableBase = 0x98, kCacheCtl = 0x9c; // gart.h:27-31
constexpr uint32_t kGartEn = 1, kDisCpu = 1u << 4, kDisIo = 1u << 5, kDisTlbWalkProbe = 1u << 6, kInvGart = 1; // gart.h:17-25
constexpr uint8_t kNodeSlot = 0x18, kMaxNodes = 8;     // amd_nb_bus_dev_ranges amd_nb.c:34-39: bus 0, devices 0x18-0x1f
constexpr uint32_t kSavedPerNode = 4;                  // aperture control, aperture base, table base, flush word
constexpr uint64_t k32M = 32ull << 20, k4G = 1ull << 32;

enum class Shadow : uint8_t { kNone, kNforce3, kUli };

struct K8Row {
    Shadow shadow;
};
constexpr K8Row kPlain{Shadow::kNone}, kNforce3{Shadow::kNforce3}, kUli{Shadow::kUli};

struct K8State {
    uint32_t nodes, order, shadow_code;
    uint64_t base;
};

// amd64_aperture_sizes :103-112: the order in bits 3:1 of the aperture control
constexpr SizeCode kSizes[] = {{32, 0}, {64, 2}, {128, 4}, {256, 6}, {512, 8}, {1024, 10}, {2048, 12}};
// nforce3_sizes :441-448, uli_sizes :380-389 (the sizes a K8 aperture can have)
constexpr SizeCode kNforce3Sizes[] = {{512, 0}, {256, 8}, {128, 0xc}, {64, 0xe}, {32, 0xf}};
constexpr SizeCode kUliSizes[] = {{256, 10}, {128, 9}, {64, 8}, {32, 7}};

Bdf node(uint32_t i) { return {0, static_cast<uint8_t>(kNodeSlot + i), 3}; }

// amd_nb_misc_ids amd_nb.c:22-32 with a GART (amd_gart_present nb.h:51-62: K8, 10h, 15h models 00h-0fh)
bool nb_misc(const Hw& hw, Bdf d) {
    uint16_t v = 0, dev = 0;
    return hw.present(d, &v, &dev) && v == 0x1022 && (dev == 0x1103 || dev == 0x1203 || dev == 0x1603);
}

// aperture_valid gart.h:91-111; the kernel refuses an aperture over usable RAM for every chipset
bool valid(uint64_t base, uint64_t size) { return base && base + size <= k4G && size >= k32M; }

uint32_t code_of(const SizeCode* v, uint32_t n, uint64_t size) {
    for (uint32_t i = 0; i < n; ++i)
        if (uint64_t{v[i].mib} << 20 == size) return v[i].code;
    return ~0u;
}

int32_t k8_probe(Ctx& c) {
    K8State& s = c.state<K8State>();
    s = K8State{};
    while (s.nodes < kMaxNodes && nb_misc(*c.hw, node(s.nodes))) ++s.nodes;
    if (!s.nodes) return abi::kErrNoEnt;
    for (uint32_t i = 0; i < s.nodes; ++i)
        if (c.hw->cfg_read(node(i), kApCtl) & kGartEn) return abi::kErrBusy;
    // fix_northbridge :271-324: the northbridge's aperture unless the bridge's is valid and larger
    const uint32_t nb_order = c.hw->cfg_read(node(0), kApCtl) >> 1 & 7u;
    const uint64_t nb_base = uint64_t{c.hw->cfg_read(node(0), kApBase) & 0x7fffu} << 25;
    const uint16_t apsize = cfg16(*c.hw, c.agp, static_cast<uint16_t>(c.cap + kCapApSize));
    int32_t order = -1;
    if (apsize != 0xffffu) {
        uint16_t a = apsize & 0xfffu;
        if (a & 0xffu) a |= 0xf00u;
        order = 7 - __builtin_popcount(a);
        if (order >= 0 && c.bar[0] + (k32M << order) > k4G) order = static_cast<int32_t>(nb_order);
    }
    if ((apsize == 0xffffu || static_cast<int32_t>(nb_order) >= order) && valid(nb_base, k32M << nb_order)) {
        s.base = nb_base, s.order = nb_order;
    } else if (apsize != 0xffffu && order >= 0 && valid(c.bar[0], k32M << order)) {
        s.base = c.bar[0], s.order = static_cast<uint32_t>(order);
    } else {
        return abi::kErrNoEnt;
    }
    const uint64_t size = k32M << s.order;
    // nforce3_agp_init :452-511 (the AGP bridge's partner at device 11), uli_agp_init :390-438 (at device 0; every ALi
    // bridge, agp_amd64_probe :562-568)
    const Shadow sh = c.param<K8Row>().shadow;
    if (sh != Shadow::kNone) {
        uint16_t v = 0, dev = 0;
        if (!c.hw->present({c.dev.bus, static_cast<uint8_t>(sh == Shadow::kNforce3 ? 11 : 0), 0}, &v, &dev)) return abi::kErrNoEnt;
        s.shadow_code = sh == Shadow::kNforce3 ? code_of(kNforce3Sizes, 5, size) : code_of(kUliSizes, 4, size);
        if (s.shadow_code == ~0u) return abi::kErrNoEnt;
    }
    c.size_index = sizes(kSizes).find(s.order << 1);
    c.geo.aper_bus = s.base, c.geo.aper_size = size;
    c.geo.entries = c.geo.table_entries = static_cast<uint32_t>(size / kPage);
    c.geo.table_reach = c.geo.page_reach = 1ull << 40;
    // amd8151_init :352-377: before B2 the 8151 reports AGP 3.5 and is 3.0
    read_version(c);
    if (c.row->device == 0x7454 && c.rev < 0x13 && c.major == 3) c.minor = 0;
    return 0;
}

int32_t k8_claim(Ctx& c) {
    const K8State& s = c.state<K8State>();
    if (!c.hw->alloc) return abi::kErrNotImpl;
    c.saved_bytes = size_t{s.nodes} * kSavedPerNode * sizeof(uint64_t);
    c.saved = static_cast<uint64_t*>(c.hw->alloc(c.saved_bytes));
    if (!c.saved) return c.saved_bytes = 0, abi::kErrNoMem;
    for (uint32_t i = 0; i < s.nodes; ++i) {
        uint64_t* v = c.saved + i * kSavedPerNode;
        v[0] = c.hw->cfg_read(node(i), kApCtl), v[1] = c.hw->cfg_read(node(i), kApBase);
        v[2] = c.hw->cfg_read(node(i), kTableBase), v[3] = c.hw->cfg_read(node(i), kCacheCtl); // amd_cache_gart amd_nb.c:224-240
    }
    return 0;
}

void k8_unclaim(const Ctx& c) {
    if (!c.saved) return;
    for (uint32_t i = 0; i < c.state<K8State>().nodes; ++i) {
        const uint64_t* v = c.saved + i * kSavedPerNode;
        c.hw->cfg_write(node(i), kApBase, static_cast<uint32_t>(v[1]));
        c.hw->cfg_write(node(i), kTableBase, static_cast<uint32_t>(v[2]));
        c.hw->cfg_write(node(i), kApCtl, static_cast<uint32_t>(v[0]) & ~kGartEn);
    }
}

// amd_flush_garts amd_nb.c:242-278: every node at once, then each until done (here at most 1 s)
void k8_flush(const Ctx& c) {
    const uint32_t n = c.state<K8State>().nodes;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t w = c.saved ? static_cast<uint32_t>(c.saved[i * kSavedPerNode + 3]) : c.hw->cfg_read(node(i), kCacheCtl);
        c.hw->cfg_write(node(i), kCacheCtl, w | kInvGart);
    }
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t t = 0; t < 100000 && (c.hw->cfg_read(node(i), kCacheCtl) & kInvGart); ++t) c.hw->delay_us(10);
}

// The bridge's copies of the aperture: nforce3_agp_init :452-511, uli_agp_init :390-438
void shadow(const Ctx& c, const K8State& s) {
    const uint32_t base = static_cast<uint32_t>(s.base), limit = base + static_cast<uint32_t>(c.geo.aper_size - 1u);
    const Shadow sh = c.param<K8Row>().shadow;
    if (sh == Shadow::kNone) return;
    c.wr(0x10, (c.rd(0x10) & 0xfu) | base);
    if (sh == Shadow::kNforce3) {
        const Bdf d1{c.dev.bus, 11, 0};
        c.hw->cfg_write(d1, 0xa8, (c.hw->cfg_read(d1, 0xa8) & ~0xfu) | s.shadow_code);
        c.hw->cfg_write(d1, 0x50, base), c.hw->cfg_write(d1, 0x54, limit);
        c.hw->cfg_write(d1, 0xd8, base), c.hw->cfg_write(d1, 0xdc, limit);
    } else {
        const Bdf d1{c.dev.bus, 0, 0};
        c.hw->cfg_write(d1, 0x50, base), c.hw->cfg_write(d1, 0x54, limit);
    }
}

// amd_8151_configure :180-195, amd64_configure :152-166, enable_gart_translation and gart_set_size_and_enable
// gart.h:61-89: the aperture of every node, the table, translation on with CPU and I/O accesses through it
void k8_enable(const Ctx& c, const Tables& t) {
    const K8State& s = c.state<K8State>();
    shadow(c, s);
    for (uint32_t i = 0; i < s.nodes; ++i) {
        const Bdf n = node(i);
        c.hw->cfg_write(n, kApBase, static_cast<uint32_t>(s.base >> 25));
        c.hw->cfg_write(n, kTableBase, static_cast<uint32_t>(t.table >> 12) << 4);
        const uint32_t ctl = c.hw->cfg_read(n, kApCtl) & ~(0xeu | kDisCpu | kDisIo);
        c.hw->cfg_write(n, kApCtl, ctl | s.order << 1 | kGartEn | kDisTlbWalkProbe);
    }
    k8_flush(c);
}

// amd64_cleanup :198-213
void k8_disable(const Ctx& c) {
    for (uint32_t i = 0; i < c.state<K8State>().nodes; ++i) c.hw->cfg_write(node(i), kApCtl, c.hw->cfg_read(node(i), kApCtl) & ~kGartEn);
}

// amd64_insert_memory :86-89: address bits 39:32 in 11:4, valid and coherent
uint32_t k8_pte(uint64_t pa) { return static_cast<uint32_t>((pa >> 28 & 0xff0u) | (pa & 0xfffff000u) | 3u); }

constexpr Ops kOps{.probe = k8_probe, .enable = k8_enable, .flush = k8_flush, .disable = k8_disable, .pte = k8_pte,
                   .claim = k8_claim, .unclaim = k8_unclaim};

// agp_amd64_pci_table :601-719, IDs include/linux/pci_ids.h
constexpr Chipset kRows[] = {
    {0x1022, 0x7454, "AMD-8151", &kOps, &kPlain, kBehindPort | kUnverified},
    {0x10b9, 0x1689, "ULi M1689", &kOps, &kUli, kBehindPort | kUnverified},
    {0x1106, 0x0282, "VIA K8T800Pro", &kOps, &kPlain, kBehindPort | kUnverified},
    {0x1106, 0x3188, "VIA K8T800", &kOps, &kPlain, kBehindPort | kUnverified},
    {0x1106, 0x0204, "VIA K8M800/K8N800", &kOps, &kPlain, kBehindPort | kUnverified},
    {0x1106, 0x0336, "VIA K8M890/K8N890", &kOps, &kPlain, kBehindPort | kUnverified},
    {0x1106, 0x0238, "VIA K8T890", &kOps, &kPlain, kBehindPort | kUnverified},
    {0x1106, 0xb188, "VIA K8T800/K8M800/K8N800", &kOps, &kPlain, kBehindPort | kUnverified},
    {0x10de, 0x00d1, "nForce3", &kOps, &kNforce3, kBehindPort | kUnverified},
    {0x10de, 0x00e1, "nForce3 250", &kOps, &kNforce3, kBehindPort | kUnverified},
    {0x1039, 0x0755, "SiS 755", &kOps, &kPlain, kBehindPort | kUnverified},
    {0x1039, 0x0760, "SiS 760", &kOps, &kPlain, kBehindPort | kUnverified},
    {0x10b9, 0x1695, "ULi M1695", &kOps, &kUli, kBehindPort | kUnverified},
};

} // namespace

extern const Family kAmd64{"amd64", kRows, sizeof(kRows) / sizeof(kRows[0])};

} // namespace kern::agp
