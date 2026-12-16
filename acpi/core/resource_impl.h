// Decoder of resource templates, included by device.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

namespace acpi {

template <class F> bool each_resource(const uint8_t* p, size_t n, const F& fn) {
    const auto get = [](const uint8_t* q, uint32_t bytes) {
        uint64_t v = 0;
        for (uint32_t i = 0; i < bytes; ++i) v |= static_cast<uint64_t>(q[i]) << (8 * i);
        return v;
    };
    using Kind = Resource::Kind;
    while (n) {
        const bool large = *p & 0x80;
        const uint8_t tag = large ? *p & 0x7F : *p >> 3 & 15;
        const size_t head = large ? 3 : 1;
        if (n < head) return false;
        const size_t len = large ? static_cast<size_t>(get(p + 1, 2)) : *p & 7;
        if (n - head < len) return false;
        const uint8_t* const d = p + head;
        Resource r{};
        p += head + len, n -= head + len;
        if (!large) {
            if (tag == 0xF) return true;
            if (tag == 0x4 && len >= 2) { // interrupts of the two PICs
                const uint8_t flags = len > 2 ? d[2] : 1;
                r.kind = Kind::kIrq, r.level = !(flags & 1), r.low = flags & 8, r.shared = flags & 0x10;
                for (uint32_t i = 0; i < 16; ++i) if (get(d, 2) >> i & 1) r.base = i, fn(r);
            } else if (tag == 0x5 && len >= 1) {
                r.kind = Kind::kDma;
                for (uint32_t i = 0; i < 8; ++i) if (d[0] >> i & 1) r.base = i, fn(r);
            } else if (tag == 0x8 && len >= 7) {
                r.kind = Kind::kIo, r.base = get(d + 1, 2), r.len = d[6];
                fn(r);
            } else if (tag == 0x9 && len >= 3) {
                r.kind = Kind::kIo, r.base = get(d, 2), r.len = d[2];
                fn(r);
            }
            continue;
        }
        if (tag == 0x02 && len >= 12) {
            r.kind = Kind::kRegister, r.space = d[0], r.width = d[1], r.offset = d[2], r.access = d[3], r.base = get(d + 4, 8);
            fn(r);
        } else if (tag == 0x01 && len >= 9) { // 24-bit memory, in units of 256 bytes
            r.kind = Kind::kMemory, r.base = get(d + 1, 2) << 8, r.len = get(d + 7, 2) << 8;
            fn(r);
        } else if (tag == 0x05 && len >= 17) {
            r.kind = Kind::kMemory, r.base = get(d + 1, 4), r.len = get(d + 13, 4);
            fn(r);
        } else if (tag == 0x06 && len >= 9) {
            r.kind = Kind::kMemory, r.base = get(d + 1, 4), r.len = get(d + 5, 4);
            fn(r);
        } else if (tag == 0x07 || tag == 0x08 || tag == 0x0A || tag == 0x0B) { // address spaces
            const uint32_t w = tag == 0x08 ? 2 : tag == 0x07 ? 4 : 8, at = tag == 0x0B ? 5 : 3;
            if (len < at + 5 * w) return false;
            if (d[0] > 2) continue;
            r.kind = d[0] == 0 ? Kind::kMemory : d[0] == 1 ? Kind::kIo : Kind::kBus;
            r.producer = !(d[1] & 1);
            r.base = get(d + at + w, w), r.translate = get(d + at + 3 * w, w), r.len = get(d + at + 4 * w, w);
            fn(r);
        } else if (tag == 0x09 && len >= 2) {
            if (len < 2 + size_t{4} * d[1]) return false;
            r.kind = Kind::kIrq, r.large = true, r.producer = !(d[0] & 1), r.level = !(d[0] & 2), r.low = d[0] & 4, r.shared = d[0] & 8;
            for (uint32_t i = 0; i < d[1]; ++i) r.base = get(d + 2 + size_t{4} * i, 4), fn(r);
        } else if (tag == 0x0C || tag == 0x0E) {
            r.kind = tag == 0x0C ? Kind::kGpio : Kind::kSerial;
            fn(r);
        }
    }
    return false; // without an end tag
}

} // namespace acpi
