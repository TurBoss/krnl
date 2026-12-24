// PS3 LV1 repository: node names and the values the HAL reads
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Key encoding and paths from linux arch/powerpc/platforms/ps3/repository.c (documentation): first field
// = the first four characters in bits 31..0 plus an index, further fields = up to eight characters
// left-aligned in a big-endian word plus an index [repository.c:76-99].

#pragma once

#include "lv1.h"

namespace ps3::repo {

inline constexpr uint64_t field(const char* text, uint64_t index = 0) {
    uint64_t n = 0;
    for (unsigned i = 0; i < 8 && text[i]; ++i) n |= static_cast<uint64_t>(static_cast<uint8_t>(text[i])) << (56 - 8 * i);
    return n + index;
}

inline constexpr uint64_t first_field(const char* text, uint64_t index = 0) { return (field(text) >> 32) + index; }

inline constexpr uint64_t kLparPme = 1; // repository.c:20-23

struct Value {
    bool ok;
    uint64_t v1, v2;
};

inline uint64_t current_lpar() { return lv1::call(lv1::kGetLogicalPartitionId).v[0]; }

inline Value read(uint64_t lpar, uint64_t n1, uint64_t n2, uint64_t n3 = 0, uint64_t n4 = 0) {
    const lv1::Result r = lv1::call(lv1::kReadRepositoryNode, lpar, n1, n2, n3, n4);
    return {r.status == 0, r.v[0], r.v[1]};
}

// RMA size of this PPE [repository.c:722-730]
inline Value rm_size(uint64_t lpar, uint64_t ppe_id) {
    return read(lpar, first_field("bi"), field("pu"), ppe_id, field("rm_size"));
}

// Memory region total [repository.c:732-739]
inline Value region_total(uint64_t lpar) { return read(lpar, first_field("bi"), field("rgntotal")); }

// Timebase of BE 0: its node id, then the clock [repository.c:985-1030]
inline Value tb_freq() {
    const Value node = read(kLparPme, first_field("be"), 0);
    if (!node.ok) return node;
    return read(kLparPme, first_field("be"), node.v1, field("clock"));
}

// Virtual UART ports of the AV and the system manager [repository.c:914-942; device-init.c:421-430]
inline uint64_t vuart_port(uint64_t lpar, const char* which, uint64_t fallback) {
    const Value v = read(lpar, first_field("bi"), field("vir_uart"), field("port"), field(which));
    return v.ok ? v.v1 : fallback;
}

// Region set up by the boot loader above the RMA [repository.c:767-803]
inline Value highmem(uint64_t lpar) {
    const Value base = read(lpar, first_field("highmem"), field("region"), field("base"));
    const Value size = read(lpar, first_field("highmem"), field("region"), field("size"));
    return {base.ok && size.ok && base.v1 && size.v1, base.v1, size.v1};
}

} // namespace ps3::repo
