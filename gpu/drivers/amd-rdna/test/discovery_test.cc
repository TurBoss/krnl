// Host test of the IP discovery parser with synthetic tables
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "host_alloc.h"
#include "drivers/amd-rdna/rdna_discovery.h"
#include "abi/endian.h"
#include <cassert>
#include <cstdio>
#include <vector>

using namespace fb::rdna;

namespace {

struct Blob {
    std::vector<uint8_t> b;
    uint32_t at(uint32_t n) { const auto o = static_cast<uint32_t>(b.size()); b.resize(o + n); return o; }
    void u8(uint32_t o, uint8_t v) { b[o] = v; }
    void u16(uint32_t o, uint16_t v) { abi::wr_le16(&b[o], v); }
    void u32(uint32_t o, uint32_t v) { abi::wr_le32(&b[o], v); }
    uint16_t sum(uint32_t o, uint32_t n) const {
        uint16_t s = 0;
        for (uint32_t i = 0; i < n; ++i) s = static_cast<uint16_t>(s + b[o + i]);
        return s;
    }
};

struct Ip { uint16_t id; uint8_t inst, major, minor, rev; std::vector<uint32_t> bases; };

// Binary header v2, IP table version 4, optionally with 64-bit bases, and a GC table v1.2.
std::vector<uint8_t> build(const std::vector<Ip>& ips, bool wide, uint32_t gc_major = 1) {
    Blob x;
    const uint32_t bh = x.at(16 + 8 * 6);
    x.u32(bh, 0x28211407);
    x.u16(bh + 4, 2);
    x.u16(bh + 12, 6);
    const uint32_t ih = x.at(80);
    x.u32(ih, 0x53445049);
    x.u16(ih + 4, 4);
    x.u16(ih + 12, 1);
    x.u8(ih + 78, wide);
    const uint32_t die = x.at(4);
    x.u16(ih + 16, static_cast<uint16_t>(die));
    x.u16(die + 2, static_cast<uint16_t>(ips.size()));
    for (const auto& ip : ips) {
        const uint32_t p = x.at(8 + static_cast<uint32_t>(ip.bases.size()) * (wide ? 8 : 4));
        x.u16(p, ip.id);
        x.u8(p + 2, ip.inst);
        x.u8(p + 3, static_cast<uint8_t>(ip.bases.size()));
        x.u8(p + 4, ip.major), x.u8(p + 5, ip.minor), x.u8(p + 6, ip.rev);
        for (size_t k = 0; k < ip.bases.size(); ++k) {
            if (wide) {
                x.u32(p + 8 + 8 * k, ip.bases[k] | 0xc0000000u);
                x.u32(p + 12 + 8 * k, 0x12);
            } else x.u32(p + 8 + 4 * k, ip.bases[k]);
        }
    }
    const uint32_t ip_size = static_cast<uint32_t>(x.b.size()) - ih;
    x.u16(ih + 6, static_cast<uint16_t>(ip_size));
    x.u16(bh + 16, static_cast<uint16_t>(ih));
    x.u16(bh + 18, x.sum(ih, ip_size));
    const uint32_t gc = x.at(12 + 4 * 22);
    x.u32(gc, 0x4347);
    x.u16(gc + 4, static_cast<uint16_t>(gc_major));
    x.u16(gc + 6, 2);
    x.u32(gc + 8, 12 + 4 * 22);
    const uint32_t v1[] = {2, 4, 4, 4, 16, 1024, 0, 0, 0, 0, 0, 32, 16, 32, 64, 0, 2};
    const uint32_t v2[] = {2, 16, 2, 4, 16, 1024, 0, 0, 0, 0, 0, 32, 16, 32, 64};
    if (gc_major == 1) for (uint32_t i = 0; i < 17; ++i) x.u32(gc + 12 + 4 * i, v1[i]);
    else for (uint32_t i = 0; i < 15; ++i) x.u32(gc + 12 + 4 * i, v2[i]);
    x.u16(bh + 24, static_cast<uint16_t>(gc));
    x.u16(bh + 26, x.sum(gc, 12 + 4 * 22));
    x.u16(bh + 10, static_cast<uint16_t>(x.b.size()));
    x.u16(bh + 8, x.sum(10, static_cast<uint32_t>(x.b.size()) - 10));
    return x.b;
}

const std::vector<Ip> kNavi33 = {
    {kHwGc, 0, 11, 0, 2, {0x1260, 0xa000, 0x1c000, 0x2402c00}},
    {kHwMp0, 0, 13, 0, 7, {0x16000, 0x243fc00, 0xdc0000}},
    {kHwVcn, 0, 4, 0, 0x84, {0x7800}},
    {kHwDmu, 0, 3, 2, 1, {0x12, 0xc0, 0x34c0, 0x9000, 0x2403c00}},
    {kHwSdma0, 0, 6, 0, 2, {0x1260, 0xa000}},
    {kHwSdma1, 0, 6, 0, 2, {0x1260, 0xa000}},
};

void check(const Discovery& d) {
    assert(d.ips.size() == kNavi33.size());
    assert(d.version(kHwGc) == ip_version(11, 0, 2) && d.version(kHwMp0) == ip_version(13, 0, 7));
    assert(d.version(kHwVcn) == ip_version(4, 0, 4));
    assert(d.version(kHwDmu) == ip_version(3, 2, 1) && !d.version(kHwMp1) && !d.version(kHwGc, 1));
    assert(d.base(kHwGc, 0) == 0x1260 && d.base(kHwGc, 1) == 0xa000 && d.base(kHwGc, 3) == 0x2402c00);
    assert(!d.base(kHwGc, 4) && d.base(kHwMp0, 0) == 0x16000 && d.base(kHwDmu, 4) == 0x2403c00);
}

} // namespace

int main() {
    Discovery d;
    auto bin = build(kNavi33, false);
    assert(d.parse(bin.data(), static_cast<uint32_t>(bin.size())));
    check(d);
    assert(d.gc.se == 2 && d.gc.wgp_per_sa == 8 && d.gc.sa_per_se == 2 && d.gc.rb_per_se == 4 && d.gc.lds == 64);

    auto wide = build(kNavi33, true, 2);
    assert(d.parse(wide.data(), static_cast<uint32_t>(wide.size())));
    check(d);
    assert(d.gc.wgp_per_sa == 8 && d.gc.sa_per_se == 2);

    // Corruption anywhere covered by a checksum, truncation and a bad signature fail.
    for (size_t i = 8; i < bin.size(); i += 7) {
        auto bad = bin;
        bad[i] ^= 0x10;
        assert(!d.parse(bad.data(), static_cast<uint32_t>(bad.size())) && d.ips.empty());
    }
    assert(!d.parse(bin.data(), static_cast<uint32_t>(bin.size()) - 1));
    bin[0] ^= 1;
    assert(!d.parse(bin.data(), static_cast<uint32_t>(bin.size())));
    std::puts("RDNA IP discovery tests passed");
}
