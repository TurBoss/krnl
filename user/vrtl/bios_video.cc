// vrtl: the BIOS: screen
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bios_data.h"
#include "dos.h"

#include "libc/string.h"

namespace vrtl {

using namespace hw;

uint32_t Bios::cell(uint8_t page, uint8_t row, uint8_t column) const { return kText + page * bda<uint16_t>(kPageBytes) + (row * kColumns + column) * 2u; }

void Bios::set_mode(uint8_t mode) {
    const bool keep = mode & 0x80u;
    mode &= 0x7Fu;
    set_bda(kMode, mode);
    set_bda(kWidth, static_cast<uint16_t>(mode == 0x13 ? 40 : kColumns));
    set_bda(kPageBytes, static_cast<uint16_t>(0x1000));
    for (uint32_t page = 0; page < 8; ++page) set_bda(kCursor + page * 2u, static_cast<uint16_t>(0));
    set_bda(kCursorShape, static_cast<uint16_t>(0x0607));
    set_bda(kPage, static_cast<uint8_t>(0));
    set_bda(kCrtc, static_cast<uint16_t>(0x3D4));
    set_bda(kLastRow, static_cast<uint8_t>(kRows - 1u));
    set_bda(kCharHeight, static_cast<uint16_t>(mode == 0x13 ? 8 : 16));
    if (keep) return;
    if (mode == 0x13) memset(vm_.at(kGraphics, 0x10000), 0, 0x10000);
    else
        for (uint32_t i = 0; i < 0x4000; ++i) vm_.put(kText + i * 2u, static_cast<uint16_t>(0x0720));
}

void Bios::scroll(uint8_t lines, uint8_t attribute, uint8_t top, uint8_t left, uint8_t bottom, uint8_t right, bool down) {
    const uint8_t page = bda<uint8_t>(kPage);
    if (bottom >= kRows) bottom = kRows - 1u;
    if (right >= kColumns) right = kColumns - 1u;
    if (top > bottom || left > right) return;
    const int height = bottom - top + 1;
    if (lines == 0 || lines > height) lines = static_cast<uint8_t>(height);
    for (int i = 0; i < height; ++i) {
        const int to = down ? bottom - i : top + i, from = down ? to - lines : to + lines;
        const bool blank = from < top || from > bottom;
        for (uint32_t x = left; x <= right; ++x)
            vm_.put(cell(page, static_cast<uint8_t>(to), static_cast<uint8_t>(x)),
                    blank ? static_cast<uint16_t>(attribute << 8 | ' ') : vm_.get<uint16_t>(cell(page, static_cast<uint8_t>(from), static_cast<uint8_t>(x))));
    }
}

void Bios::teletype(uint8_t c) {
    const uint8_t page = bda<uint8_t>(kPage);
    const uint16_t at = bda<uint16_t>(kCursor + page * 2u);
    uint8_t column = static_cast<uint8_t>(at), row = static_cast<uint8_t>(at >> 8);
    if (c == '\b') column = column ? static_cast<uint8_t>(column - 1u) : 0;
    else if (c == '\r') column = 0;
    else if (c == '\n') ++row;
    else if (c != 7) {
        if (bda<uint8_t>(kMode) <= 3) vm_.put(cell(page, row, column), c);
        if (++column >= kColumns) column = 0, ++row;
    }
    if (row >= kRows) {
        row = kRows - 1u;
        if (bda<uint8_t>(kMode) <= 3) scroll(1, vm_.get<uint8_t>(cell(page, row, column) + 1u), 0, 0, kRows - 1u, kColumns - 1u, false);
    }
    set_bda(kCursor + page * 2u, static_cast<uint16_t>(row << 8 | column));
}

void Bios::put_char(uint8_t c) {
    teletype(c);
    console_.write(c);
}

void Bios::video() {
    const uint8_t page = static_cast<uint8_t>(g_->rbx >> 8) & 7u;
    const uint32_t cursor = kCursor + page * 2u;
    const uint16_t at = bda<uint16_t>(cursor), cx = static_cast<uint16_t>(g_->rcx), dx = static_cast<uint16_t>(g_->rdx);
    const uint8_t row = static_cast<uint8_t>(at >> 8), column = static_cast<uint8_t>(at);
    switch (ah()) {
    case 0x00: return set_mode(al());
    case 0x01: return set_bda(kCursorShape, cx);
    case 0x02: return set_bda(cursor, dx);
    case 0x03: return set16(g_->rcx, bda<uint16_t>(kCursorShape)), set16(g_->rdx, at);
    case 0x05: return set_bda(kPage, static_cast<uint8_t>(al() & 7u));
    case 0x06:
    case 0x07:
        return scroll(al(), static_cast<uint8_t>(g_->rbx >> 8), static_cast<uint8_t>(cx >> 8), static_cast<uint8_t>(cx), static_cast<uint8_t>(dx >> 8), static_cast<uint8_t>(dx), ah() == 0x07);
    case 0x08: return set16(g_->rax, vm_.get<uint16_t>(cell(page, row, column)));
    case 0x09:
    case 0x0A:
        for (uint32_t i = 0; i < cx && row * kColumns + column + i < kRows * kColumns; ++i) {
            const uint32_t to = cell(page, row, column) + i * 2u;
            vm_.put(to, al());
            if (ah() == 0x09) vm_.put(to + 1u, static_cast<uint8_t>(g_->rbx));
        }
        return;
    case 0x0E: return put_char(al());
    case 0x0F:
        set16(g_->rax, bda<uint16_t>(kWidth) << 8 | bda<uint8_t>(kMode));
        return set_high(g_->rbx, bda<uint8_t>(kPage));
    case 0x12:
        if (static_cast<uint8_t>(g_->rbx) == 0x10) set16(g_->rbx, 3), set16(g_->rcx, 9); // colour, 256 KiB
        return;
    case 0x13: {
        const bool attributes = al() & 2u;
        uint32_t from = linear(g_->es.selector, g_->rbp);
        set_bda(cursor, dx);
        for (uint32_t i = 0; i < cx; ++i) {
            const uint8_t c = vm_.get<uint8_t>(from++), a = attributes ? vm_.get<uint8_t>(from++) : static_cast<uint8_t>(g_->rbx);
            const uint16_t to = bda<uint16_t>(cursor);
            if (c >= ' ') vm_.put(cell(page, static_cast<uint8_t>(to >> 8), static_cast<uint8_t>(to)) + 1u, a);
            put_char(c);
        }
        if (!(al() & 1u)) set_bda(cursor, at);
        return;
    }
    case 0x1A:
        if (al() == 0) set_low(g_->rax, 0x1A), set16(g_->rbx, 0x0008); // VGA with a colour monitor
        return;
    default: return;
    }
}

} // namespace vrtl
