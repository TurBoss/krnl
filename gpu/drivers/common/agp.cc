// Generic AGP GART bridge discovery, capability negotiation, and page-table preparation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/common/agp.h"
#include "common/read_all.h"

namespace fb::agp {
namespace {

struct BridgeEntry {
    uint16_t    vendor;
    uint16_t    device;
    Chipset     chipset;
    const char* name;
};

constexpr BridgeEntry kBridges[] = {
    // ALi Aladdin V / Aladdin Pro
    {abi::kPciVendAli,   0x1541u, Chipset::kAli,   "ali-m1541"},
    {abi::kPciVendAli,   0x1621u, Chipset::kAli,   "ali-m1621"},
    {abi::kPciVendAli,   0x1647u, Chipset::kAli,   "ali-m1647"},
    // Intel 440 / 8xx AGP host bridges
    {abi::kPciVendIntel, 0x7180u, Chipset::kIntel, "intel-440lx"},
    {abi::kPciVendIntel, 0x7190u, Chipset::kIntel, "intel-440bx"},
    {abi::kPciVendIntel, 0x71A0u, Chipset::kIntel, "intel-440gx"},
    {abi::kPciVendIntel, 0x1130u, Chipset::kIntel, "intel-i815"},
    {abi::kPciVendIntel, 0x1A30u, Chipset::kIntel, "intel-i845"},
    {abi::kPciVendIntel, 0x2570u, Chipset::kIntel, "intel-i865"},
    // VIA Apollo MVP3 / Pro133 / KT133 / KT266 / KT400
    {abi::kPciVendVia,   0x0598u, Chipset::kVia,   "via-mvp3"},
    {abi::kPciVendVia,   0x0691u, Chipset::kVia,   "via-pro133"},
    {abi::kPciVendVia,   0x0305u, Chipset::kVia,   "via-kt133"},
    {abi::kPciVendVia,   0x3099u, Chipset::kVia,   "via-kt266"},
    {abi::kPciVendVia,   0x3189u, Chipset::kVia,   "via-kt400"},
    // AMD Irongate / AMD-761
    {abi::kPciVendAmd,   0x7006u, Chipset::kAmd,   "amd-751"},
    {abi::kPciVendAmd,   0x700Eu, Chipset::kAmd,   "amd-761"},
    // SiS 530 / 630 / 735 / 645
    {abi::kPciVendSis,   0x0530u, Chipset::kSis,   "sis-530"},
    {abi::kPciVendSis,   0x0630u, Chipset::kSis,   "sis-630"},
    {abi::kPciVendSis,   0x0735u, Chipset::kSis,   "sis-735"},
    {abi::kPciVendSis,   0x0645u, Chipset::kSis,   "sis-645"},
};

// Chipset-specific GART PCI config register offsets (for TLB flush & GART enable)
constexpr uint16_t kAliTlbCtrl   = 0xC0u; // ALi M1541 GART TLB control (bit 0 = flush)
constexpr uint16_t kIntelAgpCtrl = 0xB0u; // Intel 440BX/i8xx AGPCTRL (bit 7 = GTLB_EN)
constexpr uint16_t kViaGartCtrl  = 0x80u; // VIA Apollo GARTCTRL (bit 7 = TLB flush)
constexpr uint16_t kSisTlbFlush  = 0x98u; // SiS GART TLB flush

uint16_t parse_hex_n(const char* s, int digs) {
    uint16_t v = 0;
    for (int i = 0; i < digs; ++i) {
        const char c = s[i];
        uint16_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint16_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint16_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = static_cast<uint16_t>(10 + c - 'A');
        v = static_cast<uint16_t>((v << 4) | d);
    }
    return v;
}

bool pci_cfg_write32(abi::IoRing& ring, uint32_t bdf, uint16_t off, uint32_t val, uint32_t mask) {
    abi::PciCfgWrite w{val, mask};
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&w), sizeof(w),
                                 abi::kDevMapPciCfgWrite, 138);
    sqe.aux[0] = bdf;
    sqe.aux[1] = off;
    return usr::ring_call(ring, sqe) == 0;
}

uint32_t encode_pte(Chipset cs, uint64_t phys_addr) {
    const uint32_t pfn = static_cast<uint32_t>(phys_addr & 0xFFFFF000ULL);
    switch (cs) {
        case Chipset::kIntel:
            // Intel 440BX/i8xx: bit 0 = valid
            return pfn | 0x00000001u;
        case Chipset::kAli:
        case Chipset::kVia:
        case Chipset::kAmd:
        case Chipset::kSis:
        default:
            // ALi M1541, VIA Apollo, AMD-751, SiS: page-aligned 32-bit physical address (bit 0 = valid on AMD/ALi)
            return pfn | (cs == Chipset::kAmd ? 0x00000001u : 0u);
    }
}

bool dma_alloc_32(abi::IoRing& ring, uint32_t bytes, uintptr_t* out_va, uint64_t* out_pa) {
    uint64_t va64 = 0, pa64 = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, 0, 139);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa64);
    q.aux[1] = reinterpret_cast<uintptr_t>(&va64);
    q.aux[2] = 1ULL << 32; // < 4 GiB for 32-bit GART PTEs
    if (usr::ring_call(ring, q) != 0 || pa64 == 0 || va64 == 0) return false;
    *out_va = static_cast<uintptr_t>(va64);
    *out_pa = pa64;
    return true;
}

} // namespace

bool probe(abi::IoRing& ring, AgpBridge* out) {
    if (!out) return false;
    *out = AgpBridge{};

    usr::Vec<char> list;
    if (!usr::read_all(ring, "/dev/pci", list)) return false;

    for (const char* p = list.data(); *p != '\0';) {
        const char* ln = p;
        while (*p != '\0' && *p != '\n') ++p;
        const size_t ll = static_cast<size_t>(p - ln);
        if (*p == '\n') ++p;
        if (ll < 27 || ln[2] != ':' || ln[5] != '.' || ln[12] != ':') continue;
        // Host bridges are PCI class 06:00
        if (__builtin_memcmp(ln + 18, "cls=06:00", 9) != 0) continue;

        const uint16_t vend = parse_hex_n(ln + 8, 4);
        const uint16_t dev  = parse_hex_n(ln + 13, 4);
        const BridgeEntry* match = nullptr;
        for (const auto& e : kBridges) {
            if (e.vendor == vend && e.device == dev) {
                match = &e;
                break;
            }
        }
        if (!match) continue;

        const uint32_t bdf = abi::pci_encode_bdf(
            static_cast<uint8_t>(parse_hex_n(ln, 2)),
            static_cast<uint8_t>(parse_hex_n(ln + 3, 2)),
            static_cast<uint8_t>(ln[6] - '0'));

        // Parse bar0=0x<hex>(mmio,<size>) directly from /dev/pci so we don't consume VA space mapping the aperture
        const char* bar = nullptr;
        for (size_t i = 0; i + 7u < ll; ++i) {
            if (__builtin_memcmp(ln + i, "bar0=0x", 7) == 0) {
                bar = ln + i + 7u;
                break;
            }
        }
        if (!bar) continue;
        uint64_t aper_pa = 0;
        const char* end = ln + ll;
        while (bar < end) {
            const char c = *bar;
            if (c >= '0' && c <= '9') aper_pa = (aper_pa << 4) | static_cast<uint64_t>(c - '0');
            else if (c >= 'a' && c <= 'f') aper_pa = (aper_pa << 4) | static_cast<uint64_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') aper_pa = (aper_pa << 4) | static_cast<uint64_t>(10 + c - 'A');
            else break;
            ++bar;
        }
        if (bar + 6 >= end || __builtin_memcmp(bar, "(mmio,", 6) != 0) continue;
        bar += 6;
        uint64_t aper_size = 0;
        while (bar < end && *bar >= '0' && *bar <= '9') {
            aper_size = aper_size * 10u + static_cast<uint64_t>(*bar - '0');
            ++bar;
        }
        if (aper_pa == 0 || aper_size < (4u * 1024u * 1024u)) continue;

        out->present   = true;
        out->chipset   = match->chipset;
        out->name      = match->name;
        out->bdf       = bdf;
        out->vendor    = vend;
        out->device    = dev;
        out->aper_pa   = aper_pa;
        out->aper_size = aper_size;
        return true;
    }
    return false;
}

AgpMode negotiate(uint32_t bridge_status, uint32_t dev_status) {
    AgpMode m{};
    const uint32_t common = bridge_status & dev_status;
    m.agp3 = (common & kMode30) != 0u;
    uint32_t rate_bits = 0u;
    if (m.agp3) {
        if (common & kRate2x)      m.rate = 8u, rate_bits = kRate2x;
        else if (common & kRate1x) m.rate = 4u, rate_bits = kRate1x;
    } else {
        if (common & kRate4x)      m.rate = 4u, rate_bits = kRate4x;
        else if (common & kRate2x) m.rate = 2u, rate_bits = kRate2x;
        else if (common & kRate1x) m.rate = 1u, rate_bits = kRate1x;
    }
    if (m.rate == 0u) return m;

    m.sba = (common & kSba) != 0u;
    m.fw  = (common & kFastWrite) != 0u;
    const uint8_t brq = static_cast<uint8_t>((bridge_status >> 24) & 0xFFu);
    const uint8_t drq = static_cast<uint8_t>((dev_status >> 24) & 0xFFu);
    m.rq_depth = brq < drq ? brq : drq;
    m.cmd_word = rate_bits | kEnable | (m.sba ? kSba : 0u) | (m.fw ? kFastWrite : 0u) |
                 (static_cast<uint32_t>(m.rq_depth) << 24);
    return m;
}

bool alloc_gart(abi::IoRing& ring, AgpBridge* b) {
    if (!b || !b->present || b->aper_size < (4u * 1024u * 1024u) || b->aper_size > (512u * 1024u * 1024u)) {
        return false;
    }
    if (b->gart_ready) return true;

    const uint32_t pages = static_cast<uint32_t>(b->aper_size / 4096u);
    const uint32_t tbl_bytes = (pages * 4u + 4095u) & ~4095u;

    uintptr_t tbl_va = 0, scr_va = 0;
    uint64_t tbl_pa = 0, scr_pa = 0;
    if (!dma_alloc_32(ring, 4096u, &scr_va, &scr_pa)) return false;
    if (!dma_alloc_32(ring, tbl_bytes, &tbl_va, &tbl_pa)) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kUnmap, 0, scr_va, 4096u, 0, 140));
        return false;
    }

    b->gart_table = reinterpret_cast<uint32_t*>(tbl_va);
    b->gart_pa    = tbl_pa;
    b->gart_bytes = tbl_bytes;
    b->num_pages  = pages;
    b->scratch_va = scr_va;
    b->scratch_pa = scr_pa;

    const uint32_t scratch_pte = encode_pte(b->chipset, scr_pa);
    for (uint32_t i = 0; i < pages; ++i) b->gart_table[i] = scratch_pte;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    b->gart_ready = true;
    return true;
}

void flush_tlb(abi::IoRing& ring, const AgpBridge* b) {
    if (!b || !b->present) return;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    switch (b->chipset) {
        case Chipset::kAli:
            (void)pci_cfg_write32(ring, b->bdf, kAliTlbCtrl, 0x01u, 0x01u);
            break;
        case Chipset::kIntel:
            // Toggle GTLB_EN (bit 7) off then on to invalidate Intel GART TLB
            (void)pci_cfg_write32(ring, b->bdf, kIntelAgpCtrl, 0x00u, 0x80u);
            (void)pci_cfg_write32(ring, b->bdf, kIntelAgpCtrl, 0x80u, 0x80u);
            break;
        case Chipset::kVia:
            (void)pci_cfg_write32(ring, b->bdf, kViaGartCtrl, 0x80u, 0x80u);
            break;
        case Chipset::kSis:
            (void)pci_cfg_write32(ring, b->bdf, kSisTlbFlush, 0x01u, 0x01u);
            break;
        case Chipset::kAmd:
        case Chipset::kNone:
            break;
    }
}

bool bind_pages(abi::IoRing& ring, AgpBridge* b, uint32_t pg_start, const uint64_t* phys_addrs, uint32_t count) {
    if (!b || !b->gart_ready || !phys_addrs || pg_start > b->num_pages || count > b->num_pages - pg_start) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (phys_addrs[i] >= (1ULL << 32)) return false;
        b->gart_table[pg_start + i] = encode_pte(b->chipset, phys_addrs[i]);
    }
    flush_tlb(ring, b);
    return true;
}

bool unbind_pages(abi::IoRing& ring, AgpBridge* b, uint32_t pg_start, uint32_t count) {
    if (!b || !b->gart_ready || pg_start > b->num_pages || count > b->num_pages - pg_start) {
        return false;
    }
    const uint32_t scratch_pte = encode_pte(b->chipset, b->scratch_pa);
    for (uint32_t i = 0; i < count; ++i) b->gart_table[pg_start + i] = scratch_pte;
    flush_tlb(ring, b);
    return true;
}

void release(abi::IoRing& ring, AgpBridge* b) {
    if (!b) return;
    if (b->gart_table && b->gart_bytes) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kUnmap, 0, reinterpret_cast<uintptr_t>(b->gart_table),
                                           b->gart_bytes, 0, 141));
    }
    if (b->scratch_va) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kUnmap, 0, b->scratch_va, 4096u, 0, 142));
    }
    *b = AgpBridge{};
}

} // namespace fb::agp
