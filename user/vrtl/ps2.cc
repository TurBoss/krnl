// vrtl: the 8042 keyboard controller
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "ps2.h"

namespace vrtl {

using namespace hw;

void Ps2::answer(uint8_t v, uint8_t status) {
    data_ = v;
    status_ = static_cast<uint8_t>(kIdle | kPs2StatOutFull | status);
}

void Ps2::io(uint16_t port, bool in, uint8_t& v) {
    if (in) {
        v = port == kPs2Stat ? status_ : data_;
        if (port == kPs2Data) status_ = kIdle;
    } else if (port == kPs2Cmd) {
        command_ = 0;
        switch (v) {
        case kPs2CmdReadConfig: return answer(config_);
        case kPs2CmdTest: return answer(kPs2TestOk);
        case kPs2CmdTestKbd: return answer(0);
        case kPs2CmdWriteConfig:
        case kPs2CmdWriteAux:
        case kPs2CmdWriteOutput: command_ = v; return;
        case kPs2CmdReset: reset_ = true; return;
        default: return;
        }
    } else {
        const uint8_t command = command_;
        command_ = 0;
        if (command == kPs2CmdWriteConfig) config_ = v;
        else if (command != kPs2CmdWriteOutput) answer(kPs2Resend, static_cast<uint8_t>(kPs2StatTimeout | (command == kPs2CmdWriteAux ? kPs2StatAux : 0u)));
    }
}

void Ps2::next_key() {
    if (next_ == keys_.size() || (status_ & kPs2StatOutFull)) return;
    answer(keys_[next_++]);
    if (next_ == keys_.size()) keys_.clear(), next_ = 0;
}

} // namespace vrtl
