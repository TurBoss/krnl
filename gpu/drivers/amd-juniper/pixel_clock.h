// Juniper XT PPLL1, derived from AtomBIOS 113-110419-001 SetPixelClock v5.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "timings.h"

namespace fb::juniper {

// Caller maps through the last CRTC and disables CRTC0 before changing PPLL1.
// Keep the existing 24-bit TMDS clock route. No other head may be running.
template<class Read, class Write, class Delay>
bool set_pixel_clock(Read read, Write write, Delay delay_us, const Clock& target) {
    if (read(0x4000) != 0x68ba1002 || read(0x402c) != 0x23121787 ||
        (read(0x500) & 255) || (read(0x4e0) & 255) != 1) return false;
    constexpr uint32_t heads[] = {0, 0xc00, 0x9800, 0xa400, 0xb000, 0xbc00};
    for (auto off : heads)
        if (read(0x6e70 + off) & 0x10001) return false;

    const Clock old{read(0x400), read(0x404), read(0x408), read(0x418), read(0x424),
                    bool(read(0x420) & 0x80000000), read(0x330)};
    if ((read(0x420) & 0x0037000b) != 0x00310008 || read(0x41c) != 0x10 ||
        read(0x410) || read(0x414) || read(0x434) || old.source > 1 ||
        (old.ref & 0xffffff00u) != 0x2000 || !old.post || old.post > 255 ||
        old.feedback == UINT32_MAX || old.analog == UINT32_MAX || old.fraction == UINT32_MAX) return false;

    auto update = [&](uint32_t reg, uint32_t mask, uint32_t value) {
        write(reg, (read(reg) & ~mask) | value);
    };
    auto wait = [&](unsigned us) {
        (void)read(0x420); // drain posted MMIO before the settling interval
        delay_us(us);
    };
    auto program = [&](const Clock& c) {
        // AtomBIOS command 12, offsets 0x78..0x216. Gate the output,
        // suspend fractional feedback, reset, then power down the PLL.
        update(0x41c, 0x10, 0);
        write(0x418, 0);
        update(0x420, 0x80000008, 1);
        wait(5);
        update(0x420, 0, 2);
        wait(200);
        update(0x420, 0, 0x2000);
        write(0x330, c.source);
        write(0x424, c.analog);
        update(0x400, 0xff00, 0x2000);
        update(0x420, 0xff0000, 0x10000);
        update(0x434, 0, 1);
        write(0x400, c.ref);
        write(0x404, (c.feedback & 0xffff0000u) | 0x10);
        write(0x408, c.post);
        wait(100);
        write(0x434, 0);
        update(0x420, 2, 0);
        wait(1000);
        update(0x420, 1, 0);
        update(0x420, 0x2000, 0);
        for (unsigned i = 0; i < 1000; ++i) {
            wait(10);
            const auto control = read(0x420);
            if (control == UINT32_MAX || (control & 0x300000) != 0x300000) continue;
            // Firmware XGA can have fractional feedback. Restore that
            // only after integer lock, in the same order as the ROM.
            if (c.fraction) write(0x418, c.fraction & 0xffff);
            write(0x404, c.feedback);
            if (c.fraction) write(0x418, c.fraction);
            update(0x420, 0, 8);
            update(0x420, 0x80000000, c.divide_by_two ? 0x80000000u : 0u);
            update(0x41c, 0, 0x10);
            return read(0x400) == c.ref && read(0x404) == c.feedback &&
                   read(0x408) == c.post && read(0x418) == c.fraction &&
                   read(0x424) == c.analog && read(0x41c) == 0x10 &&
                   (read(0x420) & 0x8037000b) == (c.divide_by_two ? 0x80310008u : 0x00310008u);
        }
        return false;
    };
    if (program(target)) return true;
    program(old);
    return false;
}

} // namespace fb::juniper
