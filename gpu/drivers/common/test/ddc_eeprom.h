// The monitor on the DDC lines for models of cards in host tests: a bit-level I2C EEPROM at 0x50 serving the EDID
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <vector>

namespace emu {

// update() with the levels the card drives on SCL and SDA (true: released); line_sda() is what the card reads back
struct DdcSlave {
    std::vector<uint8_t> edid;
    bool scl = true, sda = true, out = true, ack = false, master_ack = false;
    enum { kIdle, kAddr, kOffset, kRead } mode = kIdle;
    uint32_t bit = 0, byte = 0, offset = 0;
    bool line_sda() const { return sda && out; }
    void update(bool nscl, bool nsda) {
        if (scl && nscl && sda != nsda) { // start or stop
            mode = nsda ? kIdle : kAddr, bit = byte = 0, out = true, ack = false;
        } else if (!scl && nscl) { // rising: data is valid
            if (ack && mode == kRead) master_ack = !(nsda && out);
            else if (!ack && (mode == kAddr || mode == kOffset)) byte = byte << 1 | nsda, ++bit;
        } else if (scl && !nscl && mode != kIdle) { // falling: the next bit
            if (ack) {
                ack = false, out = true;
                if (mode == kAddr) {
                    mode = byte >> 1 != 0x50 ? kIdle : byte & 1 ? kRead : kOffset;
                    if (mode == kRead) load();
                } else if (mode == kOffset) {
                    offset = byte;
                } else if (master_ack) {
                    ++offset, load();
                } else {
                    mode = kIdle;
                }
                if (mode != kRead) bit = byte = 0;
            } else if (mode == kRead) {
                if (++bit < 8) out = byte >> (7 - bit) & 1;
                else out = true, ack = true;
            } else if (bit == 8) {
                ack = true, out = mode == kOffset || byte >> 1 == 0x50 ? false : true;
            }
        }
        scl = nscl, sda = nsda;
    }
    void load() { byte = offset < edid.size() ? edid[offset] : 0xff, bit = 0, out = byte >> 7 & 1; }
};

} // namespace emu
