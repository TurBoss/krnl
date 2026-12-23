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
    void set_crtc(uint32_t reg, uint8_t v) { crtc_[reg] = v; }
    void set_attr(uint32_t reg, uint8_t v) { attr_[reg] = v; }
    uint8_t crtc(uint32_t reg) const { return crtc_[reg]; }
    uint8_t attr(uint32_t reg) const { return attr_[reg]; }
    uint8_t (&dac(uint32_t i))[3] { return dac_[i & 0xFFu]; }
    uint8_t (&glyph(uint32_t c))[32] { return font_[c & 0xFFu]; } // of text modes

    static constexpr uint32_t kWindow = 0xA0000, kPlane = 0x10000;
    bool planar() const; // the window shows the planes
    uint8_t load(uint32_t at);
    void store(uint32_t at, uint8_t v);
    void unchain(const uint8_t* from); // the planes take over the linear memory
    void chain(uint8_t* to) const;

    bool graphics() const { return gc_[hw::kVgaGcMisc] & hw::kVgaGcGraphics; }
    // The picture on the screen; false if the mode is not implemented
    bool render(Vm& vm, uint64_t now, Picture& p) const;

private:
    uint32_t color(uint8_t dac) const;
    uint32_t palette(uint8_t attribute) const { return color(static_cast<uint8_t>((attr_[attribute & 15u] & 0x3Fu) | (attr_[hw::kVgaAttrSelect] & 0x0Cu) << 4)); }
    uint32_t lines() const;
    uint32_t base() const;
    void render_text(Vm& vm, uint64_t now, Picture& p) const;

    uint8_t seq_[hw::kVgaSeqRegs]{}, crtc_[hw::kVgaCrtcRegs]{}, gc_[hw::kVgaGcRegs]{}, attr_[hw::kVgaAttrRegs]{};
    uint8_t seq_index_ = 0, crtc_index_ = 0, gc_index_ = 0, attr_index_ = 0, misc_ = 0;
    bool attr_data_ = false; // the next write to 3C0h is data
    uint8_t dac_[256][3]{}, dac_mask_ = 0xFF, dac_read_ = 0, dac_write_ = 0, dac_part_ = 0;
    uint8_t font_[256][32]{};
    std::vector<uint32_t> cells_{};
    uint32_t latch_ = 0;
};

// Fonts of code page 437
constexpr uint32_t kFont8 = 256 * 8, kFont16 = 256 * 16;
extern const uint8_t* const g_font8;
extern const uint8_t* const g_font16;

} // namespace vrtl
