// Text console on a 32 bpp boot framebuffer: the embedded 8x8 font at double height, CSI cursor commands
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "boot_mods.h"
#include "boot_text.h"

namespace hal {

struct FbText {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0; // in pixels
    uint32_t fg = 0x00f0f4ff;
    volatile uint32_t* pixels = nullptr;
    uint32_t x = 0;
    uint32_t y = 0;
    enum class Escape { Text, Esc, Csi, Unsupported } escape = Escape::Text;
    utf8::Decoder text;
    uint32_t parameter = 0;
    bool has_parameter = false;
    uint32_t dirty_top = ~0u, dirty_bottom = 0; // rows changed since take_dirty(), for consoles that copy the frame

    void mark(uint32_t top, uint32_t bottom) {
        if (top < dirty_top) dirty_top = top;
        if (bottom > dirty_bottom) dirty_bottom = bottom > height ? height : bottom;
    }

    bool take_dirty(uint32_t& top, uint32_t& bottom) {
        if (dirty_top >= dirty_bottom) return false;
        top = dirty_top, bottom = dirty_bottom;
        dirty_top = ~0u, dirty_bottom = 0;
        return true;
    }

    void attach(uintptr_t address) {
        pixels = reinterpret_cast<volatile uint32_t*>(address);
        clear(0, height, 0, width);
    }

    void clear(uint32_t top, uint32_t bottom, uint32_t left, uint32_t right) {
        mark(top, bottom);
        for (uint32_t row = top; row < bottom; ++row)
            for (uint32_t col = left; col < right; ++col)
                pixels[row * stride + col] = 0;
    }

    void next_line() {
        x = 0;
        y += 16;
        // Keep the first line visible so a KVM user can distinguish krnl from the boot loader.
        if (y + 16 > height) y = height >= 32 ? 16 : 0;
        clear(y, y + 16, 0, width);
    }

    void csi(char command) {
        const uint32_t distance = (parameter ? parameter : 1u) * 8u;
        const uint32_t right_edge = width & ~7u;
        switch (command) {
        case 'C': x += distance < right_edge - x ? distance : right_edge - x; break;
        case 'D': x -= distance < x ? distance : x; break;
        case 'H': if (!has_parameter) x = y = 0; break;
        case 'J': if (parameter == 2) clear(0, height, 0, width); break;
        case 'K':
            if (parameter == 0) clear(y, y + 16, x, width);
            else if (parameter == 1) clear(y, y + 16, 0, x < right_edge ? x + 8u : width);
            else if (parameter == 2) clear(y, y + 16, 0, width);
            break;
        }
    }

    // Shell redraws use CSI. Keep the parser state across writes to /dev/kcons.
    bool consume_escape(char c) {
        if (c == '\x1b') {
            escape = Escape::Esc;
            return true;
        }
        if (escape == Escape::Text) return false;
        if (escape == Escape::Esc) {
            escape = c == '[' ? Escape::Csi : Escape::Text;
            parameter = 0;
            has_parameter = false;
            return true;
        }
        if (c >= '@' && c <= '~') {
            if (escape == Escape::Csi) csi(c);
            escape = Escape::Text;
        } else if (c >= '0' && c <= '9' && escape == Escape::Csi) {
            if (parameter < 4096) parameter = parameter * 10u + static_cast<uint32_t>(c - '0');
            has_parameter = true;
        } else if (c >= ' ' && c <= '?') {
            escape = Escape::Unsupported;
        } else {
            escape = Escape::Text;
            return false;
        }
        return true;
    }

    void put(char c) {
        if (!pixels || consume_escape(c)) return;
        if (c == '\r') { x = 0; return; }
        if (c == '\n') { next_line(); return; }
        if (c == '\b') { if (x >= 8) x -= 8; return; }
        if (static_cast<uint8_t>(c) >= ' ') text_cells(text, c, [&](uint8_t code) { cell(code); });
    }

    void cell(uint8_t code) {
        if (x + 8 > width) next_line();

        // The embedded 8x8 font is PSF1. Double its height for HDMI text.
        const uint8_t* glyph = g_mod_font8x8_start + 4 + code * 8;
        mark(y, y + 16);
        for (uint32_t row = 0; row < 16; ++row)
            for (uint32_t col = 0; col < 8; ++col)
                pixels[(y + row) * stride + x + col] = glyph[row / 2] & (0x80u >> col) ? fg : 0;
        x += 8;
    }

    void write(const char* str, size_t len) {
        for (size_t i = 0; i < len; ++i) put(str[i]);
    }
};

} // namespace hal
