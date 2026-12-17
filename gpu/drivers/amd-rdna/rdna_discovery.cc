// AMD IP discovery table parser
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-rdna/rdna_discovery.h"
#include "abi/endian.h"

namespace fb::rdna {
namespace {

// Layouts from AMD's discovery.h. All fields are little-endian and packed.
constexpr uint32_t kBinarySignature = 0x28211407, kIpSignature = 0x53445049, kGcTable = 0x4347;

uint16_t sum(const uint8_t* p, uint32_t n) {
    uint16_t s = 0;
    for (uint32_t i = 0; i < n; ++i) s = static_cast<uint16_t>(s + p[i]);
    return s;
}

struct Table {
    uint16_t offset = 0, checksum = 0;
};

bool table(const uint8_t* bin, uint32_t size, uint32_t id, Table& t) {
    const uint16_t major = abi::rd_le16(bin + 4);
    uint32_t at = 12;
    if (major == 2) {
        if (id >= abi::rd_le16(bin + 12)) return false;
        at = 16;
    } else if (major > 2 || id >= 6) return false;
    at += 8 * id;
    if (at + 8 > size) return false;
    t.offset = abi::rd_le16(bin + at);
    t.checksum = abi::rd_le16(bin + at + 2);
    return true;
}

} // namespace

bool Discovery::parse(const uint8_t* bin, uint32_t size) {
    ips.clear();
    base_list.clear();
    gc = {};
    if (!bin || size < 16 || abi::rd_le32(bin) != kBinarySignature) return false;
    const uint32_t total = abi::rd_le16(bin + 10);
    if (total < 12 || total > size || sum(bin + 10, total - 10) != abi::rd_le16(bin + 8)) return false;

    Table ip;
    if (!table(bin, total, 0, ip) || !ip.offset || ip.offset + 80u > total) return false;
    const uint8_t* hdr = bin + ip.offset;
    const uint32_t ip_size = abi::rd_le16(hdr + 6), version = abi::rd_le16(hdr + 4);
    if (abi::rd_le32(hdr) != kIpSignature || ip.offset + ip_size > total ||
        sum(hdr, ip_size) != ip.checksum) return false;
    const uint32_t dies = abi::rd_le16(hdr + 12);
    const bool wide = version >= 4 && (hdr[78] & 1u);
    if (!dies || dies > 16) return false;
    for (uint32_t die = 0; die < dies; ++die) {
        uint32_t at = abi::rd_le16(hdr + 16 + 4 * die);
        if (at + 4 > total || abi::rd_le16(bin + at) != die) return false;
        const uint32_t count = abi::rd_le16(bin + at + 2);
        at += 4;
        for (uint32_t n = 0; n < count; ++n) {
            if (at + 8 > total) return false;
            const uint8_t* p = bin + at;
            IpBlock b;
            b.hw_id = abi::rd_le16(p);
            b.instance = p[2];
            b.major = p[4], b.minor = p[5], b.revision = p[6];
            // VCN keeps its encode and decode capability in the top bits.
            if (b.hw_id == kHwVcn) b.revision &= 0x3f;
            if (version < 3) b.harvest = p[7] & 15u;
            const uint32_t width = wide ? 8 : 4;
            b.bases = p[3];
            b.first_base = static_cast<uint32_t>(base_list.size());
            if (at + 8 + b.bases * width > total) return false;
            for (uint32_t k = 0; k < b.bases; ++k)
                if (!base_list.push(abi::rd_le32(p + 8 + k * width) & (wide ? 0x3fffffffu : ~0u))) return false;
            if (!ips.push(b)) return false;
            at += 8 + b.bases * width;
        }
    }

    Table gt;
    if (table(bin, total, 1, gt) && gt.offset) {
        const uint8_t* g = bin + gt.offset;
        if (gt.offset + 12u > total || abi::rd_le32(g) != kGcTable) return false;
        const uint32_t gsize = abi::rd_le16(g + 8), major = abi::rd_le16(g + 4);
        if (gsize < 76 || gt.offset + gsize > total || sum(g, gsize) != gt.checksum) return false;
        const auto field = [&](uint32_t i) { return abi::rd_le32(g + 12 + 4 * i); };
        gc.se = field(0);
        gc.rb_per_se = field(3);
        gc.gl2c = field(4);
        gc.lds = field(14);
        if (major == 1 && gsize >= 12 + 4 * 17) {
            gc.wgp_per_sa = field(1) + field(2);
            gc.sa_per_se = field(16);
        } else if (major == 2) {
            gc.wgp_per_sa = field(1) / 2;
            gc.sa_per_se = field(2);
        }
    }
    return !ips.empty();
}

const IpBlock* Discovery::find(uint16_t hw_id, uint8_t instance) const {
    for (size_t i = 0; i < ips.size(); ++i)
        if (ips[i].hw_id == hw_id && ips[i].instance == instance) return &ips[i];
    return nullptr;
}

uint32_t Discovery::base(uint16_t hw_id, uint32_t segment, uint8_t instance) const {
    const auto* ip = find(hw_id, instance);
    return ip && segment < ip->bases ? base_list[ip->first_base + segment] : 0;
}

} // namespace fb::rdna
