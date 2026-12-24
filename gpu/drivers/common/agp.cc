// AGP host bridge discovery and the client of the kernel's GART (kDevMapAgpGart)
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

int32_t gart_op(abi::IoRing& ring, uint32_t dev_bdf, abi::AgpGart& a) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&a), sizeof(a), abi::kDevMapAgpGart, 138);
    q.aux[0] = dev_bdf;
    return usr::ring_call(ring, q);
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

bool enable(abi::IoRing& ring, AgpBridge* b, uint32_t dev_bdf, uint32_t mode) {
    if (!b || !b->present) return false;
    if (b->on) return b->dev_bdf == dev_bdf;
    abi::AgpGart a{};
    a.action = abi::kAgpGartEnable, a.mode = mode;
    if (gart_op(ring, dev_bdf, a) != 0) return false;
    b->on = true, b->dev_bdf = dev_bdf, b->command = a.command, b->aper_pa = a.aper_pa, b->aper_size = a.aper_size;
    return true;
}

bool bind(abi::IoRing& ring, const AgpBridge* b, uint32_t page, uint32_t shm, uint64_t shm_page, uint32_t count) {
    if (!b || !b->on) return false;
    abi::AgpGart a{};
    a.action = abi::kAgpGartBind, a.page = page, a.count = count, a.shm = shm, a.shm_page = shm_page;
    return gart_op(ring, b->dev_bdf, a) == 0;
}

bool unbind(abi::IoRing& ring, const AgpBridge* b, uint32_t page, uint32_t count) {
    if (!b || !b->on) return false;
    abi::AgpGart a{};
    a.action = abi::kAgpGartUnbind, a.page = page, a.count = count;
    return gart_op(ring, b->dev_bdf, a) == 0;
}

void disable(abi::IoRing& ring, AgpBridge* b) {
    if (!b || !b->on) return;
    abi::AgpGart a{};
    a.action = abi::kAgpGartDisable;
    (void)gart_op(ring, b->dev_bdf, a);
    b->on = false, b->command = 0;
}

} // namespace fb::agp
