// vrtl: the console of the guest on the terminal
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "console.h"

#include "libc/poll.h"
#include "libc/unistd.h"

namespace vrtl {

constexpr int kEscape = 'a' & 0x1F;

void Console::open() {
    if (tcgetattr(0, &saved_) != 0) return;
    termios raw = saved_;
    cfmakeraw(&raw);
    raw_ = tcsetattr(0, TCSANOW, &raw) == 0;
}

Console::~Console() {
    if (raw_) tcsetattr(0, TCSANOW, &saved_);
}

int Console::read(int ms) {
    if (eof_) {
        if (ms > 0) poll(nullptr, 0, ms);
        return -1;
    }
    pollfd p{.fd = 0, .events = POLLIN, .revents = 0};
    if (poll(&p, 1, ms) <= 0) return -1;
    uint8_t c = 0;
    if (::read(0, &c, 1) != 1) {
        eof_ = true;
        return -1;
    }
    if (escape_) {
        escape_ = false;
        quit_ = c == 'x';
        return c == kEscape ? c : -1;
    }
    escape_ = raw_ && c == kEscape;
    return escape_ ? -1 : c;
}

} // namespace vrtl
