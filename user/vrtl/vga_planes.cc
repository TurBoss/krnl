// vrtl: the VGA's memory in planes, as the graphics controller shows it to the CPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vga.h"

namespace vrtl {

using namespace hw;

// A cell holds the byte of each plane at one address, plane 0 lowest.
static constexpr uint32_t repeat(uint8_t v) { return v * 0x01010101u; }
static constexpr uint32_t planes(uint8_t mask) { return ((mask & 15u) * 0x00204081u & 0x01010101u) * 0xFFu; } // FFh for each plane of the mask

bool Vga::planar() const { return graphics() && !(seq_[kVgaSeqMemory] & kVgaSeqChain4) && (gc_[kVgaGcMisc] >> 2 & 3u) < 2; }

uint8_t Vga::load(uint32_t at) {
    latch_ = cells_[at & (kPlane - 1u)];
    if (!(gc_[kVgaGcMode] & kVgaGcReadCompare)) return static_cast<uint8_t>(latch_ >> (gc_[kVgaGcReadMap] & 3u) * 8u);
    uint32_t differ = (latch_ ^ planes(gc_[kVgaGcCompare])) & planes(gc_[kVgaGcCare]);
    differ |= differ >> 16;
    return static_cast<uint8_t>(~(differ | differ >> 8));
}

void Vga::store(uint32_t at, uint8_t v) {
    const uint32_t mode = gc_[kVgaGcMode] & 3u, rotate = gc_[kVgaGcRotate] & 7u;
    const uint8_t rotated = static_cast<uint8_t>(v >> rotate | v << (8u - rotate));
    uint32_t mask = repeat(gc_[kVgaGcMask]), data = latch_;
    if (mode != 1) {
        const uint32_t set = planes(gc_[kVgaGcSet]);
        if (mode == 0) {
            const uint32_t enabled = planes(gc_[kVgaGcSetEnable]);
            data = (repeat(rotated) & ~enabled) | (set & enabled);
        } else if (mode == 2) {
            data = planes(v);
        } else {
            data = set, mask &= repeat(rotated);
        }
        switch (gc_[kVgaGcRotate] >> 3 & 3u) {
        case 1: data &= latch_; break;
        case 2: data |= latch_; break;
        case 3: data ^= latch_; break;
        default: break;
        }
        data = (data & mask) | (latch_ & ~mask);
    }
    uint32_t& cell = cells_[at & (kPlane - 1u)];
    const uint32_t written = planes(seq_[kVgaSeqMap]);
    cell = (cell & ~written) | (data & written);
}

// With chain 4 the low bits of an address select the plane and are 0 in the plane's address.
void Vga::unchain(const uint8_t* from) {
    cells_.resize(kPlane);
    for (uint32_t i = 0; i < kPlane; i += 4) __builtin_memcpy(&cells_[i], from + i, 4);
}

void Vga::chain(uint8_t* to) const {
    for (uint32_t i = 0; i < kPlane && i < cells_.size(); i += 4) __builtin_memcpy(to + i, &cells_[i], 4);
}

} // namespace vrtl
