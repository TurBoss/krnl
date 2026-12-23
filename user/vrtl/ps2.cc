// vrtl: the 8042 keyboard controller
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "ps2.h"

namespace vrtl {

using namespace hw;

void Ps2::answer(uint8_t v, uint8_t status) {
    _data = v;
    _status = static_cast<uint8_t>(kIdle | kPs2StatOutFull | status);
}

void Ps2::io(uint16_t port, bool in, uint8_t& v) {
    if (in) {
        v = port == kPs2Stat ? _status : _data;
        if (port == kPs2Data) _status = kIdle;
    } else if (port == kPs2Cmd) {
        _command = 0;
        switch (v) {
        case kPs2CmdReadConfig: return answer(_config);
        case kPs2CmdTest: return answer(kPs2TestOk);
        case kPs2CmdTestKbd: return answer(0);
        case kPs2CmdWriteConfig:
        case kPs2CmdWriteAux:
        case kPs2CmdWriteOutput: _command = v; return;
        case kPs2CmdReset: _reset = true; return;
        default: return;
        }
    } else {
        const uint8_t command = _command;
        _command = 0;
        if (command == kPs2CmdWriteConfig) _config = v;
        else if (command != kPs2CmdWriteOutput) answer(kPs2Resend, static_cast<uint8_t>(kPs2StatTimeout | (command == kPs2CmdWriteAux ? kPs2StatAux : 0u)));
    }
}

void Ps2::next_key() {
    if (_next == _keys.size() || (_status & kPs2StatOutFull)) return;
    answer(_keys[_next++]);
    if (_next == _keys.size()) _keys.clear(), _next = 0;
}

} // namespace vrtl
