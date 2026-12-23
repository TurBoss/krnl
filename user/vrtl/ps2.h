// vrtl: the 8042 keyboard controller
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include "hw/i8042.h"

#include <stddef.h>
#include <stdint.h>

namespace vrtl {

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

} // namespace vrtl
