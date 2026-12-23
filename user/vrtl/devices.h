// vrtl: models of the PC's interrupt controllers, timer, UART and clock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include "hw/i8042.h"
#include "hw/i8254.h"
#include "hw/i8259.h"
#include "hw/mc146818.h"
#include "hw/uart16550.h"

#include <stddef.h>
#include <stdint.h>

namespace vrtl {

constexpr uint64_t kNever = ~0ull;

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

// Time is in nanoseconds of CLOCK_MONOTONIC.
class Pit {
public:
    bool io(uint16_t port, bool in, uint8_t& v, uint64_t now);
    uint64_t next_irq() const { return channels_[0].due; }
    bool irq_due(uint64_t now); // takes one interrupt of channel 0

private:
    struct Channel {
        uint8_t mode = 0, access = 3;
        bool gate = true, counting = false, high_next = false, latched = false;
        uint8_t low = 0;
        uint16_t latch = 0;
        uint32_t reload = 0;     // 1 .. 65536
        uint64_t start = 0;      // when it began to count, or counted ticks while the gate is low
        uint64_t due = kNever;   // the next rising edge of its output

        uint64_t ticks(uint64_t now) const;
        uint16_t count(uint64_t now) const;
        bool out(uint64_t now) const;
        void load(uint32_t value, uint64_t now);
        void set_gate(bool on, uint64_t now);
        uint8_t read(uint64_t now);
        void write(uint8_t v, uint64_t now);
    };
    Channel channels_[3];
    uint8_t port61_ = 0;
};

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

// The keyboard controller with a keyboard, which is only heard: there is no mouse
class Ps2 {
public:
    void io(uint16_t port, bool in, uint8_t& v);
    bool irq() const { return (status_ & (hw::kPs2StatOutFull | hw::kPs2StatAux)) == hw::kPs2StatOutFull && (config_ & hw::kPs2ConfigKbdIrq); }
    bool aux_irq() const { return (status_ & hw::kPs2StatOutFull) && (status_ & hw::kPs2StatAux) && (config_ & hw::kPs2ConfigAuxIrq); }
    bool reset() const { return reset_; }
    void enable() { config_ = hw::kPs2ConfigKbdIrq | hw::kPs2ConfigTranslate; } // as a BIOS does

    void key(uint8_t scan) { keys_.push(scan); } // of set 1, with bit 7 for the release
    size_t keys() const { return keys_.size() - next_; } // not yet moved
    void next_key(); // moves one to the output, if it is free

private:
    void answer(uint8_t v, uint8_t status = 0);

    static constexpr uint8_t kIdle = hw::kPs2StatSystem | hw::kPs2StatUnlocked;
    uint8_t status_ = kIdle, config_ = 0, data_ = 0, command_ = 0; // command_ waits for its data byte
    bool reset_ = false;
    usr::Vec<uint8_t> keys_;
    size_t next_ = 0;
};

class Rtc {
public:
    void io(uint16_t port, bool in, uint8_t& v);

private:
    uint8_t index_ = 0, ram_[128]{};
};

} // namespace vrtl
