// vrtl: the BIOS: screen
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bios_data.h"
#include "dos.h"

#include "libc/stdio.h"
#include "libc/string.h"

namespace vrtl {

using namespace hw;

constexpr uint8_t kLastText = 3, kCga640 = 6, kVga256 = 0x13;

bool Bios::text_mode() const { return bda<uint8_t>(kMode) <= kLastText; }
uint32_t Bios::columns() const { return bda<uint16_t>(kWidth); }
uint32_t Bios::rows() const { return bda<uint8_t>(kLastRow) + 1u; }
uint32_t Bios::cell(uint8_t page, uint32_t row, uint32_t column) const { return kText + ((page * bda<uint16_t>(kPageBytes) + (row * columns() + column) * 2u) & 0x7FFFu); }

void Bios::set_mode(uint8_t mode) {
    const bool keep = mode & 0x80u;
    mode &= 0x7Fu;
    Vga& vga = _machine->vga();
    if (!vga.set_mode(mode)) {
        _console.flush();
        fprintf(stderr, "\r\nvrtl: video mode %02Xh is not implemented\r\n", mode);
        return;
    }
    _machine->update_window();
    const bool text = mode <= kLastText;
    const uint32_t width = vga.crtc(kVgaCrtcColumns) + 1u;
    set_bda(kMode, mode);
    set_bda(kWidth, static_cast<uint16_t>(mode == kVga256 ? width / 2u : width));
    set_bda(kPageBytes, static_cast<uint16_t>(text ? (width == 40 ? 0x800 : 0x1000) : mode == kVga256 ? 0 : 0x4000));
    for (uint32_t page = 0; page < 8; ++page) set_bda(kCursor + page * 2u, static_cast<uint16_t>(0));
    set_bda(kCursorShape, static_cast<uint16_t>(0x0D0E));
    set_bda(kPage, static_cast<uint8_t>(0));
    set_bda(kCrtc, kVgaCrtcIndex);
    set_bda(kLastRow, static_cast<uint8_t>(24));
    set_bda(kCharHeight, static_cast<uint16_t>(text ? 16 : 8));
    const uint16_t font[2] = {static_cast<uint16_t>(text ? kRomFont16 : kRomFont8), kRom};
    _vm.put(0x43 * 4u, font);
    show_cursor();
    if (keep) return;
    if (mode == kVga256) memset(_vm.at(kGraphics, 0x10000), 0, 0x10000);
    else if (!text) memset(_vm.at(kText, 0x8000), 0, 0x8000);
    else
        for (uint32_t i = 0; i < 0x4000; ++i) _vm.put(kText + i * 2u, static_cast<uint16_t>(0x0720));
}

// The cursor of the shown page to the hardware
void Bios::show_cursor() {
    Vga& vga = _machine->vga();
    if (!text_mode()) return;
    const uint8_t page = bda<uint8_t>(kPage);
    const uint16_t at = bda<uint16_t>(kCursor + page * 2u), shape = bda<uint16_t>(kCursorShape);
    const uint32_t start = page * bda<uint16_t>(kPageBytes) / 2u, cursor = start + (at >> 8) * columns() + (at & 0xFFu), height = bda<uint16_t>(kCharHeight);
    // Programs know the shapes of the 8 lines of a CGA.
    uint32_t first = shape >> 8 & 0x1Fu, last = shape & 0x1Fu;
    if (height > 8 && last <= 7 && first <= last) first = first > 3 ? first + height - 8u - 1u : first * height / 8u, last = last > 3 ? last + height - 8u - 1u : (last + 1u) * height / 8u - 1u;
    vga.set_crtc(kVgaCrtcCursorStart, static_cast<uint8_t>(first | (shape >> 8 & kVgaCrtcCursorOff))), vga.set_crtc(kVgaCrtcCursorEnd, static_cast<uint8_t>(last));
    vga.set_crtc(kVgaCrtcCursorHigh, static_cast<uint8_t>(cursor >> 8)), vga.set_crtc(kVgaCrtcCursorLow, static_cast<uint8_t>(cursor));
    vga.set_crtc(kVgaCrtcStartHigh, static_cast<uint8_t>(start >> 8)), vga.set_crtc(kVgaCrtcStartLow, static_cast<uint8_t>(start));
}

// --- Pixels ---

uint32_t Bios::pixel_at(uint32_t x, uint32_t y, uint32_t& bits, uint32_t& shift) const {
    const uint8_t mode = bda<uint8_t>(kMode);
    if (mode == kVga256) {
        bits = 8, shift = 0;
        return x < 320 && y < 200 ? kGraphics + y * 320u + x : 0;
    }
    bits = mode == kCga640 ? 1 : 2;
    const uint32_t each = 8u / bits;
    shift = 8u - bits - x % each * bits;
    return !text_mode() && x < 80u * each && y < 200 ? kText + (y & 1u) * 0x2000u + (y >> 1) * 80u + x / each : 0;
}

uint8_t Bios::pixel(uint32_t x, uint32_t y) const {
    uint32_t bits = 0, shift = 0;
    const uint32_t at = pixel_at(x, y, bits, shift);
    return at ? static_cast<uint8_t>(_vm.get<uint8_t>(at) >> shift & ((1u << bits) - 1u)) : 0;
}

void Bios::plot(uint32_t x, uint32_t y, uint8_t color) {
    uint32_t bits = 0, shift = 0;
    const uint32_t at = pixel_at(x, y, bits, shift);
    if (!at) return;
    if (bits == 8) return void(_vm.put(at, color));
    const uint32_t mask = ((1u << bits) - 1u) << shift, old = _vm.get<uint8_t>(at), v = static_cast<uint32_t>(color) << shift & mask;
    _vm.put(at, static_cast<uint8_t>(color & 0x80u ? old ^ v : (old & ~mask) | v)); // bit 7: exclusive or
}

// A character of the font of INT 43h, and of INT 1Fh for the upper half in CGA modes
void Bios::draw(uint8_t c, uint8_t color, uint32_t row, uint32_t column) {
    const uint32_t height = bda<uint16_t>(kCharHeight);
    const bool upper = c >= 0x80 && bda<uint8_t>(kMode) != kVga256;
    const uint16_t font[2] = {_vm.get<uint16_t>(upper ? 0x1F * 4u : 0x43 * 4u), _vm.get<uint16_t>((upper ? 0x1F * 4u : 0x43 * 4u) + 2u)};
    const uint32_t at = linear(font[1], font[0]) + (upper ? c - 0x80u : c) * height;
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0, bits = _vm.get<uint8_t>(at + y); x < 8; ++x) {
            const bool set = bits & 0x80u >> x;
            if (set || !(color & 0x80u) || upper) plot(column * 8u + x, row * height + y, set ? color : 0);
        }
}

// --- Characters ---

void Bios::scroll(uint8_t lines, uint8_t attribute, uint32_t top, uint32_t left, uint32_t bottom, uint32_t right, bool down) {
    if (bottom >= rows()) bottom = rows() - 1u;
    if (right >= columns()) right = columns() - 1u;
    if (top > bottom || left > right) return;
    const uint32_t height = bottom - top + 1u, n = lines == 0 || lines > height ? height : lines, unit = text_mode() ? 1 : bda<uint16_t>(kCharHeight);
    const uint8_t page = bda<uint8_t>(kPage);
    for (uint32_t i = 0; i < height * unit; ++i) {
        const uint32_t to = down ? (bottom + 1u) * unit - 1u - i : top * unit + i;
        const bool blank = i >= (height - n) * unit;
        const uint32_t from = down ? to - n * unit : to + n * unit;
        if (text_mode())
            for (uint32_t x = left; x <= right; ++x) _vm.put(cell(page, to, x), blank ? static_cast<uint16_t>(attribute << 8 | ' ') : _vm.get<uint16_t>(cell(page, from, x)));
        else
            for (uint32_t x = left * 8u; x < (right + 1u) * 8u; ++x) plot(x, to, blank ? attribute & 0x7Fu : pixel(x, from));
    }
}

void Bios::teletype(uint8_t c, uint8_t color) {
    const uint8_t page = bda<uint8_t>(kPage);
    const uint16_t at = bda<uint16_t>(kCursor + page * 2u);
    uint32_t column = at & 0xFFu, row = at >> 8;
    if (c == '\b') column -= column ? 1u : 0u;
    else if (c == '\r') column = 0;
    else if (c == '\n') ++row;
    else if (c != 7) {
        if (text_mode()) _vm.put(cell(page, row, column), c);
        else draw(c, color, row, column);
        if (++column >= columns()) column = 0, ++row;
    }
    if (row >= rows()) {
        row = rows() - 1u;
        scroll(1, text_mode() ? _vm.get<uint8_t>(cell(page, row, column) + 1u) : 0, 0, 0, row, columns() - 1u, false);
    }
    set_bda(kCursor + page * 2u, static_cast<uint16_t>(row << 8 | column));
    show_cursor();
}

void Bios::put_char(uint8_t c, uint8_t color) {
    teletype(c, color);
    if (!_machine->screen_shown()) _console.write(c);
}

// --- Services ---

// INT 10h, AH=10h: attribute registers and palette
void Bios::palette() {
    Vga& vga = _machine->vga();
    const uint8_t bl = static_cast<uint8_t>(_g->rbx), bh = static_cast<uint8_t>(_g->rbx >> 8);
    const uint32_t es_dx = linear(_g->es.selector, _g->rdx), first = static_cast<uint16_t>(_g->rbx), n = static_cast<uint16_t>(_g->rcx);
    switch (al()) {
    case 0x00:
        if (bl < kVgaAttrRegs) vga.set_attr(bl, bh);
        return;
    case 0x01: return vga.set_attr(0x11, bh);
    case 0x02:
        for (uint32_t i = 0; i < 17; ++i) vga.set_attr(i < 16 ? i : 0x11, _vm.get<uint8_t>(es_dx + i));
        return;
    case 0x03: return vga.set_attr(kVgaAttrMode, static_cast<uint8_t>(bl ? vga.attr(kVgaAttrMode) | kVgaAttrBlink : vga.attr(kVgaAttrMode) & ~kVgaAttrBlink));
    case 0x07: return bl < kVgaAttrRegs ? set_high(_g->rbx, vga.attr(bl)) : void();
    case 0x08: return set_high(_g->rbx, vga.attr(0x11));
    case 0x09:
        for (uint32_t i = 0; i < 17; ++i) _vm.put(es_dx + i, vga.attr(i < 16 ? i : 0x11));
        return;
    case 0x10: {
        uint8_t(&c)[3] = vga.dac(first);
        c[0] = static_cast<uint8_t>(_g->rdx >> 8 & 0x3Fu), c[1] = static_cast<uint8_t>(_g->rcx >> 8 & 0x3Fu), c[2] = static_cast<uint8_t>(_g->rcx & 0x3Fu);
        return;
    }
    case 0x12:
    case 0x17:
        for (uint32_t i = 0; i < n * 3u; ++i) {
            uint8_t& c = vga.dac(first + i / 3u)[i % 3u];
            if (al() == 0x12) c = _vm.get<uint8_t>(es_dx + i) & 0x3Fu;
            else _vm.put(es_dx + i, c);
        }
        return;
    case 0x15: {
        const uint8_t(&c)[3] = vga.dac(first);
        set_high(_g->rdx, c[0]), set_high(_g->rcx, c[1]), set_low(_g->rcx, c[2]);
        return;
    }
    default: return;
    }
}

// INT 10h, AH=11h: character generator
void Bios::fonts() {
    Vga& vga = _machine->vga();
    const uint8_t which = al() & 0x0Fu;
    const uint32_t rom = which == 2 || which == 3 ? kRomFont8 : kRomFont16;
    if (al() < 0x20) {
        const bool user = which == 0;
        const uint32_t height = user ? static_cast<uint8_t>(_g->rbx >> 8) : rom == kRomFont8 ? 8 : 16, from = user ? linear(_g->es.selector, _g->rbp) : linear(kRom, rom);
        const uint32_t first = user ? static_cast<uint16_t>(_g->rdx) : 0, n = user ? static_cast<uint16_t>(_g->rcx) : 256;
        if (!text_mode() || which == 3 || height == 0 || height > sizeof(vga.glyph(0))) return;
        for (uint32_t i = 0; i < n * height; ++i) vga.glyph(first + i / height)[i % height] = _vm.get<uint8_t>(from + i);
        if (al() < 0x10) return;
        set_bda(kCharHeight, static_cast<uint16_t>(height)); // and as many lines as fit
        set_bda(kLastRow, static_cast<uint8_t>(400u / height - 1u));
        set_bda(kPageBytes, static_cast<uint16_t>((400u / height * columns() * 2u + 0xFFu) & ~0xFFu));
        vga.set_crtc(kVgaCrtcMaxScan, static_cast<uint8_t>((vga.crtc(kVgaCrtcMaxScan) & ~0x1Fu) | (height - 1u)));
        return show_cursor();
    }
    if (al() == 0x30) {
        const uint8_t bh = static_cast<uint8_t>(_g->rbx >> 8);
        uint16_t at[2] = {static_cast<uint16_t>(bh == 6 || bh == 2 ? kRomFont16 : bh == 4 ? kRomFont8 + 0x400 : kRomFont8), kRom};
        if (bh < 2)
            for (uint32_t i = 0; i < 2; ++i) at[i] = _vm.get<uint16_t>((bh ? 0x43 : 0x1F) * 4u + i * 2u);
        set_seg(_g->es, at[1]), set16(_g->rbp, at[0]);
        set16(_g->rcx, bda<uint16_t>(kCharHeight));
        return set_low(_g->rdx, bda<uint8_t>(kLastRow));
    }
    if (al() > 0x24) return;
    const uint16_t at[2] = {al() <= 0x21 ? static_cast<uint16_t>(_g->rbp) : static_cast<uint16_t>(rom), al() <= 0x21 ? _g->es.selector : kRom};
    _vm.put((al() == 0x20 ? 0x1F : 0x43) * 4u, at);
    if (al() != 0x20) set_bda(kCharHeight, al() == 0x21 ? static_cast<uint16_t>(_g->rcx) : static_cast<uint16_t>(rom == kRomFont8 ? 8 : 16));
}

void Bios::video() {
    const uint8_t page = static_cast<uint8_t>(_g->rbx >> 8) & 7u, bl = static_cast<uint8_t>(_g->rbx);
    const uint32_t cursor = kCursor + page * 2u;
    const uint16_t at = bda<uint16_t>(cursor), cx = static_cast<uint16_t>(_g->rcx), dx = static_cast<uint16_t>(_g->rdx);
    const uint32_t row = at >> 8, column = at & 0xFFu;
    switch (ah()) {
    case 0x00: return set_mode(al());
    case 0x01: return set_bda(kCursorShape, cx), show_cursor();
    case 0x02: return set_bda(cursor, dx), show_cursor();
    case 0x03: return set16(_g->rcx, bda<uint16_t>(kCursorShape)), set16(_g->rdx, at);
    case 0x05: return set_bda(kPage, static_cast<uint8_t>(al() & 7u)), show_cursor();
    case 0x06:
    case 0x07: return scroll(al(), static_cast<uint8_t>(_g->rbx >> 8), cx >> 8, cx & 0xFFu, dx >> 8, dx & 0xFFu, ah() == 0x07);
    case 0x08: return set16(_g->rax, text_mode() ? _vm.get<uint16_t>(cell(page, row, column)) : 0);
    case 0x09:
    case 0x0A:
        for (uint32_t i = 0; i < cx && row * columns() + column + i < rows() * columns(); ++i) {
            const uint32_t x = column + i;
            if (!text_mode()) {
                draw(al(), bl, row + x / columns(), x % columns());
                continue;
            }
            _vm.put(cell(page, row, x), al());
            if (ah() == 0x09) _vm.put(cell(page, row, x) + 1u, bl);
        }
        return;
    case 0x0B: { // the palettes of a CGA
        Vga& vga = _machine->vga();
        if (page == 0) return vga.set_attr(0, static_cast<uint8_t>((bl & 7u) | (bl & 8u) << 1));
        for (uint32_t i = 1; i < 4; ++i) vga.set_attr(i, static_cast<uint8_t>((i * 2u + (bl & 1u)) | 0x10u));
        return;
    }
    case 0x0C: return plot(cx, dx, al());
    case 0x0D: return set_low(_g->rax, pixel(cx, dx));
    case 0x0E: return put_char(al(), bl);
    case 0x0F:
        set16(_g->rax, columns() << 8 | bda<uint8_t>(kMode));
        return set_high(_g->rbx, bda<uint8_t>(kPage));
    case 0x10: return palette();
    case 0x11: return fonts();
    case 0x12:
        if (bl == 0x10) set16(_g->rbx, 3), set16(_g->rcx, 9); // color, 256 KiB
        return;
    case 0x13: {
        const bool attributes = al() & 2u;
        uint32_t from = linear(_g->es.selector, _g->rbp);
        set_bda(cursor, dx);
        for (uint32_t i = 0; i < cx; ++i) {
            const uint8_t c = _vm.get<uint8_t>(from++), a = attributes ? _vm.get<uint8_t>(from++) : bl;
            const uint16_t to = bda<uint16_t>(cursor);
            if (c >= ' ' && text_mode()) _vm.put(cell(page, to >> 8, to & 0xFFu) + 1u, a);
            put_char(c, a);
        }
        if (!(al() & 1u)) set_bda(cursor, at), show_cursor();
        return;
    }
    case 0x1A:
        if (al() == 0) set_low(_g->rax, 0x1A), set16(_g->rbx, 0x0008); // VGA with a color monitor
        return;
    default: return;
    }
}

} // namespace vrtl
