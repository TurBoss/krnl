// vrtl: the console of the guest on the terminal
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "console.h"

#include "libc/poll.h"
#include "libc/unistd.h"

namespace vrtl {

constexpr int kEscape = 'a' & 0x1F;

void Console::open() {
    shared_ = isatty(1) && isatty(2);
    if (tcgetattr(0, &saved_) != 0) return;
    termios raw = saved_;
    cfmakeraw(&raw);
    raw_ = tcsetattr(0, TCSANOW, &raw) == 0;
}

Console::~Console() {
    flush();
    if (raw_) tcsetattr(0, TCSANOW, &saved_);
}

bool Console::waits(int ms) {
    pollfd p{.fd = 0, .events = POLLIN, .revents = 0};
    return !eof_ && poll(&p, 1, ms) > 0;
}

void Console::write(uint8_t c) {
    constexpr size_t kEnough = 4096;
    output_.push(c);
    if (output_.size() >= kEnough) flush();
}

void Console::flush() {
    const uint8_t* p = output_.data();
    size_t n = output_.size();
    for (ssize_t w = 0; n && (w = ::write(1, p, n)) > 0; n -= static_cast<size_t>(w)) p += w;
    output_.clear();
}

int Console::read(int ms) {
    if (eof_) {
        if (ms > 0) poll(nullptr, 0, ms);
        return -1;
    }
    if (!waits(ms)) return -1;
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
