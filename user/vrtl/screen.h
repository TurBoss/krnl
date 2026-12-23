// vrtl: what shows the guest's screen and takes its keys
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "vga.h"

#include <stdint.h>

namespace vrtl {

class Machine;

class Screen {
public:
    virtual ~Screen() = default;
    // Whether it shows this mode; else its text goes to the terminal
    virtual bool shows(const Vga& vga) const = 0;
    // Called for each frame: shows what changed, and passes on the keys.
    virtual void frame(Machine& machine, uint64_t now) = 0;
};

} // namespace vrtl
