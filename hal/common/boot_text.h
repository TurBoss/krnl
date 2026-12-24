// UTF-8 text on the screens of the boot console, whose fonts have code page 437
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/cp437.h"
#include "abi/utf8.h"

namespace hal {

// Calls cell(code) for each column of what a byte completes; "?" stands for what the font does not have.
template <class Cell> void text_cells(utf8::Decoder& text, char byte, Cell&& cell) {
    text.feed(byte, [&](uint32_t c) {
        if (utf8::is_control(c)) return;
        const uint8_t code = c == utf8::kInvalid ? 0u : cp437::encode(c);
        for (uint32_t i = 0, n = utf8::width(c); i < n; ++i) cell(i != 0 ? static_cast<uint8_t>(' ') : code != 0 ? code : static_cast<uint8_t>('?'));
    });
}

} // namespace hal
