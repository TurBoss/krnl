// vrtl: the VGA's memory in planes, as the graphics controller shows it to the CPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vga.h"

namespace vrtl {

using namespace hw;

// A cell holds the byte of each plane at one address, plane 0 lowest.
static constexpr uint32_t repeat(uint8_t v) { return v * 0x01010101u; }
static constexpr uint32_t planes(uint8_t mask) { return ((mask & 15u) * 0x00204081u & 0x01010101u) * 0xFFu; } // FFh for each plane of the mask

bool Vga::planar() const { return graphics() && !(_seq[kVgaSeqMemory] & kVgaSeqChain4) && (_gc[kVgaGcMisc] >> 2 & 3u) < 2; }

uint8_t Vga::load(uint32_t at) {
    _latch = _cells[at & (kPlane - 1u)];
    if (!(_gc[kVgaGcMode] & kVgaGcReadCompare)) return static_cast<uint8_t>(_latch >> (_gc[kVgaGcReadMap] & 3u) * 8u);
    uint32_t differ = (_latch ^ planes(_gc[kVgaGcCompare])) & planes(_gc[kVgaGcCare]);
    differ |= differ >> 16;
    return static_cast<uint8_t>(~(differ | differ >> 8));
}

void Vga::store(uint32_t at, uint8_t v) {
    const uint32_t mode = _gc[kVgaGcMode] & 3u, rotate = _gc[kVgaGcRotate] & 7u;
    const uint8_t rotated = static_cast<uint8_t>(v >> rotate | v << (8u - rotate));
    uint32_t mask = repeat(_gc[kVgaGcMask]), data = _latch;
    if (mode != 1) {
        const uint32_t set = planes(_gc[kVgaGcSet]);
        if (mode == 0) {
            const uint32_t enabled = planes(_gc[kVgaGcSetEnable]);
            data = (repeat(rotated) & ~enabled) | (set & enabled);
        } else if (mode == 2) {
            data = planes(v);
        } else {
            data = set, mask &= repeat(rotated);
        }
        switch (_gc[kVgaGcRotate] >> 3 & 3u) {
        case 1: data &= _latch; break;
        case 2: data |= _latch; break;
        case 3: data ^= _latch; break;
        default: break;
        }
        data = (data & mask) | (_latch & ~mask);
    }
    uint32_t& cell = _cells[at & (kPlane - 1u)];
    const uint32_t written = planes(_seq[kVgaSeqMap]);
    cell = (cell & ~written) | (data & written);
}

// With chain 4 the low bits of an address select the plane and are 0 in the plane's address.
void Vga::unchain(const uint8_t* from) {
    _cells.resize(kPlane);
    for (uint32_t i = 0; i < kPlane; i += 4) __builtin_memcpy(&_cells[i], from + i, 4);
}

void Vga::chain(uint8_t* to) const {
    for (uint32_t i = 0; i < kPlane && i < _cells.size(); i += 4) __builtin_memcpy(to + i, &_cells[i], 4);
}

} // namespace vrtl
