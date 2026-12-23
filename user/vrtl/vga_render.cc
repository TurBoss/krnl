// vrtl: the VGA's picture from its registers and the guest's memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vga.h"

#include "vm.h"

namespace vrtl {

using namespace hw;

constexpr uint32_t kCell = 8;

uint32_t Vga::color(uint8_t i) const {
    const uint8_t* c = dac_[i & dac_mask_];
    auto wide = [](uint8_t v) { return static_cast<uint32_t>(v << 2 | v >> 4); };
    return wide(c[0]) << 16 | wide(c[1]) << 8 | wide(c[2]);
}

uint32_t Vga::lines() const { return (crtc_[kVgaCrtcLines] | (crtc_[kVgaCrtcOverflow] & 0x02u) << 7 | (crtc_[kVgaCrtcOverflow] & 0x40u) << 3) + 1u; }

uint32_t Vga::base() const {
    constexpr uint32_t kBases[] = {0xA0000, 0xA0000, 0xB0000, 0xB8000};
    return kBases[gc_[kVgaGcMisc] >> 2 & 3u];
}

void Vga::render_text(Vm& vm, uint64_t now, Picture& p) const {
    constexpr uint64_t kBlinkNs = 266'000'000;
    const uint32_t columns = crtc_[kVgaCrtcColumns] + 1u, height = (crtc_[kVgaCrtcMaxScan] & 0x1Fu) + 1u, rows = lines() / height;
    const uint32_t start = static_cast<uint32_t>(crtc_[kVgaCrtcStartHigh]) << 8 | crtc_[kVgaCrtcStartLow], cursor = static_cast<uint32_t>(crtc_[kVgaCrtcCursorHigh]) << 8 | crtc_[kVgaCrtcCursorLow];
    const uint32_t first = crtc_[kVgaCrtcCursorStart] & 0x1Fu, last = crtc_[kVgaCrtcCursorEnd] & 0x1Fu;
    const bool phase = now / kBlinkNs & 1u, slow = now / kBlinkNs & 2u, blinks = attr_[kVgaAttrMode] & kVgaAttrBlink;
    p.width = columns * kCell, p.height = rows * height;
    p.sx = columns <= 40 ? 2 : 1, p.sy = 1;
    p.pixels.resize(size_t{p.width} * p.height);
    for (uint32_t row = 0; row < rows; ++row)
        for (uint32_t column = 0; column < columns; ++column) {
            const uint32_t at = (start + row * crtc_[kVgaCrtcOffset] * 2u + column) & 0x3FFFu;
            const uint16_t cell = vm.get<uint16_t>(base() + at * 2u);
            const uint8_t a = static_cast<uint8_t>(cell >> 8);
            const uint32_t back = palette(static_cast<uint8_t>(a >> 4 & (blinks ? 7u : 15u))), fore = blinks && (a & 0x80u) && slow ? back : palette(a & 15u);
            const bool here = at == cursor && !(crtc_[kVgaCrtcCursorStart] & kVgaCrtcCursorOff) && phase;
            for (uint32_t y = 0; y < height; ++y) {
                const uint8_t bits = here && y >= first && y <= last ? 0xFF : font_[cell & 0xFFu][y];
                uint32_t* to = p.pixels.data() + (row * height + y) * p.width + column * kCell;
                for (uint32_t x = 0; x < kCell; ++x) to[x] = bits & 0x80u >> x ? fore : back;
            }
        }
}

bool Vga::render(Vm& vm, uint64_t now, Picture& p) const {
    if (!graphics()) return render_text(vm, now, p), true;
    const bool wide = gc_[kVgaGcMode] & kVgaGcShift256, quarter = gc_[kVgaGcMode] & kVgaGcShift2, cga = !(crtc_[kVgaCrtcMode] & 1u);
    const bool planes = planar();
    if (wide ? planes && cells_.empty() : !cga) return false; // 16 colors

    const uint32_t repeat = ((crtc_[kVgaCrtcMaxScan] & 0x1Fu) + 1u) * (crtc_[kVgaCrtcMaxScan] & kVgaCrtcDoubleScan ? 2u : 1u);
    const uint32_t start = static_cast<uint32_t>(crtc_[kVgaCrtcStartHigh]) << 8 | crtc_[kVgaCrtcStartLow], characters = crtc_[kVgaCrtcColumns] + 1u;
    // The register counts words for the planes, which chain 4 and the CGA modes spread over the addresses.
    const uint32_t pitch = wide ? crtc_[kVgaCrtcOffset] * 8u : quarter ? crtc_[kVgaCrtcOffset] * 4u : crtc_[kVgaCrtcOffset] * 2u;
    p.width = wide ? characters * 4u : characters * 8u;
    p.sx = p.width <= 320 ? 2 : 1;
    if (cga) p.sy = 2, p.height = lines() / 2u;
    else p.sy = repeat, p.height = lines() / repeat;
    p.pixels.resize(size_t{p.width} * p.height);

    uint32_t colors[256];
    for (uint32_t i = 0; i < (wide ? 256u : 4u); ++i) colors[i] = wide ? color(static_cast<uint8_t>(i)) : palette(static_cast<uint8_t>(i));
    uint32_t* to = p.pixels.data();
    for (uint32_t y = 0; y < p.height; ++y) {
        if (wide && planes) {
            const uint32_t row = start + y * crtc_[kVgaCrtcOffset] * 2u, shift = crtc_[kVgaCrtcUnderline] & kVgaCrtcDwords ? 2 : crtc_[kVgaCrtcMode] & kVgaCrtcBytes ? 0 : 1;
            for (uint32_t x = 0; x < p.width; ++x) *to++ = colors[cells_[(row + x / 4u) << shift & (kPlane - 1u)] >> x % 4u * 8u & 0xFFu];
            continue;
        }
        if (wide) {
            const uint32_t row = start * 4u + y * pitch;
            if (const uint8_t* from = row + p.width <= 0x10000 ? vm.at(base() + row, p.width) : nullptr)
                for (uint32_t x = 0; x < p.width; ++x) *to++ = colors[from[x]];
            else
                for (uint32_t x = 0; x < p.width; ++x) *to++ = colors[vm.get<uint8_t>(base() + ((row + x) & 0xFFFFu))];
            continue;
        }
        const uint32_t row = start * 2u + (y >> 1) * pitch, bits = quarter ? 2 : 1, each = 8 / bits;
        for (uint32_t x = 0; x < p.width; ++x) {
            const uint8_t b = vm.get<uint8_t>(base() + ((row + x / each) & 0x1FFFu) + (y & 1u) * 0x2000u);
            *to++ = colors[b >> (8u - bits - x % each * bits) & ((1u << bits) - 1u)];
        }
    }
    return true;
}

} // namespace vrtl
