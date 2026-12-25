// vrtl: the screen of the VGA's text modes on the terminal
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "term_screen.h"

#include "abi/cp437.h"
#include "libc/string.h"
#include "machine.h"

namespace vrtl {

// Without wrapping at the right edge: the last cell of the screen would scroll it.
constexpr char kEnter[] = "\x1b[?7l\x1b[2J", kLeave[] = "\x1b[0m\x1b[?7h\x1b[?25h";

TermScreen::~TermScreen() {
    if (!_used) return;
    put(kLeave);
    move(_rows ? _rows - 1u : 0u, 0);
    put("\r\n");
    _console.flush();
}

void TermScreen::put(const char* text) { _console.write(reinterpret_cast<const uint8_t*>(text), strlen(text)); }

void TermScreen::put_number(uint32_t n) {
    char digits[10];
    size_t count = 0;
    do digits[count++] = static_cast<char>('0' + n % 10u);
    while (n /= 10u);
    while (count) _console.write(static_cast<uint8_t>(digits[--count]));
}

void TermScreen::move(uint32_t row, uint32_t column) {
    if (row == _row && column == _column) return;
    put("\x1b["), put_number(row + 1u), put(";"), put_number(column + 1u), put("H");
    _row = row, _column = column;
}

// The colors of the VGA are blue, green and red from bit 0 on, those of a terminal the other way round.
void TermScreen::set_colors(uint8_t attribute, bool blinks) {
    const auto ansi = [](uint32_t c) { return (c & 1u) << 2 | (c & 2u) | (c & 4u) >> 2; };
    const uint32_t fore = attribute & 15u, back = attribute >> 4 & (blinks ? 7u : 15u);
    put("\x1b[0;"), put_number((fore & 8u ? 90u : 30u) + ansi(fore)), put(";"), put_number((back & 8u ? 100u : 40u) + ansi(back));
    if (blinks && (attribute & 0x80u)) put(";5");
    put("m");
    _attribute = attribute;
}

void TermScreen::frame(Machine& machine, uint64_t /*now*/) {
    if (!shows(machine.vga())) return;
    Vga::Text& t = _text;
    machine.vga().text(machine.vm(), t);
    if (!_used || t.columns != _columns || t.rows != _rows) {
        put(kEnter);
        _used = true, _columns = t.columns, _rows = t.rows;
        _shown.assign(t.cells.size(), 0xFFFF), _row = _column = _attribute = _cursor = kNone;
        for (size_t i = 0; i < t.cells.size(); ++i) _shown[i] = static_cast<uint16_t>(~t.cells[i]);
    }
    _row = _column = _attribute = kNone; // something else may have written to the terminal since the last frame
    bool drawn = false;
    for (uint32_t i = 0; i < t.cells.size(); ++i) {
        const uint16_t cell = t.cells[i];
        if (cell == _shown[i]) continue;
        _shown[i] = cell, drawn = true;
        move(i / t.columns, i % t.columns);
        if (static_cast<uint8_t>(cell >> 8) != _attribute) set_colors(static_cast<uint8_t>(cell >> 8), t.blinks);
        const uint32_t c = cp437::glyph(static_cast<uint8_t>(cell));
        if (c < 0x80u) _console.write(static_cast<uint8_t>(c));
        else if (c < 0x800u) _console.write(static_cast<uint8_t>(0xC0u | c >> 6)), _console.write(static_cast<uint8_t>(0x80u | (c & 0x3Fu)));
        else _console.write(static_cast<uint8_t>(0xE0u | c >> 12)), _console.write(static_cast<uint8_t>(0x80u | (c >> 6 & 0x3Fu))), _console.write(static_cast<uint8_t>(0x80u | (c & 0x3Fu)));
        _column = _column + 1u < t.columns ? _column + 1u : kNone; // at the edge it stays where it is
    }
    const uint32_t cursor = t.cursor ? t.cursor_row * t.columns + t.cursor_column : kNone;
    if (cursor == _cursor && !drawn) return;
    if (cursor != kNone) move(t.cursor_row, t.cursor_column);
    if ((cursor == kNone) != (_cursor == kNone) || _cursor == kNone) put(cursor == kNone ? "\x1b[?25l" : "\x1b[?25h");
    _cursor = cursor;
    _console.flush();
}

} // namespace vrtl
