// vrtl: the console of the guest on the terminal
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "console.h"

#include "libc/poll.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace vrtl {

constexpr int kEscape = 'a' & 0x1F;

void Console::open() {
    _shared = isatty(1) && isatty(2);
    if (tcgetattr(0, &_saved) != 0) return;
    termios raw = _saved;
    cfmakeraw(&raw);
    _raw = tcsetattr(0, TCSANOW, &raw) == 0;
}

void Console::close() {
    flush();
    if (_raw) tcsetattr(0, TCSANOW, &_saved);
    _raw = false;
}

bool Console::waits(int ms) {
    pollfd p{.fd = 0, .events = POLLIN, .revents = 0};
    return !_eof && poll(&p, 1, ms) > 0;
}

void Console::write(uint8_t c) {
    constexpr size_t kEnough = 4096;
    _output.push(c);
    if (_output.size() >= kEnough) flush();
}

void Console::write(const uint8_t* p, size_t n) { _output.append(p, n); }

void Console::flush() {
    constexpr size_t kLog = 16384;
    if (_records) {
        if (const size_t n = _output.size(); n > 2u * kLog) {
            memmove(_output.data(), _output.data() + n - kLog, kLog);
            _output.resize(kLog);
        }
        return;
    }
    const uint8_t* p = _output.data();
    size_t n = _output.size();
    for (ssize_t w = 0; n && (w = ::write(_output_fd, p, n)) > 0; n -= static_cast<size_t>(w)) p += w;
    _output.clear();
}

void Console::print_log() {
    _records = false;
    flush();
}

int Console::read(int ms) {
    if (_eof) {
        if (ms > 0) poll(nullptr, 0, ms);
        return -1;
    }
    if (!waits(ms)) return -1;
    uint8_t c = 0;
    if (::read(0, &c, 1) != 1) {
        _eof = true;
        return -1;
    }
    if (_escape) {
        _escape = false;
        _quit = c == 'x';
        return c == kEscape ? c : -1;
    }
    _escape = _raw && c == kEscape;
    return _escape ? -1 : c;
}

} // namespace vrtl
