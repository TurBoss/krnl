// vrtl: the VGA's picture in the graphics modes, from its registers and memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vga.h"

#include "vm.h"

namespace vrtl {

using namespace hw;

uint32_t Vga::color(uint8_t i) const {
    const uint8_t* c = _dac[i & _dac_mask];
    auto wide = [this](uint8_t v) { return static_cast<uint32_t>(_dac_bits == 8 ? v : v << 2 | v >> 4); };
    return wide(c[0]) << 16 | wide(c[1]) << 8 | wide(c[2]);
}

uint32_t Vga::palette(uint32_t attribute) const {
    const uint32_t p = _attr[attribute & _attr[kVgaAttrPlanes] & 15u] & 0x3Fu, select = _attr[kVgaAttrSelect];
    return color(static_cast<uint8_t>(_attr[kVgaAttrMode] & kVgaAttrSelect54 ? (p & 15u) | (select & 15u) << 4 : p | (select & 0x0Cu) << 4));
}

uint32_t Vga::base() const {
    constexpr uint32_t kBases[] = {0xA0000, 0xA0000, 0xB0000, 0xB8000};
    return kBases[_gc[kVgaGcMisc] >> 2 & 3u];
}

uint32_t Vga::shift() const { return _crtc[kVgaCrtcUnderline] & kVgaCrtcDwords ? 2 : _crtc[kVgaCrtcMode] & kVgaCrtcBytes ? 0 : 1; }

// Row y of the picture has step lines of the screen, and a row of memory scans of those after doubling. Below the split
// the screen starts again at address 0.
Vga::Row Vga::row(uint32_t y, uint32_t step, uint32_t scans) const {
    const uint32_t compare = _crtc[kVgaCrtcCompare] | (_crtc[kVgaCrtcOverflow] & 0x10u) << 4 | (_crtc[kVgaCrtcMaxScan] & 0x40u) << 3, line = y * step;
    const bool split = line > compare;
    const uint32_t n = split ? (line - compare - 1u) / step : y + (_crtc[kVgaCrtcPreset] & 0x1Fu) % scans;
    const bool pans = !split || !(_attr[kVgaAttrMode] & kVgaAttrPanTop);
    return {(split ? 0 : start()) + (pans ? _crtc[kVgaCrtcPreset] >> 5 & 3u : 0) + n / scans * _crtc[kVgaCrtcOffset] * 2u, n % scans, pans ? _attr[kVgaAttrPan] & 15u : 0};
}

// The CGA's memory: even and odd lines apart, two pixels or one in a bit pair
void Vga::render_cga(Vm& vm, Picture& p) const {
    const uint32_t bits = _gc[kVgaGcMode] & kVgaGcShift2 ? 2 : 1, each = 8 / bits, s = shift();
    p.width = (_crtc[kVgaCrtcColumns] + 1u) * 8u, p.sy = doubled(), p.height = lines() / p.sy;
    p.pixels.resize(size_t{p.width} * p.height);
    uint32_t colors[4], *to = p.pixels.data();
    for (uint32_t i = 0; i < 4; ++i) colors[i] = palette(i);
    for (uint32_t y = 0; y < p.height; ++y) {
        const Row r = row(y, p.sy, scans());
        for (uint32_t x = 0; x < p.width; ++x) {
            const uint8_t b = vm.get<uint8_t>(base() + ((((r.address + x / 8u) << s) + x % 8u / each) & 0x1FFFu) + (r.scan & 1u) * 0x2000u);
            *to++ = colors[b >> (8u - bits - x % each * bits) & ((1u << bits) - 1u)];
        }
    }
}

void Vga::render_16(Picture& p) const {
    p.width = (_crtc[kVgaCrtcColumns] + 1u) * 8u, p.sy = doubled() * scans(), p.height = lines() / p.sy;
    p.pixels.resize(size_t{p.width} * p.height);
    uint32_t colors[16], *to = p.pixels.data();
    for (uint32_t i = 0; i < 16; ++i) colors[i] = palette(i);
    const uint32_t s = shift();
    for (uint32_t y = 0; y < p.height; ++y) {
        const Row r = row(y, p.sy, 1);
        uint32_t cell = _cells[cells(r.address << s)];
        for (uint32_t x = r.pan & 7u, end = x + p.width; x < end; ++x) {
            if (x % 8u == 0) cell = _cells[cells((r.address + x / 8u) << s)];
            *to++ = colors[(cell >> (7u - x % 8u) & 0x01010101u) * 0x10204080u >> 28]; // a bit of each plane
        }
    }
}

// Four pixels at an address, one in each plane: mode 13h, and mode X without chain 4
void Vga::render_256(Vm& vm, Picture& p) const {
    p.width = (_crtc[kVgaCrtcColumns] + 1u) * 4u, p.sy = doubled() * scans(), p.height = lines() / p.sy;
    p.pixels.resize(size_t{p.width} * p.height);
    uint32_t colors[256], *to = p.pixels.data();
    for (uint32_t i = 0; i < 256; ++i) colors[i] = color(static_cast<uint8_t>(i));
    const uint8_t* const linear = view() == View::kChained ? vm.at(kWindow, kPlane) : nullptr;
    const uint32_t s = shift();
    for (uint32_t y = 0; y < p.height; ++y) {
        const Row r = row(y, p.sy, 1);
        for (uint32_t x = r.pan / 2u, end = x + p.width; x < end; ++x) {
            const uint32_t at = cells((r.address + x / 4u) << s);
            *to++ = colors[linear ? linear[(at & 0xFFFCu) + x % 4u] : _cells[at] >> x % 4u * 8u & 0xFFu];
        }
    }
}

void Vga::render(Vm& vm, uint64_t now, Picture& p) const {
    p.sx = p.sy = 1;
    if (_vbe.mode()) {
        uint32_t colors[256];
        for (uint32_t i = 0; i < 256; ++i) colors[i] = color(static_cast<uint8_t>(i));
        _vbe.render(colors, p);
    } else {
        if (!graphics()) render_text(vm, now, p);
        else if (_gc[kVgaGcMode] & kVgaGcShift256) render_256(vm, p);
        else if (_crtc[kVgaCrtcMode] & kVgaCrtcNoCga) render_16(p);
        else render_cga(vm, p);
        p.sx = p.width <= 400 ? 2 : 1;
    }
    if (_seq[kVgaSeqClock] & kVgaSeqScreenOff) p.pixels.assign(p.pixels.size(), 0);
}

} // namespace vrtl
