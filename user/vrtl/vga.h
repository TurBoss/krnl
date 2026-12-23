// vrtl: a VGA. In the modes with linear memory that is plain RAM of the guest; with planes each access comes here.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hw/vga.h"

#include <stdint.h>
#include <vector>

namespace vrtl {

class Vm;

struct Picture {
    uint32_t width = 0, height = 0; // pixels
    uint32_t sx = 1, sy = 1;        // the size of each on the screen
    std::vector<uint32_t> pixels{}; // 0x00RRGGBB
};

class Vga {
public:
    Vga();

    static bool has(uint16_t port) { return port >= hw::kVgaFirst && port <= hw::kVgaLast; }
    void io(uint16_t port, bool in, uint8_t& v, uint64_t now);

    // As a BIOS does: registers and palette of a mode; false if it is not implemented
    bool set_mode(uint8_t mode);
    void set_crtc(uint32_t reg, uint8_t v) { _crtc[reg] = v; }
    void set_attr(uint32_t reg, uint8_t v) { _attr[reg] = v; }
    uint8_t crtc(uint32_t reg) const { return _crtc[reg]; }
    uint8_t attr(uint32_t reg) const { return _attr[reg]; }
    uint8_t (&dac(uint32_t i))[3] { return _dac[i & 0xFFu]; }
    uint8_t (&glyph(uint32_t c))[32] { return _font[c & 0xFFu]; } // of text modes

    static constexpr uint32_t kWindow = 0xA0000, kPlane = 0x10000;
    bool planar() const; // the window shows the planes
    uint8_t load(uint32_t at);
    void store(uint32_t at, uint8_t v);
    void unchain(const uint8_t* from); // the planes take over the linear memory
    void chain(uint8_t* to) const;

    bool graphics() const { return _gc[hw::kVgaGcMisc] & hw::kVgaGcGraphics; }
    // The picture on the screen; false if the mode is not implemented
    bool render(Vm& vm, uint64_t now, Picture& p) const;

private:
    uint32_t color(uint8_t dac) const;
    uint32_t palette(uint8_t attribute) const { return color(static_cast<uint8_t>((_attr[attribute & 15u] & 0x3Fu) | (_attr[hw::kVgaAttrSelect] & 0x0Cu) << 4)); }
    uint32_t lines() const;
    uint32_t base() const;
    void render_text(Vm& vm, uint64_t now, Picture& p) const;

    uint8_t _seq[hw::kVgaSeqRegs]{}, _crtc[hw::kVgaCrtcRegs]{}, _gc[hw::kVgaGcRegs]{}, _attr[hw::kVgaAttrRegs]{};
    uint8_t _seq_index = 0, _crtc_index = 0, _gc_index = 0, _attr_index = 0, _misc = 0;
    bool _attr_data = false; // the next write to 3C0h is data
    uint8_t _dac[256][3]{}, _dac_mask = 0xFF, _dac_read = 0, _dac_write = 0, _dac_part = 0;
    uint8_t _font[256][32]{};
    std::vector<uint32_t> _cells{};
    uint32_t _latch = 0;
};

// Fonts of code page 437
constexpr uint32_t kFont8 = 256 * 8, kFont16 = 256 * 16;
extern const uint8_t* const g_font8;
extern const uint8_t* const g_font16;

} // namespace vrtl
