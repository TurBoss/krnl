// vrtl: the two 8259A interrupt controllers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "pic.h"

#include "hw/i8259.h"

namespace vrtl {

using namespace hw;

void Pic::set_line(uint32_t line, bool high) {
    const uint8_t bit = static_cast<uint8_t>(1u << line);
    if (level & bit) irr_ = static_cast<uint8_t>(high ? irr_ | bit : irr_ & ~bit);
    else if (high && !(lines_ & bit)) irr_ |= bit;
    lines_ = static_cast<uint8_t>(high ? lines_ | bit : lines_ & ~bit);
}

int32_t Pic::pending() const {
    const uint32_t want = irr_ & ~imr_ & 0xFFu;
    if (want == 0) return -1;
    const int32_t line = __builtin_ctz(want);
    return isr_ != 0 && __builtin_ctz(isr_) <= line ? -1 : line;
}

uint8_t Pic::ack(uint32_t line) {
    const uint8_t bit = static_cast<uint8_t>(1u << line);
    if (!(level & bit)) irr_ &= static_cast<uint8_t>(~bit);
    if (!auto_eoi_) isr_ |= bit;
    return static_cast<uint8_t>(base_ + line);
}

void Pic::write_cmd(uint8_t v) {
    if (v & kPicIcw1) {
        icw4_ = v & kPicIcw1Icw4;
        single_ = v & kPicIcw1Single;
        init_ = 2;
        irr_ = isr_ = imr_ = 0;
        auto_eoi_ = read_isr_ = false;
    } else if (v & kPicOcw3) {
        if (v == kPicReadIrr || v == kPicReadIsr) read_isr_ = v == kPicReadIsr;
    } else if ((v & 0xE0u) == kPicEoi) {
        isr_ &= static_cast<uint8_t>(isr_ - 1u);
    } else if ((v & 0xE0u) == kPicEoiSpecific) {
        isr_ &= static_cast<uint8_t>(~(1u << (v & 7u)));
    }
}

void Pic::write_data(uint8_t v) {
    if (init_ == 0) {
        imr_ = v;
        return;
    }
    if (init_ == 2) base_ = v & 0xF8u;
    if (init_ == 4) auto_eoi_ = v & kPicIcw4AutoEoi;
    if (init_ == 2 && single_) init_ = 3;
    init_ = init_ == 2 ? 3 : init_ == 3 && icw4_ ? 4 : 0;
}

void Pics::set_irq(uint32_t irq, bool high) {
    if (irq < 8) master_.set_line(irq, high);
    else slave_.set_line(irq - 8u, high);
    master_.set_line(kPicCascadeIrq, slave_.pending() >= 0);
}

uint8_t Pics::ack() {
    const int32_t line = master_.pending();
    if (line < 0) return master_.ack(7); // spurious
    const uint8_t vector = master_.ack(static_cast<uint32_t>(line));
    if (line != static_cast<int32_t>(kPicCascadeIrq)) return vector;
    const int32_t second = slave_.pending();
    const uint8_t from_slave = slave_.ack(second < 0 ? 7u : static_cast<uint32_t>(second));
    master_.set_line(kPicCascadeIrq, false);
    return from_slave;
}

bool Pics::io(uint16_t port, bool in, uint8_t& v) {
    if (port == kElcr1 || port == kElcr2) {
        Pic& pic = port == kElcr1 ? master_ : slave_;
        if (in) v = pic.level;
        else pic.level = v;
        return true;
    }
    const bool master = port == kPic1Cmd || port == kPic1Data;
    if (!master && port != kPic2Cmd && port != kPic2Data) return false;
    Pic& pic = master ? master_ : slave_;
    const bool cmd = port == kPic1Cmd || port == kPic2Cmd;
    if (in) v = cmd ? pic.read_cmd() : pic.read_data();
    else if (cmd) pic.write_cmd(v);
    else pic.write_data(v);
    master_.set_line(kPicCascadeIrq, false); // a new edge if the second one still has some
    master_.set_line(kPicCascadeIrq, slave_.pending() >= 0);
    return true;
}

} // namespace vrtl
