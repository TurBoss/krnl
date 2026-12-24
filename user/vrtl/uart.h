// vrtl: a 16550 UART
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hw/uart16550.h"

#include <stddef.h>
#include <stdint.h>

namespace vrtl {

class Console;

// Guest output goes to a buffer that flush() writes to the console.
class Uart {
public:
    // pc: OUT2 of the modem control register gates the interrupt, as the wiring of a PC has it
    explicit Uart(Console& console, bool pc = true) : _console(console), _pc(pc) {}
    void io(uint32_t reg, bool in, uint8_t& v);
    bool irq() const { return (!_pc || (_mcr & hw::kUartMcrOut2) != 0) && iir() != hw::kUartIirNone; }
    bool waiting() const { return _tx_count != 0; } // for flush()
    size_t room() const { return sizeof(_rx) - _rx_count; }
    void receive(uint8_t c);
    void flush();

private:
    uint8_t iir() const;
    uint8_t msr() const;

    Console& _console;
    bool _pc;
    uint8_t _ier = 0, _lcr = 0, _mcr = 0, _scr = 0, _fcr = 0;
    uint16_t _divisor = 1;
    bool _thre_irq = false;
    uint8_t _rx[16]{}; // the FIFO of the chip
    size_t _rx_head = 0, _rx_count = 0;
    uint8_t _tx[256]{};
    size_t _tx_count = 0;
};

} // namespace vrtl
