// vrtl: the console of the guest on the terminal
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "libc/termios.h"

#include <stdint.h>

namespace vrtl {

// Ctrl-A x ends the VM, Ctrl-A Ctrl-A sends a Ctrl-A.
class Console {
public:
    ~Console();
    void open();

    // Next typed byte, waiting up to ms (-1: until there is one), or -1. quit() tells of Ctrl-A x.
    int read(int ms);
    bool quit() const { return quit_; }
    bool at_end() const { return eof_; }

private:
    termios saved_{};
    bool raw_ = false, eof_ = false, quit_ = false, escape_ = false;
};

} // namespace vrtl
