// vrtl: the console of the guest on the terminal
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include "libc/termios.h"

#include <stdint.h>

namespace vrtl {

// Ctrl-A x ends the VM, Ctrl-A Ctrl-A sends a Ctrl-A.
class Console {
public:
    ~Console() { close(); }
    void open();
    void close();

    // Next typed byte, waiting up to ms (-1: until there is one), or -1. quit() tells of Ctrl-A x.
    int read(int ms);
    bool waits(int ms); // whether read() has a byte within that time
    bool quit() const { return _quit; }
    bool at_end() const { return _eof; }
    bool is_terminal() const { return _raw; } // the input is typed

    // Output goes out with flush().
    void write(uint8_t c);
    void flush();
    bool shares_errors() const { return _shared; } // output and errors go to the same terminal

private:
    termios _saved{};
    bool _raw = false, _eof = false, _quit = false, _escape = false, _shared = false;
    usr::Vec<uint8_t> _output;
};

} // namespace vrtl
