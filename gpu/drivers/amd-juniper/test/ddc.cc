// Host checks for HDMI DDC1. Link with i2c/core/{core,algo_bit}.cc.
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-juniper/ddc.h"
#include <cassert>
#include <cstring>

namespace i2c {
void udelay(uint32_t) {}
}

int main() {
    uint8_t edid[256]{}, result[256]{};
    memset(edid + 1, 255, 6);
    edid[126] = 1;
    edid[127] = 5;
    edid[128] = 2;
    edid[255] = 254;
    uint32_t mask = 0x10004, a = 0x105, en = 4, board = 0x23121787;
    bool nack = false, stuck = false, started = false;
    unsigned writes = 0, cycle = 0, starts = 0, off = 0;
    auto read = [&](unsigned reg) -> uint32_t {
        switch (reg) {
        case 0x4000: return 0x68ba1002;
        case 0x402c: return board;
        case 0x6430: return mask;
        case 0x6434: return a;
        case 0x6438: return en;
        default: assert(reg == 0x643c);
        }
        if (stuck) return 0;
        if (started && !nack) {
            if (cycle == 9 || cycle == 18) return 1;
            if (cycle > 9 && starts % 2 == 0) {
                const unsigned bit = cycle - 10;
                if (bit < 128 * 9 && bit % 9 < 8)
                    return 1 | (((edid[off + bit / 9] >> (7 - bit % 9)) & 1) << 8);
            }
        }
        return 0x101 & ~en;
    };
    auto write = [&](unsigned reg, uint32_t value) {
        ++writes;
        if (reg == 0x6430) { mask = value; return; }
        if (reg == 0x6434) { a = value; return; }
        assert(reg == 0x6438 && (value & ~0x101u) == 4);
        if (mask == 0x105) {
            assert(a == 4);
            if (!(en & 1) && !(value & 1) && ((en ^ value) & 256)) {
                started = value & 256;
                if (started) { ++starts; cycle = 0; }
                else if (starts % 2) ++starts; // NAK before repeated START
            }
            if ((en & 1) && !(value & 1) && started) {
                ++cycle;
                const unsigned bit = !(value & 256);
                if (cycle <= 8) assert(bit == (((starts % 2 ? 0xa0 : 0xa1) >> (8 - cycle)) & 1));
                if (starts % 2 && cycle == 10) off = bit * 128;
            }
        }
        en = value;
    };
    auto test = [&](unsigned expected) {
        starts = cycle = 0;
        const auto bytes = fb::juniper::read_edid(read, write, [](unsigned){}, result);
        assert(bytes == expected && !memcmp(edid, result, bytes));
        assert(mask == 0x10004 && a == 0x105 && en == 4);
    };
    board = 0;
    test(0);
    assert(!writes);
    board = 0x23121787;
    test(256);
    edid[255] ^= 1;
    test(128);
    edid[127] ^= 1;
    test(0);
    edid[127] = 6;
    edid[126] = 0;
    test(128);
    nack = true;
    test(0);
    nack = false;
    stuck = true;
    test(0);
}
