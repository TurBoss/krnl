// vrtl: the CMOS clock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "rtc.h"

#include "hw/mc146818.h"
#include "libc/time.h"

namespace vrtl {

using namespace hw;

void Rtc::io(uint16_t port, bool in, uint8_t& v) {
    if (port == kCmosIndex) {
        if (in) v = 0xFF;
        else _index = v & 0x7Fu;
        return;
    }
    if (!in) {
        _ram[_index] = v;
        return;
    }
    const time_t now = time(nullptr);
    tm t{};
    gmtime_r(&now, &t);
    auto bcd = [](int n) { return static_cast<uint8_t>(n / 10 << 4 | n % 10); };
    switch (_index) {
    case kRtcSeconds: v = bcd(t.tm_sec); return;
    case kRtcMinutes: v = bcd(t.tm_min); return;
    case kRtcHours: v = bcd(t.tm_hour); return;
    case kRtcDay: v = bcd(t.tm_mday); return;
    case kRtcMonth: v = bcd(t.tm_mon + 1); return;
    case kRtcYear: v = bcd(t.tm_year % 100); return;
    case kRtcRegA: v = 0x26; return; // 32768 Hz, not updating
    case kRtcRegB: v = kRtcB24h; return;
    case kRtcRegC: v = 0; return;
    case kRtcRegD: v = kRtcDValid; return;
    default: v = _ram[_index]; return;
    }
}

} // namespace vrtl
