// vrtl: the two 8259A interrupt controllers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace vrtl {

// One 8259A
class Pic {
public:
    void set_line(uint32_t line, bool high);
    int32_t pending() const; // the line to deliver, or -1
    bool in_service(uint32_t line) const { return isr_ >> line & 1u; }
    uint8_t ack(uint32_t line);
    uint8_t read_cmd() const { return read_isr_ ? isr_ : irr_; }
    uint8_t read_data() const { return imr_; }
    void write_cmd(uint8_t v);
    void write_data(uint8_t v);

    uint8_t level = 0; // ELCR

private:
    uint8_t lines_ = 0, irr_ = 0, isr_ = 0, imr_ = 0xFF, base_ = 0;
    uint8_t init_ = 0; // the next ICW to come through the data port, 0 = none
    bool icw4_ = false, single_ = false, auto_eoi_ = false, read_isr_ = false;
};

// Both 8259A as the PC wires them
class Pics {
public:
    void set_irq(uint32_t irq, bool high);
    void set_level(uint16_t irqs) { master_.level = static_cast<uint8_t>(irqs), slave_.level = static_cast<uint8_t>(irqs >> 8); }
    bool pending() const { return master_.pending() >= 0; }
    bool in_service(uint32_t line) const { return master_.in_service(line); }
    uint8_t ack();
    bool io(uint16_t port, bool in, uint8_t& v);

private:
    Pic master_, slave_;
};

} // namespace vrtl
