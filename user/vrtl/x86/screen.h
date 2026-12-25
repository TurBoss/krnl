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
    virtual void hide() {} // another one shows the mode
};

// The first of two screens that shows a mode has it.
class Screens : public Screen {
public:
    Screens(Screen* first, Screen* second) : _screens{first, second} {}
    bool shows(const Vga& vga) const override { return (_screens[0] && _screens[0]->shows(vga)) || _screens[1]->shows(vga); }
    void frame(Machine& machine, uint64_t now) override;

private:
    Screen* _screens[2];
};

} // namespace vrtl
