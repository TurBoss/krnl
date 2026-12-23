// vrtl: a 16550 UART
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hw/uart16550.h"

#include <stddef.h>
#include <stdint.h>

namespace vrtl {

// Guest output goes to a buffer that flush() writes to a descriptor.
class Uart {
public:
    void io(uint32_t reg, bool in, uint8_t& v);
    bool irq() const { return (mcr_ & hw::kUartMcrOut2) != 0 && iir() != hw::kUartIirNone; }
    size_t room() const { return sizeof(rx_) - rx_count_; }
    void receive(uint8_t c);
    void flush(int fd);

private:
    uint8_t iir() const;
    uint8_t msr() const;

    uint8_t ier_ = 0, lcr_ = 0, mcr_ = 0, scr_ = 0, fcr_ = 0;
    uint16_t divisor_ = 1;
    bool thre_irq_ = false;
    uint8_t rx_[16]{}; // the FIFO of the chip
    size_t rx_head_ = 0, rx_count_ = 0;
    uint8_t tx_[256]{};
    size_t tx_count_ = 0;
    int tx_fd_ = 1;
};

} // namespace vrtl
