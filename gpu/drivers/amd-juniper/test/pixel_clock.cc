// Host checks for Juniper PPLL1 programming and lock failure recovery.
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-juniper/pixel_clock.h"
#include <cassert>
#include <cstring>

int main() {
    uint32_t regs[0x13000 / 4]{};
    auto set = [&](unsigned r, uint32_t v) { regs[r/4] = v; };
    set(0x4000, 0x68ba1002);
    set(0x402c, 0x23121787);
    set(0x4e0, 1);
    set(0x330, 1);
    set(0x400, 0x2001);
    set(0x404, 0x002c0016);
    set(0x408, 0x12);
    set(0x418, 0x2aaac);
    set(0x41c, 0x10);
    set(0x420, 0x00310008);
    set(0x424, 0x090cf704);
    uint32_t before[sizeof regs / 4];
    memcpy(before, regs, sizeof regs);
    auto read = [&](unsigned r) { return regs[r/4]; };
    unsigned attempts = 0, writes = 0;
    bool fail = false;
    auto write = [&](unsigned r, uint32_t v) {
        ++writes;
        if (r == 0x420 && (v & 1)) v &= ~0x300000u;
        if (r == 0x434 && v == 1) ++attempts;
        if (r == 0x41c && v) assert((read(0x420) & 0x300008) == 0x300008);
        if (r == 0x400 || r == 0x408 || r == 0x424)
            assert(!read(0x41c) && (read(0x420) & 3) == 3);
        set(r, v);
    };
    auto delay = [&](unsigned us) {
        if (us == 10 && (!fail || attempts != 1)) {
            assert(!(read(0x420) & 0x2003));
            set(0x420, read(0x420) | 0x300000);
        }
    };
    auto clock = [&](bool hd) { return fb::juniper::set_pixel_clock(read, write, delay, fb::juniper::timing(hd ? 1920 : 1024, hd ? 1080 : 768)->pll); };
    set(0x12a70, 1);
    assert(!clock(true));
    set(0x12a70, 0);
    set(0x500, 1);
    assert(!clock(true) && !writes);
    set(0x500, 0);
    fail = true;
    assert(!clock(true) && attempts == 2);
    assert(!memcmp(before, regs, sizeof regs));
    fail = false;
    assert(clock(true));
    assert(read(0x400) == 0x2002 && read(0x404) == 0x00580010 && read(0x408) == 8);
    assert(read(0x424) == 0x091c1704 && !read(0x418));
    assert(clock(false));
    before[0x330/4] = 0; // non-VGA source
    assert(!memcmp(before, regs, sizeof regs));
}
