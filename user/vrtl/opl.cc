// vrtl: the ports of an OPL3. Its sound comes from the sound server of the host, by the real chip if there is one
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "opl.h"

#include "libc/fcntl.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

Opl::~Opl() {
    if (_fd >= 0) close(_fd);
}

bool Opl::available() { return access(kOplPath, F_OK) == 0; }

uint8_t Opl::status(uint64_t now) const {
    uint8_t v = 0;
    if (_timers[0].ended(now, kOplTimer1Us)) v |= kOplStatusIrq | kOplStatusTimer1;
    if (_timers[1].ended(now, kOplTimer2Us)) v |= kOplStatusIrq | kOplStatusTimer2;
    return v;
}

void Opl::timer_control(uint8_t v, uint64_t now) {
    if (v & kOplTimerReset) { // clears the flags alone: running timers begin anew
        for (Timer& t : _timers)
            if (t.start != kNever) t.start = now;
        return;
    }
    const auto set = [now](Timer& t, bool on, bool masked) {
        t.masked = masked;
        if (!on) t.start = kNever;
        else if (t.start == kNever) t.start = now;
    };
    set(_timers[0], v & kOplTimer1Start, v & kOplTimer1Mask);
    set(_timers[1], v & kOplTimer2Start, v & kOplTimer2Mask);
}

void Opl::io(uint32_t port, bool in, uint8_t& v, uint64_t now) {
    if (in) {
        v = port == 0 ? status(now) : 0;
        return;
    }
    if (!(port & 1u)) {
        _bank = static_cast<uint8_t>(port >> 1), _reg = v;
        return;
    }
    if (!_bank && _reg >= kOplTimer1 && _reg <= kOplTimerControl) {
        if (_reg == kOplTimerControl) timer_control(v, now);
        else _timers[_reg - kOplTimer1].value = v;
        return;
    }
    if (_failed) return;
    if (_writes.empty()) _due = now + kCollectNs;
    (void)_writes.push({_bank, _reg, v, 0, static_cast<uint32_t>(now / 1000u)});
    if (_writes.size() >= kMost) flush();
}

void Opl::flush() {
    if (_fd < 0) _fd = open(kOplPath, O_WRONLY | O_CLOEXEC);
    const size_t n = _writes.size() * sizeof(abi::OplWrite);
    _failed = _fd < 0 || write(_fd, _writes.data(), n) != static_cast<ssize_t>(n);
    _writes.clear();
    _due = kNever;
}

} // namespace vrtl
