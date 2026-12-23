// vrtl: DOS: characters and lines of the console
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dos.h"

namespace vrtl {

void Dos::echo(uint8_t c) {
    if (c < ' ' && c != '\r' && c != '\n' && c != '\b' && c != '\t') put_char('^'), c = static_cast<uint8_t>(c + '@');
    put_char(c);
}

bool Dos::read_char(uint8_t& c) {
    if (!console_.is_terminal()) { // a file or pipe instead of the keyboard
        const int typed = console_.read(-1);
        if (typed < 0) return end(0, 0), false;
        c = typed == '\n' ? '\r' : static_cast<uint8_t>(typed);
        return true;
    }
    if (input_at_ < input_.size()) { // the second byte of a key without a character
        c = static_cast<uint8_t>(input_[input_at_++]);
        if (input_at_ == input_.size()) input_.clear(), input_at_ = 0;
        return true;
    }
    uint16_t code = 0;
    if (!key(true, code)) return again(), false;
    c = static_cast<uint8_t>(code);
    if (!c) input_ = static_cast<char>(code >> 8), input_at_ = 0;
    if (c == 3 && ah() != 0x07 && ah() != 0x06) {
        echo(c), put_char('\r'), put_char('\n');
        return end(0, 1), false;
    }
    return true;
}

// INT 21h, AH=0Ah
void Dos::read_line() {
    const uint32_t at = linear(g_->ds.selector, g_->rdx), max = vm_.get<uint8_t>(at);
    for (uint8_t c; read_char(c);) {
        if (c == '\r') {
            vm_.put(at + 1u, static_cast<uint8_t>(line_.size()));
            line_ += '\r';
            for (size_t i = 0; i < line_.size() && i < max; ++i) vm_.put(at + 2u + i, line_[i]);
            line_.clear();
            return put_char('\r');
        }
        if (c == '\b') {
            if (!line_.empty()) line_.pop_back(), put_char('\b'), put_char(' '), put_char('\b');
        } else if (!c) {
            read_char(c); // no editing keys
        } else if (line_.size() + 1u < max) {
            line_ += static_cast<char>(c);
            echo(c);
        } else {
            put_char(7);
        }
    }
}

} // namespace vrtl
