// AMD family 0Fh (K8) frequency and voltage registers: fields and the steps the clock generator allows
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi::k8 {

inline constexpr uint32_t kMsrFidVidCtl = 0xC0010041u, kMsrFidVidStatus = 0xC0010042u;
inline constexpr uint32_t kMaxFid = 0x2Au; // 5000 MHz, higher codes are reserved

// FIDVID_STATUS. A lower VID is a higher voltage.
struct Status {
    uint64_t v;
    bool pending() const { return v >> 31 & 1u; }
    uint32_t fid() const { return v & 0x3Fu; }
    uint32_t max_fid() const { return v >> 16 & 0x3Fu; }
    uint32_t vid() const { return v >> 32 & 0x3Fu; }
    uint32_t max_vid() const { return v >> 48 & 0x3Fu; } // code of the highest voltage
};

inline uint64_t control(uint32_t fid, uint32_t vid, uint32_t stop_grant) {
    return static_cast<uint64_t>(stop_grant & 0xFFFFFu) << 32 | 1u << 16 | vid << 8 | fid;
}

// FIDs below 8 run the VCO at twice the core clock. Result in units of 100 MHz above 800 MHz.
inline uint32_t vco(uint32_t fid) { return fid < 8u ? 8u + 2u * fid : fid; }

// One change moves the VCO by at most 200 MHz, and not between two FIDs of the low table.
inline bool fid_step_ok(uint32_t from, uint32_t to) {
    const uint32_t a = vco(from), b = vco(to);
    return from <= kMaxFid && to <= kMaxFid && !(from < 8u && to < 8u) && (a > b ? a - b : b - a) <= 2u;
}

} // namespace abi::k8
