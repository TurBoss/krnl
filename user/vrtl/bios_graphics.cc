// vrtl: the BIOS: pixels, and characters made of them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bios_data.h"
#include "dos.h"

#include <algorithm>

namespace vrtl {

using namespace hw;

uint8_t Bios::pixel(uint8_t page, uint32_t x, uint32_t y) const {
    if (x >= _width || y >= _height || text_mode()) return 0;
    Vga& vga = _machine->vga();
    switch (_layout) {
    case Layout::k256: return _vm.get<uint8_t>(kGraphics + y * 320u + x);
    case Layout::kLinear: return static_cast<uint8_t>(vga.vbe().pixel(x, y));
    case Layout::kPlanes: return vga.pixel(page * bda<uint16_t>(kPageBytes) + y * columns() + x / 8u, 7u - x % 8u);
    default: {
        const uint32_t bits = _width == 640 ? 1 : 2, each = 8u / bits;
        return static_cast<uint8_t>(_vm.get<uint8_t>(kText + (y & 1u) * 0x2000u + (y >> 1) * 80u + x / each) >> (8u - bits - x % each * bits) & ((1u << bits) - 1u));
    }
    }
}

void Bios::plot(uint8_t page, uint32_t x, uint32_t y, uint8_t color) {
    if (x >= _width || y >= _height || text_mode()) return;
    Vga& vga = _machine->vga();
    if (_layout == Layout::k256) return void(_vm.put(kGraphics + y * 320u + x, color));
    if (_layout == Layout::kLinear) return vga.vbe().set_pixel(x, y, color);
    if (color & 0x80u) color = pixel(page, x, y) ^ (color & 0x7Fu); // bit 7: exclusive or
    if (_layout == Layout::kPlanes) return vga.set_pixel(page * bda<uint16_t>(kPageBytes) + y * columns() + x / 8u, 7u - x % 8u, color);
    const uint32_t bits = _width == 640 ? 1 : 2, each = 8u / bits, shift = 8u - bits - x % each * bits, mask = ((1u << bits) - 1u) << shift;
    const uint32_t at = kText + (y & 1u) * 0x2000u + (y >> 1) * 80u + x / each;
    _vm.put(at, static_cast<uint8_t>((_vm.get<uint8_t>(at) & ~mask) | (static_cast<uint32_t>(color) << shift & mask)));
}

// A character of the font of INT 43h, and of INT 1Fh for the upper half in CGA modes
void Bios::draw(uint8_t page, uint8_t c, uint8_t color, uint32_t row, uint32_t column) {
    const uint32_t height = std::min<uint32_t>(bda<uint16_t>(kCharHeight), Vga::kGlyph);
    if (!height) return;
    const bool upper = c >= 0x80 && _layout == Layout::kCga, over = (color & 0x80u) && _layout != Layout::k256 && _layout != Layout::kLinear;
    const uint32_t vector = (upper ? 0x1F : 0x43) * 4u, at = linear(_vm.get<uint16_t>(vector + 2u), _vm.get<uint16_t>(vector)) + (upper ? c - 0x80u : c) * height;
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0, bits = _vm.get<uint8_t>(at + y); x < 8; ++x) {
            const bool set = bits & 0x80u >> x;
            if (set || !over) plot(page, column * 8u + x, row * height + y, set ? color : 0);
        }
}

} // namespace vrtl
