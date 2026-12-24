// The upper case table that the exFAT specification recommends (section 7.2.5.1)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include "fs/exfat.h"
#include "fs/upcase.h"

namespace exfat {

constexpr uint32_t kUsualUpcaseSum = 0xE619D30D;

// In the short form of the specification: 0xffff and a count stand for many characters that stay.
inline bool make_upcase(usr::Vec<uint8_t>& out) {
    using namespace upcase;
    constexpr uint32_t kShortest = 512;
    size_t range = 0;
    uint32_t same = 0;
    const auto put = [&](uint32_t c) {
        uint8_t unit[2];
        wr_le16(unit, static_cast<uint16_t>(c));
        return out.append(unit, sizeof(unit));
    };
    const auto shorten = [&] {
        if (same < kShortest) return true;
        return out.resize(out.size() - size_t{same} * 2) && put(0xffff) && put(same);
    };
    out.clear();
    for (uint32_t c = 0; c <= 0xffff; ++c) {
        while (range < kFolds && kFoldRanges[range].last < c) ++range;
        const FoldRange* const r = range < kFolds ? &kFoldRanges[range] : nullptr;
        const bool folds = r && c >= r->first && (c - r->first) % r->step == 0;
        if (folds && !shorten()) return false;
        if (!put(folds ? static_cast<uint32_t>(static_cast<int32_t>(c) + r->distance) : c)) return false;
        same = folds ? 0 : same + 1;
    }
    return shorten();
}

inline uint32_t upcase_sum(const usr::Vec<uint8_t>& table) {
    uint32_t sum = 0;
    for (const uint8_t b : table) sum = add32(sum, b);
    return sum;
}

} // namespace exfat
