// vrtl: the CMOS clock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace vrtl {

class Rtc {
public:
    void io(uint16_t port, bool in, uint8_t& v);

private:
    uint8_t index_ = 0, ram_[128]{};
};

} // namespace vrtl
